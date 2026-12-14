#include "backend.h"

#include "ai_verifier.h"
#include "cache.h"
#include "ffmpeg_extractor.h"
#include "portalfilepicker.h"
#include "scorer.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

namespace {

QString frameImageUrl(const QString &path, double ts, int w, int h) {
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("path"), QString::fromUtf8(QUrl::toPercentEncoding(path)));
    q.addQueryItem(QStringLiteral("t"), QString::number(std::max(0.0, ts), 'f', 2));
    q.addQueryItem(QStringLiteral("w"), QString::number(w));
    q.addQueryItem(QStringLiteral("h"), QString::number(h));
    return QStringLiteral("image://duplis/frame?") + q.toString(QUrl::FullyEncoded);
}

QString formatBitrate(qint64 bps) {
    if (bps <= 0)
        return {};
    if (bps >= 1000000)
        return QStringLiteral("%1 Mbps").arg(bps / 1e6, 0, 'f', 1);
    return QStringLiteral("%1 kbps").arg(bps / 1000);
}

}  // namespace

Backend::Backend(QObject *parent, FilePicker *picker,
                 const QString &cachePath, const QString &modelPath)
    : QObject(parent),
      m_picker(picker ? picker : new PortalFilePicker(this)),
      m_cachePath(cachePath.isEmpty() ? FingerprintCache::defaultCachePath() : cachePath),
      m_modelPath(modelPath.isEmpty() ? AiVerifier::defaultModelPath() : modelPath),
      m_persistSettings(cachePath.isEmpty() && modelPath.isEmpty()) {
    if (m_persistSettings) {
        QSettings settings(QStringLiteral("duplis"), QStringLiteral("duplis"));
        m_uiScale = std::clamp(settings.value(QStringLiteral("uiScale"), 1.0).toDouble(), 0.70, 1.50);
    }
    const FfmpegExtractor::HardwareInfo hw = FfmpegExtractor::detectHardware();
    m_hasGpu = hw.hasCudaHwaccel && !hw.gpuNames.isEmpty();
    if (m_hasGpu) {
        m_gpuSummary = QStringLiteral("%1× CUDA (%2)")
                           .arg(hw.gpuNames.size())
                           .arg(hw.gpuNames.join(QStringLiteral(", ")));
    } else {
        m_gpuSummary = QStringLiteral("CPU");
    }

    refreshAiStatus();
    refreshCacheStats();

    connect(m_picker, &FilePicker::foldersSelected, this, [this](const QList<QUrl> &urls) {
        for (const QUrl &url : urls)
            addFolder(url.isLocalFile() ? url.toLocalFile() : url.toString());
    });
    connect(m_picker, &FilePicker::failed, this, [this](const QString &msg) {
        m_statusError = msg;
        emit statusChanged();
    });

    connect(&m_scanner, &Scanner::progressChanged, this,
            [this](const QString &stage, int cur, int tot, const QString &item) {
                const bool stageChanged = (m_scanStage != stage);
                m_scanStage = stage;
                m_scanCurrent = cur;
                m_scanTotal = tot;
                m_scanCurrentFile = item;
                m_scanProgress = (tot > 0) ? std::clamp(static_cast<double>(cur) / tot, 0.0, 1.0) : 0.0;
                if (stageChanged) {
                    m_etaSamples.clear();
                    m_scanEtaSec = -1;
                }
                if (tot > 0 && cur >= 0) {
                    const qint64 nowMs = currentActiveElapsedMs();
                    if (m_etaSamples.empty() || m_etaSamples.back().second != cur)
                        m_etaSamples.emplace_back(nowMs, cur);
                    while (m_etaSamples.size() > 2 && (nowMs - m_etaSamples.front().first) > 60000)
                        m_etaSamples.pop_front();
                }
                updateScanClock();
                emit scanStateChanged();
            });

    m_clockTimer.setInterval(1000);
    connect(&m_clockTimer, &QTimer::timeout, this, &Backend::updateScanClock);

    connect(&m_scanner, &Scanner::pausedChanged, this, [this](bool paused) {
        if (m_paused == paused)
            return;
        if (paused) {
            if (m_activeTimer.isValid()) {
                m_accumElapsedMs += m_activeTimer.elapsed();
                m_activeTimer.invalidate();
            }
            m_clockTimer.stop();
        } else if (m_scanning) {
            m_activeTimer.start();
            m_clockTimer.start();
        }
        m_paused = paused;
        updateScanClock();
        emit scanStateChanged();
    });

    connect(&m_scanner, &Scanner::finished, this,
            [this](const QVector<DuplicateGroup> &groups, const ScanStats &stats) {
                if (m_activeTimer.isValid()) {
                    m_accumElapsedMs += m_activeTimer.elapsed();
                    m_activeTimer.invalidate();
                }
                m_clockTimer.stop();
                m_scanning = false;
                m_paused = false;
                m_scanStage = QStringLiteral("idle");
                m_scanProgress = 1.0;
                m_scanEtaSec = 0;
                m_scanElapsedSec = m_accumElapsedMs / 1000;
                m_hasScanned = true;
                m_groups = groups;
                m_lastStats = stats;
                // Auto-select non-best duplicates by default so user can immediately review & clean.
                for (DuplicateGroup &g : m_groups)
                    Scorer::applySelectionRule(g, Scorer::SelectionRule::KeepBest);
                m_filterKind = QStringLiteral("all");
                ensureValidSelection();
                refreshCacheStats();
                emit scanClockChanged();
                emit scanStateChanged();
                emit resultsChanged();
                emit currentGroupChanged();
                emit currentEntriesChanged();
                emit selectionChanged();
                emit scanCompleted();
            });

    connect(&m_scanner, &Scanner::failed, this, [this](const QString &err) {
        m_clockTimer.stop();
        m_activeTimer.invalidate();
        m_scanning = false;
        m_paused = false;
        m_scanStage = QStringLiteral("idle");
        m_scanEtaSec = -1;
        m_statusError = err;
        emit scanClockChanged();
        emit scanStateChanged();
        emit statusChanged();
    });

    connect(&m_scanner, &Scanner::cancelled, this, [this]() {
        m_clockTimer.stop();
        m_activeTimer.invalidate();
        m_scanning = false;
        m_paused = false;
        m_scanStage = QStringLiteral("idle");
        m_scanEtaSec = -1;
        emit scanClockChanged();
        emit scanStateChanged();
    });
}

