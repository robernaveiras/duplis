#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

#include "ai_verifier.h"
#include "backend.h"
#include "cache.h"
#include "ffmpeg_extractor.h"
#include "filepicker.h"
#include "fingerprint.h"
#include "frameprovider.h"
#include "matcher.h"
#include "scanner.h"
#include "scorer.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

bool runFfmpeg(const QStringList &args) {
    QProcess p;
    p.start(QStringLiteral("ffmpeg"), QStringList{QStringLiteral("-hide_banner"), QStringLiteral("-loglevel"), QStringLiteral("error"), QStringLiteral("-y")} + args);
    return p.waitForFinished(30000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

// Generates a realistic synthetic video with distinct motion, structure, and audio tone pattern.
bool generateBaseVideo(const QString &path, int durationSec, int width, int height, const QString &crf = QStringLiteral("20")) {
    return runFfmpeg({
        QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("testsrc2=duration=%1:size=%2x%3:rate=25").arg(durationSec).arg(width).arg(height),
        QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("aevalsrc='0.3*sin(2*PI*(300+80*sin(2*PI*0.35*t))*t)+0.2*sin(2*PI*(700+120*cos(2*PI*0.2*t))*t)':d=%1:s=44100").arg(durationSec),
        QStringLiteral("-c:v"), QStringLiteral("libx264"),
        QStringLiteral("-preset"), QStringLiteral("ultrafast"),
        QStringLiteral("-crf"), crf,
        QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
        QStringLiteral("-c:a"), QStringLiteral("aac"),
        QStringLiteral("-b:a"), QStringLiteral("96k"),
        path,
    });
}

// Generates a completely unrelated video with totally different visual & audio content.
bool generateDistinctVideo(const QString &path, int durationSec) {
    return runFfmpeg({
        QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("mandelbrot=size=320x180:rate=25,trim=duration=%1").arg(durationSec),
        QStringLiteral("-f"), QStringLiteral("lavfi"),
        QStringLiteral("-i"), QStringLiteral("aevalsrc='0.3*sin(2*PI*(1400-200*sin(2*PI*0.9*t))*t)':d=%1:s=44100").arg(durationSec),
        QStringLiteral("-c:v"), QStringLiteral("libx264"),
        QStringLiteral("-preset"), QStringLiteral("ultrafast"),
        QStringLiteral("-crf"), QStringLiteral("24"),
        QStringLiteral("-pix_fmt"), QStringLiteral("yuv420p"),
        QStringLiteral("-c:a"), QStringLiteral("aac"),
        QStringLiteral("-b:a"), QStringLiteral("96k"),
        path,
    });
}

class FakeFilePicker : public FilePicker {
    Q_OBJECT
public:
    explicit FakeFilePicker(QObject *parent = nullptr) : FilePicker(parent) {}
    QList<QUrl> nextUrls;
    int calls = 0;
    void pickFolders() override {
        ++calls;
        if (!nextUrls.isEmpty())
            emit foldersSelected(nextUrls);
    }
};

}  // namespace

class DuplisTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    // -------------------------------------------------------------------------
    // Core duplicate detection tests (real synthetic FFmpeg videos)
    // -------------------------------------------------------------------------

    void detectsExactAndReencodedAndRanksBestToKeep() {
        QTemporaryDir dir;
        const QString hd = dir.filePath("clip_hd.mp4");
        const QString exactCopy = dir.filePath("clip_hd_copy.mp4");
        const QString sd = dir.filePath("clip_sd.mp4");
        const QString other = dir.filePath("unrelated.mp4");

        QVERIFY(generateBaseVideo(hd, 10, 640, 360, "18"));
        QVERIFY(QFile::copy(hd, exactCopy));
        // Re-encode at lower resolution & higher compression.
        QVERIFY(runFfmpeg({
            "-i", hd, "-vf", "scale=320:180",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "32",
            "-c:a", "aac", "-b:a", "64k", sd,
        }));
        QVERIFY(generateDistinctVideo(other, 10));

        ScanOptions opts;
        opts.folders = {dir.path()};
        opts.minFileSizeBytes = 0;
        opts.minSimilarityPercent = 75;
        opts.useGpu = false;
        opts.useAudio = true;
        opts.useAi = false;
        opts.cachePath = dir.filePath("cache.db");

        const ScanResult res = Scanner::scanBlocking(opts);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.stats.totalFiles, 4);
        QCOMPARE(res.groups.size(), 1);
        QCOMPARE(res.groups[0].entries.size(), 3);

        // Best-to-keep must be one of the 640x360 HD copies (never the 320x180 SD copy).
        const DuplicateEntry &best = res.groups[0].entries[0];
        QVERIFY(best.isBest);
        QCOMPARE(best.info.width, 640);
        QVERIFY(best.bestHigherRes);

        bool sawExact = false;
        bool sawSd = false;
        for (int i = 1; i < res.groups[0].entries.size(); ++i) {
            const DuplicateEntry &e = res.groups[0].entries[i];
            if (e.info.path.endsWith("clip_sd.mp4")) {
                sawSd = true;
                QVERIFY2(e.similarity >= 80.0, qPrintable(QString("SD similarity too low: %1").arg(e.similarity)));
            } else {
                sawExact = true;
                QCOMPARE(e.matchKind, MatchKind::Exact);
                QCOMPARE(e.similarity, 100.0);
            }
        }
        QVERIFY(sawExact);
        QVERIFY(sawSd);
    }

    void detectsTrimmedCutShortVideoAndPrefersFullDuration() {
        QTemporaryDir dir;
        const QString full = dir.filePath("full_12s.mp4");
        const QString cut = dir.filePath("cut_6s.mp4");

        QVERIFY(generateBaseVideo(full, 12, 480, 270, "22"));
        // Cut off at 6 seconds (first half of the video).
        QVERIFY(runFfmpeg({
            "-i", full, "-t", "6",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "24",
            "-c:a", "aac", "-b:a", "96k", cut,
        }));

        ScanOptions opts;
        opts.folders = {dir.path()};
        opts.minFileSizeBytes = 0;
        opts.minSimilarityPercent = 75;
        opts.useGpu = false;
        opts.useAudio = true;
        opts.useAi = false;
        opts.cachePath = dir.filePath("cache.db");

        const ScanResult res = Scanner::scanBlocking(opts);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.groups.size(), 1);
        QCOMPARE(res.groups[0].entries.size(), 2);

        // Longest (most complete) video must be Best to keep.
        QVERIFY(res.groups[0].entries[0].isBest);
        QVERIFY(res.groups[0].entries[0].info.path.endsWith("full_12s.mp4"));
        QVERIFY(res.groups[0].entries[0].bestLonger);

        const DuplicateEntry &dup = res.groups[0].entries[1];
        QVERIFY(dup.info.path.endsWith("cut_6s.mp4"));
        QCOMPARE(dup.matchKind, MatchKind::Partial);
        QVERIFY2(dup.similarity >= 80.0, qPrintable(QString("Trimmed similarity too low: %1").arg(dup.similarity)));
        QVERIFY(dup.overlapRatio > 0.35 && dup.overlapRatio < 0.75);
    }

    void detectsIntroShiftedVideoWithCorrectOffset() {
        QTemporaryDir dir;
        const QString orig = dir.filePath("original.mp4");
        const QString intro = dir.filePath("intro_bumper.mp4");
        const QString withIntro = dir.filePath("with_intro.mp4");

        QVERIFY(generateBaseVideo(orig, 10, 480, 270, "22"));
        // Create a 4-second static blue title-card intro bumper.
        QVERIFY(runFfmpeg({
            "-f", "lavfi", "-i", "color=c=0x1e3a8a:s=480x270:d=4:r=25",
            "-f", "lavfi", "-i", "anullsrc=r=44100:cl=mono:d=4",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "22", "-pix_fmt", "yuv420p",
            "-c:a", "aac", "-b:a", "96k", intro,
        }));
        // Concatenate intro + original video (14s total, content shifted by +4s).
        QVERIFY(runFfmpeg({
            "-i", intro, "-i", orig,
            "-filter_complex", "[0:v][0:a][1:v][1:a]concat=n=2:v=1:a=1[v][a]",
            "-map", "[v]", "-map", "[a]",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "22", "-pix_fmt", "yuv420p",
            "-c:a", "aac", "-b:a", "96k", withIntro,
        }));

        ScanOptions opts;
        opts.folders = {dir.path()};
        opts.minFileSizeBytes = 0;
        opts.minSimilarityPercent = 75;
        opts.useGpu = false;
        opts.useAudio = true;
        opts.useAi = false;
        opts.cachePath = dir.filePath("cache.db");

        const ScanResult res = Scanner::scanBlocking(opts);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.groups.size(), 1);
        QCOMPARE(res.groups[0].entries.size(), 2);

        const DuplicateEntry &dup = res.groups[0].entries[1];
        QVERIFY2(dup.similarity >= 80.0, qPrintable(QString("Intro-shifted similarity too low: %1").arg(dup.similarity)));
        // Offset magnitude between original and intro+original must be ~4 seconds.
        QVERIFY2(std::abs(std::abs(dup.offsetSec) - 4.0) <= 1.5,
                 qPrintable(QString("Expected ~4s offset, got %1s").arg(dup.offsetSec)));
    }

    void detectsLetterboxedAndMirroredDuplicates() {
        QTemporaryDir dir;
        const QString orig = dir.filePath("orig.mp4");
        const QString letterbox = dir.filePath("letterbox.mp4");
        const QString mirrored = dir.filePath("mirrored.mp4");

        QVERIFY(generateBaseVideo(orig, 8, 480, 270, "22"));
        // Add top & bottom black bars (letterbox).
        QVERIFY(runFfmpeg({
            "-i", orig, "-vf", "pad=480:360:0:45:black",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "24", "-an", letterbox,
        }));
        // Horizontally flip the video.
        QVERIFY(runFfmpeg({
            "-i", orig, "-vf", "hflip",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "24", "-an", mirrored,
        }));

        ScanOptions opts;
        opts.folders = {dir.path()};
        opts.minFileSizeBytes = 0;
        opts.minSimilarityPercent = 75;
        opts.useGpu = false;
        opts.useAudio = false;
        opts.useAi = false;
        opts.cachePath = dir.filePath("cache.db");

        const ScanResult res = Scanner::scanBlocking(opts);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.groups.size(), 1);
        QCOMPARE(res.groups[0].entries.size(), 3);

        bool sawMirrored = false;
        for (const DuplicateEntry &e : res.groups[0].entries) {
            if (e.info.path.endsWith("mirrored.mp4"))
                sawMirrored = e.mirrored;
        }
        QVERIFY(sawMirrored);
    }

    void detectsLongVideosWithDifferentGopsViaFastKeyframePath() {
        QTemporaryDir dir;
        const QString longA = dir.filePath("long_gop2s.mp4");
        const QString longB = dir.filePath("long_gop4s_trimmed.mp4");

        // 100-second video (> 90s threshold) with 2-second keyframes (GOP=50 at 25 fps).
        QVERIFY(runFfmpeg({
            "-f", "lavfi", "-i", "testsrc2=duration=100:size=320x180:rate=25",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "26", "-g", "50",
            "-pix_fmt", "yuv420p", "-an", longA,
        }));
        // Re-encoded copy with DIFFERENT keyframe spacing (GOP=100 = 4s) and cut at 65s.
        QVERIFY(runFfmpeg({
            "-i", longA, "-t", "65",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "30", "-g", "100",
            "-an", longB,
        }));

        ScanOptions opts;
        opts.folders = {dir.path()};
        opts.minFileSizeBytes = 0;
        opts.minSimilarityPercent = 75;
        opts.useGpu = false;
        opts.useAudio = false;
        opts.useAi = false;
        opts.cachePath = dir.filePath("cache.db");

        const ScanResult res = Scanner::scanBlocking(opts);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.groups.size(), 1);
        QCOMPARE(res.groups[0].entries.size(), 2);
        QVERIFY(res.groups[0].entries[0].isBest);
        QVERIFY(res.groups[0].entries[0].info.path.endsWith("long_gop2s.mp4"));
        QCOMPARE(res.groups[0].entries[1].matchKind, MatchKind::Partial);
        QVERIFY2(res.groups[0].entries[1].similarity >= 80.0,
                 qPrintable(QString("Long keyframe match similarity too low: %1").arg(res.groups[0].entries[1].similarity)));
    }

    void detectsX264DefaultGop250ViaSingleFastPass() {
        QTemporaryDir dir;
        const QString a = dir.filePath("x264_gop250_a.mp4");
        const QString b = dir.filePath("x264_gop250_b.mp4");

        // 130-second video with x264's default keyint=250 (~10s keyframe spacing at 25 fps).
        QVERIFY(runFfmpeg({
            "-f", "lavfi", "-i", "testsrc2=duration=130:size=320x180:rate=25",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "26", "-g", "250",
            "-pix_fmt", "yuv420p", "-an", a,
        }));
        QVERIFY(runFfmpeg({
            "-i", a, "-c:v", "libx264", "-preset", "ultrafast", "-crf", "30", "-g", "250",
            "-an", b,
        }));

        ScanOptions opts;
        opts.folders = {dir.path()};
        opts.minFileSizeBytes = 0;
        opts.minSimilarityPercent = 75;
        opts.useGpu = false;
        opts.useAudio = false;
        opts.useAi = false;
        opts.cachePath = dir.filePath("cache.db");

        const ScanResult res = Scanner::scanBlocking(opts);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.groups.size(), 1);
        QCOMPARE(res.groups[0].entries.size(), 2);
        // Must have stayed on the single fast -discard nokey pass (~13 keyframes, not 130 dense frames).
        QVERIFY2(res.groups[0].entries[0].info.frames.size() <= 30,
                 qPrintable(QString("Expected keyframe pass, got %1 frames").arg(res.groups[0].entries[0].info.frames.size())));
    }

    void largeScaleLshAndIndexedAudioMatchFast() {
        // Exercise the >80 video 20-bit visual + 24-bit audio LSH path and 10-bit
        // indexed alignAudio path with 120 videos (300 frames + 1000 audio subprints each).
        QVector<VideoInfo> videos;
        videos.reserve(123);

        auto makeRngVideo = [](int id, uint64_t seed) {
            VideoInfo v;
            v.path = QString("/fake/vid_%1.mp4").arg(id);
            v.fileSize = 5000000 + id * 100;
            v.durationSec = 300.0;
            v.effectiveDurationSec = 300.0;
            v.width = 1920;
            v.height = 1080;
            v.bitrate = 4000000;
            v.videoCodec = "h264";
            v.audioChannels = 2;
            v.audioStepSec = 0.1238;
            uint64_t x = seed * 0x9E3779B97F4A7C15ULL + 1;
            auto next64 = [&]() {
                x ^= x >> 12;
                x ^= x << 25;
                x ^= x >> 27;
                return x * 0x2545F4914F6CDD1DULL;
            };
            v.frames.resize(300);
            for (int f = 0; f < 300; ++f) {
                v.frames[f].timestampSec = static_cast<double>(f);
                v.frames[f].phash = next64();
                v.frames[f].mirroredPhash = next64();
                v.frames[f].entropy = 120;
                for (int c = 0; c < 16; ++c)
                    v.frames[f].colorHist[c] = static_cast<uint8_t>((seed * 31 + f + c * 7) % 64);
            }
            v.audioSubprints.resize(1000);
            for (int a = 0; a < 1000; ++a)
                v.audioSubprints[a] = static_cast<uint32_t>(next64() & 0xFFFFFFFFu);
            return v;
        };

        for (int i = 0; i < 120; ++i)
            videos.append(makeRngVideo(i, static_cast<uint64_t>(i + 1)));

        // Duplicate #1: trimmed + 1-bit noisy copy of video 10.
        VideoInfo dupVis = videos[10];
        dupVis.path = "/fake/vid_10_trim.mp4";
        dupVis.fileSize = 2500000;
        dupVis.durationSec = 150.0;
        dupVis.effectiveDurationSec = 150.0;
        dupVis.frames.resize(150);
        for (int f = 0; f < 150; ++f)
            dupVis.frames[f].phash ^= (uint64_t{1} << (f % 64));
        dupVis.audioSubprints.clear();
        videos.append(dupVis);

        // Duplicate #2: mirrored copy of video 20.
        VideoInfo dupMirror = videos[20];
        dupMirror.path = "/fake/vid_20_mirror.mp4";
        dupMirror.fileSize = 4800000;
        for (int f = 0; f < dupMirror.frames.size(); ++f)
            std::swap(dupMirror.frames[f].phash, dupMirror.frames[f].mirroredPhash);
        dupMirror.audioSubprints.clear();
        videos.append(dupMirror);

        // Duplicate #3: audio-only match of video 30 shifted by +40 subprints (~5s).
        VideoInfo dupAud = makeRngVideo(999, 99999);
        dupAud.path = "/fake/vid_30_audio.mp4";
        dupAud.fileSize = 4200000;
        for (int a = 40; a < 1000; ++a)
            dupAud.audioSubprints[a] = videos[30].audioSubprints[a - 40] ^ (uint32_t{1} << (a % 32));
        videos.append(dupAud);

        ScanOptions opts;
        opts.minSimilarityPercent = 75;
        opts.useAudio = true;
        opts.useAi = false;

        QElapsedTimer timer;
        timer.start();
        const QVector<DuplicateGroup> groups = Matcher::findGroups(videos, opts);
        const qint64 elapsedMs = timer.elapsed();

        QCOMPARE(groups.size(), 3);
        QVERIFY2(elapsedMs < 3000, qPrintable(QString("LSH matching too slow: %1 ms").arg(elapsedMs)));
    }

    void singlePassMediaAndDiskDetectionWorkCleanly() {
        QTemporaryDir dir;
        const QString vid = dir.filePath("single_pass.mp4");
        QVERIFY(generateBaseVideo(vid, 8, 480, 270, "22"));

        const FfmpegExtractor::DiskInfo disk = FfmpegExtractor::detectDisk(vid);
        QVERIFY(!disk.deviceKey.isEmpty());

        int acquired = 0;
        int released = 0;
        FfmpegExtractor::GpuAllocator alloc;
        alloc.acquire = [&]() { ++acquired; return -1; };
        alloc.release = [&](int) { ++released; };

        QVector<FrameSignature> frames;
        QString pcmPath;
        QVERIFY(FfmpegExtractor::extractMediaSinglePass(vid, 8.0, true, alloc, frames, pcmPath));
        QVERIFY(frames.size() >= 8);
        QCOMPARE(acquired, 1);
        QCOMPARE(released, 0);  // release only fires for gpuIdx >= 0
        QVERIFY(!pcmPath.isEmpty());
        QVERIFY(QFileInfo::exists(pcmPath));

        QVector<uint32_t> singlePassAud;
        double singleStep = 0.0;
        QVERIFY(FfmpegExtractor::fingerprintAudioFromPcm11k(pcmPath, singlePassAud, singleStep));
        // Temporary RAM PCM file must be deleted after fingerprinting.
        QVERIFY(!QFileInfo::exists(pcmPath));

        QVector<uint32_t> directAud;
        double directStep = 0.0;
        QVERIFY(FfmpegExtractor::extractAudio(vid, directAud, directStep));
        QCOMPARE(singleStep, directStep);
        QCOMPARE(singlePassAud, directAud);
    }

    void sameFolderOnlyRestrictsMatchesToSameDirectory() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("folderA"));
        QVERIFY(QDir(dir.path()).mkpath("folderB"));

        const QString a1 = dir.filePath("folderA/clip1.mp4");
        const QString a2 = dir.filePath("folderA/clip2.mp4");
        const QString b1 = dir.filePath("folderB/clip3.mp4");
        QVERIFY(generateBaseVideo(a1, 6, 320, 180, "24"));
        QVERIFY(QFile::copy(a1, a2));
        QVERIFY(QFile::copy(a1, b1));

        ScanOptions opts;
        opts.folders = {dir.path()};
        opts.minFileSizeBytes = 0;
        opts.useGpu = false;
        opts.useAudio = false;
        opts.useAi = false;
        opts.cachePath = dir.filePath("cache.db");

        // Cross-folder enabled (default): all 3 copies form one group.
        opts.sameFolderOnly = false;
        const ScanResult crossRes = Scanner::scanBlocking(opts);
        QVERIFY2(crossRes.error.isEmpty(), qPrintable(crossRes.error));
        QCOMPARE(crossRes.groups.size(), 1);
        QCOMPARE(crossRes.groups[0].entries.size(), 3);

        // Same-folder only: only folderA's 2 copies group; folderB stays separate.
        opts.sameFolderOnly = true;
        const ScanResult sameRes = Scanner::scanBlocking(opts);
        QVERIFY2(sameRes.error.isEmpty(), qPrintable(sameRes.error));
        QCOMPARE(sameRes.groups.size(), 1);
        QCOMPARE(sameRes.groups[0].entries.size(), 2);
        for (const DuplicateEntry &e : sameRes.groups[0].entries)
            QVERIFY(e.info.path.contains("/folderA/"));
    }

    void audioFingerprintRescuesHeavilyAlteredVisuals() {
        QTemporaryDir dir;
        const QString orig = dir.filePath("orig_audio.mp4");
        const QString heavilyEdited = dir.filePath("same_audio_diff_visual.mp4");

        QVERIFY(generateBaseVideo(orig, 10, 480, 270, "22"));
        // Keep exact audio track, replace video with completely different mandelbrot visuals.
        QVERIFY(runFfmpeg({
            "-f", "lavfi", "-i", "mandelbrot=size=320x180:rate=25,trim=duration=10",
            "-i", orig,
            "-map", "0:v:0", "-map", "1:a:0",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "24", "-pix_fmt", "yuv420p",
            "-c:a", "aac", "-b:a", "96k", heavilyEdited,
        }));

        ScanOptions opts;
        opts.folders = {dir.path()};
        opts.minFileSizeBytes = 0;
        opts.minSimilarityPercent = 70;
        opts.useGpu = false;
        opts.useAudio = true;
        opts.useAi = false;
        opts.cachePath = dir.filePath("cache.db");

        const ScanResult res = Scanner::scanBlocking(opts);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.groups.size(), 1);
        QCOMPARE(res.groups[0].entries.size(), 2);
        QVERIFY(res.groups[0].entries[1].audioMatched);
    }

    void sqliteCacheReusesFingerprintsAndInvalidatesOnChange() {
        QTemporaryDir dir;
        const QString a = dir.filePath("a.mp4");
        const QString b = dir.filePath("b.mp4");
        QVERIFY(generateBaseVideo(a, 6, 320, 180, "24"));
        QVERIFY(QFile::copy(a, b));

        ScanOptions opts;
        opts.folders = {dir.path()};
        opts.minFileSizeBytes = 0;
        opts.useGpu = false;
        opts.useAudio = false;
        opts.useAi = false;
        opts.cachePath = dir.filePath("cache.db");

        const ScanResult first = Scanner::scanBlocking(opts);
        QCOMPARE(first.stats.analyzedFiles, 2);
        QCOMPARE(first.stats.cachedFiles, 0);

        const ScanResult second = Scanner::scanBlocking(opts);
        QCOMPARE(second.stats.analyzedFiles, 0);
        QCOMPARE(second.stats.cachedFiles, 2);
        QCOMPARE(second.groups.size(), 1);

        // Replace b.mp4 with a distinct video so size/mtime change and cache invalidates.
        QVERIFY(generateDistinctVideo(b, 6));
        const ScanResult third = Scanner::scanBlocking(opts);
        QCOMPARE(third.stats.analyzedFiles, 1);
        QCOMPARE(third.stats.cachedFiles, 1);
        QCOMPARE(third.groups.size(), 0);
    }

    void localAiVerifierDistinguishesSameVsDifferentFrames() {
        AiVerifier verifier;
        if (!verifier.isAvailable())
            return;  // Optional runtime/model not present in minimal CI container.

        QTemporaryDir dir;
        const QString v1 = dir.filePath("v1.mp4");
        const QString v2 = dir.filePath("v2.mp4");
        QVERIFY(generateBaseVideo(v1, 5, 320, 180, "22"));
        QVERIFY(generateDistinctVideo(v2, 5));

        const double sameSim = verifier.verifyPair(v1, v1, {{1.0, 1.0}, {3.0, 3.0}});
        const double diffSim = verifier.verifyPair(v1, v2, {{1.0, 1.0}, {3.0, 3.0}});
        QVERIFY2(sameSim > 0.95, qPrintable(QString("Expected >0.95 for identical frames, got %1").arg(sameSim)));
        QVERIFY2(diffSim < sameSim - 0.15, qPrintable(QString("AI did not separate distinct frames: same=%1 diff=%2").arg(sameSim).arg(diffSim)));
    }

    void scannerPausesAndResumesCleanly() {
        QTemporaryDir dir;
        const QString a = dir.filePath("a.mp4");
        const QString b = dir.filePath("b.mp4");
        QVERIFY(generateBaseVideo(a, 6, 320, 180, "24"));
        QVERIFY(QFile::copy(a, b));

        auto *picker = new FakeFilePicker();
        Backend backend(nullptr, picker, dir.filePath("cache.db"), dir.filePath("no_model.onnx"));
        backend.addFolder(dir.path());
        backend.setMinSizeMb(0.0);
        backend.setUseGpu(false);
        backend.setUseAudio(false);
        backend.setUseAi(false);

        backend.startScan();
        QVERIFY(backend.scanning());
        backend.togglePauseScan();
        QVERIFY(backend.paused());

        // While paused, scan must stay running and elapsed time must stay frozen.
        const qint64 pausedElapsed = backend.scanElapsedSec();
        QTest::qWait(350);
        QVERIFY(backend.scanning());
        QVERIFY(backend.paused());
        QCOMPARE(backend.scanElapsedSec(), pausedElapsed);

        // Resuming completes the scan cleanly and finds the exact duplicate group.
        backend.togglePauseScan();
        QVERIFY(!backend.paused());
        QTRY_VERIFY_WITH_TIMEOUT(!backend.scanning(), 15000);
        QVERIFY(backend.hasResults());
        QCOMPARE(backend.totalGroups(), 1);
        QCOMPARE(backend.scanEtaSec(), 0);
    }

    void backendSelectionRulesAndSafeDeletion() {
        QTemporaryDir dir;
        const QString bestFile = dir.filePath("best.mp4");
        const QString dupFile = dir.filePath("dup.mp4");
        QVERIFY(write(bestFile, QByteArray(4096, 'A')));
        QVERIFY(write(dupFile, QByteArray(2048, 'B')));

        DuplicateGroup g;
        g.id = 1;
        g.primaryKind = MatchKind::Similar;
        DuplicateEntry e1;
        e1.info.path = bestFile;
        e1.info.fileSize = 4096;
        e1.info.durationSec = 120.0;
        e1.info.effectiveDurationSec = 120.0;
        e1.info.width = 1920;
        e1.info.height = 1080;
        e1.info.bitrate = 8000000;
        e1.info.videoCodec = "h264";

        DuplicateEntry e2;
        e2.info.path = dupFile;
        e2.info.fileSize = 2048;
        e2.info.durationSec = 60.0;
        e2.info.effectiveDurationSec = 60.0;
        e2.info.width = 1280;
        e2.info.height = 720;
        e2.info.bitrate = 2000000;
        e2.info.videoCodec = "h264";
        e2.similarity = 94.0;
        e2.matchKind = MatchKind::Partial;

        g.entries = {e1, e2};
        Scorer::rankGroup(g);

        auto *picker = new FakeFilePicker();
        Backend backend(nullptr, picker, dir.filePath("cache.db"), dir.filePath("no_model.onnx"));
        backend.setResultsForTesting({g});

        QCOMPARE(backend.totalGroups(), 1);
        QCOMPARE(backend.selectedCount(), 1);
        QCOMPARE(backend.selectedPaths(), QStringList{dupFile});

        // Switch rule to Keep Smallest -> bestFile becomes selected instead.
        backend.applyRuleToAllGroups(static_cast<int>(Scorer::SelectionRule::KeepSmallest));
        QCOMPARE(backend.selectedPaths(), QStringList{bestFile});

        // Switch back to Keep Best and delete permanently.
        backend.applyRuleToAllGroups(static_cast<int>(Scorer::SelectionRule::KeepBest));
        QVERIFY(backend.deleteSelected(true));
        QVERIFY(QFileInfo::exists(bestFile));
        QVERIFY(!QFileInfo::exists(dupFile));
        QCOMPARE(backend.totalGroups(), 0);
        QCOMPARE(backend.lastDeletedCount(), 1);
    }

    void headlessCliScansAndOutputsJson() {
        QTemporaryDir dir;
        const QString a = dir.filePath("a.mp4");
        const QString b = dir.filePath("b.mp4");
        QVERIFY(generateBaseVideo(a, 5, 320, 180, "24"));
        QVERIFY(QFile::copy(a, b));

        const QString binary = QCoreApplication::applicationDirPath() + "/duplis";
        QVERIFY2(QFileInfo::exists(binary), qPrintable("Binary not found: " + binary));

        QProcess p;
        p.start(binary, {"scan", dir.path(), "--min-size-kb", "0", "--no-gpu", "--no-ai", "--cache", dir.filePath("cli.db"), "--json"});
        QVERIFY(p.waitForFinished(30000));
        QCOMPARE(p.exitCode(), 0);

        const QJsonDocument doc = QJsonDocument::fromJson(p.readAllStandardOutput());
        QVERIFY(doc.isObject());
        QCOMPARE(doc.object().value("group_count").toInt(), 1);
        const QJsonArray groups = doc.object().value("groups").toArray();
        QCOMPARE(groups.size(), 1);
        QCOMPARE(groups[0].toObject().value("kind").toString(), QString("exact"));
    }

    // -------------------------------------------------------------------------
    // Omarchy standard tests: Theme, Translator, Catalogs, Real Window
    // -------------------------------------------------------------------------

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        auto *picker = new FakeFilePicker();
        picker->nextUrls = {QUrl::fromLocalFile(dir.path())};
        Backend backend(nullptr, picker, dir.filePath("cache.db"), dir.filePath("no_model.onnx"));

        QQmlApplicationEngine engine;
        engine.addImageProvider(QStringLiteral("duplis"), new FrameImageProvider());
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // Ctrl+O invokes fake FilePicker and adds folder, enabling the scan button.
        QTest::keyClick(window, Qt::Key_O, Qt::ControlModifier);
        QCOMPARE(picker->calls, 1);
        QCOMPARE(backend.folders().size(), 1);

        // Enabled highlighted button caption reads on the accent (black on fallback yellow).
        auto *scanBtn = item(window->contentItem(), "scanButton");
        QVERIFY(scanBtn);
        QCOMPARE(scanBtn->property("contentItem").value<QQuickItem *>()->property("color").value<QColor>(),
                 theme.accentForeground());

        // '?' opens help popup, Escape closes it.
        auto *help = window->findChild<QObject *>("helpPopup");
        QVERIFY(help);
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        // Inject results to exercise Results mode shortcuts (Space toggles, Delete opens dialog).
        DuplicateGroup g;
        g.id = 1;
        g.primaryKind = MatchKind::Partial;
        DuplicateEntry e1;
        e1.info.path = dir.filePath("movie_full.mp4");
        e1.info.fileSize = 8000000;
        e1.info.durationSec = 90.0;
        e1.info.width = 1920;
        e1.info.height = 1080;
        e1.info.videoCodec = "h264";
        DuplicateEntry e2;
        e2.info.path = dir.filePath("movie_cut.mp4");
        e2.info.fileSize = 3500000;
        e2.info.durationSec = 45.0;
        e2.info.width = 1280;
        e2.info.height = 720;
        e2.info.videoCodec = "h264";
        e2.similarity = 96.0;
        e2.overlapRatio = 0.50;
        e2.matchKind = MatchKind::Partial;
        g.entries = {e1, e2};
        Scorer::rankGroup(g);
        backend.setResultsForTesting({g});

        QCOMPARE(backend.selectedCount(), 1);
        QSignalSpy groupsResetSpy(&backend, &Backend::resultsChanged);
        QSignalSpy entriesResetSpy(&backend, &Backend::currentEntriesChanged);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(backend.selectedCount(), 0);
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(backend.selectedCount(), 1);
        // Selecting/toggling entries must never rebuild the group list or entry list.
        QCOMPARE(groupsResetSpy.count(), 0);
        QCOMPARE(entriesResetSpy.count(), 0);

        // UI zoom shortcuts: Ctrl+= zooms in, Ctrl+- zooms out, Ctrl+0 resets to 100%.
        QCOMPARE(backend.uiScale(), 1.0);
        QTest::keyClick(window, Qt::Key_Equal, Qt::ControlModifier);
        QVERIFY(std::abs(backend.uiScale() - 1.1) < 1e-4);
        QTest::keyClick(window, Qt::Key_Minus, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Minus, Qt::ControlModifier);
        QVERIFY(std::abs(backend.uiScale() - 0.9) < 1e-4);
        QTest::keyClick(window, Qt::Key_0, Qt::ControlModifier);
        QCOMPARE(backend.uiScale(), 1.0);

        auto *delDlg = window->findChild<QObject *>("deleteDialog");
        QVERIFY(delDlg);
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_VERIFY(delDlg->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!delDlg->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(DuplisTests)
#include "duplis_tests.moc"
