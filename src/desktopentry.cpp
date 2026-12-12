#include "desktopentry.h"

#include "ranker.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>

#include <algorithm>

namespace kestrel {
namespace {

/// Resolves the escapes allowed in .desktop string values (\s \n \t \r \\).
QString unescapeValue(const QString &value)
{
    QString out;
    out.reserve(value.size());
    for (qsizetype i = 0; i < value.size(); ++i) {
        const QChar c = value.at(i);
        if (c != u'\\' || i + 1 >= value.size()) {
            out += c;
            continue;
        }
        const QChar next = value.at(++i);
        switch (next.unicode()) {
        case u's':
            out += u' ';
            break;
        case u'n':
            out += u'\n';
            break;
        case u't':
            out += u'\t';
            break;
        case u'r':
            out += u'\r';
            break;
        case u';':
            out += u';';
            break;
        case u'\\':
            out += u'\\';
            break;
        default:
            out += next;
            break;
        }
    }
    return out;
}

/// Splits `a;b;c;` style lists while preserving escaped `\;` characters.
QStringList splitList(const QString &value)
{
    QStringList items;
    QString current;
    for (qsizetype i = 0; i < value.size(); ++i) {
        const QChar c = value.at(i);
        if (c == u'\\' && i + 1 < value.size()) {
            current += c;
            current += value.at(++i);
            continue;
        }
        if (c == u';') {
            const QString item = unescapeValue(current).trimmed();
            if (!item.isEmpty()) {
                items.append(item);
            }
            current.clear();
            continue;
        }
        current += c;
    }
    const QString tail = unescapeValue(current).trimmed();
    if (!tail.isEmpty()) {
        items.append(tail);
    }
    return items;
}

bool parseInto(const QString &path, QHash<QString, QString> *values)
{
    values->reserve(32);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return false;
    }

    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);

    bool inDesktopEntry = false;
    while (!stream.atEnd()) {
        const QString line = stream.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(u'#')) {
            continue;
        }
        if (line.startsWith(u'[')) {
            inDesktopEntry = line == QLatin1String("[Desktop Entry]");
            continue;
        }
        if (!inDesktopEntry) {
            continue;
        }
        const qsizetype eq = line.indexOf(u'=');
        if (eq <= 0) {
            continue;
        }
        // Per the specification: if a key appears more than once, the first one counts.
        const QString key = line.left(eq).trimmed();
        if (!values->contains(key)) {
            values->insert(key, line.mid(eq + 1).trimmed());
        }
    }
    return true;
}

/// Message locale in the `ll_CC.ENCODING@modifier` form, preferring the environment over
/// `QLocale` so that the modifier survives (QLocale drops it).
QString messageLocale()
{
    for (const char *variable : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        const QString value = qEnvironmentVariable(variable);
        if (!value.isEmpty()) {
            return value;
        }
    }
    return QLocale::system().name();
}

/// Lookup order from the desktop entry specification:
/// `ll_CC@modifier`, `ll_CC`, `ll@modifier`, `ll`.
/// Cached per locale string: this runs per localized field per file during a scan, and
/// re-deriving the tag list (environment reads, splits) hundreds of times is pure waste.
const QStringList &localeTags()
{
    static QString cachedLocale;
    static QStringList cachedTags;
    const QString locale = messageLocale();
    if (locale == cachedLocale) {
        return cachedTags;
    }
    cachedLocale = locale;

    QString tag = locale;
    QString modifier;
    if (const qsizetype at = tag.indexOf(u'@'); at >= 0) {
        modifier = tag.mid(at + 1);
        tag.truncate(at);
    }
    if (const qsizetype dot = tag.indexOf(u'.'); dot >= 0) {
        tag.truncate(dot); // the encoding is not part of desktop entry keys
    }
    tag.replace(u'-', u'_');
    if (tag.isEmpty() || tag == QLatin1String("C") || tag == QLatin1String("POSIX")) {
        cachedTags = {};
        return cachedTags;
    }

    const QString language = tag.left(2);
    const bool hasCountry = tag.size() > 2;
    QStringList tags;
    if (hasCountry && !modifier.isEmpty()) {
        tags << tag + u'@' + modifier;
    }
    if (hasCountry) {
        tags << tag;
    }
    if (!modifier.isEmpty()) {
        tags << language + u'@' + modifier;
    }
    tags << language;
    tags.removeDuplicates();
    cachedTags = tags;
    return cachedTags;
}

/// Cached per environment value for the same reason as localeTags().
const QStringList &currentDesktops()
{
    static QString cachedEnv;
    static QStringList cachedDesktops;
    const QString env = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    if (env == cachedEnv) {
        return cachedDesktops;
    }
    cachedEnv = env;

    QStringList desktops = env.split(u':', Qt::SkipEmptyParts);
    for (QString &desktop : desktops) {
        desktop = desktop.trimmed();
    }
    desktops.removeAll(QString());
    cachedDesktops = desktops;
    return cachedDesktops;
}