Backend::~Backend() {
    m_scanner.cancel();
}

void Backend::refreshAiStatus() {
    const QFileInfo modelFi(m_modelPath);
    if (!modelFi.exists()) {
        m_aiAvailable = false;
        m_aiProvider.clear();
        m_aiDetail = QStringLiteral("Model not installed");
        emit aiStatusChanged();
        return;
    }
    AiVerifier probe(m_modelPath);
    const AiStatus st = probe.status();
    m_aiAvailable = st.available;
    m_aiProvider = st.provider;
    m_aiDetail = st.detail;
    emit aiStatusChanged();
}

void Backend::refreshCacheStats() {
    FingerprintCache cache(m_cachePath);
    m_cacheCount = cache.entryCount();
    m_cacheBytes = cache.databaseSizeBytes();
    emit cacheChanged();
}

void Backend::setMinSimilarity(int value) {
    const int clamped = std::clamp(value, 50, 100);
    if (m_minSimilarity == clamped)
        return;
    m_minSimilarity = clamped;
    emit optionsChanged();
}

void Backend::setMinSizeMb(double value) {
    const double clamped = std::clamp(value, 0.0, 10240.0);
    if (std::abs(m_minSizeMb - clamped) < 1e-4)
        return;
    m_minSizeMb = clamped;
    emit optionsChanged();
}

void Backend::setExactOnly(bool value) {
    if (m_exactOnly == value)
        return;
    m_exactOnly = value;
    emit optionsChanged();
}

void Backend::setSameFolderOnly(bool value) {
    if (m_sameFolderOnly == value)
        return;
    m_sameFolderOnly = value;
    emit optionsChanged();
}

void Backend::setUseGpu(bool value) {
    if (m_useGpu == value)
        return;
    m_useGpu = value;
    emit optionsChanged();
}

void Backend::setUseAudio(bool value) {
    if (m_useAudio == value)
        return;
    m_useAudio = value;
    emit optionsChanged();
}

void Backend::setUseAi(bool value) {
    if (m_useAi == value)
        return;
    m_useAi = value;
    emit optionsChanged();
}

