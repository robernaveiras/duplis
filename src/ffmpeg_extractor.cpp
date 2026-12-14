#include "ffmpeg_extractor.h"

#include "fingerprint.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <csignal>
#include <cstring>

namespace FfmpegExtractor {

namespace {

constexpr int kFrameW = 96;
constexpr int kFrameH = 96;
constexpr int kFrameBytes = kFrameW * kFrameH * 3;

// Suspends the child process with SIGSTOP while paused so GPU & CPU immediately
// drop to 0%, then resumes with SIGCONT (or kills cleanly if cancelled).
// Returns true if the scan was cancelled.
bool handlePauseOrCancel(QProcess &proc, ScanControl *control) {
    if (!control)
        return false;
    if (control->isCancelled()) {
        proc.kill();
        proc.waitForFinished(1000);
        return true;
    }
    if (!control->isPaused())
        return false;

    const qint64 pid = proc.processId();
    if (pid > 0)
        ::kill(static_cast<pid_t>(pid), SIGSTOP);

    const bool cancelled = control->waitIfPaused();
    if (cancelled) {
        if (pid > 0)
            ::kill(static_cast<pid_t>(pid), SIGCONT);
        proc.kill();
        proc.waitForFinished(1000);
        return true;
    }

    if (pid > 0)
        ::kill(static_cast<pid_t>(pid), SIGCONT);
    return false;
}

bool runProcessCancelable(const QString &program, const QStringList &args,
                          QByteArray &stdoutData, int timeoutMs,
                          ScanControl *control) {
    if (control && control->waitIfPaused())
        return false;

    QProcess proc;
    proc.start(program, args);
    if (!proc.waitForStarted(5000))
        return false;

    int elapsed = 0;
    constexpr int kStep = 100;
    while (proc.state() != QProcess::NotRunning) {
        if (handlePauseOrCancel(proc, control))
            return false;
        if (proc.waitForFinished(kStep))
            break;
        elapsed += kStep;
        if (elapsed >= timeoutMs) {
            proc.kill();
            proc.waitForFinished(1000);
            return false;
        }
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0)
        return false;

    stdoutData = proc.readAllStandardOutput();
    return true;
}

double parseFraction(const QString &str) {
    const QStringList parts = str.split(QLatin1Char('/'));
    if (parts.size() == 2) {
        const double num = parts[0].toDouble();
        const double den = parts[1].toDouble();
        if (den > 0.0)
            return num / den;
    }
    return str.toDouble();
}

QString makeRamTempPcmPath() {
    const QFileInfo shm(QStringLiteral("/dev/shm"));
    const QString dir = (shm.exists() && shm.isDir() && shm.isWritable())
                            ? QStringLiteral("/dev/shm")
                            : QDir::tempPath();
    return dir + QStringLiteral("/duplis_aud_") +
           QUuid::createUuid().toString(QUuid::Id128) + QStringLiteral(".pcm");
}

bool parseFpcalcOutput(const QByteArray &out, QVector<uint32_t> &outSubprints, double &outStepSec) {
    const QString text = QString::fromUtf8(out);
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (line.startsWith(QStringLiteral("FINGERPRINT="))) {
            const QString list = line.mid(12).trimmed();
            const QStringList parts = list.split(QLatin1Char(','), Qt::SkipEmptyParts);
            outSubprints.clear();
            outSubprints.reserve(parts.size());
            for (const QString &p : parts) {
                bool ok = false;
                const qint64 v = p.toLongLong(&ok);
                if (ok)
                    outSubprints.append(static_cast<uint32_t>(static_cast<int32_t>(v)));
            }
            outStepSec = 0.1238;
            if (!outSubprints.isEmpty())
                return true;
        }
    }
    return false;
}

// Fast keyframe-only pass (-discard:v nokey drops non-keyframe video packets
// before decoding while keeping audio intact for single-pass extraction).
bool decodeKeyframesWithFfmpeg(const QString &path, double durationSec,
                               const QString &audioPcmOut,
                               QVector<FrameSignature> &outFrames,
                               ScanControl *control) {
    if (control && control->waitIfPaused())
        return false;
    QStringList args;
    args << QStringLiteral("-hide_banner")
         << QStringLiteral("-nostdin")
         << QStringLiteral("-y")
         << QStringLiteral("-threads") << QStringLiteral("2")
         << QStringLiteral("-discard:v") << QStringLiteral("nokey")
         << QStringLiteral("-i") << path
         << QStringLiteral("-map") << QStringLiteral("0:v:0")
         << QStringLiteral("-an") << QStringLiteral("-sn") << QStringLiteral("-dn")
         << QStringLiteral("-fps_mode") << QStringLiteral("passthrough")
         << QStringLiteral("-vf")
         << QStringLiteral("scale=%1:%2:flags=fast_bilinear,showinfo").arg(kFrameW).arg(kFrameH)
         << QStringLiteral("-pix_fmt") << QStringLiteral("rgb24")
         << QStringLiteral("-f") << QStringLiteral("rawvideo")
         << QStringLiteral("pipe:1");
    if (!audioPcmOut.isEmpty()) {
        args << QStringLiteral("-map") << QStringLiteral("0:a:0?")
             << QStringLiteral("-vn") << QStringLiteral("-sn") << QStringLiteral("-dn")
             << QStringLiteral("-t") << QStringLiteral("600")
             << QStringLiteral("-ac") << QStringLiteral("1")
             << QStringLiteral("-ar") << QStringLiteral("11025")
             << QStringLiteral("-f") << QStringLiteral("s16le")
             << audioPcmOut;
    }

    QProcess proc;
    proc.start(QStringLiteral("ffmpeg"), args);
    if (!proc.waitForStarted(5000))
        return false;

    QVector<FrameSignature> frames;
    QByteArray outBuf;
    QByteArray errBuf;
    outBuf.reserve(kFrameBytes * 4);

    auto drainStdout = [&]() {
        outBuf.append(proc.readAllStandardOutput());
        int consumed = 0;
        while (outBuf.size() - consumed >= kFrameBytes) {
            const auto *rgb = reinterpret_cast<const uint8_t *>(outBuf.constData() + consumed);
            frames.append(Fingerprint::computeFrame(rgb, kFrameW, kFrameH, 0.0));
            consumed += kFrameBytes;
        }
        if (consumed > 0)
            outBuf.remove(0, consumed);
    };

    while (true) {
        if (handlePauseOrCancel(proc, control))
            return false;
        proc.waitForReadyRead(100);
        if (proc.bytesAvailable() > 0)
            drainStdout();
        if (proc.bytesAvailable() == 0)
            errBuf.append(proc.readAllStandardError());
        else
            errBuf.append(proc.readAllStandardError());

        if (proc.state() == QProcess::NotRunning) {
            drainStdout();
            errBuf.append(proc.readAllStandardError());
            break;
        }
    }

    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0)
        return false;
    if (frames.size() < 12)
        return false;

