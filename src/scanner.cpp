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

    // Stage 2: Parallel metadata + fingerprint extraction with SQLite cache and GPU distribution.
    FingerprintCache cache(options.cachePath);
    QVector<VideoInfo> videos(files.size());
    QVector<bool> okFlags(files.size(), false);

    std::atomic<int> nextIndex{0};
    std::atomic<int> completed{0};
    std::atomic<int> cachedCount{0};
    std::atomic<int> analyzedCount{0};
    std::atomic<int> failedCount{0};
    QMutex progressMutex;

    // Hybrid GPU + CPU worker pool: dedicate 2 NVDEC slots per NVIDIA GPU AND
    // parallel CPU workers so all GPUs and all CPU cores work simultaneously.
    const int hwThreads = static_cast<int>(std::thread::hardware_concurrency());
    const int cpuCores = hwThreads > 0 ? hwThreads : 4;
    const int gpuCount = static_cast<int>(hw.gpuNames.size());
    QVector<int> workerGpuSlots;
    if (useGpu && gpuCount > 0) {
        const int gpuWorkers = std::min(6, gpuCount * 2);
        for (int g = 0; g < gpuWorkers; ++g)
            workerGpuSlots.append(g % gpuCount);
        const int cpuWorkers = std::clamp(cpuCores - 2, 2, 6);
        for (int c = 0; c < cpuWorkers; ++c)
            workerGpuSlots.append(-1);
    } else {
        const int cpuWorkers = std::clamp(cpuCores, 2, 8);
        for (int c = 0; c < cpuWorkers; ++c)
            workerGpuSlots.append(-1);
    }

    const int actualWorkers = std::min(static_cast<int>(workerGpuSlots.size()), static_cast<int>(files.size()));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(actualWorkers));

    for (int w = 0; w < actualWorkers; ++w) {
        const int gpuIndex = workerGpuSlots[w];
        workers.emplace_back([&, gpuIndex]() {
            while (true) {
                if (control && control->waitIfPaused())
                    return;
                const int idx = nextIndex.fetch_add(1, std::memory_order_relaxed);
                if (idx >= files.size())
                    return;

                const QString &path = files[idx];
                const QFileInfo fi(path);
                const qint64 size = fi.size();
                const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();

                VideoInfo info;
                bool fromCache = false;
                if (auto cached = cache.lookup(path, size, mtime)) {
                    const bool hasVisual = options.exactOnly || !cached->frames.isEmpty();
                    const bool hasAudio = options.exactOnly || !options.useAudio ||
                                          cached->audioChannels == 0 || !cached->audioSubprints.isEmpty();
                    if (hasVisual && hasAudio) {
                        info = std::move(*cached);
                        fromCache = true;
                        cachedCount.fetch_add(1, std::memory_order_relaxed);
                    }
                }

                bool ok = fromCache;
                if (!fromCache) {
                    if (FfmpegExtractor::probeVideo(path, info, control)) {
                        info.quickHash = Fingerprint::computeQuickHash(path, info.fileSize);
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
                        cache.store(info);
                        analyzedCount.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        failedCount.fetch_add(1, std::memory_order_relaxed);
                    }
                }

                if (ok) {
                    videos[idx] = std::move(info);
                    okFlags[idx] = true;
                }

                const int done = completed.fetch_add(1, std::memory_order_relaxed) + 1;
                if (progress) {
                    QMutexLocker lock(&progressMutex);
                    progress(QStringLiteral("analyzing"), done, files.size(), fi.fileName());
                }
            }
        });
    }

    for (auto &t : workers)
        t.join();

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
