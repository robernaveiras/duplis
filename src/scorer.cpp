#include "scorer.h"

#include <algorithm>
#include <cmath>

namespace Scorer {

namespace {

double codecEfficiencyFactor(const QString &codec) {
    const QString c = codec.toLower();
    if (c == QStringLiteral("av1") || c == QStringLiteral("libaom-av1"))
        return 1.35;
    if (c == QStringLiteral("hevc") || c == QStringLiteral("h265") || c == QStringLiteral("libx265"))
        return 1.25;
    if (c == QStringLiteral("vp9"))
        return 1.20;
    if (c == QStringLiteral("h264") || c == QStringLiteral("avc1") || c == QStringLiteral("libx264"))
        return 1.00;
    if (c == QStringLiteral("vp8"))
        return 0.90;
    if (c == QStringLiteral("mpeg4") || c == QStringLiteral("msmpeg4v3"))
        return 0.75;
    if (c == QStringLiteral("mpeg2video") || c == QStringLiteral("mpeg1video"))
        return 0.65;
    return 0.85;
}

double durationForRanking(const VideoInfo &v) {
    return v.effectiveDurationSec > 0.5 ? v.effectiveDurationSec : v.durationSec;
}

}  // namespace

double visualQualityScore(const VideoInfo &info) {
    const double pixels = static_cast<double>(std::max(1, info.width)) *
                          static_cast<double>(std::max(1, info.height));
    // Logarithmic resolution score: 4K (~8.3M) > 1080p (~2.07M) > 720p (~0.92M) > 480p (~0.3M).
    const double resScore = std::log2(pixels / (320.0 * 240.0) + 1.0) * 18.0;

    // Effective bitrate adjusted by codec efficiency (Mbps).
    const double effectiveMbps = (std::max<qint64>(10000, info.bitrate) / 1e6) *
                                 codecEfficiencyFactor(info.videoCodec);
    const double bitrateScore = std::log2(effectiveMbps + 1.0) * 10.0;

    // Small bonus for smoother frame rate (60 fps vs 24/30 fps).
    const double fpsBonus = (info.fps >= 48.0) ? 2.5 : 0.0;

    return resScore + bitrateScore + fpsBonus;
}

int compareBestToKeep(const VideoInfo &a, const VideoInfo &b) {
    // 1. Most complete content (duration), allowing small 2 s / 2% container jitter tolerance.
    const double durA = durationForRanking(a);
    const double durB = durationForRanking(b);
    const double maxDur = std::max(durA, durB);
    const double tol = std::max(2.0, maxDur * 0.02);
    if (std::abs(durA - durB) > tol)
        return (durA > durB) ? 1 : -1;

    // 2. Highest visual quality (resolution + codec efficiency + bitrate).
    const double qA = visualQualityScore(a);
    const double qB = visualQualityScore(b);
    if (std::abs(qA - qB) > 1.5)
        return (qA > qB) ? 1 : -1;

    // 3. Largest file size (less compression).
    if (a.fileSize != b.fileSize)
        return (a.fileSize > b.fileSize) ? 1 : -1;

    // Deterministic tie-breaker: shorter path, then lexicographical.
    if (a.path.size() != b.path.size())
        return (a.path.size() < b.path.size()) ? 1 : -1;
    return a.path < b.path ? 1 : (a.path > b.path ? -1 : 0);
}

void rankGroup(DuplicateGroup &group) {
    if (group.entries.isEmpty())
        return;

    for (DuplicateEntry &e : group.entries) {
        e.qualityScore = visualQualityScore(e.info);
        e.isBest = false;
        e.bestLonger = false;
        e.bestHigherRes = false;
        e.bestHigherBitrate = false;
        e.bestLarger = false;
    }

    int bestIdx = 0;
    for (int i = 1; i < group.entries.size(); ++i) {
        if (compareBestToKeep(group.entries[i].info, group.entries[bestIdx].info) > 0)
            bestIdx = i;
    }

    if (bestIdx != 0)
        std::swap(group.entries[0], group.entries[bestIdx]);

    DuplicateEntry &best = group.entries[0];
    best.isBest = true;

    // Determine human-readable reason flags compared to the rest of the group.
    // A reason applies when Best is at least as good as every copy and strictly
    // better than at least one copy (so 2 HD exact copies + 1 SD copy still
    // shows "Higher resolution").
    double minOtherDur = 1e18, maxOtherDur = 0.0;
    qint64 minOtherPixels = (1LL << 60), maxOtherPixels = 0;
    qint64 minOtherBitrate = (1LL << 60), maxOtherBitrate = 0;
    qint64 minOtherSize = (1LL << 60), maxOtherSize = 0;
    for (int i = 1; i < group.entries.size(); ++i) {
        const VideoInfo &v = group.entries[i].info;
        const double d = durationForRanking(v);
        const qint64 px = static_cast<qint64>(v.width) * v.height;
        minOtherDur = std::min(minOtherDur, d);
        maxOtherDur = std::max(maxOtherDur, d);
        minOtherPixels = std::min(minOtherPixels, px);
        maxOtherPixels = std::max(maxOtherPixels, px);
        minOtherBitrate = std::min(minOtherBitrate, v.bitrate);
        maxOtherBitrate = std::max(maxOtherBitrate, v.bitrate);
        minOtherSize = std::min(minOtherSize, v.fileSize);
        maxOtherSize = std::max(maxOtherSize, v.fileSize);
    }

    const double bestDur = durationForRanking(best.info);
    const double tol = std::max(2.0, bestDur * 0.02);
    const qint64 bestPixels = static_cast<qint64>(best.info.width) * best.info.height;
    best.bestLonger = (bestDur + tol >= maxOtherDur && bestDur > minOtherDur + tol);
    best.bestHigherRes = (bestPixels >= maxOtherPixels && bestPixels > minOtherPixels);
    best.bestHigherBitrate = (best.info.bitrate >= maxOtherBitrate && best.info.bitrate > minOtherBitrate * 1.05);
    best.bestLarger = (best.info.fileSize >= maxOtherSize && best.info.fileSize > minOtherSize);

    // Sort remaining entries: higher similarity first, then larger reclaimable size.
    if (group.entries.size() > 2) {
        std::sort(group.entries.begin() + 1, group.entries.end(),
                  [](const DuplicateEntry &a, const DuplicateEntry &b) {
                      if (std::abs(a.similarity - b.similarity) > 0.5)
                          return a.similarity > b.similarity;
                      return a.info.fileSize > b.info.fileSize;
                  });
    }

    qint64 reclaim = 0;
    double maxSim = 0.0;
    for (int i = 1; i < group.entries.size(); ++i) {
        reclaim += group.entries[i].info.fileSize;
        maxSim = std::max(maxSim, group.entries[i].similarity);
    }
    group.reclaimableBytes = reclaim;
    group.maxSimilarity = maxSim;
    // Reflect the group's highest match percentage on the Best-to-keep reference
    // as well so every video in the group displays a truthful similarity badge.
    if (maxSim > 0.0)
        group.entries[0].similarity = maxSim;
}

void applySelectionRule(DuplicateGroup &group, SelectionRule rule) {
    if (group.entries.size() < 2)
        return;

    if (rule == SelectionRule::SelectNone) {
        for (DuplicateEntry &e : group.entries)
            e.selected = false;
        return;
    }

    if (rule == SelectionRule::Invert) {
        for (DuplicateEntry &e : group.entries)
            e.selected = !e.selected;
        // Guard: never leave every single file selected via invert if avoidable.
        bool allSelected = true;
        for (const DuplicateEntry &e : group.entries)
            if (!e.selected) allSelected = false;
        if (allSelected)
            group.entries[0].selected = false;
        return;
    }

    int keepIdx = 0;
    for (int i = 1; i < group.entries.size(); ++i) {
        const VideoInfo &cand = group.entries[i].info;
        const VideoInfo &best = group.entries[keepIdx].info;
        bool better = false;
        switch (rule) {
        case SelectionRule::KeepBest:
            better = compareBestToKeep(cand, best) > 0;
            break;
        case SelectionRule::KeepLongest:
            better = durationForRanking(cand) > durationForRanking(best);
            break;
        case SelectionRule::KeepHighestQuality:
            better = visualQualityScore(cand) > visualQualityScore(best);
            break;
        case SelectionRule::KeepLargest:
            better = cand.fileSize > best.fileSize;
            break;
        case SelectionRule::KeepSmallest:
            better = cand.fileSize < best.fileSize;
            break;
        case SelectionRule::SelectNone:
        case SelectionRule::Invert:
            break;
        }
        if (better)
            keepIdx = i;
    }

    for (int i = 0; i < group.entries.size(); ++i)
        group.entries[i].selected = (i != keepIdx);
}

}  // namespace Scorer