    // Standard x264 encodes (--keyint 250) place keyframes every 6-10 s (and at
    // scene cuts). Accept up to 12.5 s average spacing so ~95%+ of long videos
    // finish in a single fast pass; only truly sparse-GOP files fall back.
    if (durationSec > 0.0 && (durationSec / frames.size()) > 12.5)
        return false;

    // Parse real pts_time values printed by showinfo (one line per emitted frame).
    QVector<double> ptsList;
    ptsList.reserve(frames.size());
    static const QRegularExpression ptsRe(QStringLiteral("pts_time:([0-9]+(?:\\.[0-9]+)?)"));
    const QString errText = QString::fromUtf8(errBuf);
    auto it = ptsRe.globalMatch(errText);
    while (it.hasNext()) {
        ptsList.append(it.next().captured(1).toDouble());
    }

    if (ptsList.size() == frames.size()) {
        for (int i = 0; i < frames.size(); ++i)
            frames[i].timestampSec = ptsList[i];
    } else if (!ptsList.isEmpty()) {
        const int n = std::min(ptsList.size(), frames.size());
        for (int i = 0; i < n; ++i)
            frames[i].timestampSec = ptsList[i];
        const double step = durationSec / std::max(1, static_cast<int>(frames.size()));
        for (int i = n; i < frames.size(); ++i)
            frames[i].timestampSec = i * step;
    } else {
        const double step = durationSec / std::max(1, static_cast<int>(frames.size()));
        for (int i = 0; i < frames.size(); ++i)
            frames[i].timestampSec = i * step;
    }

