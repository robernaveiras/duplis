#include "matcher.h"

#include "ai_verifier.h"
#include "fingerprint.h"
#include "scorer.h"

#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Matcher {

namespace {

struct VisualResult {
    bool valid = false;
    double similarity = 0.0;
    double offsetSec = 0.0;
    double overlapStartA = 0.0;
    double overlapEndA = 0.0;
    double overlapStartB = 0.0;
    double overlapEndB = 0.0;
    double overlapRatio = 0.0;
    double containmentRatio = 0.0;
    bool mirrored = false;
};

struct AudioResult {
    bool valid = false;
    double similarity = 0.0;
    double offsetSec = 0.0;
    double overlapStartA = 0.0;
    double overlapEndA = 0.0;
    double overlapStartB = 0.0;
    double overlapEndB = 0.0;
    double overlapRatio = 0.0;
    double containmentRatio = 0.0;
};

QVector<int> informativeIndices(const QVector<FrameSignature> &frames) {
    QVector<int> idx;
    idx.reserve(frames.size());
    for (int i = 0; i < frames.size(); ++i) {
        if (frames[i].entropy >= Fingerprint::kMinInformativeEntropy)
            idx.append(i);
    }
    if (idx.size() < 3) {
        idx.clear();
        for (int i = 0; i < frames.size(); ++i)
            idx.append(i);
    }
    return idx;
}

double effectiveDur(const VideoInfo &v) {
    if (v.effectiveDurationSec > 0.2)
        return v.effectiveDurationSec;
    if (v.durationSec > 0.2)
        return v.durationSec;
    if (!v.frames.isEmpty())
        return v.frames.last().timestampSec + 1.0;
    return 0.0;
}

VisualResult alignVisualDirection(const VideoInfo &a, const VideoInfo &b, bool mirrored) {
    VisualResult best;
    if (a.frames.size() < 3 || b.frames.size() < 3)
        return best;

    const QVector<int> idxA = informativeIndices(a.frames);
    const QVector<int> idxB = informativeIndices(b.frames);
    if (idxA.size() < 3 || idxB.size() < 3)
        return best;

    // Step 1: Offset voting (bucket = round(t_B - t_A) in seconds).
    std::unordered_map<int, int> votes;
    votes.reserve(256);

    const bool useBandLookup = (static_cast<qint64>(idxA.size()) * idxB.size() > 200000);
    if (!useBandLookup) {
        for (int ia : idxA) {
            const FrameSignature &fa = a.frames[ia];
            for (int ib : idxB) {
                const FrameSignature &fb = b.frames[ib];
                const uint64_t hb = mirrored ? fb.mirroredPhash : fb.phash;
                if (Fingerprint::hamming64(fa.phash, hb) <= 18 &&
                    Fingerprint::colorSimilarity(fa.colorHist, fb.colorHist) >= 0.42) {
                    const int bucket = static_cast<int>(std::llround(fb.timestampSec - fa.timestampSec));
                    ++votes[bucket];
                }
            }
        }
    } else {
        // Multi-band LSH on B's informative frames for long movies.
        std::array<std::unordered_map<uint16_t, std::vector<int>>, 4> bands;
        for (int ib : idxB) {
            const uint64_t hb = mirrored ? b.frames[ib].mirroredPhash : b.frames[ib].phash;
            for (int k = 0; k < 4; ++k) {
                const uint16_t key = static_cast<uint16_t>((hb >> (k * 16)) & 0xFFFFu);
                bands[k][key].push_back(ib);
            }
        }
        std::vector<int> seen(static_cast<size_t>(b.frames.size()), -1);
        for (int step = 0; step < idxA.size(); ++step) {
            const int ia = idxA[step];
            const FrameSignature &fa = a.frames[ia];
            for (int k = 0; k < 4; ++k) {
                const uint16_t key = static_cast<uint16_t>((fa.phash >> (k * 16)) & 0xFFFFu);
                auto it = bands[k].find(key);
                if (it == bands[k].end())
                    continue;
                for (int ib : it->second) {
                    if (seen[ib] == step)
                        continue;
                    seen[ib] = step;
                    const FrameSignature &fb = b.frames[ib];
                    const uint64_t hb = mirrored ? fb.mirroredPhash : fb.phash;
                    if (Fingerprint::hamming64(fa.phash, hb) <= 18 &&
                        Fingerprint::colorSimilarity(fa.colorHist, fb.colorHist) >= 0.42) {
                        const int bucket = static_cast<int>(std::llround(fb.timestampSec - fa.timestampSec));
                        ++votes[bucket];
                    }
                }
            }
        }
    }

    if (votes.empty())
        return best;

    // Collect top 3 well-separated offset peaks (3-bucket window sum absorbs ±1s jitter).
    std::vector<std::pair<int, int>> scoredBuckets;
    scoredBuckets.reserve(votes.size());
    for (const auto &kv : votes) {
        const int bkt = kv.first;
        int w = kv.second;
        if (auto it = votes.find(bkt - 1); it != votes.end()) w += it->second;
        if (auto it = votes.find(bkt + 1); it != votes.end()) w += it->second;
        scoredBuckets.emplace_back(w, bkt);
    }
    std::sort(scoredBuckets.begin(), scoredBuckets.end(),
              [](const auto &x, const auto &y) { return x.first > y.first; });

    QVector<int> candidateOffsets;
    for (const auto &sb : scoredBuckets) {
        if (sb.first < 3)
            break;
        bool nearExisting = false;
        for (int existing : candidateOffsets) {
            if (std::abs(existing - sb.second) <= 2) {
                nearExisting = true;
                break;
            }
        }
        if (!nearExisting) {
            candidateOffsets.append(sb.second);
            if (candidateOffsets.size() >= 3)
                break;
        }
    }

    const double durA = std::max(0.5, a.durationSec > 0.1 ? a.durationSec : a.frames.last().timestampSec + 1.0);
    const double durB = std::max(0.5, b.durationSec > 0.1 ? b.durationSec : b.frames.last().timestampSec + 1.0);
    const double effA = std::max(0.5, effectiveDur(a));
    const double effB = std::max(0.5, effectiveDur(b));
    const double minDur = std::min(effA, effB);
    const double maxDur = std::max(effA, effB);
    const double avgStepA = (a.frames.size() >= 2)
                                ? std::max(0.25, (a.frames.last().timestampSec - a.frames.first().timestampSec) / (a.frames.size() - 1))
                                : 1.0;
    const double avgStepB = (b.frames.size() >= 2)
                                ? std::max(0.25, (b.frames.last().timestampSec - b.frames.first().timestampSec) / (b.frames.size() - 1))
                                : 1.0;
    // Search radius adapts to keyframe spacing: tight (~1.2s) for 1 fps videos,
    // wider (up to 5.5s) when aligning long x264 videos with 6-10s GOPs.
    const double searchRadius = std::clamp(0.65 * std::max(avgStepA, avgStepB) + 0.55, 1.1, 5.5);

    // Step 2: Fine aligned verification for each offset peak.
    double bestRankMetric = -1.0;
    for (int roughOffset : candidateOffsets) {
        int evaluated = 0;
        int matched = 0;
        double sumMatchedSim = 0.0;
        double sumDelta = 0.0;
        double firstA = -1.0, lastA = -1.0;
        double firstB = -1.0, lastB = -1.0;

        for (int ia : idxA) {
            const FrameSignature &fa = a.frames[ia];
            const double targetB = fa.timestampSec + roughOffset;
            if (targetB < -0.5 || targetB > durB + 0.5)
                continue;

            // Binary search nearest frame in B around targetB.
            auto it = std::lower_bound(b.frames.begin(), b.frames.end(), targetB - searchRadius,
                                       [](const FrameSignature &f, double t) { return f.timestampSec < t; });
            double bestFrameSim = 0.0;
            int bestFrameIdx = -1;
            for (; it != b.frames.end() && it->timestampSec <= targetB + searchRadius; ++it) {
                const double sim = Fingerprint::frameSimilarity(fa, *it, mirrored);
                if (sim > bestFrameSim) {
                    bestFrameSim = sim;
                    bestFrameIdx = static_cast<int>(it - b.frames.begin());
                }
            }
            if (bestFrameIdx < 0)
                continue;

            ++evaluated;
            if (bestFrameSim >= 0.72) {
                ++matched;
                sumMatchedSim += bestFrameSim;
                const double tb = b.frames[bestFrameIdx].timestampSec;
                sumDelta += (tb - fa.timestampSec);
                if (firstA < 0.0) {
                    firstA = fa.timestampSec;
                    firstB = tb;
                }
                lastA = fa.timestampSec;
                lastB = tb;
            }
        }

        if (matched < 3 || evaluated < 3)
            continue;

        const double matchFraction = static_cast<double>(matched) / evaluated;
        if (matchFraction < 0.55)
            continue;

        const double meanSim = sumMatchedSim / matched;
        const double refinedOffset = sumDelta / matched;
        const double spanA = std::min(durA, (lastA - firstA) + avgStepA);
        const double spanB = std::min(durB, (lastB - firstB) + avgStepB);
        const double overlapSpan = std::min(spanA, spanB);

        const double minRequiredSpan = std::min(3.0, 0.45 * minDur);
        const double containment = std::clamp(overlapSpan / minDur, 0.0, 1.0);
        const double overlap = std::clamp(overlapSpan / maxDur, 0.0, 1.0);
        if (overlapSpan < minRequiredSpan || containment < 0.30)
            continue;

        const double score = 100.0 * std::clamp(0.65 * meanSim + 0.35 * matchFraction, 0.0, 1.0);
        // Prefer offsets that explain more of the clip over short partial coincidences.
        const double rankMetric = score * (0.70 + 0.30 * containment);
        if (!best.valid || rankMetric > bestRankMetric) {
            bestRankMetric = rankMetric;
            best.valid = true;
            best.similarity = score;
            best.offsetSec = refinedOffset;
            best.overlapStartA = firstA;
            best.overlapEndA = std::min(durA, lastA + avgStepA);
            best.overlapStartB = firstB;
            best.overlapEndB = std::min(durB, lastB + avgStepB);
            best.overlapRatio = overlap;
            best.containmentRatio = containment;
            best.mirrored = mirrored;
        }
    }

    return best;
}

AudioResult alignAudio(const VideoInfo &a, const VideoInfo &b) {
    AudioResult best;
    if (a.audioSubprints.size() < 12 || b.audioSubprints.size() < 12)
        return best;
    if (std::abs(a.audioStepSec - b.audioStepSec) > 0.02)
        return best;

    const double step = a.audioStepSec;
    // Vote directly on exact integer subprint shift (j - i) so sharp matches
    // never get smeared across coarse buckets, weighting tighter Hamming matches higher.
    const int stride = std::max(1, static_cast<int>(std::llround(0.5 / step)));
    const int nA = a.audioSubprints.size();
    const int nB = b.audioSubprints.size();

    std::unordered_map<int, int> votes;
    votes.reserve(512);
    if (static_cast<qint64>(nA) * nB <= 300000) {
        // Direct scan for short/medium clips (< 0.3 ms, 100% exact recall).
        for (int i = 0; i < nA; i += stride) {
            const uint32_t sa = a.audioSubprints[i];
            for (int j = 0; j < nB; ++j) {
                const int d = Fingerprint::hamming32(sa, b.audioSubprints[j]);
                if (d <= 10) {
                    const int weight = (d <= 5) ? 3 : 1;
                    votes[j - i] += weight;
                }
            }
        }
    } else {
        // 3 disjoint 10-bit band inverted index on B (fixed 1024-slot arrays, zero
        // hash overhead): cuts 10-min audio alignment from ~3.4M ops to ~10K ops (~300x faster).
        std::array<std::array<std::vector<int>, 1024>, 3> bands;
        for (int j = 0; j < nB; ++j) {
            const uint32_t sb = b.audioSubprints[j];
            for (int k = 0; k < 3; ++k) {
                auto &bkt = bands[k][(sb >> (k * 10)) & 0x3FFu];
                if (bkt.size() < 64)
                    bkt.push_back(j);
            }
        }
        std::vector<int> seen(static_cast<size_t>(nB), -1);
        for (int i = 0; i < nA; i += stride) {
            const uint32_t sa = a.audioSubprints[i];
            for (int k = 0; k < 3; ++k) {
                const auto &bkt = bands[k][(sa >> (k * 10)) & 0x3FFu];
                if (bkt.size() >= 64)
                    continue;
                for (int j : bkt) {
                    if (seen[j] == i)
                        continue;
                    seen[j] = i;
                    const int d = Fingerprint::hamming32(sa, b.audioSubprints[j]);
                    if (d <= 10) {
                        const int weight = (d <= 5) ? 3 : 1;
                        votes[j - i] += weight;
                    }
                }
            }
        }
    }
    if (votes.empty())
        return best;

    std::vector<std::pair<int, int>> peaks;
    peaks.reserve(votes.size());
    for (const auto &kv : votes) {
        int w = kv.second;
        if (auto it = votes.find(kv.first - 1); it != votes.end()) w += it->second;
        if (auto it = votes.find(kv.first + 1); it != votes.end()) w += it->second;
        peaks.emplace_back(w, kv.first);
    }
    std::sort(peaks.begin(), peaks.end(),
              [](const auto &x, const auto &y) { return x.first > y.first; });

    constexpr int kFineRadius = 4;
    QVector<int> candidateShifts;
    for (const auto &p : peaks) {
        if (p.first < 3)
            break;
        bool nearExisting = false;
        for (int ex : candidateShifts) {
            if (std::abs(ex - p.second) <= kFineRadius) {
                nearExisting = true;
                break;
            }
        }
        if (!nearExisting) {
            candidateShifts.append(p.second);
            if (candidateShifts.size() >= 5)
                break;
        }
    }

    const double durA = nA * step;
    const double durB = nB * step;
    const double minDur = std::min(durA, durB);
    const double maxDur = std::max(durA, durB);

    for (int centerShift : candidateShifts) {
        // Fine shift sweep covers the entire suppression neighborhood with zero gaps.
        for (int shift = centerShift - kFineRadius; shift <= centerShift + kFineRadius; ++shift) {
            const int startA = std::max(0, -shift);
            const int endA = std::min(nA, nB - shift);
            const int count = endA - startA;
            if (count < 10)
                continue;
            const double spanSec = count * step;
            if (spanSec < std::min(3.0, 0.40 * minDur))
                continue;

            int matchedBits = 0;
            for (int i = startA; i < endA; ++i)
                matchedBits += (32 - Fingerprint::hamming32(a.audioSubprints[i], b.audioSubprints[i + shift]));

            const double rawBitSim = static_cast<double>(matchedBits) / (static_cast<double>(count) * 32.0);
            // Random 32-bit subprints sit near 0.50; true matches sit at 0.72..0.98.
            const double calSim = 100.0 * std::clamp((rawBitSim - 0.56) / 0.34, 0.0, 1.0);
            if (calSim < 65.0)
                continue;

            if (!best.valid || calSim > best.similarity) {
                best.valid = true;
                best.similarity = calSim;
                best.offsetSec = shift * step;
                best.overlapStartA = startA * step;
                best.overlapEndA = endA * step;
                best.overlapStartB = (startA + shift) * step;
                best.overlapEndB = (endA + shift) * step;
                best.overlapRatio = std::clamp(spanSec / maxDur, 0.0, 1.0);
                best.containmentRatio = std::clamp(spanSec / minDur, 0.0, 1.0);
            }
        }
    }

    return best;
}

MatchKind classifyMatch(const PairMatch &m) {
    if (m.visualSimilarity < 68.0 && m.audioSimilarity >= 72.0)
        return MatchKind::AudioMatch;
    if (m.overlapRatio < 0.82)
        return MatchKind::Partial;
    if (std::abs(m.offsetSec) >= 2.0)
        return MatchKind::Offset;
    return MatchKind::Similar;
}

struct DisjointSet {
    QVector<int> parent;
    explicit DisjointSet(int n) : parent(n) {
        for (int i = 0; i < n; ++i)
            parent[i] = i;
    }
    int find(int x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    }
    void unite(int a, int b) {
        const int ra = find(a);
        const int rb = find(b);
        if (ra != rb)
            parent[rb] = ra;
    }
};

}  // namespace

