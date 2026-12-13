#include "cache.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <sqlite3.h>
#include <cstring>

namespace {

constexpr int kSchemaVersion = 1;

QByteArray packFrames(const QVector<FrameSignature> &frames) {
    QByteArray out;
    out.resize(frames.size() * 41);  // 8 (double) + 8 + 8 + 16 + 1
    char *ptr = out.data();
    for (const FrameSignature &f : frames) {
        std::memcpy(ptr, &f.timestampSec, 8); ptr += 8;
        std::memcpy(ptr, &f.phash, 8); ptr += 8;
        std::memcpy(ptr, &f.mirroredPhash, 8); ptr += 8;
        std::memcpy(ptr, f.colorHist.data(), 16); ptr += 16;
        *ptr++ = static_cast<char>(f.entropy);
    }
    return out;
}

QVector<FrameSignature> unpackFrames(const void *data, int bytes) {
    QVector<FrameSignature> frames;
    if (!data || bytes <= 0 || (bytes % 41) != 0)
        return frames;
    const int count = bytes / 41;
    frames.resize(count);
    const auto *ptr = static_cast<const char *>(data);
    for (int i = 0; i < count; ++i) {
        FrameSignature &f = frames[i];
        std::memcpy(&f.timestampSec, ptr, 8); ptr += 8;
        std::memcpy(&f.phash, ptr, 8); ptr += 8;
        std::memcpy(&f.mirroredPhash, ptr, 8); ptr += 8;
        std::memcpy(f.colorHist.data(), ptr, 16); ptr += 16;
        f.entropy = static_cast<uint8_t>(*ptr++);
    }
    return frames;
}

QByteArray packAudio(const QVector<uint32_t> &subprints) {
    QByteArray out;
    out.resize(subprints.size() * 4);
    if (!subprints.isEmpty())
        std::memcpy(out.data(), subprints.constData(), static_cast<size_t>(out.size()));
    return out;
}

QVector<uint32_t> unpackAudio(const void *data, int bytes) {
    QVector<uint32_t> out;
    if (!data || bytes <= 0 || (bytes % 4) != 0)
        return out;
    out.resize(bytes / 4);
    std::memcpy(out.data(), data, static_cast<size_t>(bytes));
    return out;
}

}  // namespace

QString FingerprintCache::defaultCachePath() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return base + QStringLiteral("/duplis/cache.db");
}

FingerprintCache::FingerprintCache(const QString &dbPath)
    : m_path(dbPath.isEmpty() ? defaultCachePath() : dbPath) {
    open();
}

FingerprintCache::~FingerprintCache() {
    QMutexLocker lock(&m_mutex);
    if (m_db) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

bool FingerprintCache::open() {
    QMutexLocker lock(&m_mutex);
    if (m_db)
        return true;

    const QFileInfo fi(m_path);
    QDir().mkpath(fi.absolutePath());

    if (sqlite3_open(m_path.toUtf8().constData(), &m_db) != SQLITE_OK) {
        if (m_db) {
            sqlite3_close(m_db);
            m_db = nullptr;
        }
        return false;
    }
    sqlite3_busy_timeout(m_db, 5000);
    sqlite3_exec(m_db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);
    ensureSchema();
    return true;
}

void FingerprintCache::ensureSchema() {
    if (!m_db)
        return;

    int version = 0;
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "PRAGMA user_version;", -1, &stmt, nullptr) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW)
            version = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
    }

    if (version != kSchemaVersion) {
        sqlite3_exec(m_db, "DROP TABLE IF EXISTS videos;", nullptr, nullptr, nullptr);
        const QByteArray pragma = QByteArray("PRAGMA user_version = ") + QByteArray::number(kSchemaVersion) + ";";
        sqlite3_exec(m_db, pragma.constData(), nullptr, nullptr, nullptr);
    }

    const char *createSql =
        "CREATE TABLE IF NOT EXISTS videos ("
        "  path TEXT PRIMARY KEY,"
        "  file_size INTEGER NOT NULL,"
        "  mtime_ms INTEGER NOT NULL,"
        "  quick_hash BLOB,"
        "  full_hash BLOB,"
        "  duration_sec REAL,"
        "  effective_duration_sec REAL,"
        "  width INTEGER,"
        "  height INTEGER,"
        "  fps REAL,"
        "  bitrate INTEGER,"
        "  video_codec TEXT,"
        "  audio_codec TEXT,"
        "  audio_channels INTEGER,"
        "  frames BLOB,"
        "  audio_subprints BLOB,"
        "  audio_step_sec REAL"
        ");";
    sqlite3_exec(m_db, createSql, nullptr, nullptr, nullptr);
}

