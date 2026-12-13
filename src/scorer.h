#pragma once

#include "models.h"

namespace Scorer {

enum class SelectionRule {
    KeepBest = 0,          // Default: most complete -> highest quality -> largest file
    KeepLongest = 1,       // Keep longest duration
    KeepHighestQuality = 2,// Keep highest resolution/codec/bitrate regardless of duration
    KeepLargest = 3,       // Keep largest file size
    KeepSmallest = 4,      // Keep smallest file size (maximize space saved)
    SelectNone = 5,
    Invert = 6,
};

// Visual quality score combining resolution, codec efficiency, and bitrate.
double visualQualityScore(const VideoInfo &info);

// Overall keep score reflecting the user's priority:
// 1. Most complete content (effective duration, within 2s / 2% tolerance)
// 2. Highest visual quality (resolution + codec efficiency + bitrate)
// 3. Largest file size (less compression)
int compareBestToKeep(const VideoInfo &a, const VideoInfo &b);

// Ranks entries in a group, puts Best-to-keep at index 0, populates bestReason flags,
// and computes reclaimableBytes.
void rankGroup(DuplicateGroup &group);

// Applies a selection rule to a group (never selects all entries in a group
// for Keep* rules — at least one copy is always kept safe).
void applySelectionRule(DuplicateGroup &group, SelectionRule rule);

}  // namespace Scorer
