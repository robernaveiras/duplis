#pragma once

#include <QCache>
#include <QImage>
#include <QMutex>
#include <QQuickAsyncImageProvider>
#include <QThreadPool>

// Serves video thumbnails and synchronized comparison keyframes asynchronously
// off the GUI thread via image://duplis/frame?path=<enc>&t=<sec>&w=<px>&h=<px>.
class FrameImageProvider : public QQuickAsyncImageProvider {
public:
    FrameImageProvider();
    ~FrameImageProvider() override;

    QQuickImageResponse *requestImageResponse(const QString &id, const QSize &requestedSize) override;

private:
    QThreadPool m_pool;
    QMutex m_cacheMutex;
    QCache<QString, QImage> m_cache;
};
