#pragma once

#include "filepicker.h"
#include "models.h"
#include "scanner.h"

#include <QElapsedTimer>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

#include <deque>
#include <utility>

class Backend : public QObject {
    Q_OBJECT

    Q_PROPERTY(QStringList folders READ folders NOTIFY foldersChanged)
    Q_PROPERTY(bool scanning READ scanning NOTIFY scanStateChanged)
    Q_PROPERTY(bool paused READ paused NOTIFY scanStateChanged)
    Q_PROPERTY(QString scanStage READ scanStage NOTIFY scanStateChanged)
    Q_PROPERTY(double scanProgress READ scanProgress NOTIFY scanStateChanged)
    Q_PROPERTY(int scanCurrent READ scanCurrent NOTIFY scanStateChanged)
    Q_PROPERTY(int scanTotal READ scanTotal NOTIFY scanStateChanged)
    Q_PROPERTY(QString scanCurrentFile READ scanCurrentFile NOTIFY scanStateChanged)
    Q_PROPERTY(qint64 scanElapsedSec READ scanElapsedSec NOTIFY scanClockChanged)
    Q_PROPERTY(qint64 scanEtaSec READ scanEtaSec NOTIFY scanClockChanged)

    Q_PROPERTY(int minSimilarity READ minSimilarity WRITE setMinSimilarity NOTIFY optionsChanged)
    Q_PROPERTY(double minSizeMb READ minSizeMb WRITE setMinSizeMb NOTIFY optionsChanged)
    Q_PROPERTY(bool exactOnly READ exactOnly WRITE setExactOnly NOTIFY optionsChanged)
    Q_PROPERTY(bool sameFolderOnly READ sameFolderOnly WRITE setSameFolderOnly NOTIFY optionsChanged)
    Q_PROPERTY(bool useGpu READ useGpu WRITE setUseGpu NOTIFY optionsChanged)
    Q_PROPERTY(bool useAudio READ useAudio WRITE setUseAudio NOTIFY optionsChanged)
    Q_PROPERTY(bool useAi READ useAi WRITE setUseAi NOTIFY optionsChanged)
    Q_PROPERTY(bool aiAllCandidates READ aiAllCandidates WRITE setAiAllCandidates NOTIFY optionsChanged)

    Q_PROPERTY(bool hasGpu READ hasGpu CONSTANT)
    Q_PROPERTY(QString gpuSummary READ gpuSummary CONSTANT)
    Q_PROPERTY(bool aiAvailable READ aiAvailable NOTIFY aiStatusChanged)
    Q_PROPERTY(QString aiProvider READ aiProvider NOTIFY aiStatusChanged)
    Q_PROPERTY(QString aiDetail READ aiDetail NOTIFY aiStatusChanged)

    Q_PROPERTY(QString filterKind READ filterKind WRITE setFilterKind NOTIFY resultsChanged)
    Q_PROPERTY(QVariantList groups READ groups NOTIFY resultsChanged)
    Q_PROPERTY(int currentGroupIndex READ currentGroupIndex WRITE setCurrentGroupIndex NOTIFY currentGroupChanged)
    Q_PROPERTY(int currentEntryIndex READ currentEntryIndex WRITE setCurrentEntryIndex NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList currentEntries READ currentEntries NOTIFY currentEntriesChanged)
    Q_PROPERTY(QVariantList currentEntrySelection READ currentEntrySelection NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList compareFrames READ compareFrames NOTIFY selectionChanged)
    Q_PROPERTY(double uiScale READ uiScale WRITE setUiScale NOTIFY uiScaleChanged)

    Q_PROPERTY(bool hasResults READ hasResults NOTIFY resultsChanged)
    Q_PROPERTY(int totalGroups READ totalGroups NOTIFY resultsChanged)
    Q_PROPERTY(int totalDuplicateFiles READ totalDuplicateFiles NOTIFY resultsChanged)
    Q_PROPERTY(qint64 totalReclaimableBytes READ totalReclaimableBytes NOTIFY resultsChanged)
    Q_PROPERTY(int selectedCount READ selectedCount NOTIFY selectionChanged)
    Q_PROPERTY(qint64 selectedBytes READ selectedBytes NOTIFY selectionChanged)
    Q_PROPERTY(QStringList selectedPaths READ selectedPaths NOTIFY selectionChanged)
    Q_PROPERTY(int fullySelectedGroups READ fullySelectedGroups NOTIFY selectionChanged)