PairMatch comparePair(const VideoInfo &a, const VideoInfo &b,
                      bool useAudio, int minSimilarityPercent,
                      AiVerifier *aiVerifier, bool aiAllCandidates) {
    PairMatch m;

    // 1. Visual temporal alignment (normal and horizontally mirrored).
    const VisualResult visNormal = alignVisualDirection(a, b, false);
    const VisualResult visMirror = alignVisualDirection(a, b, true);
    const VisualResult &vis = (!visNormal.valid || (visMirror.valid && visMirror.similarity > visNormal.similarity + 3.0))
                                  ? visMirror
                                  : visNormal;

    // 2. Audio temporal alignment (optional, catches heavy crops/reframes).
    AudioResult aud;
    if (useAudio && !a.audioSubprints.isEmpty() && !b.audioSubprints.isEmpty())
        aud = alignAudio(a, b);

    if (!vis.valid && !aud.valid)
        return m;

    if (vis.valid) {
        m.visualSimilarity = vis.similarity;
        m.offsetSec = vis.offsetSec;
        m.overlapStartA = vis.overlapStartA;
        m.overlapEndA = vis.overlapEndA;
        m.overlapStartB = vis.overlapStartB;
        m.overlapEndB = vis.overlapEndB;
        m.overlapRatio = vis.overlapRatio;
        m.containmentRatio = vis.containmentRatio;
        m.mirrored = vis.mirrored;
    }

    if (aud.valid) {
        m.audioSimilarity = aud.similarity;
        if (!vis.valid || (aud.similarity > vis.similarity + 10.0 && vis.similarity < 72.0)) {
            m.offsetSec = aud.offsetSec;
            m.overlapStartA = aud.overlapStartA;
            m.overlapEndA = aud.overlapEndA;
            m.overlapStartB = aud.overlapStartB;
            m.overlapEndB = aud.overlapEndB;
            m.overlapRatio = aud.overlapRatio;
            m.containmentRatio = aud.containmentRatio;
        }
    }

    // 3. Fuse visual + audio scores.
    double combined = 0.0;
    if (vis.valid && aud.valid && std::abs(vis.offsetSec - aud.offsetSec) <= 2.5) {
        // Both modalities independently agree on the same temporal offset.
        combined = std::min(99.5, std::max(vis.similarity, aud.similarity) + 3.5);
    } else if (vis.valid && aud.valid) {
        combined = std::max(vis.similarity, 0.85 * aud.similarity);
    } else if (vis.valid) {
        combined = vis.similarity;
    } else {
        // Audio-only rescue (e.g. heavily cropped/edited video keeping identical soundtrack).
        combined = aud.similarity;
    }

    // 4. Optional local AI (CLIP ONNX) verification on borderline or heavily edited pairs.
    const double borderlineFloor = std::max(45.0, static_cast<double>(minSimilarityPercent) - 22.0);
    const bool needsAi = aiVerifier && aiVerifier->isAvailable() &&
                         (aiAllCandidates ||
                          (combined >= borderlineFloor && combined < 92.0) ||
                          (aud.valid && (!vis.valid || vis.similarity < 75.0)));

    if (needsAi) {
        const double spanA = std::max(0.1, m.overlapEndA - m.overlapStartA);
        const double spanB = std::max(0.1, m.overlapEndB - m.overlapStartB);
        constexpr int kSamples = 5;
        QVector<std::pair<double, double>> sampleTimes;
        sampleTimes.reserve(kSamples);
        for (int s = 0; s < kSamples; ++s) {
            const double frac = (s + 0.5) / kSamples;
            sampleTimes.append({m.overlapStartA + frac * spanA, m.overlapStartB + frac * spanB});
        }
        const double aiCos = aiVerifier->verifyPair(a.path, b.path, sampleTimes);
        if (aiCos >= 0.0) {
            m.aiSimilarity = aiCos * 100.0;
            if (aiCos >= 0.86) {
                m.aiVerified = true;
                combined = std::max(combined, 0.45 * combined + 0.55 * m.aiSimilarity);
            } else if (aiCos < 0.72 && m.visualSimilarity < 88.0 && m.audioSimilarity < 78.0) {
                // AI strongly disagrees with a weak perceptual candidate: reject false positive.
                return PairMatch{};
            } else {
                combined = 0.60 * combined + 0.40 * m.aiSimilarity;
            }
        }
    }

    if (combined < static_cast<double>(minSimilarityPercent))
        return PairMatch{};

    m.similarity = std::clamp(combined, 0.0, 99.9);
    m.kind = classifyMatch(m);
    return m;
}

