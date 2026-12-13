#pragma once

#include "models.h"

#include <atomic>
#include <functional>

class AiVerifier;

namespace Matcher {

using ProgressCallback = std::function<void(int done, int total)>;

// Evaluates visual + audio temporal alignment for a single pair of videos.
// Returns a PairMatch with similarity == 0 if no valid match is found.
PairMatch comparePair(const VideoInfo &a, const VideoInfo &b,
                      bool useAudio, int minSimilarityPercent,
                      AiVerifier *aiVerifier = nullptr,
                      bool aiAllCandidates = false);

// Finds all duplicate groups (exact + similar/partial/offset/audio/AI-verified)
// across the analyzed video list, ranks each group with Best-to-keep at index 0,
// and computes each entry's metrics relative to the group's Best-to-keep video.
QVector<DuplicateGroup> findGroups(QVector<VideoInfo> &videos,
                                   const ScanOptions &options,
                                   AiVerifier *aiVerifier = nullptr,
                                   const std::atomic<bool> *cancelled = nullptr,
                                   const ProgressCallback &progress = {});

}  // namespace Matcher