/// `OnlyShowIn` / `NotShowIn` against `$XDG_CURRENT_DESKTOP`. With an unknown desktop the
/// entry is hidden when `OnlyShowIn` is set: the specification forbids showing it anywhere
/// that is not listed, and an unknown environment cannot be proven to be listed.
bool shownOnCurrentDesktop(const QHash<QString, QString> &values)
{
    const QStringList current = currentDesktops();

    const QStringList onlyShowIn = splitList(values.value(QStringLiteral("OnlyShowIn")));
    if (!onlyShowIn.isEmpty()
        && std::none_of(onlyShowIn.cbegin(), onlyShowIn.cend(),
                        [&current](const QString &desktop) { return current.contains(desktop); })) {
        return false;
    }

    const QStringList notShowIn = splitList(values.value(QStringLiteral("NotShowIn")));
    return std::none_of(notShowIn.cbegin(), notShowIn.cend(),
                        [&current](const QString &desktop) { return current.contains(desktop); });
}

/// `TryExec` is a binary name (searched in `$PATH`) or an absolute path. A missing binary
/// means the entry would not launch, so it is dropped.
bool tryExecAvailable(const QHash<QString, QString> &values)
{
    const QString tryExec = unescapeValue(values.value(QStringLiteral("TryExec"))).trimmed();
    if (tryExec.isEmpty()) {
        return true;
    }
    // findExecutable() stats every PATH directory; many entries share one binary, and a
    // scan may call this hundreds of times. Cache per thread (the scan runs on one worker).
    thread_local QHash<QString, bool> cache;
    const auto it = cache.constFind(tryExec);
    if (it != cache.constEnd()) {
        return it.value();
    }
    const bool available = !QStandardPaths::findExecutable(tryExec).isEmpty();
    cache.insert(tryExec, available);
    return available;
}

/// The Exec line without field codes: `%U` or `%f` are not something the user searches for.
QString searchableExec(const QString &execRaw)
{
    static const QRegularExpression fieldCode(QStringLiteral("%[a-zA-Z]"));
    QString exec = execRaw;
    exec.remove(fieldCode);
    exec.replace(QStringLiteral("%%"), QStringLiteral("%"));
    return exec.trimmed();
}

QString localizedValue(const QHash<QString, QString> &values, const QString &key,
                       const QStringList &tags)
{
    for (const QString &tag : tags) {
        const QString localizedKey = key + u'[' + tag + u']';
        if (const auto it = values.constFind(localizedKey); it != values.constEnd()) {
            const QString value = unescapeValue(*it).trimmed();
            if (!value.isEmpty()) {
                return value;
            }
        }
    }
    return unescapeValue(values.value(key)).trimmed();
}

} // namespace

void ensureFoldedFields(DesktopEntry &entry)
{
    if (entry.nameFolded.isEmpty() && !entry.name.isEmpty()) {
        entry.nameFolded = foldText(entry.name);
    }
    if (entry.genericNameFolded.isEmpty() && !entry.genericName.isEmpty()) {
        entry.genericNameFolded = foldText(entry.genericName);
    }
    if (entry.commentFolded.isEmpty() && !entry.comment.isEmpty()) {
        entry.commentFolded = foldText(entry.comment);
    }
    if (entry.keywordsFolded.isEmpty() && !entry.keywords.isEmpty()) {
        entry.keywordsFolded.reserve(entry.keywords.size());
        for (const QString &keyword : entry.keywords) {
            entry.keywordsFolded.append(foldText(keyword));
        }
    }
    if (entry.idFolded.isEmpty() && !entry.id.isEmpty()) {
        entry.idFolded = foldText(QFileInfo(entry.id).completeBaseName());
    }
    if (entry.execFolded.isEmpty() && !entry.execRaw.isEmpty()) {
        entry.execFolded = foldText(searchableExec(entry.execRaw));
    }
    if (entry.categoriesFolded.isEmpty() && !entry.categories.isEmpty()) {
        entry.categoriesFolded.reserve(entry.categories.size());
        for (const QString &category : entry.categories) {
            entry.categoriesFolded.append(foldText(category));
        }
    }
}

void ensureFoldedFields(QVector<DesktopEntry> &entries)
{
    for (DesktopEntry &entry : entries) {
        ensureFoldedFields(entry);
    }
}

QString executableFileName(const QString &execRaw)
{
    qsizetype index = 0;
    const QStringList tokens = QProcess::splitCommand(execRaw);

    // `env VAR=value /path/app` and bare `VAR=value /path/app` both end up at the same binary.
    if (index < tokens.size() && QFileInfo(tokens.at(index)).fileName() == QLatin1String("env")) {
        ++index;
    }
    while (index < tokens.size()) {
        const QString &token = tokens.at(index);
        if (token.startsWith(u'/') || !token.contains(u'=')) {
            break;
        }
        ++index;
    }
    if (index >= tokens.size()) {
        return {};
    }
    return QFileInfo(tokens.at(index)).fileName();
}

