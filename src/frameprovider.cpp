#include "frameprovider.h"

#include "ffmpeg_extractor.h"

#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QUrlQuery>

#include <algorithm>
#include <atomic>
#include <memory>

namespace {

class FrameResponse : public QQuickImageResponse {
public:
    FrameResponse() : m_cancelled(std::make_shared<std::atomic<bool>>(false)) {}
    ~FrameResponse() override {
        m_cancelled->store(true, std::memory_order_relaxed);
    }

    QQuickTextureFactory *textureFactory() const override {
        return m_image.isNull() ? nullptr : QQuickTextureFactory::textureFactoryForImage(m_image);
    }

    QString errorString() const override { return m_error; }

    void cancel() override {
        m_cancelled->store(true, std::memory_order_relaxed);
    }

    std::shared_ptr<std::atomic<bool>> cancelToken() const { return m_cancelled; }

    void setResult(const QImage &img) {
        m_image = img;
        emit finished();
    }

    void setError(const QString &err) {
        m_error = err;
        emit finished();
    }

private:
    QImage m_image;
    QString m_error;
    std::shared_ptr<std::atomic<bool>> m_cancelled;
};

class FrameTask : public QRunnable {
public:
    FrameTask(QPointer<FrameResponse> response, std::shared_ptr<std::atomic<bool>> cancelToken,
              QString cacheKey, QString path, double ts, int width, int height,
              QMutex *cacheMutex, QCache<QString, QImage> *cache)
        : m_response(std::move(response)),
          m_cancelled(std::move(cancelToken)),
          m_cacheKey(std::move(cacheKey)),
          m_path(std::move(path)),
          m_ts(ts),
          m_width(width),
          m_height(height),
          m_cacheMutex(cacheMutex),
          m_cache(cache) {}

    void run() override {
        if (m_cancelled->load(std::memory_order_relaxed))
            return;

        QImage img = FfmpegExtractor::extractFrameImage(m_path, m_ts, m_width, m_height);
        if (m_cancelled->load(std::memory_order_relaxed))
            return;

        if (img.isNull()) {
            // Return a clean dark placeholder instead of failing with a QML warning
            // if a file is unreadable or deleted while thumbnails are loading.
            img = QImage(m_width, m_height, QImage::Format_RGB888);
            img.fill(QColor(28, 28, 36));
        } else {
            QMutexLocker lock(m_cacheMutex);
            m_cache->insert(m_cacheKey, new QImage(img), 1);
        }

        if (m_cancelled->load(std::memory_order_relaxed))
            return;

        QPointer<FrameResponse> resp = m_response;
        if (resp) {
            QMetaObject::invokeMethod(
                resp.data(),
                [resp, img]() {
                    if (resp)
                        resp->setResult(img);
                },
                Qt::QueuedConnection);
        }
    }

private:
    QPointer<FrameResponse> m_response;
    std::shared_ptr<std::atomic<bool>> m_cancelled;
    QString m_cacheKey;
    QString m_path;
    double m_ts;
    int m_width;
    int m_height;
    QMutex *m_cacheMutex;
    QCache<QString, QImage> *m_cache;
};

}  // namespace

FrameImageProvider::FrameImageProvider() : m_cache(256) {
    m_pool.setMaxThreadCount(3);
}

FrameImageProvider::~FrameImageProvider() {
    m_pool.clear();
    m_pool.waitForDone(5000);
}

QQuickImageResponse *FrameImageProvider::requestImageResponse(const QString &id, const QSize &requestedSize) {
    auto *response = new FrameResponse();

    const int qIdx = id.indexOf(QLatin1Char('?'));
    const QUrlQuery query(qIdx >= 0 ? id.mid(qIdx + 1) : id);
    const QString path = QUrl::fromPercentEncoding(query.queryItemValue(QStringLiteral("path")).toUtf8());
    const double ts = query.queryItemValue(QStringLiteral("t")).toDouble();
    int w = query.queryItemValue(QStringLiteral("w")).toInt();
    int h = query.queryItemValue(QStringLiteral("h")).toInt();
    if (w <= 0) w = requestedSize.width() > 0 ? requestedSize.width() : 160;
    if (h <= 0) h = requestedSize.height() > 0 ? requestedSize.height() : 90;
    w = std::clamp(w, 32, 640);
    h = std::clamp(h, 32, 360);

    if (path.isEmpty()) {
        response->setError(QStringLiteral("Empty path"));
        return response;
    }

    const QString key = QStringLiteral("%1|%2|%3x%4").arg(path).arg(ts, 0, 'f', 2).arg(w).arg(h);
    {
        QMutexLocker lock(&m_cacheMutex);
        if (const QImage *cached = m_cache.object(key)) {
            response->setResult(*cached);
            return response;
        }
    }

    m_pool.start(new FrameTask(response, response->cancelToken(), key, path, ts, w, h, &m_cacheMutex, &m_cache));
    return response;
}