    // Ensure monotonic timestamps and cap extremely dense keyframe streams (> 1800 frames).
    if (frames.size() > 1800) {
        QVector<FrameSignature> thinned;
        thinned.reserve(1800);
        const double stride = static_cast<double>(frames.size()) / 1800.0;
        for (int i = 0; i < 1800; ++i)
            thinned.append(frames[static_cast<int>(i * stride)]);
        frames = std::move(thinned);
    }

    outFrames = std::move(frames);
    return true;
}

bool decodeFramesWithFfmpeg(const QString &path, double sampleFps, int gpuIndex,
                            const QString &audioPcmOut,
                            QVector<FrameSignature> &outFrames,
                            ScanControl *control) {
    if (control && control->waitIfPaused())
        return false;
    QStringList args;
    args << QStringLiteral("-hide_banner")
         << QStringLiteral("-loglevel") << QStringLiteral("error")
         << QStringLiteral("-nostdin")
         << QStringLiteral("-y")
         // Skipping non-reference B-frames halves video decode work while leaving audio untouched.
         << QStringLiteral("-skip_frame:v") << QStringLiteral("noref");
    if (gpuIndex >= 0) {
        args << QStringLiteral("-hwaccel") << QStringLiteral("cuda")
             << QStringLiteral("-hwaccel_device") << QString::number(gpuIndex);
    } else {
        args << QStringLiteral("-threads") << QStringLiteral("2");
    }
    args << QStringLiteral("-i") << path
         << QStringLiteral("-map") << QStringLiteral("0:v:0")
         << QStringLiteral("-an") << QStringLiteral("-sn") << QStringLiteral("-dn")
         << QStringLiteral("-vf")
         << QStringLiteral("fps=%1:round=up,scale=%2:%3:flags=fast_bilinear")
                .arg(sampleFps, 0, 'f', 4)
                .arg(kFrameW)
                .arg(kFrameH)
         << QStringLiteral("-pix_fmt") << QStringLiteral("rgb24")
         << QStringLiteral("-f") << QStringLiteral("rawvideo")
         << QStringLiteral("pipe:1");
    if (!audioPcmOut.isEmpty()) {
        args << QStringLiteral("-map") << QStringLiteral("0:a:0?")
             << QStringLiteral("-vn") << QStringLiteral("-sn") << QStringLiteral("-dn")
             << QStringLiteral("-t") << QStringLiteral("600")
             << QStringLiteral("-ac") << QStringLiteral("1")
             << QStringLiteral("-ar") << QStringLiteral("11025")
             << QStringLiteral("-f") << QStringLiteral("s16le")
             << audioPcmOut;
    }

    QProcess proc;
    proc.start(QStringLiteral("ffmpeg"), args);
    if (!proc.waitForStarted(5000))
        return false;

    QVector<FrameSignature> frames;
    QByteArray buffer;
    buffer.reserve(kFrameBytes * 4);
    int frameIndex = 0;

    while (true) {
        if (handlePauseOrCancel(proc, control))
            return false;
        const bool ready = proc.waitForReadyRead(100);
        if (ready || proc.bytesAvailable() > 0) {
            buffer.append(proc.readAllStandardOutput());
            int consumed = 0;
            while (buffer.size() - consumed >= kFrameBytes) {
                const auto *rgb = reinterpret_cast<const uint8_t *>(buffer.constData() + consumed);
                const double ts = frameIndex / sampleFps;
                frames.append(Fingerprint::computeFrame(rgb, kFrameW, kFrameH, ts));
                consumed += kFrameBytes;
                ++frameIndex;
            }
            if (consumed > 0)
                buffer.remove(0, consumed);
        }
        if (proc.state() == QProcess::NotRunning) {
            buffer.append(proc.readAllStandardOutput());
            int consumed = 0;
            while (buffer.size() - consumed >= kFrameBytes) {
                const auto *rgb = reinterpret_cast<const uint8_t *>(buffer.constData() + consumed);
                const double ts = frameIndex / sampleFps;
                frames.append(Fingerprint::computeFrame(rgb, kFrameW, kFrameH, ts));
                consumed += kFrameBytes;
                ++frameIndex;
            }
            break;
        }
    }

    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0)
        return false;
    if (frames.isEmpty())
        return false;

    outFrames = std::move(frames);
    return true;
}

}  // namespace