void Backend::setAiAllCandidates(bool value) {
    if (m_aiAllCandidates == value)
        return;
    m_aiAllCandidates = value;
    emit optionsChanged();
}

void Backend::setFilterKind(const QString &kind) {
    if (m_filterKind == kind)
        return;
    m_filterKind = kind;
    ensureValidSelection();
    emit resultsChanged();
    emit currentGroupChanged();
    emit currentEntriesChanged();
    emit selectionChanged();
}

void Backend::pickFolders() {
    if (m_picker)
        m_picker->pickFolders();
}

void Backend::addFolder(const QString &pathOrUrl) {
    QString local = pathOrUrl.trimmed();
    if (local.startsWith(QStringLiteral("file://")))
        local = QUrl(local).toLocalFile();
    const QFileInfo fi(local);
    if (!fi.exists() || !fi.isDir())
        return;
    const QString clean = fi.canonicalFilePath().isEmpty()
                              ? QDir::cleanPath(fi.absoluteFilePath())
                              : fi.canonicalFilePath();
    if (m_folders.contains(clean))
        return;
    m_folders.append(clean);
    emit foldersChanged();
}

void Backend::removeFolder(int index) {
    if (index < 0 || index >= m_folders.size())
        return;
    m_folders.removeAt(index);
    emit foldersChanged();
}

void Backend::clearFolders() {
    if (m_folders.isEmpty())
        return;
    m_folders.clear();
    emit foldersChanged();
}

void Backend::startScan() {
    if (m_scanning)
        return;
    if (m_folders.isEmpty()) {
        m_statusError = tr("Add at least one folder to scan.");
        emit statusChanged();
        return;
    }

    m_statusError.clear();
    m_lastDeletedCount = 0;
    m_lastFreedBytes = 0;
    m_scanning = true;
    m_paused = false;
    m_scanStage = QStringLiteral("discovering");
    m_scanProgress = 0.0;
    m_scanCurrent = 0;
    m_scanTotal = 0;
    m_scanCurrentFile.clear();
    m_accumElapsedMs = 0;
    m_scanElapsedSec = 0;
    m_scanEtaSec = -1;
    m_etaSamples.clear();
    m_activeTimer.start();
    m_clockTimer.start();
    emit statusChanged();
    emit scanClockChanged();
    emit scanStateChanged();

    ScanOptions opts;
    opts.folders = m_folders;
    opts.minFileSizeBytes = static_cast<qint64>(std::llround(m_minSizeMb * 1024.0 * 1024.0));
    opts.minSimilarityPercent = m_minSimilarity;
    opts.exactOnly = m_exactOnly;
    opts.sameFolderOnly = m_sameFolderOnly;
    opts.useGpu = m_useGpu;
    opts.useAudio = m_useAudio;
    opts.useAi = m_useAi;
    opts.aiAllCandidates = m_aiAllCandidates;
    opts.cachePath = m_cachePath;
    opts.modelPath = m_modelPath;

    m_scanner.start(opts);
}

void Backend::togglePauseScan() {
    setPaused(!m_paused);
}

void Backend::setPaused(bool paused) {
    if (!m_scanning || m_paused == paused)
        return;
    if (paused) {
        if (m_activeTimer.isValid()) {
            m_accumElapsedMs += m_activeTimer.elapsed();
            m_activeTimer.invalidate();
        }
        m_clockTimer.stop();
    } else {
        m_activeTimer.start();
        m_clockTimer.start();
    }
    m_paused = paused;
    m_scanner.setPaused(paused);
    updateScanClock();
    emit scanStateChanged();
}

qint64 Backend::currentActiveElapsedMs() const {
    return m_accumElapsedMs + (m_activeTimer.isValid() ? m_activeTimer.elapsed() : 0);
}

