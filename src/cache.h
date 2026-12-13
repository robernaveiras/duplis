#pragma once

#include "models.h"

#include <QMutex>
#include <QString>

#include <optional>

struct sqlite3;

class FingerprintCache {
public:
    explicit FingerprintCache(const QString &dbPath = {});
    ~FingerprintCache();

    FingerprintCache(const FingerprintCache &) = delete;
    FingerprintCache &operator=(const FingerprintCache &) = delete;

    static QString defaultCachePath();

    bool isOpen() const { return m_db != nullptr; }
    QString path() const { return m_path; }

    std::optional<VideoInfo> lookup(const QString &filePath, qint64 fileSize, qint64 mtimeMs);
    bool store(const VideoInfo &info);
    bool storeBatch(const QVector<VideoInfo> &items);
    bool clear();
    int entryCount();
    qint64 databaseSizeBytes() const;

private:
    bool open();
    void ensureSchema();

    QString m_path;
    sqlite3 *m_db = nullptr;
    QMutex m_mutex;
};
