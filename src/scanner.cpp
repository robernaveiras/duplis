#include "scanner.h"

#include "ai_verifier.h"
#include "cache.h"
#include "ffmpeg_extractor.h"
#include "fingerprint.h"
#include "matcher.h"

#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QMutex>
#include <QSet>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

Scanner::Scanner(QObject *parent) : QObject(parent) {}

Scanner::~Scanner() {
    cancel();
    if (m_worker && m_worker->joinable())
        m_worker->join();
}

void Scanner::cancel() {
    m_control.cancel();
}

void Scanner::setPaused(bool paused) {
    if (!m_running.load(std::memory_order_relaxed))
        return;
    if (m_control.isPaused() == paused)
        return;
    m_control.setPaused(paused);
    emit pausedChanged(paused);
}

void Scanner::start(const ScanOptions &options) {
    if (m_running.load(std::memory_order_relaxed))
        return;
    if (m_worker && m_worker->joinable())
        m_worker->join();

    m_control.reset();
    m_running.store(true, std::memory_order_relaxed);

    m_worker = std::make_unique<std::thread>([this, options]() {
        const auto progressFn = [this](const QString &stage, int cur, int tot, const QString &item) {
            QMetaObject::invokeMethod(
                this,
                [this, stage, cur, tot, item]() {
                    emit progressChanged(stage, cur, tot, item);
                },
                Qt::QueuedConnection);
        };

        ScanResult res = scanBlocking(options, &m_control, progressFn);
        m_control.setPaused(false);
        m_running.store(false, std::memory_order_relaxed);

        QMetaObject::invokeMethod(
            this,
            [this, res = std::move(res)]() {
                if (res.cancelled)
                    emit cancelled();
                else if (!res.error.isEmpty())
                    emit failed(res.error);
                else
                    emit finished(res.groups, res.stats);
            },
            Qt::QueuedConnection);
    });
}