void Backend::updateScanClock() {
    const qint64 elapsedMs = currentActiveElapsedMs();
    const qint64 newElapsedSec = elapsedMs / 1000;
    qint64 newEtaSec = m_scanEtaSec;

    if (!m_scanning) {
        newEtaSec = -1;
    } else if (!m_paused) {
        // Compute ETA from a 60-second rolling throughput window so ETA adapts
        // quickly once initial cache hits finish and remains steady on long videos.
        if (m_scanTotal > 0 && m_scanCurrent > 0 && m_scanCurrent < m_scanTotal && !m_etaSamples.empty()) {
            const auto &oldest = m_etaSamples.front();
            const qint64 deltaMs = elapsedMs - oldest.first;
            const int deltaItems = m_scanCurrent - oldest.second;
            if (deltaItems > 0 && deltaMs >= 1000) {
                const double itemsPerSec = (static_cast<double>(deltaItems) * 1000.0) / deltaMs;
                newEtaSec = std::max<qint64>(1, static_cast<qint64>(std::llround((m_scanTotal - m_scanCurrent) / itemsPerSec)));
            } else if (elapsedMs >= 1000) {
                const double itemsPerSec = (static_cast<double>(m_scanCurrent) * 1000.0) / elapsedMs;
                newEtaSec = std::max<qint64>(1, static_cast<qint64>(std::llround((m_scanTotal - m_scanCurrent) / itemsPerSec)));
            } else {
                newEtaSec = -1;
            }
        } else if (m_scanTotal > 0 && m_scanCurrent >= m_scanTotal) {
            newEtaSec = 0;
        } else {
            newEtaSec = -1;
        }
    }

    if (newElapsedSec != m_scanElapsedSec || newEtaSec != m_scanEtaSec) {
        m_scanElapsedSec = newElapsedSec;
        m_scanEtaSec = newEtaSec;
        emit scanClockChanged();
    }
}

void Backend::cancelScan() {
    if (m_scanning)
        m_scanner.cancel();
}

void Backend::resetToSetup() {
    if (m_scanning)
        return;
    m_hasScanned = false;
    emit resultsChanged();
}

QVector<int> Backend::filteredGroupIndices() const {
    QVector<int> indices;
    indices.reserve(m_groups.size());
    for (int i = 0; i < m_groups.size(); ++i) {
        if (m_filterKind == QStringLiteral("all") ||
            matchKindKey(m_groups[i].primaryKind) == m_filterKind) {
            indices.append(i);
        }
    }
    return indices;
}

int Backend::realGroupIndex(int filteredIdx) const {
    const QVector<int> indices = filteredGroupIndices();
    if (filteredIdx < 0 || filteredIdx >= indices.size())
        return -1;
    return indices[filteredIdx];
}

void Backend::ensureValidSelection() {
    const QVector<int> indices = filteredGroupIndices();
    if (indices.isEmpty()) {
        m_currentGroupIndex = -1;
        m_currentEntryIndex = -1;
        return;
    }
    if (m_currentGroupIndex < 0 || m_currentGroupIndex >= indices.size())
        m_currentGroupIndex = 0;

    const DuplicateGroup &g = m_groups[indices[m_currentGroupIndex]];
    if (g.entries.size() >= 2) {
        if (m_currentEntryIndex < 0 || m_currentEntryIndex >= g.entries.size())
            m_currentEntryIndex = 1;
    } else {
        m_currentEntryIndex = g.entries.isEmpty() ? -1 : 0;
    }
}

QVariantList Backend::groups() const {
    QVariantList list;
    const QVector<int> indices = filteredGroupIndices();
    list.reserve(indices.size());
    for (int realIdx : indices) {
        const DuplicateGroup &g = m_groups[realIdx];
        if (g.entries.isEmpty())
            continue;
        const DuplicateEntry &best = g.entries.first();
        int selCount = 0;
        for (const DuplicateEntry &e : g.entries)
            if (e.selected) ++selCount;

        const double thumbTs = std::min(std::max(0.5, best.info.durationSec * 0.15),
                                        std::max(0.0, best.info.durationSec - 0.5));
        QVariantMap map;
        map.insert(QStringLiteral("id"), g.id);
        map.insert(QStringLiteral("title"), QFileInfo(best.info.path).fileName());
        map.insert(QStringLiteral("count"), g.entries.size());
        map.insert(QStringLiteral("similarity"), std::round(g.maxSimilarity));
        map.insert(QStringLiteral("kind"), matchKindKey(g.primaryKind));
        map.insert(QStringLiteral("reclaimableBytes"), g.reclaimableBytes);
        map.insert(QStringLiteral("selectedCount"), selCount);
        map.insert(QStringLiteral("thumbUrl"), frameImageUrl(best.info.path, thumbTs, 112, 64));
        list.append(map);
    }
    return list;
}

