#include "scanner.h"

#include "ai_verifier.h"
#include "cache.h"
#include "ffmpeg_extractor.h"
#include "fingerprint.h"
#include "matcher.h"

#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMetaObject>
#include <QMutex>
#include <QSet>

#include <algorithm>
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

    // Stage 3: Parallel metadata + fingerprint extraction on unique representatives,
    // with balanced GPU+CPU worker pool and batched SQLite cache commits.
    QVector<VideoInfo> videos(totalFiles);
    QVector<bool> okFlags(totalFiles, false);

    std::atomic<int> nextWork{0};
    std::atomic<int> completed{0};
    std::atomic<int> cachedCount{0};
    std::atomic<int> analyzedCount{0};
    std::atomic<int> failedCount{0};
    QMutex progressMutex;
    QMutex cacheBatchMutex;
    QVector<VideoInfo> pendingCache;
    pendingCache.reserve(24);

    auto enqueueCache = [&](const VideoInfo &info) {
        QVector<VideoInfo> toFlush;
        {
            QMutexLocker lock(&cacheBatchMutex);
            pendingCache.append(info);
            if (pendingCache.size() >= 16)
                toFlush.swap(pendingCache);
        }
        if (!toFlush.isEmpty())
            cache.storeBatch(toFlush);
    };

    // Balanced hybrid worker pool: 2 NVDEC slots per GPU + half the CPU cores so
    // CPU and SATA/NVMe storage are fully utilized without thread oversubscription.
    const int hwThreads = static_cast<int>(std::thread::hardware_concurrency());
    const int cpuCores = hwThreads > 0 ? hwThreads : 4;
    const int gpuCount = static_cast<int>(hw.gpuNames.size());
    QVector<int> workerGpuSlots;
    if (useGpu && gpuCount > 0) {
        const int gpuWorkers = std::min(4, gpuCount * 2);
        for (int g = 0; g < gpuWorkers; ++g)
            workerGpuSlots.append(g % gpuCount);
        const int cpuWorkers = std::clamp(cpuCores / 2, 2, 4);
        for (int c = 0; c < cpuWorkers; ++c)
            workerGpuSlots.append(-1);
    } else {
        const int cpuWorkers = std::clamp(cpuCores, 2, 6);
        for (int c = 0; c < cpuWorkers; ++c)
            workerGpuSlots.append(-1);
    }

    const int actualWorkers = std::min(static_cast<int>(workerGpuSlots.size()), static_cast<int>(workIndices.size()));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(actualWorkers));

    for (int w = 0; w < actualWorkers; ++w) {
        const int gpuIndex = workerGpuSlots[w];
        workers.emplace_back([&, gpuIndex]() {
            while (true) {
                if (control && control->waitIfPaused())
                    return;
                const int wi = nextWork.fetch_add(1, std::memory_order_relaxed);
                if (wi >= workIndices.size())
                    return;

                const int idx = workIndices[wi];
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
                if (!fromCache) {
                    if (FfmpegExtractor::probeVideo(path, info, control)) {
                        info.quickHash = preQuick[idx].isEmpty()
                                             ? Fingerprint::computeQuickHash(path, info.fileSize)
                                             : preQuick[idx];
                        if (!preFull[idx].isEmpty())
                            info.fullHash = preFull[idx];
                        if (!options.exactOnly) {
                            if (FfmpegExtractor::extractFrames(path, info.durationSec, gpuIndex,
                                                               info.frames, control)) {
                                info.effectiveDurationSec =
                                    Fingerprint::computeEffectiveDuration(info.frames, info.durationSec);
                                if (options.useAudio && info.audioChannels > 0) {
                                    FfmpegExtractor::extractAudio(path, info.audioSubprints,
                                                                  info.audioStepSec, control);
                                }
                                ok = true;
                            }
                        } else {
                            ok = true;
                        }
                    }

                    if (control && control->isCancelled())
                        return;

                    if (ok) {
                        enqueueCache(info);
                        analyzedCount.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        failedCount.fetch_add(1, std::memory_order_relaxed);
                    }
                }

                int stepDone = 1;
                if (ok) {
                    // Populate byte-identical siblings directly without re-decoding them.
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

    // Flush any remaining cached entries even if cancelled so completed work is preserved.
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