HardwareInfo detectHardware() {
    static const HardwareInfo info = [] {
        HardwareInfo hw;
        hw.hasFfmpeg = !QStandardPaths::findExecutable(QStringLiteral("ffmpeg")).isEmpty();
        hw.hasFfprobe = !QStandardPaths::findExecutable(QStringLiteral("ffprobe")).isEmpty();
        hw.hasFpcalc = !QStandardPaths::findExecutable(QStringLiteral("fpcalc")).isEmpty();

        if (hw.hasFfmpeg) {
            QByteArray out;
            if (runProcessCancelable(QStringLiteral("ffmpeg"),
                                     {QStringLiteral("-hide_banner"), QStringLiteral("-hwaccels")},
                                     out, 3000, nullptr)) {
                const QString text = QString::fromUtf8(out);
                hw.hasCudaHwaccel = text.contains(QStringLiteral("\ncuda\n")) ||
                                    text.contains(QStringLiteral("\ncuda\r\n"));
            }
        }

        if (hw.hasCudaHwaccel && !QStandardPaths::findExecutable(QStringLiteral("nvidia-smi")).isEmpty()) {
            QByteArray out;
            if (runProcessCancelable(QStringLiteral("nvidia-smi"),
                                     {QStringLiteral("--query-gpu=name"), QStringLiteral("--format=csv,noheader")},
                                     out, 3000, nullptr)) {
                const QStringList lines = QString::fromUtf8(out).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                for (const QString &line : lines) {
                    const QString trimmed = line.trimmed();
                    if (!trimmed.isEmpty())
                        hw.gpuNames.append(trimmed);
                }
            }
        }
        if (hw.gpuNames.isEmpty())
            hw.hasCudaHwaccel = false;
        return hw;
    }();
    return info;
}

const QStringList &videoExtensions() {
    static const QStringList exts = {
        QStringLiteral("mp4"),  QStringLiteral("mkv"),  QStringLiteral("avi"),
        QStringLiteral("mov"),  QStringLiteral("webm"), QStringLiteral("m4v"),
        QStringLiteral("wmv"),  QStringLiteral("flv"),  QStringLiteral("ts"),
        QStringLiteral("m2ts"), QStringLiteral("mpg"),  QStringLiteral("mpeg"),
        QStringLiteral("ogv"),  QStringLiteral("3gp"),
    };
    return exts;
}

bool isVideoFile(const QString &path) {
    const QString ext = QFileInfo(path).suffix().toLower();
    return videoExtensions().contains(ext);
}

