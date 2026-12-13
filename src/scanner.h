#pragma once

#include "models.h"

#include <QObject>

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

struct ScanResult {
    QVector<DuplicateGroup> groups;
    ScanStats stats;
    QString error;
    bool cancelled = false;
};

class Scanner : public QObject {
    Q_OBJECT

public:
    using ProgressFn = std::function<void(const QString &stage, int current, int total, const QString &item)>;

    explicit Scanner(QObject *parent = nullptr);
    ~Scanner() override;

    bool isRunning() const { return m_running.load(std::memory_order_relaxed); }

    void start(const ScanOptions &options);
    void cancel();

    // Synchronous entry point used by the background thread, CLI, and tests.
    static ScanResult scanBlocking(const ScanOptions &options,
                                   const std::atomic<bool> *cancelled = nullptr,
                                   const ProgressFn &progress = {});

signals:
    void progressChanged(const QString &stage, int current, int total, const QString &item);
    void finished(const QVector<DuplicateGroup> &groups, const ScanStats &stats);
    void failed(const QString &error);
    void cancelled();

private:
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_cancelFlag{false};
    std::unique_ptr<std::thread> m_worker;
};