    Q_PROPERTY(int lastAnalyzedFiles READ lastAnalyzedFiles NOTIFY resultsChanged)
    Q_PROPERTY(int lastCachedFiles READ lastCachedFiles NOTIFY resultsChanged)
    Q_PROPERTY(qint64 lastElapsedMs READ lastElapsedMs NOTIFY resultsChanged)

    Q_PROPERTY(int cacheCount READ cacheCount NOTIFY cacheChanged)
    Q_PROPERTY(qint64 cacheBytes READ cacheBytes NOTIFY cacheChanged)

    Q_PROPERTY(QString statusError READ statusError NOTIFY statusChanged)
    Q_PROPERTY(int lastDeletedCount READ lastDeletedCount NOTIFY statusChanged)
    Q_PROPERTY(qint64 lastFreedBytes READ lastFreedBytes NOTIFY statusChanged)

public:
    explicit Backend(QObject *parent = nullptr, FilePicker *picker = nullptr,
                     const QString &cachePath = {}, const QString &modelPath = {});
    ~Backend() override;

    QStringList folders() const { return m_folders; }
    bool scanning() const { return m_scanning; }
    bool paused() const { return m_paused; }
    QString scanStage() const { return m_scanStage; }
    double scanProgress() const { return m_scanProgress; }
    int scanCurrent() const { return m_scanCurrent; }
    int scanTotal() const { return m_scanTotal; }
    QString scanCurrentFile() const { return m_scanCurrentFile; }
    qint64 scanElapsedSec() const { return m_scanElapsedSec; }
    qint64 scanEtaSec() const { return m_scanEtaSec; }

    int minSimilarity() const { return m_minSimilarity; }
    void setMinSimilarity(int value);
    double minSizeMb() const { return m_minSizeMb; }
    void setMinSizeMb(double value);
    bool exactOnly() const { return m_exactOnly; }
    void setExactOnly(bool value);
    bool sameFolderOnly() const { return m_sameFolderOnly; }
    void setSameFolderOnly(bool value);
    bool useGpu() const { return m_useGpu; }
    void setUseGpu(bool value);
    bool useAudio() const { return m_useAudio; }
    void setUseAudio(bool value);
    bool useAi() const { return m_useAi; }
    void setUseAi(bool value);
    bool aiAllCandidates() const { return m_aiAllCandidates; }
    void setAiAllCandidates(bool value);

    bool hasGpu() const { return m_hasGpu; }
    QString gpuSummary() const { return m_gpuSummary; }
    bool aiAvailable() const { return m_aiAvailable; }
    QString aiProvider() const { return m_aiProvider; }
    QString aiDetail() const { return m_aiDetail; }

    QString filterKind() const { return m_filterKind; }
    void setFilterKind(const QString &kind);
    QVariantList groups() const;
    int currentGroupIndex() const { return m_currentGroupIndex; }
    void setCurrentGroupIndex(int index);
    int currentEntryIndex() const { return m_currentEntryIndex; }
    void setCurrentEntryIndex(int index);
    QVariantList currentEntries() const;
    QVariantList currentEntrySelection() const;
    QVariantList compareFrames() const;
    double uiScale() const { return m_uiScale; }
    void setUiScale(double scale);

    bool hasResults() const { return m_hasScanned; }
    int totalGroups() const { return m_groups.size(); }
    int totalDuplicateFiles() const;
    qint64 totalReclaimableBytes() const;
    int selectedCount() const;
    qint64 selectedBytes() const;
    QStringList selectedPaths() const;
    int fullySelectedGroups() const;

    int lastAnalyzedFiles() const { return m_lastStats.analyzedFiles; }
    int lastCachedFiles() const { return m_lastStats.cachedFiles; }
    qint64 lastElapsedMs() const { return m_lastStats.elapsedMs; }