ScanResult Scanner::scanBlocking(const ScanOptions &options,
                                 ScanControl *control,
                                 const ProgressFn &progress) {
    ScanResult result;
    QElapsedTimer timer;
    timer.start();

    const FfmpegExtractor::HardwareInfo hw = FfmpegExtractor::detectHardware();
    if (!hw.hasFfmpeg || !hw.hasFfprobe) {
        result.error = QStringLiteral("ffmpeg and ffprobe are required to analyze videos.");
        return result;
    }

    if (options.folders.isEmpty()) {
        result.error = QStringLiteral("Select at least one folder to scan.");
        return result;
    }

    const bool useGpu = options.useGpu && hw.hasCudaHwaccel && !hw.gpuNames.isEmpty();
    result.stats.gpuCount = hw.gpuNames.size();
    result.stats.usedGpu = useGpu;

    // Stage 1: Discover video files recursively across all folders.
    if (progress)
        progress(QStringLiteral("discovering"), 0, 0, {});

    QStringList files;
    QSet<QString> seenPaths;
    for (const QString &folder : options.folders) {
        if (control && control->waitIfPaused()) {
            result.cancelled = true;
            return result;
        }
        const QFileInfo dirFi(folder);
        if (!dirFi.exists() || !dirFi.isDir())
            continue;

        QDirIterator it(folder, QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            if (control && control->waitIfPaused()) {
                result.cancelled = true;
                return result;
            }
            const QString filePath = it.next();
            if (!FfmpegExtractor::isVideoFile(filePath))
                continue;
            const QFileInfo fi = it.fileInfo();
            if (fi.size() < options.minFileSizeBytes)
                continue;
            const QString canonical = fi.canonicalFilePath().isEmpty()
                                          ? fi.absoluteFilePath()
                                          : fi.canonicalFilePath();
            if (seenPaths.contains(canonical))
                continue;
            seenPaths.insert(canonical);
            files.append(canonical);
        }
    }

    result.stats.totalFiles = files.size();
    if (files.size() < 2) {
        result.stats.elapsedMs = timer.elapsed();
        return result;
    }

    // Stage 2: Exact-duplicate pre-pass (size -> quickHash -> fullHash) BEFORE
    // running FFmpeg/fpcalc so byte-identical copies only get decoded once.
    FingerprintCache cache(options.cachePath);
    const int totalFiles = files.size();
    QVector<qint64> fileSizes(totalFiles, 0);
    QVector<qint64> fileMtimes(totalFiles, 0);
    QVector<QByteArray> preQuick(totalFiles);
    QVector<QByteArray> preFull(totalFiles);
    QVector<int> exactRep(totalFiles);
    QHash<qint64, QVector<int>> bySize;
    bySize.reserve(totalFiles);

    for (int i = 0; i < totalFiles; ++i) {
        exactRep[i] = i;
        const QFileInfo fi(files[i]);
        fileSizes[i] = fi.size();
        fileMtimes[i] = fi.lastModified().toMSecsSinceEpoch();
        bySize[fileSizes[i]].append(i);
    }

    for (auto it = bySize.cbegin(); it != bySize.cend(); ++it) {
        if (control && control->waitIfPaused()) {
            result.cancelled = true;
            return result;
        }
        const QVector<int> &bucket = it.value();
        if (bucket.size() < 2)
            continue;

        QHash<QByteArray, QVector<int>> byQuick;
        for (int idx : bucket) {
            if (auto cached = cache.lookup(files[idx], fileSizes[idx], fileMtimes[idx])) {
                preQuick[idx] = cached->quickHash;
                preFull[idx] = cached->fullHash;
            }
            if (preQuick[idx].isEmpty())
                preQuick[idx] = Fingerprint::computeQuickHash(files[idx], fileSizes[idx]);
            if (!preQuick[idx].isEmpty())
                byQuick[preQuick[idx]].append(idx);
        }

        for (auto qit = byQuick.cbegin(); qit != byQuick.cend(); ++qit) {
            const QVector<int> &qbucket = qit.value();
            if (qbucket.size() < 2)
                continue;

            QHash<QByteArray, QVector<int>> byFull;
            for (int idx : qbucket) {
                if (control && control->waitIfPaused()) {
                    result.cancelled = true;
                    return result;
                }
                if (preFull[idx].isEmpty())
                    preFull[idx] = Fingerprint::computeFullHash(files[idx]);
                if (!preFull[idx].isEmpty())
                    byFull[preFull[idx]].append(idx);
            }

            for (auto fit = byFull.cbegin(); fit != byFull.cend(); ++fit) {
                const QVector<int> &fbucket = fit.value();
                if (fbucket.size() < 2)
                    continue;
                // Prefer an already-cached copy as representative when available.
                int rep = fbucket.first();
                for (int idx : fbucket) {
                    if (auto cached = cache.lookup(files[idx], fileSizes[idx], fileMtimes[idx])) {
                        if (options.exactOnly || !cached->frames.isEmpty()) {
                            rep = idx;
                            break;
                        }
                    }
                }
                for (int idx : fbucket)
                    exactRep[idx] = rep;
            }
        }
    }

    QVector<int> workIndices;
    QHash<int, QVector<int>> exactSiblings;
    workIndices.reserve(totalFiles);
    for (int i = 0; i < totalFiles; ++i) {
        if (exactRep[i] == i)
            workIndices.append(i);
        else
            exactSiblings[exactRep[i]].append(i);
    }

    // Stage 3: Per-device HDD/SSD scheduling, dynamic NVIDIA GPU NVDEC slot pool,
    // single-pass video+audio extraction, and timed/batched SQLite cache commits.
    QVector<VideoInfo> videos(totalFiles);
    QVector<bool> okFlags(totalFiles, false);

    // Group work items by physical block device so spinning HDDs (rotational=1)
    // run pure sequential reads (1 active reader/HDD) while SSDs/NVMe run full
    // parallelism, and multiple drives run concurrently without thrashing.
    struct DeviceQueue {
        QString key;
        bool rotational = false;
        int maxActive = 6;
        int active = 0;
        QVector<int> items;
        int head = 0;
    };

    QHash<QString, FfmpegExtractor::DiskInfo> dirDiskCache;
    QHash<QString, int> deviceToQueueIdx;
    QVector<DeviceQueue> deviceQueues;

    for (int idx : workIndices) {
        const QString dirPath = QFileInfo(files[idx]).absolutePath();
        auto dit = dirDiskCache.find(dirPath);
        if (dit == dirDiskCache.end())
            dit = dirDiskCache.insert(dirPath, FfmpegExtractor::detectDisk(files[idx]));
        const FfmpegExtractor::DiskInfo &dinfo = dit.value();

        int qIdx = deviceToQueueIdx.value(dinfo.deviceKey, -1);
        if (qIdx < 0) {
            qIdx = deviceQueues.size();
            deviceToQueueIdx.insert(dinfo.deviceKey, qIdx);
            DeviceQueue dq;
            dq.key = dinfo.deviceKey;
            dq.rotational = dinfo.rotational;
            // Pure sequential stream (1 active reader) maximizes throughput on
            // spinning HDDs (~160 MB/s vs ~20 MB/s under multi-reader thrashing).
            dq.maxActive = dinfo.rotational ? 1 : 8;
            deviceQueues.append(std::move(dq));
        }
        deviceQueues[qIdx].items.append(idx);
    }

    int totalDiskSlots = 0;
    bool hasRotational = false;
    for (const DeviceQueue &dq : deviceQueues) {
        totalDiskSlots += dq.maxActive;
        if (dq.rotational)
            hasRotational = true;
    }

    std::mutex schedMutex;
    std::condition_variable schedCv;
    int rrCursor = 0;

    auto claimNextWork = [&](int &outIdx, int &outQueueIdx) -> bool {
        std::unique_lock<std::mutex> lock(schedMutex);
        while (true) {
            if (control && control->isCancelled())
                return false;

            bool anyRemaining = false;
            const int nQueues = deviceQueues.size();
            for (int step = 0; step < nQueues; ++step) {
                const int qi = (rrCursor + step) % nQueues;
                DeviceQueue &dq = deviceQueues[qi];
                if (dq.head < dq.items.size()) {
                    anyRemaining = true;
                    if (dq.active < dq.maxActive) {
                        outIdx = dq.items[dq.head++];
                        ++dq.active;
                        outQueueIdx = qi;
                        rrCursor = (qi + 1) % nQueues;
                        return true;
                    }
                }
            }
            if (!anyRemaining)
                return false;

            schedCv.wait_for(lock, std::chrono::milliseconds(100));
        }
    };

    auto releaseDiskSlot = [&](int queueIdx) {
        {
            std::lock_guard<std::mutex> lock(schedMutex);
            if (queueIdx >= 0 && queueIdx < deviceQueues.size() && deviceQueues[queueIdx].active > 0)
                --deviceQueues[queueIdx].active;
        }
        schedCv.notify_all();
    };

    // Dynamic NVIDIA GPU NVDEC slot pool (2 slots per GPU): any worker entering
    // dense decoding acquires a free GPU immediately so GPUs never sit idle.
    QMutex gpuPoolMutex;
    QVector<int> freeGpuSlots;
    const int gpuCount = static_cast<int>(hw.gpuNames.size());
    if (useGpu && gpuCount > 0) {
        const int totalGpuSlots = std::min(6, gpuCount * 2);
        freeGpuSlots.reserve(totalGpuSlots);
        for (int s = 0; s < totalGpuSlots; ++s)
            freeGpuSlots.append(s % gpuCount);
    }

    FfmpegExtractor::GpuAllocator gpuAlloc;
    gpuAlloc.acquire = [&]() -> int {
        QMutexLocker lock(&gpuPoolMutex);
        if (freeGpuSlots.isEmpty())
            return -1;
        const int idx = freeGpuSlots.first();
        freeGpuSlots.removeFirst();
        return idx;
    };
    gpuAlloc.release = [&](int gpuIdx) {
        if (gpuIdx < 0)
            return;
        QMutexLocker lock(&gpuPoolMutex);
        freeGpuSlots.append(gpuIdx);
    };

    std::atomic<int> completed{0};
    std::atomic<int> cachedCount{0};
    std::atomic<int> analyzedCount{0};
    std::atomic<int> failedCount{0};
    QMutex progressMutex;
    QMutex cacheBatchMutex;
    QVector<VideoInfo> pendingCache;
    pendingCache.reserve(16);
    QElapsedTimer cacheFlushTimer;
    cacheFlushTimer.start();

    auto enqueueCache = [&](const VideoInfo &info) {
        QVector<VideoInfo> toFlush;
        {
            QMutexLocker lock(&cacheBatchMutex);
            pendingCache.append(info);
            // Flush every 8 files OR every 5 seconds so HDD scans keep progress persisted.
            if (pendingCache.size() >= 8 || cacheFlushTimer.elapsed() >= 5000) {
                toFlush.swap(pendingCache);
                cacheFlushTimer.restart();
            }
        }
        if (!toFlush.isEmpty())
            cache.storeBatch(toFlush);
    };

    const int hwThreads = static_cast<int>(std::thread::hardware_concurrency());
    const int cpuCores = hwThreads > 0 ? hwThreads : 4;
    const int maxWorkers = std::clamp(useGpu ? std::min(8, cpuCores) : std::min(6, cpuCores), 2, 8);
    // Keep at least +1 pipeline worker when scanning HDDs so RAM fpcalc overlaps
    // cleanly with the next sequential HDD read once the disk slot is released.
    const int desiredWorkers = std::min(maxWorkers, hasRotational ? (totalDiskSlots + 1) : totalDiskSlots);
    const int actualWorkers = std::clamp(desiredWorkers, 1, std::max(1, static_cast<int>(workIndices.size())));

    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(actualWorkers));

    for (int w = 0; w < actualWorkers; ++w) {
        workers.emplace_back([&]() {
            while (true) {
                if (control && control->waitIfPaused())
                    return;

                int idx = -1;
                int queueIdx = -1;
                if (!claimNextWork(idx, queueIdx))
                    return;

                const QString &path = files[idx];
                const qint64 size = fileSizes[idx];
                const qint64 mtime = fileMtimes[idx];

                VideoInfo info;
                bool fromCache = false;
                if (auto cached = cache.lookup(path, size, mtime)) {
                    const bool hasVisual = options.exactOnly || !cached->frames.isEmpty();
                    const bool hasAudio = options.exactOnly || !options.useAudio ||
                                          cached->audioChannels == 0 || !cached->audioSubprints.isEmpty();
                    if (hasVisual && hasAudio) {
                        info = std::move(*cached);
                        if (info.fullHash.isEmpty() && !preFull[idx].isEmpty())
                            info.fullHash = preFull[idx];
                        fromCache = true;
                        cachedCount.fetch_add(1, std::memory_order_relaxed);
                    }
                }

                bool ok = fromCache;
                QString ramAudioPcm;
                bool needFallbackAudio = false;

                if (!fromCache) {
                    if (FfmpegExtractor::probeVideo(path, info, control)) {
                        info.quickHash = preQuick[idx].isEmpty()
                                             ? Fingerprint::computeQuickHash(path, info.fileSize)
                                             : preQuick[idx];
                        if (!preFull[idx].isEmpty())
                            info.fullHash = preFull[idx];
                        if (!options.exactOnly) {
                            const bool wantAudio = options.useAudio && info.audioChannels > 0;
                            if (FfmpegExtractor::extractMediaSinglePass(path, info.durationSec, wantAudio,
                                                                        gpuAlloc, info.frames, ramAudioPcm,
                                                                        control)) {
                                info.effectiveDurationSec =
                                    Fingerprint::computeEffectiveDuration(info.frames, info.durationSec);
                                needFallbackAudio = wantAudio && ramAudioPcm.isEmpty();
                                ok = true;
                            }
                        } else {
                            ok = true;
                        }
                    }
                }

                // Release the physical disk slot BEFORE fingerprinting RAM PCM audio
                // so a spinning HDD immediately starts reading the next video sequentially.
                if (!needFallbackAudio)
                    releaseDiskSlot(queueIdx);

                if (!fromCache && ok && !(control && control->isCancelled())) {
                    if (!ramAudioPcm.isEmpty()) {
                        FfmpegExtractor::fingerprintAudioFromPcm11k(ramAudioPcm, info.audioSubprints,
                                                                    info.audioStepSec, control);
                    } else if (needFallbackAudio) {
                        FfmpegExtractor::extractAudio(path, info.audioSubprints, info.audioStepSec, control);
                        releaseDiskSlot(queueIdx);
                    }
                } else {
                    if (!ramAudioPcm.isEmpty())
                        QFile::remove(ramAudioPcm);
                    if (needFallbackAudio)
                        releaseDiskSlot(queueIdx);
                }

                if (control && control->isCancelled())
                    return;

                if (!fromCache) {
                    if (ok) {
                        enqueueCache(info);
                        analyzedCount.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        failedCount.fetch_add(1, std::memory_order_relaxed);
                    }
                }

                int stepDone = 1;
                if (ok) {
                    const QVector<int> siblings = exactSiblings.value(idx);
                    for (int sib : siblings) {
                        VideoInfo sibInfo = info;
                        sibInfo.path = files[sib];
                        sibInfo.mtimeMs = fileMtimes[sib];
                        if (!preQuick[sib].isEmpty())
                            sibInfo.quickHash = preQuick[sib];
                        if (!preFull[sib].isEmpty())
                            sibInfo.fullHash = preFull[sib];

                        const bool sibCached = cache.lookup(sibInfo.path, sibInfo.fileSize, sibInfo.mtimeMs).has_value();
                        if (sibCached) {
                            cachedCount.fetch_add(1, std::memory_order_relaxed);
                        } else {
                            enqueueCache(sibInfo);
                            analyzedCount.fetch_add(1, std::memory_order_relaxed);
                        }
                        videos[sib] = std::move(sibInfo);
                        okFlags[sib] = true;
                        ++stepDone;
                    }
                    videos[idx] = std::move(info);
                    okFlags[idx] = true;
                }

                const int done = completed.fetch_add(stepDone, std::memory_order_relaxed) + stepDone;
                if (progress) {
                    QMutexLocker lock(&progressMutex);
                    progress(QStringLiteral("analyzing"), std::min(done, totalFiles), totalFiles,
                             QFileInfo(path).fileName());
                }
            }
        });
    }

    for (auto &t : workers)
        t.join();

    if (!pendingCache.isEmpty())
        cache.storeBatch(pendingCache);

    if (control && control->isCancelled()) {
        result.cancelled = true;
        return result;
    }

    QVector<VideoInfo> validVideos;
    validVideos.reserve(files.size());
    for (int i = 0; i < videos.size(); ++i) {
        if (okFlags[i])
            validVideos.append(std::move(videos[i]));
    }

    result.stats.cachedFiles = cachedCount.load(std::memory_order_relaxed);
    result.stats.analyzedFiles = analyzedCount.load(std::memory_order_relaxed);
    result.stats.failedFiles = failedCount.load(std::memory_order_relaxed);

    // Stage 3: Initialize optional local AI verifier.
    std::unique_ptr<AiVerifier> aiVerifier;
    if (options.useAi && !options.exactOnly) {
        aiVerifier = std::make_unique<AiVerifier>(options.modelPath);
        result.stats.usedAi = aiVerifier->isAvailable();
    }

    // Stage 4: Match exact + perceptual + audio + AI verification + Best-to-keep ranking.
    if (progress)
        progress(QStringLiteral("matching"), 0, validVideos.size(), {});

    result.groups = Matcher::findGroups(
        validVideos, options, aiVerifier.get(), control,
        [&progress](int done, int total) {
            if (progress)
                progress(QStringLiteral("matching"), done, total, {});
        });

    if (control && control->isCancelled()) {
        result.cancelled = true;
        return result;
    }

    result.stats.elapsedMs = timer.elapsed();
    return result;
}