QVector<QString> applicationDirectories()
{
    QStringList dirs;
    const QString dataHome = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (!dataHome.isEmpty()) {
        dirs << dataHome + QStringLiteral("/applications");
    }
    for (const QString &dir : QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation)) {
        dirs << dir + QStringLiteral("/applications");
    }
    dirs.removeDuplicates();
    return QVector<QString>(dirs.cbegin(), dirs.cend());
}

DesktopEntry parseDesktopFile(const QString &path, bool *ok)
{
    if (ok) {
        *ok = false;
    }

    QHash<QString, QString> values;
    if (!parseInto(path, &values)) {
        return {};
    }
    if (values.value(QStringLiteral("Type")) != QLatin1String("Application")) {
        return {};
    }
    if (values.value(QStringLiteral("Hidden")) == QLatin1String("true")) {
        return {};
    }
    if (values.value(QStringLiteral("NoDisplay")) == QLatin1String("true")) {
        return {};
    }
    if (!shownOnCurrentDesktop(values)) {
        return {};
    }
    if (!tryExecAvailable(values)) {
        return {};
    }

    const QStringList &tags = localeTags();

    DesktopEntry entry;
    entry.desktopFile = path;
    entry.id = QFileInfo(path).fileName();
    entry.name = localizedValue(values, QStringLiteral("Name"), tags);
    if (entry.name.isEmpty()) {
        entry.name = QFileInfo(path).completeBaseName();
    }
    entry.genericName = localizedValue(values, QStringLiteral("GenericName"), tags);
    entry.comment = localizedValue(values, QStringLiteral("Comment"), tags);
    entry.iconName = values.value(QStringLiteral("Icon")).trimmed();
    entry.execRaw = unescapeValue(values.value(QStringLiteral("Exec"))).trimmed();
    entry.workingDir = unescapeValue(values.value(QStringLiteral("Path"))).trimmed();
    entry.startupWmClass = values.value(QStringLiteral("StartupWMClass")).trimmed();
    entry.keywords = splitList(values.value(QStringLiteral("Keywords")));
    entry.categories = splitList(values.value(QStringLiteral("Categories")));
    entry.terminal = values.value(QStringLiteral("Terminal")) == QLatin1String("true");
    entry.dbusActivatable =
        values.value(QStringLiteral("DBusActivatable")) == QLatin1String("true");

    if (entry.execRaw.isEmpty()) {
        return {};
    }

    ensureFoldedFields(entry);

    if (ok) {
        *ok = true;
    }
    return entry;
}

DesktopScan scanDesktopEntries()
{
    DesktopScan scan;
    QSet<QString> seen;
    QSet<QString> seenPrograms;

    for (const QString &directory : applicationDirectories()) {
        QDirIterator it(directory, {QStringLiteral("*.desktop")}, QDir::Files,
                        QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            ++scan.filesRead;

            bool ok = false;
            DesktopEntry entry = parseDesktopFile(path, &ok);
            if (!ok) {
                ++scan.filesSkipped;
                continue;
            }
            if (seen.contains(entry.id)) {
                ++scan.filesSkipped;
                continue;
            }
            seen.insert(entry.id);

            // Two entries for the same program (e.g. a hand-written and a generated
            // shortcut to one AppImage) would otherwise show up twice in the list.
            const QString binary = executableFileName(entry.execRaw);
            if (!binary.isEmpty()) {
                // nameFolded was built during parsing; folding again here is wasted work.
                const QString programKey = entry.nameFolded + u'\n' + binary;
                if (seenPrograms.contains(programKey)) {
                    ++scan.filesSkipped;
                    continue;
                }
                seenPrograms.insert(programKey);
            }

            scan.entries.push_back(std::move(entry));
        }
    }

    std::sort(scan.entries.begin(), scan.entries.end(), [](const DesktopEntry &a, const DesktopEntry &b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });
    return scan;
}

QStringList expandExec(const DesktopEntry &entry)
{
    static const QRegularExpression dropCodes(QStringLiteral("%[fFuUdDnNvmi]"));

    QStringList out;
    const QStringList tokens = QProcess::splitCommand(entry.execRaw);
    out.reserve(tokens.size());

    for (QString token : tokens) {
        token.remove(dropCodes);
        token.replace(QStringLiteral("%%"), QStringLiteral("%"));
        token.replace(QStringLiteral("%c"), entry.name);
        token.replace(QStringLiteral("%k"), entry.desktopFile);
        if (!token.isEmpty()) {
            out.append(token);
        }
    }
    return out;
}

QStringList launchCommand(const DesktopEntry &entry)
{
    QStringList command = expandExec(entry);
    if (entry.terminal && !command.isEmpty()) {
        const QString terminal = qEnvironmentVariable("KESTREL_TERMINAL", QStringLiteral("konsole"));
        command.prepend(QStringLiteral("-e"));
        command.prepend(terminal);
    }
    return command;
}

} // namespace kestrel
