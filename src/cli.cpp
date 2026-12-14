#include "cli.h"

#include "ai_verifier.h"
#include "cache.h"
#include "models.h"
#include "scanner.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>

#include <cmath>
#include <cstring>

namespace Cli {

namespace {

void printUsage(QTextStream &out) {
    out << "duplis " << "0.1.0" << " — exact and similar video duplicate finder\n\n"
        << "Usage:\n"
        << "  duplis [open] [folder...]             Open desktop window\n"
        << "  duplis scan <folder...> [options]     Scan folders without a display\n"
        << "  duplis cache stats [--json]           Show fingerprint cache statistics\n"
        << "  duplis cache clear                    Clear cached video fingerprints\n\n"
        << "Scan options:\n"
        << "  --min-similarity <50..100>            Minimum match percentage (default: 78)\n"
        << "  --min-size-kb <N>                     Minimum file size in KB (default: 100)\n"
        << "  --exact-only                          Only match byte-identical files\n"
        << "  --same-folder-only                    Only match duplicates inside the same folder\n"
        << "  --no-gpu                              Disable CUDA NVDEC hardware decoding\n"
        << "  --no-audio                            Disable audio fingerprint matching\n"
        << "  --no-ai                               Disable local ONNX AI verifier\n"
        << "  --ai-all                              Verify all non-exact pairs with AI\n"
        << "  --cache <path>                        Custom SQLite cache path\n"
        << "  --json                                Output structured JSON\n";
}

QJsonObject entryToJson(const DuplicateEntry &e) {
    QJsonObject obj;
    obj.insert(QStringLiteral("path"), e.info.path);
    obj.insert(QStringLiteral("size_bytes"), e.info.fileSize);
    obj.insert(QStringLiteral("duration_sec"), std::round(e.info.durationSec * 100.0) / 100.0);
    obj.insert(QStringLiteral("width"), e.info.width);
    obj.insert(QStringLiteral("height"), e.info.height);
    obj.insert(QStringLiteral("codec"), e.info.videoCodec);
    obj.insert(QStringLiteral("bitrate"), e.info.bitrate);
    obj.insert(QStringLiteral("is_best"), e.isBest);
    obj.insert(QStringLiteral("similarity"), std::round(e.similarity * 10.0) / 10.0);
    obj.insert(QStringLiteral("match_kind"), matchKindKey(e.matchKind));
    obj.insert(QStringLiteral("overlap_ratio"), std::round(e.overlapRatio * 1000.0) / 1000.0);
    obj.insert(QStringLiteral("offset_sec"), std::round(e.offsetSec * 100.0) / 100.0);
    obj.insert(QStringLiteral("mirrored"), e.mirrored);
    obj.insert(QStringLiteral("audio_matched"), e.audioMatched);
    obj.insert(QStringLiteral("ai_verified"), e.aiVerified);
    if (e.aiSimilarity >= 0.0)
        obj.insert(QStringLiteral("ai_similarity"), std::round(e.aiSimilarity * 10.0) / 10.0);
    return obj;
}

int runScan(const QStringList &args) {
    QTextStream out(stdout);
    QTextStream err(stderr);

    ScanOptions opts;
    bool jsonOutput = false;

    for (int i = 2; i < args.size(); ++i) {
        const QString &arg = args[i];
        if (arg == QStringLiteral("--json")) {
            jsonOutput = true;
        } else if (arg == QStringLiteral("--exact-only")) {
            opts.exactOnly = true;
        } else if (arg == QStringLiteral("--same-folder-only")) {
            opts.sameFolderOnly = true;
        } else if (arg == QStringLiteral("--no-gpu")) {
            opts.useGpu = false;
        } else if (arg == QStringLiteral("--no-audio")) {
            opts.useAudio = false;
        } else if (arg == QStringLiteral("--no-ai")) {
            opts.useAi = false;
        } else if (arg == QStringLiteral("--ai-all")) {
            opts.aiAllCandidates = true;
        } else if (arg == QStringLiteral("--min-similarity") && i + 1 < args.size()) {
            bool ok = false;
            const int val = args[++i].toInt(&ok);
            if (!ok || val < 50 || val > 100) {
                err << "Error: --min-similarity must be between 50 and 100.\n";
                return 1;
            }
            opts.minSimilarityPercent = val;
        } else if (arg == QStringLiteral("--min-size-kb") && i + 1 < args.size()) {
            bool ok = false;
            const qint64 kb = args[++i].toLongLong(&ok);
            if (!ok || kb < 0) {
                err << "Error: --min-size-kb must be >= 0.\n";
                return 1;
            }
            opts.minFileSizeBytes = kb * 1024;
        } else if (arg == QStringLiteral("--cache") && i + 1 < args.size()) {
            opts.cachePath = args[++i];
        } else if (arg.startsWith(QLatin1Char('-'))) {
            err << "Error: unknown option " << arg << "\n";
            return 1;
        } else {
            const QFileInfo fi(arg);
            if (!fi.exists() || !fi.isDir()) {
                err << "Error: folder not found: " << arg << "\n";
                return 1;
            }
            opts.folders.append(fi.absoluteFilePath());
        }
    }

    if (opts.folders.isEmpty()) {
        err << "Error: specify at least one folder to scan.\n";
        return 1;
    }

    const ScanResult res = Scanner::scanBlocking(opts);
    if (!res.error.isEmpty()) {
        err << "Error: " << res.error << "\n";
        return 1;
    }

    if (jsonOutput) {
        QJsonObject root;
        QJsonObject statsObj;
        statsObj.insert(QStringLiteral("total_files"), res.stats.totalFiles);
        statsObj.insert(QStringLiteral("cached_files"), res.stats.cachedFiles);
        statsObj.insert(QStringLiteral("analyzed_files"), res.stats.analyzedFiles);
        statsObj.insert(QStringLiteral("failed_files"), res.stats.failedFiles);
        statsObj.insert(QStringLiteral("used_gpu"), res.stats.usedGpu);
        statsObj.insert(QStringLiteral("used_ai"), res.stats.usedAi);
        statsObj.insert(QStringLiteral("elapsed_ms"), res.stats.elapsedMs);
        root.insert(QStringLiteral("stats"), statsObj);

        QJsonArray groupsArr;
        qint64 totalReclaim = 0;
        for (const DuplicateGroup &g : res.groups) {
            totalReclaim += g.reclaimableBytes;
            QJsonObject gObj;
            gObj.insert(QStringLiteral("id"), g.id);
            gObj.insert(QStringLiteral("kind"), matchKindKey(g.primaryKind));
            gObj.insert(QStringLiteral("max_similarity"), std::round(g.maxSimilarity * 10.0) / 10.0);
            gObj.insert(QStringLiteral("reclaimable_bytes"), g.reclaimableBytes);
            QJsonArray entriesArr;
            for (const DuplicateEntry &e : g.entries)
                entriesArr.append(entryToJson(e));
            gObj.insert(QStringLiteral("entries"), entriesArr);
            groupsArr.append(gObj);
        }
        root.insert(QStringLiteral("group_count"), res.groups.size());
        root.insert(QStringLiteral("reclaimable_bytes"), totalReclaim);
        root.insert(QStringLiteral("groups"), groupsArr);
        out << QJsonDocument(root).toJson(QJsonDocument::Indented);
        return 0;
    }

    out << "Scanned " << res.stats.totalFiles << " videos ("
        << res.stats.cachedFiles << " cached, "
        << res.stats.elapsedMs << " ms). Found "
        << res.groups.size() << " duplicate group(s).\n";
    for (const DuplicateGroup &g : res.groups) {
        out << "\nGroup #" << g.id << " [" << matchKindKey(g.primaryKind)
            << ", up to " << static_cast<int>(std::llround(g.maxSimilarity))
            << "%, reclaimable " << formatBytes(g.reclaimableBytes) << "]\n";
        for (const DuplicateEntry &e : g.entries) {
            out << (e.isBest ? "  [KEEP] " : "  [DUP ] ")
                << static_cast<int>(std::llround(e.similarity)) << "%  "
                << formatDuration(e.info.durationSec) << "  "
                << e.info.width << "x" << e.info.height << "  "
                << formatBytes(e.info.fileSize) << "  "
                << e.info.path;
            if (!e.isBest && std::abs(e.offsetSec) >= 2.0)
                out << "  (offset " << formatOffset(e.offsetSec) << ")";
            out << "\n";
        }
    }
    return 0;
}

int runCache(const QStringList &args) {
    QTextStream out(stdout);
    QTextStream err(stderr);
    const QString action = args.size() >= 3 ? args[2] : QStringLiteral("stats");
    bool json = args.contains(QStringLiteral("--json"));
    QString customPath;
    for (int i = 3; i + 1 < args.size(); ++i) {
        if (args[i] == QStringLiteral("--cache"))
            customPath = args[i + 1];
    }

    FingerprintCache cache(customPath);
    if (action == QStringLiteral("clear")) {
        if (!cache.clear()) {
            err << "Error: could not clear cache.\n";
            return 1;
        }
        if (json)
            out << "{\"cleared\":true}\n";
        else
            out << "Cache cleared.\n";
        return 0;
    }
    if (action == QStringLiteral("stats")) {
        const int count = cache.entryCount();
        const qint64 bytes = cache.databaseSizeBytes();
        if (json) {
            QJsonObject obj;
            obj.insert(QStringLiteral("path"), cache.path());
            obj.insert(QStringLiteral("entries"), count);
            obj.insert(QStringLiteral("size_bytes"), bytes);
            out << QJsonDocument(obj).toJson(QJsonDocument::Indented);
        } else {
            out << "Cache: " << cache.path() << "\n"
                << "Entries: " << count << "\n"
                << "Size: " << formatBytes(bytes) << "\n";
        }
        return 0;
    }

    err << "Error: unknown cache subcommand: " << action << "\n";
    return 1;
}

}  // namespace

bool isHeadlessCommand(int argc, char *argv[]) {
    if (argc < 2)
        return false;
    const char *cmd = argv[1];
    return std::strcmp(cmd, "--help") == 0 ||
           std::strcmp(cmd, "-h") == 0 ||
           std::strcmp(cmd, "--version") == 0 ||
           std::strcmp(cmd, "-v") == 0 ||
           std::strcmp(cmd, "scan") == 0 ||
           std::strcmp(cmd, "cache") == 0;
}

int runHeadless(int argc, char *argv[]) {
    QStringList args;
    args.reserve(argc);
    for (int i = 0; i < argc; ++i)
        args.append(QString::fromLocal8Bit(argv[i]));

    QTextStream out(stdout);
    const QString &cmd = args[1];
    if (cmd == QStringLiteral("--help") || cmd == QStringLiteral("-h")) {
        printUsage(out);
        return 0;
    }
    if (cmd == QStringLiteral("--version") || cmd == QStringLiteral("-v")) {
        out << "duplis 0.1.0\n";
        return 0;
    }
    if (cmd == QStringLiteral("scan"))
        return runScan(args);
    if (cmd == QStringLiteral("cache"))
        return runCache(args);
    return 1;
}

QStringList guiFoldersFromArgs(const QStringList &args) {
    QStringList folders;
    int start = 1;
    if (args.size() > 1 && args[1] == QStringLiteral("open"))
        start = 2;
    for (int i = start; i < args.size(); ++i) {
        if (args[i].startsWith(QLatin1Char('-')))
            continue;
        const QFileInfo fi(args[i]);
        if (fi.exists() && fi.isDir())
            folders.append(fi.absoluteFilePath());
    }
    return folders;
}

}  // namespace Cli
