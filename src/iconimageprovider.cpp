#include "iconimageprovider.h"

#include <QFileInfo>
#include <QIcon>
#include <QMutexLocker>
#include <QPainter>
#include <QPixmap>
#include <QUrl>

namespace kestrel {
namespace {

constexpr int kDefaultSize = 64;

/// Neutral stand-in for icons the theme cannot resolve. Drawn rather than bundled so it
/// always matches the requested size and never fails.
QPixmap placeholderPixmap(int width, int height)
{
    QPixmap pixmap(width, height);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 255, 255, 34));

    const qreal side = std::min(width, height);
    const qreal radius = side * 0.22;
    painter.drawRoundedRect(QRectF(0, 0, side, side), radius, radius);
    return pixmap;
}

} // namespace

IconImageProvider::IconImageProvider()
    : QQuickImageProvider(QQuickImageProvider::Pixmap)
{
    // Cost is width*height/1024 per entry below; cap the cache at roughly 8M pixels.
    m_cache.setMaxCost(8192);
}

QPixmap IconImageProvider::requestPixmap(const QString &id, QSize *size, const QSize &requestedSize)
{
    const int width = requestedSize.width() > 0 ? requestedSize.width() : kDefaultSize;
    const int height = requestedSize.height() > 0 ? requestedSize.height() : kDefaultSize;

    const QString cacheKey = QStringLiteral("%1@%2x%3").arg(id).arg(width).arg(height);
    {
        const QMutexLocker locker(&m_cacheMutex);
        if (const QPixmap *cached = m_cache.object(cacheKey)) {
            if (size) {
                *size = cached->size();
            }
            return *cached;
        }
    }

    // QML passes the icon name through encodeURIComponent(), so absolute paths arrive
    // percent-encoded (e.g. "%2Fhome%2F..."). Decode first so file-based icons resolve.
    const QString decoded = QUrl::fromPercentEncoding(id.toUtf8());
    const QString candidate = decoded.isEmpty() ? id : decoded;

    QPixmap pixmap;
    if (candidate.startsWith(u'/') && QFileInfo::exists(candidate)) {
        pixmap = QPixmap(candidate);
    } else if (candidate != id && id.startsWith(u'/') && QFileInfo::exists(id)) {
        pixmap = QPixmap(id);
    } else if (!candidate.isEmpty()) {
        pixmap = QIcon::fromTheme(candidate).pixmap(width, height);
    }
    if (pixmap.isNull() && !id.isEmpty() && id != candidate) {
        pixmap = QIcon::fromTheme(id).pixmap(width, height);
    }
    if (pixmap.isNull()) {
        pixmap = placeholderPixmap(width, height);
    }

    {
        const QMutexLocker locker(&m_cacheMutex);
        const int cost = qMax(1, (width * height) / 1024);
        m_cache.insert(cacheKey, new QPixmap(pixmap), cost);
    }

    if (size) {
        *size = pixmap.size();
    }
    return pixmap;
}

} // namespace kestrel
