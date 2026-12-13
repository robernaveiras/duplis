#pragma once

#include "models.h"

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>

namespace FfmpegExtractor {

struct HardwareInfo {
    bool hasFfmpeg = false;
    bool hasFfprobe = false;
    bool hasFpcalc = false;
    bool hasCudaHwaccel = false;
    QStringList gpuNames;
};

// Detects ffmpeg, ffprobe, fpcalc, and NVIDIA CUDA GPUs once and caches the result.
HardwareInfo detectHardware();

// Supported video file extensions (lowercase, without dot).
const QStringList &videoExtensions();
bool isVideoFile(const QString &path);

// Probes container + video/audio stream metadata via ffprobe.
bool probeVideo(const QString &path, VideoInfo &out, const std::atomic<bool> *cancelled = nullptr);

// Extracts temporal frame signatures via ffmpeg (NVDEC CUDA when gpuIndex >= 0,
// transparently falling back to CPU decoding on unsupported codecs).
bool extractFrames(const QString &path, double durationSec, int gpuIndex,
                   QVector<FrameSignature> &outFrames,
                   const std::atomic<bool> *cancelled = nullptr);

// Extracts temporal audio subprints via fpcalc (Chromaprint) or ffmpeg 8 kHz PCM fallback.
bool extractAudio(const QString &path, QVector<uint32_t> &outSubprints, double &outStepSec,
                  const std::atomic<bool> *cancelled = nullptr);

// Extracts a single RGB24 frame at timestampSec scaled to width x height.
// Used for aligned side-by-side comparison strips and AI verifier embeddings.
QImage extractFrameImage(const QString &path, double timestampSec, int width, int height);

}  // namespace FfmpegExtractor