void Backend::setCurrentGroupIndex(int index) {
    const QVector<int> indices = filteredGroupIndices();
    const int clamped = indices.isEmpty() ? -1 : std::clamp(index, 0, static_cast<int>(indices.size()) - 1);
    if (m_currentGroupIndex == clamped)
        return;
    m_currentGroupIndex = clamped;
    m_currentEntryIndex = (clamped >= 0 && m_groups[indices[clamped]].entries.size() >= 2) ? 1 : 0;
    emit currentGroupChanged();
    emit currentEntriesChanged();
    emit selectionChanged();
}

void Backend::setCurrentEntryIndex(int index) {
    const int gIdx = realGroupIndex(m_currentGroupIndex);
    if (gIdx < 0)
        return;
    const int count = m_groups[gIdx].entries.size();
    const int clamped = (count == 0) ? -1 : std::clamp(index, 0, count - 1);
    if (m_currentEntryIndex == clamped)
        return;
    m_currentEntryIndex = clamped;
    emit selectionChanged();
}

QVariantList Backend::currentEntries() const {
    QVariantList list;
    const int gIdx = realGroupIndex(m_currentGroupIndex);
    if (gIdx < 0)
        return list;

    const DuplicateGroup &g = m_groups[gIdx];
    list.reserve(g.entries.size());
    for (const DuplicateEntry &e : g.entries) {
        const QFileInfo fi(e.info.path);
        QVariantMap map;
        map.insert(QStringLiteral("path"), e.info.path);
        map.insert(QStringLiteral("fileName"), fi.fileName());
        map.insert(QStringLiteral("dirPath"), fi.absolutePath());
        map.insert(QStringLiteral("fileSize"), e.info.fileSize);
        map.insert(QStringLiteral("durationSec"), e.info.durationSec);
        map.insert(QStringLiteral("width"), e.info.width);
        map.insert(QStringLiteral("height"), e.info.height);
        map.insert(QStringLiteral("resolutionText"),
                   QStringLiteral("%1×%2").arg(e.info.width).arg(e.info.height));
        map.insert(QStringLiteral("codec"), e.info.videoCodec.toUpper());
        map.insert(QStringLiteral("bitrateText"), formatBitrate(e.info.bitrate));
        map.insert(QStringLiteral("fps"), std::round(e.info.fps));
        map.insert(QStringLiteral("similarity"), std::round(e.similarity));
        map.insert(QStringLiteral("matchKind"), matchKindKey(e.matchKind));
        map.insert(QStringLiteral("overlapPercent"), static_cast<int>(std::llround(e.overlapRatio * 100.0)));
        map.insert(QStringLiteral("offsetSec"), e.offsetSec);
        map.insert(QStringLiteral("overlapStartRef"), e.overlapStartRef);
        map.insert(QStringLiteral("overlapEndRef"), e.overlapEndRef);
        map.insert(QStringLiteral("overlapStartSelf"), e.overlapStartSelf);
        map.insert(QStringLiteral("overlapEndSelf"), e.overlapEndSelf);
        map.insert(QStringLiteral("isBest"), e.isBest);
        map.insert(QStringLiteral("selected"), e.selected);
        map.insert(QStringLiteral("mirrored"), e.mirrored);
        map.insert(QStringLiteral("aiVerified"), e.aiVerified);
        map.insert(QStringLiteral("aiSimilarity"), e.aiSimilarity >= 0.0 ? std::round(e.aiSimilarity) : -1.0);
        map.insert(QStringLiteral("audioMatched"), e.audioMatched);
        map.insert(QStringLiteral("bestLonger"), e.bestLonger);
        map.insert(QStringLiteral("bestHigherRes"), e.bestHigherRes);
        map.insert(QStringLiteral("bestHigherBitrate"), e.bestHigherBitrate);
        map.insert(QStringLiteral("bestLarger"), e.bestLarger);
        list.append(map);
    }
    return list;
}

QVariantList Backend::currentEntrySelection() const {
    QVariantList list;
    const int gIdx = realGroupIndex(m_currentGroupIndex);
    if (gIdx < 0)
        return list;
    const DuplicateGroup &g = m_groups[gIdx];
    list.reserve(g.entries.size());
    for (const DuplicateEntry &e : g.entries)
        list.append(e.selected);
    return list;
}