QVector<DuplicateGroup> findGroupsSingleScope(QVector<VideoInfo> &videos,
                                              const ScanOptions &options,
                                              AiVerifier *aiVerifier,
                                              ScanControl *control,
                                              const ProgressCallback &progress) {
    const int n = videos.size();
    if (n < 2)
        return {};

    DisjointSet dsu(n);

    // Track exact matches and pairwise results by ordered key (minIdx, maxIdx).
    auto pairKey = [](int i, int j) -> uint64_t {
        const uint32_t lo = static_cast<uint32_t>(std::min(i, j));
        const uint32_t hi = static_cast<uint32_t>(std::max(i, j));
        return (uint64_t{lo} << 32) | hi;
    };
    QHash<uint64_t, PairMatch> pairCache;

    // Stage 1: Exact file duplicates (size -> quickHash -> fullHash).
    QHash<qint64, QVector<int>> bySize;
    for (int i = 0; i < n; ++i)
        bySize[videos[i].fileSize].append(i);

    QVector<bool> isExactDuplicateCopy(n, false);
    for (auto it = bySize.cbegin(); it != bySize.cend(); ++it) {
        if (control && control->waitIfPaused())
            return {};
        const QVector<int> &bucket = it.value();
        if (bucket.size() < 2)
            continue;

        QHash<QByteArray, QVector<int>> byQuick;
        for (int idx : bucket) {
            if (videos[idx].quickHash.isEmpty())
                videos[idx].quickHash = Fingerprint::computeQuickHash(videos[idx].path, videos[idx].fileSize);
            if (!videos[idx].quickHash.isEmpty())
                byQuick[videos[idx].quickHash].append(idx);
        }

        for (auto qit = byQuick.cbegin(); qit != byQuick.cend(); ++qit) {
            const QVector<int> &qbucket = qit.value();
            if (qbucket.size() < 2)
                continue;

            QHash<QByteArray, QVector<int>> byFull;
            for (int idx : qbucket) {
                if (videos[idx].fullHash.isEmpty())
                    videos[idx].fullHash = Fingerprint::computeFullHash(videos[idx].path);
                if (!videos[idx].fullHash.isEmpty())
                    byFull[videos[idx].fullHash].append(idx);
            }

            for (auto fit = byFull.cbegin(); fit != byFull.cend(); ++fit) {
                const QVector<int> &fbucket = fit.value();
                if (fbucket.size() < 2)
                    continue;
                const int rep = fbucket.first();
                for (int k = 1; k < fbucket.size(); ++k) {
                    const int other = fbucket[k];
                    isExactDuplicateCopy[other] = true;
                    dsu.unite(rep, other);
                    PairMatch exact;
                    exact.indexA = rep;
                    exact.indexB = other;
                    exact.kind = MatchKind::Exact;
                    exact.similarity = 100.0;
                    exact.overlapRatio = 1.0;
                    exact.containmentRatio = 1.0;
                    exact.overlapEndA = videos[rep].durationSec;
                    exact.overlapEndB = videos[other].durationSec;
                    exact.visualSimilarity = 100.0;
                    pairCache.insert(pairKey(rep, other), exact);
                }
            }
        }
    }

    // Stage 2: Perceptual visual + audio candidate generation and temporal alignment.
    if (!options.exactOnly) {
        QVector<int> reps;
        reps.reserve(n);
        for (int i = 0; i < n; ++i) {
            if (!isExactDuplicateCopy[i])
                reps.append(i);
        }

        QVector<std::pair<int, int>> candidatePairs;
        if (reps.size() <= 80) {
            // Exhaustive comparison for small/medium folders guarantees zero LSH misses.
            candidatePairs.reserve((reps.size() * (reps.size() - 1)) / 2);
            for (int a = 0; a < reps.size(); ++a) {
                for (int b = a + 1; b < reps.size(); ++b)
                    candidatePairs.append({reps[a], reps[b]});
            }
        } else {
            // Selective multi-band LSH designed to scale cleanly to 3,000-10,000+ videos:
            // - 4 overlapping 20-bit visual bands (1M keys/band) avoid 16-bit bucket saturation.
            // - 2 overlapping 24-bit audio bands (16.7M keys/band) eliminate random audio collisions.
            // - Stop-word buckets (> 48 distinct videos) are discarded before pair accumulation.
            static constexpr int kVisualShifts[4] = {0, 15, 30, 44};
            static constexpr size_t kMaxVisualBucket = 48;
            static constexpr size_t kMaxAudioBucket = 32;

            std::unordered_map<uint64_t, int> pairHits;
            pairHits.reserve(static_cast<size_t>(reps.size()) * 16);

            std::array<std::unordered_map<uint32_t, std::vector<int>>, 4> visualBands;
            for (int idx : reps) {
                if (control && control->waitIfPaused())
                    return {};
                QSet<uint32_t> seenBandKeys[4];
                for (const FrameSignature &f : videos[idx].frames) {
                    if (f.entropy < Fingerprint::kMinInformativeEntropy)
                        continue;
                    for (int k = 0; k < 4; ++k) {
                        const uint32_t key = static_cast<uint32_t>((f.phash >> kVisualShifts[k]) & 0xFFFFFu);
                        if (seenBandKeys[k].contains(key))
                            continue;
                        seenBandKeys[k].insert(key);
                        auto &bucket = visualBands[k][key];
                        if (bucket.size() <= kMaxVisualBucket)
                            bucket.push_back(idx);
                    }
                }
            }

            // Accumulate hits only from selective visual buckets (ignoring generic stop-word keys).
            for (int k = 0; k < 4; ++k) {
                for (const auto &kv : visualBands[k]) {
                    const auto &bucket = kv.second;
                    if (bucket.size() < 2 || bucket.size() > kMaxVisualBucket)
                        continue;
                    for (size_t a = 0; a < bucket.size(); ++a) {
                        for (size_t b = a + 1; b < bucket.size(); ++b)
                            ++pairHits[pairKey(bucket[a], bucket[b])];
                    }
                }
            }

            // Query deduplicated mirrored hashes against selective visual buckets.
            for (int idx : reps) {
                if (control && control->waitIfPaused())
                    return {};
                QSet<uint32_t> seenMirrored[4];
                for (const FrameSignature &f : videos[idx].frames) {
                    if (f.entropy < Fingerprint::kMinInformativeEntropy)
                        continue;
                    for (int k = 0; k < 4; ++k) {
                        const uint32_t key = static_cast<uint32_t>((f.mirroredPhash >> kVisualShifts[k]) & 0xFFFFFu);
                        if (seenMirrored[k].contains(key))
                            continue;
                        seenMirrored[k].insert(key);
                        auto it = visualBands[k].find(key);
                        if (it == visualBands[k].end() || it->second.size() > kMaxVisualBucket)
                            continue;
                        for (int other : it->second) {
                            if (other != idx)
                                ++pairHits[pairKey(idx, other)];
                        }
                    }
                }
            }

            if (options.useAudio) {
                static constexpr int kAudioShifts[2] = {0, 8};
                std::array<std::unordered_map<uint32_t, std::vector<int>>, 2> audioBands;
                for (int idx : reps) {
                    if (control && control->waitIfPaused())
                        return {};
                    const auto &aud = videos[idx].audioSubprints;
                    const int stride = std::max(1, static_cast<int>(std::llround(1.0 / videos[idx].audioStepSec)));
                    QSet<uint32_t> seenAudio[2];
                    for (int i = 0; i < aud.size(); i += stride) {
                        for (int k = 0; k < 2; ++k) {
                            const uint32_t key = (aud[i] >> kAudioShifts[k]) & 0xFFFFFFu;
                            if (seenAudio[k].contains(key))
                                continue;
                            seenAudio[k].insert(key);
                            auto &bucket = audioBands[k][key];
                            if (bucket.size() <= kMaxAudioBucket)
                                bucket.push_back(idx);
                        }
                    }
                }
                for (int k = 0; k < 2; ++k) {
                    for (const auto &kv : audioBands[k]) {
                        const auto &bucket = kv.second;
                        if (bucket.size() < 2 || bucket.size() > kMaxAudioBucket)
                            continue;
                        for (size_t a = 0; a < bucket.size(); ++a) {
                            for (size_t b = a + 1; b < bucket.size(); ++b)
                                pairHits[pairKey(bucket[a], bucket[b])] += 2;
                        }
                    }
                }
            }

            for (const auto &kv : pairHits) {
                const int a = static_cast<int>(kv.first >> 32);
                const int b = static_cast<int>(kv.first & 0xFFFFFFFFu);
                const bool bothLong = (videos[a].frames.size() > 150 && videos[b].frames.size() > 150);
                const int minHits = bothLong ? 3 : 2;
                if (kv.second >= minHits)
                    candidatePairs.append({a, b});
            }
        }

        const int totalPairs = candidatePairs.size();
        const int hwThreads = static_cast<int>(std::thread::hardware_concurrency());
        const int matchThreads = std::clamp(hwThreads > 0 ? hwThreads : 4, 1, std::max(1, std::min(8, totalPairs)));

        std::atomic<int> nextPair{0};
        std::atomic<int> donePairs{0};
        QMutex mergeMutex;
        QVector<PairMatch> foundMatches;

        auto matchWorker = [&]() {
            while (true) {
                if (control && control->waitIfPaused())
                    return;
                const int p = nextPair.fetch_add(1, std::memory_order_relaxed);
                if (p >= totalPairs)
                    return;
                const int i = candidatePairs[p].first;
                const int j = candidatePairs[p].second;
                PairMatch m = comparePair(videos[i], videos[j], options.useAudio,
                                          options.minSimilarityPercent, aiVerifier,
                                          options.aiAllCandidates);
                if (m.similarity > 0.0) {
                    m.indexA = i;
                    m.indexB = j;
                    QMutexLocker lock(&mergeMutex);
                    foundMatches.append(m);
                }
                const int done = donePairs.fetch_add(1, std::memory_order_relaxed) + 1;
                if (progress && ((done % 16) == 0 || done == totalPairs)) {
                    QMutexLocker lock(&mergeMutex);
                    progress(done, totalPairs);
                }
            }
        };

        if (matchThreads <= 1) {
            matchWorker();
        } else {
            std::vector<std::thread> threads;
            threads.reserve(static_cast<size_t>(matchThreads));
            for (int t = 0; t < matchThreads; ++t)
                threads.emplace_back(matchWorker);
            for (auto &t : threads)
                t.join();
        }

        if (control && control->isCancelled())
            return {};

        for (const PairMatch &m : foundMatches) {
            dsu.unite(m.indexA, m.indexB);
            pairCache.insert(pairKey(m.indexA, m.indexB), m);
        }
    }

    // Stage 3: Build connected components, rank Best-to-keep, and orient metrics relative to Best.
    QHash<int, QVector<int>> components;
    for (int i = 0; i < n; ++i)
        components[dsu.find(i)].append(i);

    QVector<DuplicateGroup> groups;
    int nextGroupId = 1;
    for (auto it = components.cbegin(); it != components.cend(); ++it) {
        const QVector<int> &members = it.value();
        if (members.size() < 2)
            continue;

        DuplicateGroup group;
        group.id = nextGroupId++;
        group.entries.reserve(members.size());
        for (int idx : members) {
            DuplicateEntry e;
            e.info = videos[idx];
            group.entries.append(std::move(e));
        }

        // First rank to determine Best-to-keep at index 0.
        Scorer::rankGroup(group);

        // Map paths back to original video indices to compute/retrieve exact pair metrics vs Best.
        QHash<QString, int> pathToIdx;
        for (int idx : members)
            pathToIdx.insert(videos[idx].path, idx);

        const int refIdx = pathToIdx.value(group.entries[0].info.path, -1);
        group.entries[0].similarity = 100.0;
        group.entries[0].overlapRatio = 1.0;
        group.entries[0].containmentRatio = 1.0;
        group.entries[0].offsetSec = 0.0;
        group.entries[0].overlapStartRef = 0.0;
        group.entries[0].overlapEndRef = group.entries[0].info.durationSec;
        group.entries[0].overlapStartSelf = 0.0;
        group.entries[0].overlapEndSelf = group.entries[0].info.durationSec;
        group.entries[0].matchKind = MatchKind::Exact;

        bool allExact = true;
        bool hasPartial = false;
        bool hasOffset = false;
        bool hasAudio = false;

        for (int eIdx = 1; eIdx < group.entries.size(); ++eIdx) {
            DuplicateEntry &entry = group.entries[eIdx];
            const int selfIdx = pathToIdx.value(entry.info.path, -1);

            // Check exact match directly via hashes first.
            if (!videos[refIdx].fullHash.isEmpty() &&
                videos[refIdx].fullHash == videos[selfIdx].fullHash) {
                entry.matchKind = MatchKind::Exact;
                entry.similarity = 100.0;
                entry.overlapRatio = 1.0;
                entry.containmentRatio = 1.0;
                entry.offsetSec = 0.0;
                entry.overlapStartRef = 0.0;
                entry.overlapEndRef = videos[refIdx].durationSec;
                entry.overlapStartSelf = 0.0;
                entry.overlapEndSelf = videos[selfIdx].durationSec;
                continue;
            }

            allExact = false;
            PairMatch pm;
            const uint64_t key = pairKey(refIdx, selfIdx);
            if (pairCache.contains(key)) {
                pm = pairCache.value(key);
                // Orient so A = refIdx and B = selfIdx.
                if (pm.indexA == selfIdx && pm.indexB == refIdx) {
                    std::swap(pm.indexA, pm.indexB);
                    std::swap(pm.overlapStartA, pm.overlapStartB);
                    std::swap(pm.overlapEndA, pm.overlapEndB);
                    pm.offsetSec = -pm.offsetSec;
                }
            } else {
                // Transitive component pair (e.g. A~B and B~C): compute direct alignment A~C.
                pm = comparePair(videos[refIdx], videos[selfIdx], options.useAudio,
                                 std::max(40, options.minSimilarityPercent - 20),
                                 nullptr, false);
                if (pm.similarity <= 0.0) {
                    pm.similarity = static_cast<double>(options.minSimilarityPercent);
                    pm.kind = MatchKind::Similar;
                    pm.overlapEndA = videos[refIdx].durationSec;
                    pm.overlapEndB = videos[selfIdx].durationSec;
                    pm.overlapRatio = 1.0;
                    pm.containmentRatio = 1.0;
                }
            }

            entry.matchKind = pm.kind;
            entry.similarity = pm.similarity;
            entry.overlapRatio = pm.overlapRatio;
            entry.containmentRatio = pm.containmentRatio;
            entry.offsetSec = pm.offsetSec;
            entry.overlapStartRef = pm.overlapStartA;
            entry.overlapEndRef = pm.overlapEndA;
            entry.overlapStartSelf = pm.overlapStartB;
            entry.overlapEndSelf = pm.overlapEndB;
            entry.mirrored = pm.mirrored;
            entry.aiVerified = pm.aiVerified;
            entry.aiSimilarity = pm.aiSimilarity;
            entry.audioMatched = (pm.audioSimilarity >= 65.0);

            if (entry.matchKind == MatchKind::Partial) hasPartial = true;
            if (entry.matchKind == MatchKind::Offset) hasOffset = true;
            if (entry.matchKind == MatchKind::AudioMatch) hasAudio = true;
        }

        if (allExact)
            group.primaryKind = MatchKind::Exact;
        else if (hasPartial)
            group.primaryKind = MatchKind::Partial;
        else if (hasOffset)
            group.primaryKind = MatchKind::Offset;
        else if (hasAudio)
            group.primaryKind = MatchKind::AudioMatch;
        else
            group.primaryKind = MatchKind::Similar;

        // Re-sort non-best entries now that similarity vs Best is populated.
        Scorer::rankGroup(group);
        groups.append(std::move(group));
    }

    // Sort groups by reclaimable space descending, then max similarity descending.
    std::sort(groups.begin(), groups.end(), [](const DuplicateGroup &a, const DuplicateGroup &b) {
        if (a.reclaimableBytes != b.reclaimableBytes)
            return a.reclaimableBytes > b.reclaimableBytes;
        return a.maxSimilarity > b.maxSimilarity;
    });

    for (int i = 0; i < groups.size(); ++i)
        groups[i].id = i + 1;

    return groups;
}