    int cacheCount() const { return m_cacheCount; }
    qint64 cacheBytes() const { return m_cacheBytes; }

    QString statusError() const { return m_statusError; }
    int lastDeletedCount() const { return m_lastDeletedCount; }
    qint64 lastFreedBytes() const { return m_lastFreedBytes; }

    // Injects precomputed groups directly (used by UI tests and preview harness).
    void setResultsForTesting(const QVector<DuplicateGroup> &groups, const ScanStats &stats = {});

    Q_INVOKABLE void pickFolders();
    Q_INVOKABLE void addFolder(const QString &pathOrUrl);
    Q_INVOKABLE void removeFolder(int index);
    Q_INVOKABLE void clearFolders();
    Q_INVOKABLE void startScan();
    Q_INVOKABLE void togglePauseScan();
    Q_INVOKABLE void setPaused(bool paused);
    Q_INVOKABLE void cancelScan();
    Q_INVOKABLE void resetToSetup();

    Q_INVOKABLE void toggleEntrySelected(int entryIndex);
    Q_INVOKABLE void applyRuleToCurrentGroup(int rule);
    Q_INVOKABLE void applyRuleToAllGroups(int rule);
    Q_INVOKABLE bool deleteSelected(bool permanent);

    Q_INVOKABLE void openFileExternal(const QString &path);
    Q_INVOKABLE void openFolderExternal(const QString &path);
    Q_INVOKABLE void clearCache();
    Q_INVOKABLE void clearError();
    Q_INVOKABLE void zoomIn();
    Q_INVOKABLE void zoomOut();
    Q_INVOKABLE void resetZoom();

    Q_INVOKABLE QString formatSize(qint64 bytes) const;
    Q_INVOKABLE QString formatTime(double seconds) const;
    Q_INVOKABLE QString formatDelta(double offsetSec) const;

signals:
    void foldersChanged();
    void scanStateChanged();
    void scanClockChanged();
    void optionsChanged();
    void aiStatusChanged();
    void resultsChanged();
    void currentGroupChanged();
    void currentEntriesChanged();
    void selectionChanged();
    void uiScaleChanged();
    void cacheChanged();
    void statusChanged();
    void scanCompleted();

private:
    QVector<int> filteredGroupIndices() const;
    int realGroupIndex(int filteredIdx) const;
    void refreshCacheStats();
    void refreshAiStatus();
    void ensureValidSelection();
    qint64 currentActiveElapsedMs() const;
    void updateScanClock();

    FilePicker *m_picker = nullptr;
    Scanner m_scanner;
    QString m_cachePath;
    QString m_modelPath;

    QStringList m_folders;
    bool m_scanning = false;
    bool m_paused = false;
    QString m_scanStage = QStringLiteral("idle");
    double m_scanProgress = 0.0;
    int m_scanCurrent = 0;
    int m_scanTotal = 0;
    QString m_scanCurrentFile;
    qint64 m_scanElapsedSec = 0;
    qint64 m_scanEtaSec = -1;
    qint64 m_accumElapsedMs = 0;
    QElapsedTimer m_activeTimer;
    QTimer m_clockTimer;
    std::deque<std::pair<qint64, int>> m_etaSamples;

    int m_minSimilarity = 78;
    double m_minSizeMb = 0.1;
    bool m_exactOnly = false;
    bool m_sameFolderOnly = false;
    bool m_useGpu = true;
    bool m_useAudio = true;
    bool m_useAi = true;
    bool m_aiAllCandidates = false;

    bool m_hasGpu = false;
    QString m_gpuSummary;
    bool m_aiAvailable = false;
    QString m_aiProvider;
    QString m_aiDetail;

    bool m_hasScanned = false;
    QString m_filterKind = QStringLiteral("all");
    QVector<DuplicateGroup> m_groups;
    ScanStats m_lastStats;
    int m_currentGroupIndex = -1;
    int m_currentEntryIndex = 1;
    double m_uiScale = 1.0;
    bool m_persistSettings = true;

    int m_cacheCount = 0;
    qint64 m_cacheBytes = 0;

    QString m_statusError;
    int m_lastDeletedCount = 0;
    qint64 m_lastFreedBytes = 0;
};