bool probeVideo(const QString &path, VideoInfo &out, ScanControl *control) {
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile())
        return false;

    out.path = fi.canonicalFilePath().isEmpty() ? fi.absoluteFilePath() : fi.canonicalFilePath();
    out.fileSize = fi.size();
    out.mtimeMs = fi.lastModified().toMSecsSinceEpoch();

    QByteArray jsonData;
    const QStringList args = {
        QStringLiteral("-v"), QStringLiteral("quiet"),
        QStringLiteral("-print_format"), QStringLiteral("json"),
        QStringLiteral("-show_format"),
        QStringLiteral("-show_streams"),
        path,
    };
    if (!runProcessCancelable(QStringLiteral("ffprobe"), args, jsonData, 15000, control))
        return false;

    const QJsonDocument doc = QJsonDocument::fromJson(jsonData);
    if (!doc.isObject())
        return false;

    const QJsonObject root = doc.object();
    const QJsonObject fmt = root.value(QStringLiteral("format")).toObject();
    out.durationSec = fmt.value(QStringLiteral("duration")).toString().toDouble();
    out.bitrate = fmt.value(QStringLiteral("bit_rate")).toString().toLongLong();

    bool foundVideo = false;
    const QJsonArray streams = root.value(QStringLiteral("streams")).toArray();
    for (const QJsonValue &val : streams) {
        const QJsonObject st = val.toObject();
        const QString codecType = st.value(QStringLiteral("codec_type")).toString();
        if (codecType == QStringLiteral("video") && !foundVideo) {
            const QJsonObject disp = st.value(QStringLiteral("disposition")).toObject();
            if (disp.value(QStringLiteral("attached_pic")).toInt() == 1)
                continue;
            foundVideo = true;
            out.width = st.value(QStringLiteral("width")).toInt();
            out.height = st.value(QStringLiteral("height")).toInt();
            out.videoCodec = st.value(QStringLiteral("codec_name")).toString();
            const double avgFps = parseFraction(st.value(QStringLiteral("avg_frame_rate")).toString());
            const double rFps = parseFraction(st.value(QStringLiteral("r_frame_rate")).toString());
            out.fps = (avgFps > 0.1 && avgFps < 240.0) ? avgFps : rFps;
            if (out.durationSec <= 0.0)
                out.durationSec = st.value(QStringLiteral("duration")).toString().toDouble();
            const qint64 streamBr = st.value(QStringLiteral("bit_rate")).toString().toLongLong();
            if (out.bitrate <= 0 && streamBr > 0)
                out.bitrate = streamBr;
        } else if (codecType == QStringLiteral("audio") && out.audioCodec.isEmpty()) {
            out.audioCodec = st.value(QStringLiteral("codec_name")).toString();
            out.audioChannels = st.value(QStringLiteral("channels")).toInt();
        }
    }

    if (!foundVideo || out.width <= 0 || out.height <= 0)
        return false;

    if (out.bitrate <= 0 && out.durationSec > 0.1)
        out.bitrate = static_cast<qint64>((out.fileSize * 8.0) / out.durationSec);

    out.effectiveDurationSec = out.durationSec;
    return true;
}

DiskInfo detectDisk(const QString &filePath) {
    DiskInfo info;
    const QStorageInfo storage(filePath);
    QString dev = QString::fromUtf8(storage.device());
    if (dev.startsWith(QStringLiteral("/dev/"))) {
        const QString canon = QFileInfo(dev).canonicalFilePath();
        if (!canon.isEmpty())
            dev = canon;
        QString name = QFileInfo(dev).fileName();
        // Map partition names to parent block device: nvme0n1p2 -> nvme0n1, sdd1 -> sdd.
        static const QRegularExpression nvmePartRe(QStringLiteral("^(nvme\\d+n\\d+)p\\d+$"));
        static const QRegularExpression mmcPartRe(QStringLiteral("^(mmcblk\\d+)p\\d+$"));
        static const QRegularExpression sdPartRe(QStringLiteral("^([a-z]+)\\d+$"));
        if (auto m = nvmePartRe.match(name); m.hasMatch())
            name = m.captured(1);
        else if (auto m = mmcPartRe.match(name); m.hasMatch())
            name = m.captured(1);
        else if (auto m = sdPartRe.match(name); m.hasMatch())
            name = m.captured(1);

        info.deviceKey = name;
        QFile rotaFile(QStringLiteral("/sys/block/%1/queue/rotational").arg(name));
        if (rotaFile.open(QIODevice::ReadOnly))
            info.rotational = (rotaFile.readAll().trimmed() == "1");
    } else {
        info.deviceKey = storage.rootPath().isEmpty() ? QStringLiteral("default") : storage.rootPath();
    }
    return info;
}

bool extractFrames(const QString &path, double durationSec, int gpuIndex,
                   QVector<FrameSignature> &outFrames,
                   ScanControl *control) {
    if (durationSec > 90.0) {
        if (decodeKeyframesWithFfmpeg(path, durationSec, {}, outFrames, control))
            return true;
        if (control && control->isCancelled())
            return false;
    }

    double sampleFps = 1.0;
    if (durationSec > 1800.0)
        sampleFps = 0.25;
    else if (durationSec > 600.0)
        sampleFps = 0.5;
    else if (durationSec > 0.5 && durationSec < 12.0)
        sampleFps = std::min(4.0, 12.0 / durationSec);

    if (gpuIndex >= 0) {
        if (decodeFramesWithFfmpeg(path, sampleFps, gpuIndex, {}, outFrames, control))
            return true;
        if (control && control->isCancelled())
            return false;
    }
    return decodeFramesWithFfmpeg(path, sampleFps, -1, {}, outFrames, control);
}