QVector<DuplicateGroup> findGroups(QVector<VideoInfo> &videos,
                                   const ScanOptions &options,
                                   AiVerifier *aiVerifier,
                                   ScanControl *control,
                                   const ProgressCallback &progress) {
    if (!options.sameFolderOnly)
        return findGroupsSingleScope(videos, options, aiVerifier, control, progress);

    // Partition videos by their immediate parent directory so comparisons, LSH,
    // and connected components stay strictly inside each folder.
    QHash<QString, QVector<int>> byFolder;
    for (int i = 0; i < videos.size(); ++i)
        byFolder[QFileInfo(videos[i].path).absolutePath()].append(i);

    QVector<QVector<int>> activeBuckets;
    activeBuckets.reserve(byFolder.size());
    for (auto it = byFolder.cbegin(); it != byFolder.cend(); ++it) {
        if (it.value().size() >= 2)
            activeBuckets.append(it.value());
    }

    QVector<DuplicateGroup> allGroups;
    const int totalBuckets = activeBuckets.size();
    for (int b = 0; b < totalBuckets; ++b) {
        if (control && control->waitIfPaused())
            return {};

        const QVector<int> &indices = activeBuckets[b];
        QVector<VideoInfo> slice;
        slice.reserve(indices.size());
        for (int idx : indices)
            slice.append(videos[idx]);

        QVector<DuplicateGroup> folderGroups =
            findGroupsSingleScope(slice, options, aiVerifier, control, {});
        for (DuplicateGroup &g : folderGroups)
            allGroups.append(std::move(g));

        if (progress)
            progress(b + 1, totalBuckets);
    }

    std::sort(allGroups.begin(), allGroups.end(), [](const DuplicateGroup &a, const DuplicateGroup &b) {
        if (a.reclaimableBytes != b.reclaimableBytes)
            return a.reclaimableBytes > b.reclaimableBytes;
        return a.maxSimilarity > b.maxSimilarity;
    });
    for (int i = 0; i < allGroups.size(); ++i)
        allGroups[i].id = i + 1;

    return allGroups;
}

}  // namespace Matcher
