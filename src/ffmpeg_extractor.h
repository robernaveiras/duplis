#pragma once

#include "models.h"

#include <QByteArray>
#include <QImage>
#include <QString>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <functional>

namespace FfmpegExtractor {

struct HardwareInfo {
    bool hasFfmpeg = false;
    bool hasFfprobe = false;
    bool hasFpcalc = false;
    bool hasCudaHwaccel = false;
    QStringList gpuNames;
};

struct GpuAllocator {
    std::function<int()> acquire;
    std::function<void(int)> release;
};

struct DiskInfo {
    QString deviceKey;
    bool rotational = false;
};

// Detects the underlying physical block device and whether it is a spinning HDD
// (/sys/block/<dev>/queue/rotational == 1) so the scanner avoids head thrashing.
DiskInfo detectDisk(const QString &filePath);

// Detects ffmpeg, ffprobe, fpcalc, and NVIDIA CUDA GPUs once and caches the result.
HardwareInfo detectHardware();

// Supported video file extensions (lowercase, without dot).
const QStringList &videoExtensions();
bool isVideoFile(const QString &path);

// Probes container + video/audio stream metadata via ffprobe.
bool probeVideo(const QString &path, VideoInfo &out, ScanControl *control = nullptr);

// Extracts temporal frame signatures via ffmpeg (NVDEC CUDA when gpuIndex >= 0,
// transparently falling back to CPU decoding on unsupported codecs).
bool extractFrames(const QString &path, double durationSec, int gpuIndex,
                   QVector<FrameSignature> &outFrames,
                   ScanControl *control = nullptr);

// Extracts temporal frame signatures AND optional 11025 Hz mono PCM audio to
// a RAM temp file (/dev/shm) in ONE sequential disk read, acquiring a dynamic
// GPU NVDEC slot only when dense frame decoding is needed.
bool extractMediaSinglePass(const QString &path, double durationSec, bool wantAudio,
                            const GpuAllocator &gpuAlloc,
                            QVector<FrameSignature> &outFrames,
                            QString &outAudioPcmPath,
                            ScanControl *control = nullptr);

// Fingerprints a 11025 Hz mono s16le PCM file via fpcalc (Chromaprint) or
// internal spectral fallback, and deletes the temporary PCM file afterward.
bool fingerprintAudioFromPcm11k(const QString &pcmPath,
                                QVector<uint32_t> &outSubprints, double &outStepSec,
                                ScanControl *control = nullptr);

// Extracts temporal audio subprints via fpcalc (Chromaprint) or ffmpeg 8 kHz PCM fallback.
bool extractAudio(const QString &path, QVector<uint32_t> &outSubprints, double &outStepSec,
                  ScanControl *control = nullptr);

// Extracts a single RGB24 frame at timestampSec scaled to width x height.
// Used for aligned side-by-side comparison strips and AI verifier embeddings.
QImage extractFrameImage(const QString &path, double timestampSec, int width, int height);

}  // namespace FfmpegExtractor
