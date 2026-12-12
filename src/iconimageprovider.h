#pragma once

#include <QCache>
#include <QMutex>
#include <QQuickImageProvider>

namespace kestrel {

/// Resolves `image://icon/<theme-name>` (or `image://icon/<absolute-path>`) via the icon theme.
/// Missing icons resolve to a drawn placeholder instead of a failed image.
///
/// Resolved pixmaps are cached by name+size: delegates are recreated on almost every
/// keystroke, and a theme lookup (plus possible PNG decode) per recreation is the kind of
/// disk work the search path must never do.
class IconImageProvider : public QQuickImageProvider
{
public:
    IconImageProvider();

    QPixmap requestPixmap(const QString &id, QSize *size, const QSize &requestedSize) override;

private:
    QCache<QString, QPixmap> m_cache;
    QMutex m_cacheMutex; // requestPixmap runs on QML image threads, possibly several at once
};

} // namespace kestrel