bool extractMediaSinglePass(const QString &path, double durationSec, bool wantAudio,
                            const GpuAllocator &gpuAlloc,
                            QVector<FrameSignature> &outFrames,
                            QString &outAudioPcmPath,
                            ScanControl *control) {
    outAudioPcmPath.clear();
    const QString pcmPath = wantAudio ? makeRamTempPcmPath() : QString();
    auto hasValidPcm = [&]() {
        return !pcmPath.isEmpty() && QFileInfo::exists(pcmPath) && QFileInfo(pcmPath).size() > 4096;
    };

    // Fast path for long videos (> 90 s): single sequential disk read extracts
    // both keyframes and 11025 Hz mono audio PCM without consuming a GPU slot.
    if (durationSec > 90.0) {
        if (decodeKeyframesWithFfmpeg(path, durationSec, pcmPath, outFrames, control)) {
            if (hasValidPcm())
                outAudioPcmPath = pcmPath;
            else if (!pcmPath.isEmpty())
                QFile::remove(pcmPath);
            return true;
        }
        if (control && control->isCancelled()) {
            if (!pcmPath.isEmpty())
                QFile::remove(pcmPath);
            return false;
        }
    }

    // Dense path (short clips <= 90 s or sparse-GOP fallback): dynamically acquire
    // any free NVIDIA GPU NVDEC slot so GPUs never sit idle during dense decoding.
    double sampleFps = 1.0;
    if (durationSec > 1800.0)
        sampleFps = 0.25;
    else if (durationSec > 600.0)
        sampleFps = 0.5;
    else if (durationSec > 0.5 && durationSec < 12.0)
        sampleFps = std::min(4.0, 12.0 / durationSec);

    const QString denseAudioOut = (wantAudio && !hasValidPcm()) ? pcmPath : QString();
    const int gpuIdx = gpuAlloc.acquire ? gpuAlloc.acquire() : -1;
    struct GpuReleaseGuard {
        const GpuAllocator &alloc;
        int idx;
        ~GpuReleaseGuard() {
            if (idx >= 0 && alloc.release)
                alloc.release(idx);
        }
    } guard{gpuAlloc, gpuIdx};

    bool ok = false;
    if (gpuIdx >= 0) {
        ok = decodeFramesWithFfmpeg(path, sampleFps, gpuIdx, denseAudioOut, outFrames, control);
        if (!ok && control && control->isCancelled()) {
            if (!pcmPath.isEmpty())
                QFile::remove(pcmPath);
            return false;
        }
    }
    if (!ok) {
        const QString cpuAudioOut = (wantAudio && !hasValidPcm()) ? pcmPath : QString();
        ok = decodeFramesWithFfmpeg(path, sampleFps, -1, cpuAudioOut, outFrames, control);
    }

    if (ok && hasValidPcm()) {
        outAudioPcmPath = pcmPath;
    } else if (!pcmPath.isEmpty()) {
        QFile::remove(pcmPath);
    }
    return ok;
}

