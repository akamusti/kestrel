#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace kestrel {

/// The subset of an XDG desktop entry a launcher needs.
struct DesktopEntry
{
    QString id;          ///< "org.kde.dolphin.desktop"
    QString desktopFile; ///< absolute path
    QString name;
    QString genericName;
    QString comment;
    QString iconName;
    QString execRaw;
    QString workingDir;
    QString startupWmClass;
    QStringList keywords;
    QStringList categories;
    bool terminal = false;
    bool dbusActivatable = false;

    /// Case-folded copies of the searchable fields. Built once in the scan worker so the
    /// per-keystroke search path never has to allocate a folded copy of a desktop entry.
    QString nameFolded;
    QString genericNameFolded;
    QString commentFolded;
    QStringList keywordsFolded;
    QString idFolded;          ///< file name without the `.desktop` suffix
    QString execFolded;        ///< Exec line with field codes removed
    QStringList categoriesFolded;
};

struct DesktopScan
{
    QVector<DesktopEntry> entries;
    int filesRead = 0;
    int filesSkipped = 0;
};

/// `applications` directories from the XDG data dirs, in precedence order.
QVector<QString> applicationDirectories();

/// Fills any missing case-folded search fields. Safe to call more than once.
void ensureFoldedFields(DesktopEntry &entry);

/// Fills the folded fields of every entry in a scanned list.
void ensureFoldedFields(QVector<DesktopEntry> &entries);

/// Parses a single .desktop file. Returns an empty entry when it is hidden, not an
/// application, or disabled for this session (`TryExec`, `OnlyShowIn`, `NotShowIn`).
DesktopEntry parseDesktopFile(const QString &path, bool *ok = nullptr);

/// Scans every XDG directory; when an id appears twice, the first one wins.
DesktopScan scanDesktopEntries();

/// Splits the Exec line into arguments and expands field codes (%f, %U, %i, %c, %k, ...).
QStringList expandExec(const DesktopEntry &entry);

/// File name of the binary an Exec line runs, skipping `env` and `VAR=value` prefixes.
QString executableFileName(const QString &execRaw);

/// Builds the command line to run, wrapping terminal applications in a terminal emulator.
QStringList launchCommand(const DesktopEntry &entry);

} // namespace kestrel