QVariantList Backend::compareFrames() const {
    QVariantList list;
    const int gIdx = realGroupIndex(m_currentGroupIndex);
    if (gIdx < 0)
        return list;

    const DuplicateGroup &g = m_groups[gIdx];
    if (g.entries.size() < 2)
        return list;

    const DuplicateEntry &ref = g.entries[0];
    const int cmpIdx = (m_currentEntryIndex >= 1 && m_currentEntryIndex < g.entries.size())
                           ? m_currentEntryIndex
                           : 1;
    const DuplicateEntry &dup = g.entries[cmpIdx];

    const double refStart = std::max(0.0, dup.overlapStartRef);
    const double refEnd = (dup.overlapEndRef > refStart + 0.1) ? dup.overlapEndRef : ref.info.durationSec;
    const double selfStart = std::max(0.0, dup.overlapStartSelf);
    const double selfEnd = (dup.overlapEndSelf > selfStart + 0.1) ? dup.overlapEndSelf : dup.info.durationSec;
    const double refSpan = std::max(0.1, refEnd - refStart);
    const double selfSpan = std::max(0.1, selfEnd - selfStart);

    constexpr int kCount = 4;
    for (int i = 0; i < kCount; ++i) {
        const double frac = (i + 0.5) / kCount;
        const double tRef = std::clamp(refStart + frac * refSpan, 0.0, std::max(0.0, ref.info.durationSec - 0.1));
        const double tSelf = std::clamp(selfStart + frac * selfSpan, 0.0, std::max(0.0, dup.info.durationSec - 0.1));
        QVariantMap item;
        item.insert(QStringLiteral("refUrl"), frameImageUrl(ref.info.path, tRef, 192, 108));
        item.insert(QStringLiteral("selfUrl"), frameImageUrl(dup.info.path, tSelf, 192, 108));
        item.insert(QStringLiteral("refTime"), tRef);
        item.insert(QStringLiteral("selfTime"), tSelf);
        list.append(item);
    }
    return list;
}

int Backend::totalDuplicateFiles() const {
    int total = 0;
    for (const DuplicateGroup &g : m_groups)
        total += std::max(0, static_cast<int>(g.entries.size()) - 1);
    return total;
}

qint64 Backend::totalReclaimableBytes() const {
    qint64 total = 0;
    for (const DuplicateGroup &g : m_groups)
        total += g.reclaimableBytes;
    return total;
}

int Backend::selectedCount() const {
    int count = 0;
    for (const DuplicateGroup &g : m_groups)
        for (const DuplicateEntry &e : g.entries)
            if (e.selected) ++count;
    return count;
}

qint64 Backend::selectedBytes() const {
    qint64 bytes = 0;
    for (const DuplicateGroup &g : m_groups)
        for (const DuplicateEntry &e : g.entries)
            if (e.selected) bytes += e.info.fileSize;
    return bytes;
}

QStringList Backend::selectedPaths() const {
    QStringList paths;
    for (const DuplicateGroup &g : m_groups)
        for (const DuplicateEntry &e : g.entries)
            if (e.selected) paths.append(e.info.path);
    return paths;
}

int Backend::fullySelectedGroups() const {
    int count = 0;
    for (const DuplicateGroup &g : m_groups) {
        if (g.entries.isEmpty())
            continue;
        bool allSel = true;
        for (const DuplicateEntry &e : g.entries) {
            if (!e.selected) {
                allSel = false;
                break;
            }
        }
        if (allSel)
            ++count;
    }
    return count;
}

void Backend::setResultsForTesting(const QVector<DuplicateGroup> &groups, const ScanStats &stats) {
    m_groups = groups;
    m_lastStats = stats;
    m_hasScanned = true;
    m_scanning = false;
    m_filterKind = QStringLiteral("all");
    for (DuplicateGroup &g : m_groups)
        Scorer::applySelectionRule(g, Scorer::SelectionRule::KeepBest);
    ensureValidSelection();
    emit resultsChanged();
    emit currentGroupChanged();
    emit currentEntriesChanged();
    emit selectionChanged();
}