std::optional<VideoInfo> FingerprintCache::lookup(const QString &filePath, qint64 fileSize, qint64 mtimeMs) {
    QMutexLocker lock(&m_mutex);
    if (!m_db)
        return std::nullopt;

    const char *sql =
        "SELECT quick_hash, full_hash, duration_sec, effective_duration_sec,"
        "       width, height, fps, bitrate, video_codec, audio_codec, audio_channels,"
        "       frames, audio_subprints, audio_step_sec "
        "FROM videos WHERE path = ? AND file_size = ? AND mtime_ms = ?;";

    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return std::nullopt;

    const QByteArray pathUtf8 = filePath.toUtf8();
    sqlite3_bind_text(stmt, 1, pathUtf8.constData(), pathUtf8.size(), SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, fileSize);
    sqlite3_bind_int64(stmt, 3, mtimeMs);

    std::optional<VideoInfo> result;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        VideoInfo info;
        info.path = filePath;
        info.fileSize = fileSize;
        info.mtimeMs = mtimeMs;
        if (const void *qh = sqlite3_column_blob(stmt, 0))
            info.quickHash = QByteArray(static_cast<const char *>(qh), sqlite3_column_bytes(stmt, 0));
        if (const void *fh = sqlite3_column_blob(stmt, 1))
            info.fullHash = QByteArray(static_cast<const char *>(fh), sqlite3_column_bytes(stmt, 1));
        info.durationSec = sqlite3_column_double(stmt, 2);
        info.effectiveDurationSec = sqlite3_column_double(stmt, 3);
        info.width = sqlite3_column_int(stmt, 4);
        info.height = sqlite3_column_int(stmt, 5);
        info.fps = sqlite3_column_double(stmt, 6);
        info.bitrate = sqlite3_column_int64(stmt, 7);
        if (const unsigned char *vc = sqlite3_column_text(stmt, 8))
            info.videoCodec = QString::fromUtf8(reinterpret_cast<const char *>(vc));
        if (const unsigned char *ac = sqlite3_column_text(stmt, 9))
            info.audioCodec = QString::fromUtf8(reinterpret_cast<const char *>(ac));
        info.audioChannels = sqlite3_column_int(stmt, 10);
        info.frames = unpackFrames(sqlite3_column_blob(stmt, 11), sqlite3_column_bytes(stmt, 11));
        info.audioSubprints = unpackAudio(sqlite3_column_blob(stmt, 12), sqlite3_column_bytes(stmt, 12));
        info.audioStepSec = sqlite3_column_double(stmt, 13);
        if (info.audioStepSec <= 0.0)
            info.audioStepSec = 0.1238;
        result = std::move(info);
    }

    sqlite3_finalize(stmt);
    return result;
}

bool FingerprintCache::store(const VideoInfo &info) {
    return storeBatch({info});
}

bool FingerprintCache::storeBatch(const QVector<VideoInfo> &items) {
    if (items.isEmpty())
        return true;

    QMutexLocker lock(&m_mutex);
    if (!m_db)
        return false;

    const char *sql =
        "INSERT OR REPLACE INTO videos ("
        "  path, file_size, mtime_ms, quick_hash, full_hash,"
        "  duration_sec, effective_duration_sec, width, height, fps, bitrate,"
        "  video_codec, audio_codec, audio_channels, frames, audio_subprints, audio_step_sec"
        ") VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?);";

    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) != SQLITE_OK)
        return false;

    if (sqlite3_exec(m_db, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_finalize(stmt);
        return false;
    }

    bool allOk = true;
    for (const VideoInfo &info : items) {
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);

        const QByteArray pathUtf8 = info.path.toUtf8();
        const QByteArray vcUtf8 = info.videoCodec.toUtf8();
        const QByteArray acUtf8 = info.audioCodec.toUtf8();
        const QByteArray framesBlob = packFrames(info.frames);
        const QByteArray audioBlob = packAudio(info.audioSubprints);

        sqlite3_bind_text(stmt, 1, pathUtf8.constData(), pathUtf8.size(), SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 2, info.fileSize);
        sqlite3_bind_int64(stmt, 3, info.mtimeMs);
        sqlite3_bind_blob(stmt, 4, info.quickHash.constData(), info.quickHash.size(), SQLITE_TRANSIENT);
        sqlite3_bind_blob(stmt, 5, info.fullHash.constData(), info.fullHash.size(), SQLITE_TRANSIENT);
        sqlite3_bind_double(stmt, 6, info.durationSec);
        sqlite3_bind_double(stmt, 7, info.effectiveDurationSec);
        sqlite3_bind_int(stmt, 8, info.width);
        sqlite3_bind_int(stmt, 9, info.height);
        sqlite3_bind_double(stmt, 10, info.fps);
        sqlite3_bind_int64(stmt, 11, info.bitrate);
        sqlite3_bind_text(stmt, 12, vcUtf8.constData(), vcUtf8.size(), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 13, acUtf8.constData(), acUtf8.size(), SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 14, info.audioChannels);
        sqlite3_bind_blob(stmt, 15, framesBlob.constData(), framesBlob.size(), SQLITE_TRANSIENT);
        sqlite3_bind_blob(stmt, 16, audioBlob.constData(), audioBlob.size(), SQLITE_TRANSIENT);
        sqlite3_bind_double(stmt, 17, info.audioStepSec);

        if (sqlite3_step(stmt) != SQLITE_DONE) {
            allOk = false;
            break;
        }
    }

    sqlite3_finalize(stmt);
    if (allOk)
        sqlite3_exec(m_db, "COMMIT;", nullptr, nullptr, nullptr);
    else
        sqlite3_exec(m_db, "ROLLBACK;", nullptr, nullptr, nullptr);
    return allOk;
}

bool FingerprintCache::clear() {
    QMutexLocker lock(&m_mutex);
    if (!m_db)
        return false;
    const bool ok = (sqlite3_exec(m_db, "DELETE FROM videos; VACUUM;", nullptr, nullptr, nullptr) == SQLITE_OK);
    return ok;
}

int FingerprintCache::entryCount() {
    QMutexLocker lock(&m_mutex);
    if (!m_db)
        return 0;
    sqlite3_stmt *stmt = nullptr;
    int count = 0;
    if (sqlite3_prepare_v2(m_db, "SELECT COUNT(*) FROM videos;", -1, &stmt, nullptr) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW)
            count = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
    }
    return count;
}

qint64 FingerprintCache::databaseSizeBytes() const {
    const QFileInfo fi(m_path);
    return fi.exists() ? fi.size() : 0;
}
