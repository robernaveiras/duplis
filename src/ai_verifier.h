#pragma once

#include <QImage>
#include <QMutex>
#include <QString>
#include <QVector>

#include <utility>
#include <vector>

struct AiStatus {
    bool available = false;
    bool usingCuda = false;
    QString provider;
    QString modelPath;
    QString detail;
};

class AiVerifier {
public:
    explicit AiVerifier(const QString &modelPath = {});
    ~AiVerifier();

    AiVerifier(const AiVerifier &) = delete;
    AiVerifier &operator=(const AiVerifier &) = delete;

    static QString defaultModelPath();

    AiStatus status() const { return m_status; }
    bool isAvailable() const { return m_status.available; }

    // Computes an L2-normalized CLIP visual embedding for a single image.
    std::vector<float> embedImage(const QImage &image);

    // Compares aligned timestamp pairs {(tA, tB)} between two videos using
    // CLIP visual embeddings. Returns cosine similarity in [0, 1], or -1 on failure.
    double verifyPair(const QString &pathA, const QString &pathB,
                      const QVector<std::pair<double, double>> &alignedTimestamps);

private:
    bool initialize(const QString &modelPath);

    struct Impl;
    Impl *m_impl = nullptr;
    AiStatus m_status;
    QMutex m_mutex;
};
