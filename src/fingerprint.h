#pragma once

#include "models.h"

#include <QByteArray>
#include <QVector>

#include <cstdint>

namespace Fingerprint {

// Computes a robust perceptual frame signature from an RGB24 buffer:
// auto-crops letterbox/pillarbox black bars, computes 64-bit AC DCT pHash
// (and its horizontally mirrored twin at zero extra DCT cost), quantized
// YCbCr color histogram, and luminance entropy.
FrameSignature computeFrame(const uint8_t *rgb24, int width, int height, double timestampSec);

// Hamming distance between two 64-bit hashes (0..64).
inline int hamming64(uint64_t a, uint64_t b) {
    return __builtin_popcountll(a ^ b);
}

// Hamming distance between two 32-bit audio subprints (0..32).
inline int hamming32(uint32_t a, uint32_t b) {
    return __builtin_popcount(a ^ b);
}

// Similarity in [0, 1] between two 16-byte normalized YCbCr histograms.
double colorSimilarity(const std::array<uint8_t, 16> &a, const std::array<uint8_t, 16> &b);

// Combined visual similarity in [0, 1] for two frames (normal or mirrored).
double frameSimilarity(const FrameSignature &a, const FrameSignature &b, bool mirrored = false);

// Computes effective duration excluding leading/trailing solid or black frames.
double computeEffectiveDuration(const QVector<FrameSignature> &frames, double totalDurationSec);

// Fallback spectral audio fingerprint from mono 8 kHz signed 16-bit PCM.
// Produces one 32-bit subprint every 0.25 s (4 Hz) based on log-energy
// differences across 16 frequency bands over adjacent windows.
QVector<uint32_t> computeAudioFromPcm8k(const QByteArray &pcmS16Le);

// Fast SHA-256 of up to three 64 KB blocks (start, middle, end) + file size.
QByteArray computeQuickHash(const QString &path, qint64 fileSize);

// Full streaming SHA-256 of the entire file.
QByteArray computeFullHash(const QString &path);

// Minimum entropy for a frame to participate in visual matching/LSH voting.
inline constexpr uint8_t kMinInformativeEntropy = 14;

}  // namespace Fingerprint