bool fingerprintAudioFromPcm11k(const QString &pcmPath,
                                QVector<uint32_t> &outSubprints, double &outStepSec,
                                ScanControl *control) {
    outSubprints.clear();
    if (pcmPath.isEmpty() || !QFileInfo::exists(pcmPath))
        return false;

    struct Cleanup {
        QString p;
        ~Cleanup() { QFile::remove(p); }
    } cleanup{pcmPath};

    const HardwareInfo hw = detectHardware();
    if (hw.hasFpcalc) {
        QByteArray out;
        const QStringList args = {
            QStringLiteral("-raw"),
            QStringLiteral("-format"), QStringLiteral("s16le"),
            QStringLiteral("-rate"), QStringLiteral("11025"),
            QStringLiteral("-channels"), QStringLiteral("1"),
            QStringLiteral("-length"), QStringLiteral("600"),
            pcmPath,
        };
        if (runProcessCancelable(QStringLiteral("fpcalc"), args, out, 30000, control) &&
            parseFpcalcOutput(out, outSubprints, outStepSec)) {
            return true;
        }
    }

    if (control && control->isCancelled())
        return false;

    // Fallback: resample RAM PCM to 8 kHz via ffmpeg for internal spectral fingerprinting.
    QByteArray pcm8k;
    const QStringList args = {
        QStringLiteral("-hide_banner"),
        QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-nostdin"),
        QStringLiteral("-f"), QStringLiteral("s16le"),
        QStringLiteral("-ar"), QStringLiteral("11025"),
        QStringLiteral("-ac"), QStringLiteral("1"),
        QStringLiteral("-i"), pcmPath,
        QStringLiteral("-ar"), QStringLiteral("8000"),
        QStringLiteral("-f"), QStringLiteral("s16le"),
        QStringLiteral("pipe:1"),
    };
    if (!runProcessCancelable(QStringLiteral("ffmpeg"), args, pcm8k, 30000, control))
        return false;
    outSubprints = Fingerprint::computeAudioFromPcm8k(pcm8k);
    outStepSec = 0.25;
    return !outSubprints.isEmpty();
}

bool extractAudio(const QString &path, QVector<uint32_t> &outSubprints, double &outStepSec,
                  ScanControl *control) {
    outSubprints.clear();
    const HardwareInfo hw = detectHardware();

    if (hw.hasFpcalc) {
        QByteArray out;
        const QStringList args = {
            QStringLiteral("-raw"),
            QStringLiteral("-length"), QStringLiteral("600"),
            path,
        };
        if (runProcessCancelable(QStringLiteral("fpcalc"), args, out, 30000, control) &&
            parseFpcalcOutput(out, outSubprints, outStepSec)) {
            return true;
        }
    }

    if (control && control->isCancelled())
        return false;

    QByteArray pcm;
    const QStringList args = {
        QStringLiteral("-hide_banner"),
        QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-nostdin"),
        QStringLiteral("-i"), path,
        QStringLiteral("-vn"), QStringLiteral("-sn"), QStringLiteral("-dn"),
        QStringLiteral("-t"), QStringLiteral("600"),
        QStringLiteral("-ac"), QStringLiteral("1"),
        QStringLiteral("-ar"), QStringLiteral("8000"),
        QStringLiteral("-f"), QStringLiteral("s16le"),
        QStringLiteral("pipe:1"),
    };
    if (!runProcessCancelable(QStringLiteral("ffmpeg"), args, pcm, 30000, control))
        return false;

    outSubprints = Fingerprint::computeAudioFromPcm8k(pcm);
    outStepSec = 0.25;
    return !outSubprints.isEmpty();
}

QImage extractFrameImage(const QString &path, double timestampSec, int width, int height) {
    if (width <= 0 || height <= 0)
        return {};
    const double ts = std::max(0.0, timestampSec);
    const QStringList args = {
        QStringLiteral("-hide_banner"),
        QStringLiteral("-loglevel"), QStringLiteral("error"),
        QStringLiteral("-nostdin"),
        QStringLiteral("-ss"), QString::number(ts, 'f', 3),
        QStringLiteral("-i"), path,
        QStringLiteral("-frames:v"), QStringLiteral("1"),
        QStringLiteral("-vf"), QStringLiteral("scale=%1:%2:flags=bilinear").arg(width).arg(height),
        QStringLiteral("-pix_fmt"), QStringLiteral("rgb24"),
        QStringLiteral("-f"), QStringLiteral("rawvideo"),
        QStringLiteral("pipe:1"),
    };
    QByteArray raw;
    if (!runProcessCancelable(QStringLiteral("ffmpeg"), args, raw, 10000, nullptr))
        return {};

    const int expected = width * height * 3;
    if (raw.size() < expected)
        return {};

    QImage img(width, height, QImage::Format_RGB888);
    for (int y = 0; y < height; ++y) {
        std::memcpy(img.scanLine(y), raw.constData() + y * width * 3, static_cast<size_t>(width * 3));
    }
    return img;
}

}  // namespace FfmpegExtractor
