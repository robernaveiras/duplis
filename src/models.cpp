#include "models.h"

#include <QLocale>
#include <cmath>

QString matchKindKey(MatchKind kind) {
    switch (kind) {
    case MatchKind::Exact: return QStringLiteral("exact");
    case MatchKind::Similar: return QStringLiteral("similar");
    case MatchKind::Partial: return QStringLiteral("partial");
    case MatchKind::Offset: return QStringLiteral("offset");
    case MatchKind::AudioMatch: return QStringLiteral("audio");
    }
    return QStringLiteral("similar");
}

QString formatBytes(qint64 bytes) {
    const QLocale loc;
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(loc.toString(bytes));
    const double kb = bytes / 1024.0;
    if (kb < 1024.0)
        return QStringLiteral("%1 KB").arg(loc.toString(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return QStringLiteral("%1 MB").arg(loc.toString(mb, 'f', 1));
    const double gb = mb / 1024.0;
    return QStringLiteral("%1 GB").arg(loc.toString(gb, 'f', 2));
}

QString formatDuration(double seconds) {
    if (seconds < 0.0 || !std::isfinite(seconds))
        seconds = 0.0;
    const qint64 total = static_cast<qint64>(std::llround(seconds));
    const qint64 hours = total / 3600;
    const qint64 minutes = (total % 3600) / 60;
    const qint64 secs = total % 60;
    if (hours > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(hours)
            .arg(minutes, 2, 10, QLatin1Char('0'))
            .arg(secs, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(minutes)
        .arg(secs, 2, 10, QLatin1Char('0'));
}

QString formatOffset(double offsetSec) {
    const qint64 rounded = static_cast<qint64>(std::llround(offsetSec));
    if (rounded == 0)
        return QStringLiteral("0s");
    const QString sign = rounded > 0 ? QStringLiteral("+") : QStringLiteral("-");
    const qint64 absSec = std::abs(rounded);
    if (absSec >= 60)
        return sign + formatDuration(static_cast<double>(absSec));
    return QStringLiteral("%1%2s").arg(sign).arg(absSec);
}