void Backend::toggleEntrySelected(int entryIndex) {
    const int gIdx = realGroupIndex(m_currentGroupIndex);
    if (gIdx < 0)
        return;
    DuplicateGroup &g = m_groups[gIdx];
    if (entryIndex < 0 || entryIndex >= g.entries.size())
        return;
    g.entries[entryIndex].selected = !g.entries[entryIndex].selected;
    // Do NOT emit resultsChanged() or currentEntriesChanged(): keeps both the
    // left group list and right entry list anchored at their exact scroll positions.
    emit selectionChanged();
}

void Backend::applyRuleToCurrentGroup(int rule) {
    const int gIdx = realGroupIndex(m_currentGroupIndex);
    if (gIdx < 0)
        return;
    Scorer::applySelectionRule(m_groups[gIdx], static_cast<Scorer::SelectionRule>(rule));
    emit selectionChanged();
}

void Backend::applyRuleToAllGroups(int rule) {
    for (DuplicateGroup &g : m_groups)
        Scorer::applySelectionRule(g, static_cast<Scorer::SelectionRule>(rule));
    emit selectionChanged();
}

bool Backend::deleteSelected(bool permanent) {
    int deleted = 0;
    qint64 freed = 0;
    QStringList failures;

    for (int gIdx = m_groups.size() - 1; gIdx >= 0; --gIdx) {
        DuplicateGroup &g = m_groups[gIdx];
        bool groupChanged = false;
        for (int eIdx = g.entries.size() - 1; eIdx >= 0; --eIdx) {
            const DuplicateEntry &e = g.entries[eIdx];
            if (!e.selected)
                continue;

            bool ok = false;
            if (permanent) {
                ok = QFile::remove(e.info.path);
            } else {
                ok = QFile::moveToTrash(e.info.path);
            }

            if (ok) {
                ++deleted;
                freed += e.info.fileSize;
                g.entries.removeAt(eIdx);
                groupChanged = true;
            } else {
                failures.append(QFileInfo(e.info.path).fileName());
            }
        }

        if (g.entries.size() < 2) {
            m_groups.removeAt(gIdx);
        } else if (groupChanged) {
            Scorer::rankGroup(g);
        }
    }

    m_lastDeletedCount = deleted;
    m_lastFreedBytes = freed;
    if (!failures.isEmpty()) {
        m_statusError = tr("Could not delete: %1").arg(failures.join(QStringLiteral(", ")));
    } else {
        m_statusError.clear();
    }

    ensureValidSelection();
    emit statusChanged();
    emit resultsChanged();
    emit currentGroupChanged();
    emit currentEntriesChanged();
    emit selectionChanged();
    return failures.isEmpty();
}

void Backend::openFileExternal(const QString &path) {
    if (!path.isEmpty())
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void Backend::openFolderExternal(const QString &path) {
    const QFileInfo fi(path);
    if (fi.exists())
        QDesktopServices::openUrl(QUrl::fromLocalFile(fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath()));
}

void Backend::clearCache() {
    FingerprintCache cache(m_cachePath);
    cache.clear();
    refreshCacheStats();
}

void Backend::clearError() {
    if (m_statusError.isEmpty())
        return;
    m_statusError.clear();
    emit statusChanged();
}

void Backend::setUiScale(double scale) {
    const double rounded = std::round(std::clamp(scale, 0.70, 1.50) * 20.0) / 20.0;
    if (std::abs(m_uiScale - rounded) < 1e-4)
        return;
    m_uiScale = rounded;
    if (m_persistSettings) {
        QSettings settings(QStringLiteral("duplis"), QStringLiteral("duplis"));
        settings.setValue(QStringLiteral("uiScale"), m_uiScale);
    }
    emit uiScaleChanged();
}

void Backend::zoomIn() {
    setUiScale(m_uiScale + 0.10);
}

void Backend::zoomOut() {
    setUiScale(m_uiScale - 0.10);
}

void Backend::resetZoom() {
    setUiScale(1.0);
}

QString Backend::formatSize(qint64 bytes) const {
    return formatBytes(bytes);
}

QString Backend::formatTime(double seconds) const {
    return formatDuration(seconds);
}

QString Backend::formatDelta(double offsetSec) const {
    return formatOffset(offsetSec);
}
