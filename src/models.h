#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

// Shared cooperative cancel & pause state for scanning workers and subprocesses.
struct ScanControl {
    std::atomic<bool> cancelled{false};
    std::atomic<bool> paused{false};
    std::mutex mutex;
    std::condition_variable cv;

    bool isCancelled() const { return cancelled.load(std::memory_order_relaxed); }
    bool isPaused() const { return paused.load(std::memory_order_relaxed); }

    void setPaused(bool value) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            paused.store(value, std::memory_order_relaxed);
        }
        cv.notify_all();
    }

    void cancel() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            cancelled.store(true, std::memory_order_relaxed);
            paused.store(false, std::memory_order_relaxed);
        }
        cv.notify_all();
    }

    void reset() {
        std::lock_guard<std::mutex> lock(mutex);
        cancelled.store(false, std::memory_order_relaxed);
        paused.store(false, std::memory_order_relaxed);
    }

    // Sleeps at 0% CPU while paused; returns true if the scan was cancelled.
    bool waitIfPaused() {
        if (!paused.load(std::memory_order_relaxed))
            return cancelled.load(std::memory_order_relaxed);
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this]() {
            return !paused.load(std::memory_order_relaxed) ||
                   cancelled.load(std::memory_order_relaxed);
        });
        return cancelled.load(std::memory_order_relaxed);
    }
};

struct FrameSignature {
    double timestampSec = 0.0;
    uint64_t phash = 0;
    uint64_t mirroredPhash = 0;
    std::array<uint8_t, 16> colorHist{};
    uint8_t entropy = 0;
};

struct VideoInfo {
    QString path;
    qint64 fileSize = 0;
    qint64 mtimeMs = 0;
    QByteArray quickHash;
    QByteArray fullHash;
    double durationSec = 0.0;
    double effectiveDurationSec = 0.0;
    int width = 0;
    int height = 0;
    double fps = 0.0;
    qint64 bitrate = 0;
    QString videoCodec;
    QString audioCodec;
    int audioChannels = 0;
    QVector<FrameSignature> frames;
    QVector<uint32_t> audioSubprints;
    double audioStepSec = 0.1238;
};

enum class MatchKind {
    Exact = 0,
    Similar = 1,
    Partial = 2,
    Offset = 3,
    AudioMatch = 4,
};

struct PairMatch {
    int indexA = -1;
    int indexB = -1;
    MatchKind kind = MatchKind::Similar;
    // Headline similarity on the aligned shared segment (0..100).
    double similarity = 0.0;
    // Fraction of the longer video covered by the shared segment (0..1).
    double overlapRatio = 0.0;
    // Fraction of the shorter video covered by the shared segment (0..1).
    double containmentRatio = 0.0;
    // t_B - t_A in seconds. Positive means B starts with extra content before A.
    double offsetSec = 0.0;
    double overlapStartA = 0.0;
    double overlapEndA = 0.0;
    double overlapStartB = 0.0;
    double overlapEndB = 0.0;
    double visualSimilarity = 0.0;
    double audioSimilarity = 0.0;
    double aiSimilarity = -1.0;
    bool mirrored = false;
    bool aiVerified = false;
};

struct DuplicateEntry {
    VideoInfo info;
    bool isBest = false;
    bool selected = false;
    double qualityScore = 0.0;
    MatchKind matchKind = MatchKind::Similar;
    double similarity = 100.0;
    double overlapRatio = 1.0;
    double containmentRatio = 1.0;
    // Relative to the group's Best-to-keep reference: t_self - t_ref.
    double offsetSec = 0.0;
    double overlapStartSelf = 0.0;
    double overlapEndSelf = 0.0;
    double overlapStartRef = 0.0;
    double overlapEndRef = 0.0;
    bool mirrored = false;
    bool aiVerified = false;
    double aiSimilarity = -1.0;
    bool audioMatched = false;
    // Structured reason bits explaining why this entry was picked as Best.
    bool bestLonger = false;
    bool bestHigherRes = false;
    bool bestHigherBitrate = false;
    bool bestLarger = false;
};

struct DuplicateGroup {
    int id = 0;
    QVector<DuplicateEntry> entries;
    MatchKind primaryKind = MatchKind::Similar;
    double maxSimilarity = 0.0;
    qint64 reclaimableBytes = 0;
};

struct ScanOptions {
    QStringList folders;
    qint64 minFileSizeBytes = 100 * 1024;
    int minSimilarityPercent = 78;
    bool exactOnly = false;
    bool sameFolderOnly = false;
    bool useGpu = true;
    bool useAudio = true;
    bool useAi = true;
    bool aiAllCandidates = false;
    QString cachePath;
    QString modelPath;
};

struct ScanStats {
    int totalFiles = 0;
    int cachedFiles = 0;
    int analyzedFiles = 0;
    int failedFiles = 0;
    int gpuCount = 0;
    bool usedGpu = false;
    bool usedAi = false;
    qint64 elapsedMs = 0;
};

QString matchKindKey(MatchKind kind);
QString formatBytes(qint64 bytes);
QString formatDuration(double seconds);
QString formatOffset(double offsetSec);

Q_DECLARE_METATYPE(VideoInfo)
Q_DECLARE_METATYPE(DuplicateGroup)
Q_DECLARE_METATYPE(ScanStats)
