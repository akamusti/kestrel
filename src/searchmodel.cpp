#include "searchmodel.h"

#include "desktopentry.h"
#include "launcher.h"
#include "ranker.h"

#include <QClipboard>
#include <QFileInfo>
#include <QProcess>
#include <QDateTime>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QSettings>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>

namespace kestrel {
namespace {

constexpr int kEmptyQueryLimit = 8;
constexpr int kResultLimit = 60;
constexpr int kWebFallbackDelayMs = 150;

// Score weights per field, mirroring Raycast's emphasis on title over metadata.
constexpr int kTitleWeight = 10;
constexpr int kKeywordWeight = 5;
constexpr int kFileNameWeight = 4;
constexpr int kGenericNameWeight = 3;
constexpr int kExecWeight = 3;
constexpr int kCommentWeight = 1;
constexpr int kCategoryWeight = 1;

constexpr auto kDefaultWebSearch = "https://www.google.com/search?q=%1";

enum Section { SuggestionsSection = 0, ResultsSection = 1 };

struct Scored
{
    int entryIndex = -1;
    int score = kNoMatch;
    double frecency = 1.0;
    int termTier = 0;
    int aliasTier = 0; // 0 = none, 1 = prefix, 2 = exact
    bool exactTitle = false;
    bool prefixTitle = false;
    int typePriority = 5;
};

QVariantMap makeAction(const QString &id, const QString &title, const QString &shortcut = {})
{
    QVariantMap action;
    action.insert(QStringLiteral("id"), id);
    action.insert(QStringLiteral("title"), title);
    action.insert(QStringLiteral("shortcut"), shortcut);
    return action;
}

/// Flattens multi-line clipboard text into a single-line preview.
QString clipboardPreview(const QString &text, int limit)
{
    const QString flat = text.simplified();
    return flat.left(limit);
}

/// Styled-text name with matched runs wrapped in <b>. Built in C++ so QML only paints it.
QString highlightedName(const QString &name, const QString &query)
{
    const auto ranges = fuzzyMatchRanges(name, query);
    if (ranges.isEmpty()) {
        return name.toHtmlEscaped();
    }

    QString html;
    html.reserve(name.size() + 16 * ranges.size());
    qsizetype pos = 0;
    for (const auto &range : ranges) {
        html += name.mid(pos, range.first - pos).toHtmlEscaped();
        html += QStringLiteral("<b>");
        html += name.mid(range.first, range.second).toHtmlEscaped();
        html += QStringLiteral("</b>");
        pos = range.first + range.second;
    }
    html += name.mid(pos).toHtmlEscaped();
    return html;
}

} // namespace

SearchModel::SearchModel(QObject *parent)
    : QAbstractListModel(parent)
    , m_usage(new UsageStore(this))
    , m_krunnerClient(new KRunnerClient(this))
    , m_fileSearch(new FileSearchClient(this))
    , m_clipboardStore(new ClipboardStore(this))
{
    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("Kestrel"), QStringLiteral("kestrel"));
    m_webSearchTemplate =
        settings.value(QStringLiteral("web/searchUrl"), QString::fromLatin1(kDefaultWebSearch))
            .toString();
    m_theme = settings.value(QStringLiteral("ui/theme"), QStringLiteral("dark")).toString();
    if (!m_webSearchTemplate.contains(QStringLiteral("%1"))) {
        m_webSearchTemplate = QString::fromLatin1(kDefaultWebSearch);
    }

    connect(m_krunnerClient, &KRunnerClient::matchesReady, this,
            &SearchModel::appendKRunnerMatches);
    connect(m_fileSearch, &FileSearchClient::resultsReady, this,
            &SearchModel::appendFileMatches);

    // Give local and KRunner sources a beat to answer before offering the web fallback,
    // so the row does not flash for queries that do have local results.
    m_webFallbackTimer.setSingleShot(true);
    m_webFallbackTimer.setInterval(kWebFallbackDelayMs);
    connect(&m_webFallbackTimer, &QTimer::timeout, this, &SearchModel::showWebFallback);
}

void SearchModel::setIndex(AppIndex *indexed)
{
    if (m_index == indexed) {
        return;
    }
    if (m_index) {
        disconnect(m_index, nullptr, this, nullptr);
    }
    m_index = indexed;
    if (m_index) {
        connect(m_index, &AppIndex::ready, this, [this] {
            m_entries = m_index->entries();
            ensureFoldedFields(m_entries);
            rebuild();
        });
        m_entries = m_index->entries();
        ensureFoldedFields(m_entries);
    } else {
        m_entries.clear();
    }
    rebuild();
    emit indexChanged();
}

void SearchModel::setQuery(const QString &query)
{
    if (m_query == query) {
        return;
    }
    const QString previous = m_query;
    m_query = query;
    m_krunnerMatches.clear();
    m_fileMatches.clear();
    m_fileNames.clear();
    m_clipboardMatches.clear();
    m_clipboardPreviews.clear();
    emit queryChanged();
    rebuild(canFilterIncrementally(previous, query));
    m_krunnerClient->search(query);
    m_fileSearch->search(query);
}

void SearchModel::setFilter(Filter filter)
{
    if (m_filter == filter) {
        return;
    }
    m_filter = filter;
    rebuild();
    emit filterChanged();
}

QString SearchModel::filterLabel() const
{
    switch (m_filter) {
    case Filter::All:
        return tr("All");
    case Filter::Applications:
        return tr("Applications");
    case Filter::KRunner:
        return tr("KRunner");
    case Filter::Calculator:
        return tr("Calculator");
    }
    return {};
}

void SearchModel::nextFilter()
{
    switch (m_filter) {
    case Filter::All:
        setFilter(Filter::Applications);
        break;
    case Filter::Applications:
        setFilter(Filter::KRunner);
        break;
    case Filter::KRunner:
        setFilter(Filter::Calculator);
        break;
    case Filter::Calculator:
        setFilter(Filter::All);
        break;
    }
}

void SearchModel::setWebSearchUrl(const QString &url)
{
    QString template_ = url.trimmed();
    if (!template_.contains(QStringLiteral("%1"))) {
        template_ = QString::fromLatin1(kDefaultWebSearch);
    }
    if (template_ == m_webSearchTemplate) {
        return;
    }
    m_webSearchTemplate = template_;

    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("Kestrel"), QStringLiteral("kestrel"));
    settings.setValue(QStringLiteral("web/searchUrl"), m_webSearchTemplate);

    emit webSearchUrlChanged();
}

void SearchModel::setTheme(const QString &theme)
{
    const QString normalized = theme.trimmed().toLower();
    static const QStringList known{
        QStringLiteral("dark"),        QStringLiteral("light"),
        QStringLiteral("breeze-dark"), QStringLiteral("breeze-light"),
        QStringLiteral("nord"),        QStringLiteral("dracula"),
        QStringLiteral("solarized"),
    };
    const QString value = known.contains(normalized) ? normalized : QStringLiteral("dark");
    if (value == m_theme) {
        return;
    }
    m_theme = value;

    QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                       QStringLiteral("Kestrel"), QStringLiteral("kestrel"));
    settings.setValue(QStringLiteral("ui/theme"), m_theme);

    emit themeChanged();
}

int SearchModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid()) {
        return 0;
    }
    return static_cast<int>(m_results.size());
}

QHash<int, QByteArray> SearchModel::roleNames() const
{
    return {
        {IdRole, QByteArrayLiteral("appId")},
        {NameRole, QByteArrayLiteral("name")},
        {SubtitleRole, QByteArrayLiteral("subtitle")},
        {IconRole, QByteArrayLiteral("iconName")},
        {SectionRole, QByteArrayLiteral("section")},
        {KindRole, QByteArrayLiteral("kind")},
        {TerminalRole, QByteArrayLiteral("isTerminal")},
        {SourceRole, QByteArrayLiteral("source")},
        {HighlightedNameRole, QByteArrayLiteral("highlightedName")},
    };
}

QVariant SearchModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_results.size()) {
        return {};
    }
    const Result &result = m_results.at(index.row());

    if (result.kind == ResultKind::Calculator) {
        switch (role) {
        case IdRole:
            return QStringLiteral("calculator/") + m_query.trimmed();
        case NameRole:
            return m_calculator.title;
        case SubtitleRole:
            return m_calculator.subtitle;
        case IconRole:
            return QStringLiteral("accessories-calculator");
        case SectionRole:
            return QStringLiteral("calculator");
        case KindRole:
            return QStringLiteral("Calculator");
        case TerminalRole:
            return false;
        case SourceRole:
            return QStringLiteral("calculator");
        default:
            return {};
        }
    }

    if (result.kind == ResultKind::Web) {
        switch (role) {
        case IdRole:
            return result.auxSubtitle;
        case NameRole:
            return result.auxName;
        case SubtitleRole:
            return result.auxSubtitle;
        case IconRole:
            return QStringLiteral("system-search");
        case SectionRole:
            return QStringLiteral("web");
        case KindRole:
            return QStringLiteral("Web");
        case TerminalRole:
            return false;
        case SourceRole:
            return QStringLiteral("web");
        default:
            return {};
        }
    }

    if (result.kind == ResultKind::Runner) {
        if (result.runnerIndex < 0 || result.runnerIndex >= m_krunnerMatches.size()) {
            return {};
        }
        const KRunnerMatch &match = m_krunnerMatches.at(result.runnerIndex);
        switch (role) {
        case IdRole:
            return match.service + QLatin1Char('/') + match.id;
        case NameRole:
            return match.text;
        case SubtitleRole:
            return match.subtitle.isEmpty() ? match.category : match.subtitle;
        case IconRole:
            return match.iconName.isEmpty() ? QStringLiteral("system-search") : match.iconName;
        case SectionRole:
            return QStringLiteral("krunner");
        case KindRole:
            return QStringLiteral("KRunner");
        case TerminalRole:
            return false;
        case SourceRole:
            return QStringLiteral("krunner");
        default:
            return {};
        }
    }

    if (result.kind == ResultKind::File) {
        if (result.fileIndex < 0 || result.fileIndex >= m_fileMatches.size()) {
            return {};
        }
        const QString &path = m_fileMatches.at(result.fileIndex);
        switch (role) {
        case IdRole:
            return path;
        case NameRole:
            return result.fileIndex < m_fileNames.size() ? m_fileNames.at(result.fileIndex)
                                                          : QFileInfo(path).fileName();
        case SubtitleRole:
            return path;
        case IconRole:
            return QStringLiteral("text-x-generic");
        case SectionRole:
            return QStringLiteral("files");
        case KindRole:
            return QStringLiteral("File");
        case TerminalRole:
            return false;
        case SourceRole:
            return QStringLiteral("file");
        default:
            return {};
        }
    }

    if (result.kind == ResultKind::Clipboard) {
        if (result.clipboardIndex < 0 || result.clipboardIndex >= m_clipboardMatches.size()) {
            return {};
        }
        switch (role) {
        case IdRole:
            return QStringLiteral("clipboard/") + QString::number(result.clipboardIndex);
        case NameRole:
            return result.clipboardIndex < m_clipboardPreviews.size()
                ? m_clipboardPreviews.at(result.clipboardIndex).first
                : clipboardPreview(m_clipboardMatches.at(result.clipboardIndex), 80);
        case SubtitleRole:
            return result.clipboardIndex < m_clipboardPreviews.size()
                ? m_clipboardPreviews.at(result.clipboardIndex).second
                : clipboardPreview(m_clipboardMatches.at(result.clipboardIndex), 160);
        case IconRole:
            return QStringLiteral("edit-paste");
        case SectionRole:
            return QStringLiteral("clipboard");
        case KindRole:
            return QStringLiteral("Clipboard");
        case TerminalRole:
            return false;
        case SourceRole:
            return QStringLiteral("clipboard");
        default:
            return {};
        }
    }

    if (result.entryIndex < 0 || result.entryIndex >= m_entries.size()) {
        return {};
    }
    const DesktopEntry &entry = m_entries.at(result.entryIndex);

    switch (role) {
    case IdRole:
        return entry.id;
    case NameRole:
        return entry.name;
    case HighlightedNameRole:
        return result.highlightedName;
    case SubtitleRole:
        return entry.comment.isEmpty() ? entry.genericName : entry.comment;
    case IconRole:
        return entry.iconName.isEmpty() ? QStringLiteral("application-x-executable") : entry.iconName;
    case SectionRole:
        return result.section == SuggestionsSection ? QStringLiteral("suggestions")
                                                    : QStringLiteral("results");
    case KindRole:
        return entry.terminal ? QStringLiteral("Terminal") : QStringLiteral("Application");
    case TerminalRole:
        return entry.terminal;
    case SourceRole:
        return QStringLiteral("application");
    default:
        return {};
    }
}

QString SearchModel::nameAt(int row) const
{
    if (row < 0 || row >= m_results.size()) {
        return {};
    }
    const Result &result = m_results.at(row);
    switch (result.kind) {
    case ResultKind::Calculator:
        return m_calculator.title;
    case ResultKind::Web:
        return result.auxName;
    case ResultKind::Runner:
        if (result.runnerIndex < 0 || result.runnerIndex >= m_krunnerMatches.size()) {
            return {};
        }
        return m_krunnerMatches.at(result.runnerIndex).text;
    case ResultKind::File:
        if (result.fileIndex < 0 || result.fileIndex >= m_fileMatches.size()) {
            return {};
        }
        return result.fileIndex < m_fileNames.size()
            ? m_fileNames.at(result.fileIndex)
            : QFileInfo(m_fileMatches.at(result.fileIndex)).fileName();
    case ResultKind::Clipboard:
        if (result.clipboardIndex < 0 || result.clipboardIndex >= m_clipboardMatches.size()) {
            return {};
        }
        return result.clipboardIndex < m_clipboardPreviews.size()
            ? m_clipboardPreviews.at(result.clipboardIndex).first
            : clipboardPreview(m_clipboardMatches.at(result.clipboardIndex), 80);
    case ResultKind::Entry:
        break;
    }
    if (result.entryIndex < 0 || result.entryIndex >= m_entries.size()) {
        return {};
    }
    return m_entries.at(result.entryIndex).name;
}

QString SearchModel::sourceAt(int row) const
{
    if (row < 0 || row >= m_results.size()) {
        return {};
    }
    switch (m_results.at(row).kind) {
    case ResultKind::Calculator:
        return QStringLiteral("calculator");
    case ResultKind::Web:
        return QStringLiteral("web");
    case ResultKind::Runner:
        return QStringLiteral("krunner");
    case ResultKind::File:
        return QStringLiteral("file");
    case ResultKind::Clipboard:
        return QStringLiteral("clipboard");
    case ResultKind::Entry:
        break;
    }
    return QStringLiteral("application");
}

QVariantList SearchModel::actionsAt(int row) const
{
    QVariantList actions;
    if (row < 0 || row >= m_results.size()) {
        return actions;
    }

    const Result &result = m_results.at(row);
    switch (result.kind) {
    case ResultKind::Calculator:
        actions.append(makeAction(QStringLiteral("copy-result"), tr("Copy Result"),
                                  QStringLiteral("↵")));
        break;
    case ResultKind::Web:
        actions.append(makeAction(QStringLiteral("open"), tr("Search the Web"),
                                  QStringLiteral("↵")));
        actions.append(makeAction(QStringLiteral("copy-url"), tr("Copy URL")));
        break;
    case ResultKind::Runner:
        actions.append(makeAction(QStringLiteral("open"), tr("Run"), QStringLiteral("↵")));
        actions.append(makeAction(QStringLiteral("copy-name"), tr("Copy Name"),
                                  QStringLiteral("Ctrl+Shift+C")));
        actions.append(makeAction(QStringLiteral("copy-id"), tr("Copy Identifier")));
        break;
    case ResultKind::File:
        actions.append(makeAction(QStringLiteral("open"), tr("Open"), QStringLiteral("↵")));
        actions.append(makeAction(QStringLiteral("copy-path"), tr("Copy Path")));
        break;
    case ResultKind::Clipboard:
        actions.append(makeAction(QStringLiteral("copy-result"), tr("Copy to Clipboard"),
                                  QStringLiteral("↵")));
        break;
    case ResultKind::Entry:
        actions.append(makeAction(QStringLiteral("open"), tr("Open"), QStringLiteral("↵")));
        actions.append(makeAction(QStringLiteral("copy-name"), tr("Copy Name"),
                                  QStringLiteral("Ctrl+Shift+C")));
        actions.append(makeAction(QStringLiteral("copy-id"), tr("Copy Desktop ID")));
        actions.append(makeAction(QStringLiteral("copy-exec"), tr("Copy Command")));
        actions.append(makeAction(QStringLiteral("open-desktop-file"),
                                  tr("Open Desktop File")));
        break;
    }
    return actions;
}

bool SearchModel::runAction(int row, const QString &actionId)
{
    if (row < 0 || row >= m_results.size()) {
        return false;
    }
    const Result &result = m_results.at(row);
    if (actionId == QLatin1String("open")) {
        return launch(row);
    }
    if (actionId == QLatin1String("copy-name")) {
        return copyToClipboard(nameAt(row));
    }

    switch (result.kind) {
    case ResultKind::Calculator:
        return actionId == QLatin1String("copy-result") && copyToClipboard(m_calculator.value);

    case ResultKind::Web:
        return actionId == QLatin1String("copy-url")
            && copyToClipboard(webSearchUrl(m_query));

    case ResultKind::Runner: {
        if (result.runnerIndex < 0 || result.runnerIndex >= m_krunnerMatches.size()) {
            return false;
        }
        const KRunnerMatch &match = m_krunnerMatches.at(result.runnerIndex);
        if (actionId == QLatin1String("copy-id")) {
            return copyToClipboard(match.service + QLatin1Char('/') + match.id);
        }
        return false;
    }

    case ResultKind::File: {
        if (result.fileIndex < 0 || result.fileIndex >= m_fileMatches.size()) {
            return false;
        }
        const QString path = m_fileMatches.at(result.fileIndex);
        if (actionId == QLatin1String("copy-path")) {
            return copyToClipboard(path);
        }
        return false;
    }

    case ResultKind::Clipboard: {
        if (result.clipboardIndex < 0 || result.clipboardIndex >= m_clipboardMatches.size()) {
            return false;
        }
        if (actionId == QLatin1String("copy-result")) {
            return copyToClipboard(m_clipboardMatches.at(result.clipboardIndex));
        }
        return false;
    }

    case ResultKind::Entry:
        break;
    }

    if (result.entryIndex < 0 || result.entryIndex >= m_entries.size()) {
        return false;
    }
    const DesktopEntry &entry = m_entries.at(result.entryIndex);
    if (actionId == QLatin1String("copy-id")) {
        return copyToClipboard(entry.id);
    }
    if (actionId == QLatin1String("copy-exec")) {
        return copyToClipboard(launchCommand(entry).join(u' '));
    }
    if (actionId == QLatin1String("open-desktop-file")) {
        return QDesktopServices::openUrl(QUrl::fromLocalFile(entry.desktopFile));
    }
    return false;
}

bool SearchModel::launch(int row)
{
    if (row < 0 || row >= m_results.size()) {
        return false;
    }
    const Result &result = m_results.at(row);

    switch (result.kind) {
    case ResultKind::Calculator:
        return copyToClipboard(m_calculator.value);

    case ResultKind::Web: {
        const QString url = webSearchUrl(m_query);
        if (QDesktopServices::openUrl(QUrl(url))) {
            return true;
        }
        // openUrl goes through the desktop portal where available, and that path can
        // refuse the request (no app-id, portal timeout) even though a perfectly good
        // default browser is configured. xdg-open resolves the same default browser,
        // so it is the reliable fallback for "search the web".
        return QProcess::startDetached(QStringLiteral("xdg-open"), {url});
    }

    case ResultKind::Runner: {
        if (result.runnerIndex < 0 || result.runnerIndex >= m_krunnerMatches.size()) {
            return false;
        }
        m_krunnerClient->run(m_krunnerMatches.at(result.runnerIndex));
        return true;
    }

    case ResultKind::File: {
        if (result.fileIndex < 0 || result.fileIndex >= m_fileMatches.size()) {
            return false;
        }
        return QDesktopServices::openUrl(QUrl::fromLocalFile(m_fileMatches.at(result.fileIndex)));
    }

    case ResultKind::Clipboard: {
        if (result.clipboardIndex < 0 || result.clipboardIndex >= m_clipboardMatches.size()) {
            return false;
        }
        return copyToClipboard(m_clipboardMatches.at(result.clipboardIndex));
    }

    case ResultKind::Entry:
        break;
    }

    if (result.entryIndex < 0 || result.entryIndex >= m_entries.size()) {
        return false;
    }

    const DesktopEntry &entry = m_entries.at(result.entryIndex);
    if (!kestrel::launch(entry)) {
        return false;
    }

    m_usage->recordLaunch(entry.id, m_query, QDateTime::currentSecsSinceEpoch());
    emit launched(entry.id);
    return true;
}

void SearchModel::rebuild(bool incremental)
{
    m_webFallbackTimer.stop();
    QVector<Result> results;

    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString query = m_query.trimmed();
    const QString foldedQuery = foldText(query);

    const bool showApplications = m_filter == Filter::All || m_filter == Filter::Applications;
    const bool showCalculator = m_filter == Filter::All || m_filter == Filter::Calculator;
    const bool showRunner = m_filter == Filter::All || m_filter == Filter::KRunner;

    if (query.isEmpty()) {
        if (showApplications) {
            QVector<Result> all;
            all.reserve(m_entries.size());
            for (int i = 0; i < m_entries.size(); ++i) {
                Result result;
                result.entryIndex = i;
                result.frecency = m_usage->frecency(m_entries.at(i).id, now);
                result.section = SuggestionsSection;
                all.append(result);
            }
            // Entries arrive sorted by (locale-aware) name from the background scan, so the
            // entry index is the name order. Tie-breaking on it avoids a localeAwareCompare
            // (ICU collation) per comparison on the keystroke path.
            std::stable_sort(all.begin(), all.end(), [](const Result &a, const Result &b) {
                if (a.frecency != b.frecency) {
                    return a.frecency > b.frecency;
                }
                return a.entryIndex < b.entryIndex;
            });
            results = all.mid(0, kEmptyQueryLimit);
        }

        // Clipboard history is available even without a query.
        m_clipboardMatches.clear();
        const QStringList &history = m_clipboardStore->items();
        for (int i = 0; i < history.size() && i < 5; ++i) {
            m_clipboardMatches.append(history.at(i));
        }
        buildClipboardPreviews();
        appendClipboardRows(results);

        m_applicationCandidates.clear();
        applyResults(std::move(results));
        return;
    }

    m_calculator = evaluateCalculator(query);

    QVector<Scored> scored;
    scored.reserve(m_entries.size());

    // Field text is already case-folded by the index scan; do not allocate a folded copy here.
    const auto fieldScore = [&foldedQuery, &query](const QString &foldedText, int weight) {
        if (foldedText.isEmpty()) {
            return kNoMatch;
        }
        int skipped = 0;
        const int raw = fuzzyScore(foldedText, foldedQuery, &skipped);
        if (raw == kNoMatch) {
            return kNoMatch;
        }
        if (!passesThreshold(raw, static_cast<int>(query.size()), skipped, Sensitivity::Medium)) {
            return kNoMatch;
        }
        return raw * weight;
    };

    if (showApplications) {
        // Adding one character cannot turn a non-match into a match (canFilterIncrementally
        // rules out separator skipping), so only the previous candidates need re-scoring.
        const bool reuseCandidates = incremental && !m_applicationCandidates.isEmpty();
        scored.reserve(reuseCandidates ? m_applicationCandidates.size() : m_entries.size());

        const auto scoreEntry = [&](int i) {
            const DesktopEntry &entry = m_entries.at(i);
            // Borrowed pointer: no Entry copy (with its terms list) per entry per keystroke.
            const UsageStore::Entry *usage = m_usage->findEntry(entry.id);

            Scored item;
            item.entryIndex = i;

            item.exactTitle = entry.nameFolded == foldedQuery;
            item.prefixTitle = !item.exactTitle && entry.nameFolded.startsWith(foldedQuery);

            const QString &foldedAlias = m_usage->aliasFolded(entry.id);
            if (!foldedAlias.isEmpty()) {
                if (foldedAlias == foldedQuery) {
                    item.aliasTier = 2;
                } else if (foldedAlias.startsWith(foldedQuery)) {
                    item.aliasTier = 1;
                }
            }

            if (usage) {
                for (const QString &term : usage->terms) {
                    item.termTier =
                        std::max(item.termTier, searchTermTierFolded(foldText(term), foldedQuery));
                }
            }

            // Fields scored in descending weight order. A perfect raw score is 10000, so
            // once `best` reaches weight*10000 for every remaining field they cannot win
            // and are skipped entirely. An exact title match is that case for weight 10.
            constexpr int kPerfectRaw = 10000;
            int best = kNoMatch;
            const auto consider = [&](const QString &foldedText, int weight) {
                if (weight * kPerfectRaw <= best) {
                    return;
                }
                best = std::max(best, fieldScore(foldedText, weight));
            };
            const auto considerList = [&](const QStringList &foldedItems, int weight) {
                for (const QString &foldedItem : foldedItems) {
                    consider(foldedItem, weight);
                    if (best == weight * kPerfectRaw) {
                        break;
                    }
                }
            };

            if (item.exactTitle) {
                best = kPerfectRaw * kTitleWeight;
            } else {
                consider(entry.nameFolded, kTitleWeight);
                considerList(entry.keywordsFolded, kKeywordWeight);
                consider(entry.idFolded, kFileNameWeight);
                consider(entry.genericNameFolded, kGenericNameWeight);
                consider(entry.execFolded, kExecWeight);
                consider(entry.commentFolded, kCommentWeight);
                considerList(entry.categoriesFolded, kCategoryWeight);
            }
            item.score = best;

            const bool matched = item.aliasTier > 0 || item.termTier > 0 || item.exactTitle
                || item.prefixTitle || item.score != kNoMatch;
            if (matched) {
                // exp() only for rows that survived; most entries have no usage at all.
                item.frecency = usage ? frecencyScore(usage->anchor, now) : 1.0;
                scored.append(item);
            }
        };

        if (reuseCandidates) {
            for (const int index : m_applicationCandidates) {
                scoreEntry(index);
            }
        } else {
            for (int i = 0; i < m_entries.size(); ++i) {
                scoreEntry(i);
            }
        }
    }

    std::stable_sort(scored.begin(), scored.end(), [this](const Scored &a, const Scored &b) {
        // 1. exact alias
        const bool aExactAlias = a.aliasTier == 2;
        const bool bExactAlias = b.aliasTier == 2;
        if (aExactAlias != bExactAlias) {
            return aExactAlias;
        }

        // 2. exact learned search term
        const bool aExactTerm = a.termTier == 3;
        const bool bExactTerm = b.termTier == 3;
        if (aExactTerm != bExactTerm) {
            return aExactTerm;
        }
        if (aExactTerm && a.frecency != b.frecency) {
            return a.frecency > b.frecency;
        }

        // 3. exact title
        if (a.exactTitle != b.exactTitle) {
            return a.exactTitle;
        }
        if (a.exactTitle && a.frecency != b.frecency) {
            return a.frecency > b.frecency;
        }

        // 4. prefix: alias, then title, then learned term
        const bool aAliasPrefix = a.aliasTier == 1;
        const bool bAliasPrefix = b.aliasTier == 1;
        if (aAliasPrefix != bAliasPrefix) {
            return aAliasPrefix;
        }
        if (a.prefixTitle != b.prefixTitle) {
            return a.prefixTitle;
        }
        const bool aTermPrefix = a.termTier == 2;
        const bool bTermPrefix = b.termTier == 2;
        if (aTermPrefix != bTermPrefix) {
            return aTermPrefix;
        }

        // 5. overbounds (1-3 extra characters) beats no term match
        if (a.termTier != b.termTier) {
            return a.termTier > b.termTier;
        }

        // 6. match quality
        if (a.score != b.score) {
            return a.score > b.score;
        }

        // 7. frecency
        if (a.frecency != b.frecency) {
            return a.frecency > b.frecency;
        }

        // 8. type priority (applications all tie today; kept for later sources)
        if (a.typePriority != b.typePriority) {
            return a.typePriority > b.typePriority;
        }

        // 9. title order: entries arrive sorted by (locale-aware) name from the scan, so
        // the entry index encodes it without collating strings on every comparison.
        return a.entryIndex < b.entryIndex;
    });

    m_applicationCandidates.clear();
    if (showApplications) {
        m_applicationCandidates.reserve(scored.size());
        for (const Scored &item : scored) {
            m_applicationCandidates.append(item.entryIndex);
        }
    }

    if (showCalculator && m_calculator.isValid()) {
        Result result;
        result.kind = ResultKind::Calculator;
        result.section = ResultsSection;
        results.append(result);
    }

    if (showApplications) {
        results.reserve(results.size() + std::min<qsizetype>(scored.size(), kResultLimit)
                        + (showRunner ? m_krunnerMatches.size() : 0) + 1);
        for (int i = 0; i < scored.size() && i < kResultLimit; ++i) {
            Result result;
            result.entryIndex = scored.at(i).entryIndex;
            result.score = scored.at(i).score;
            result.frecency = scored.at(i).frecency;
            result.section = ResultsSection;
            result.highlightedName = highlightedName(m_entries.at(result.entryIndex).name, query);
            results.append(result);
        }
    }

    if (showRunner) {
        appendRunnerRows(results);
    }

    // Clipboard history: fuzzy-match the stored items against the query. fuzzyScore folds
    // internally, so no folded copies are allocated here; matching is capped to the first
    // 512 characters so a huge clipboard text cannot stall a keystroke.
    m_clipboardMatches.clear();
    const QStringList &history = m_clipboardStore->items();
    for (const QString &item : history) {
        if (m_clipboardMatches.size() >= 20) {
            break;
        }
        const QString head = item.size() > 512 ? item.left(512) : item;
        if (fuzzyScore(head, query) != kNoMatch) {
            m_clipboardMatches.append(item);
        }
    }
    buildClipboardPreviews();
    appendClipboardRows(results);

    // File search results already collected for this query.
    appendFileRows(results);

    // The web fallback is the last resort: no local result and the index has finished loading.
    if (m_filter == Filter::All && results.isEmpty()
        && !(m_index && m_index->isLoading())) {
        scheduleWebFallback();
    }

    applyResults(std::move(results));
}

void SearchModel::applyResults(QVector<Result> &&results)
{
    const auto sameRow = [](const Result &a, const Result &b) {
        return a.kind == b.kind && a.entryIndex == b.entryIndex
            && a.runnerIndex == b.runnerIndex && a.fileIndex == b.fileIndex
            && a.clipboardIndex == b.clipboardIndex && a.section == b.section
            && a.highlightedName == b.highlightedName && a.auxName == b.auxName
            && a.auxSubtitle == b.auxSubtitle;
    };

    const qsizetype oldCount = m_results.size();
    const qsizetype newCount = results.size();

    // Replace only the changed span; stable prefix and suffix rows keep their identities.
    qsizetype first = 0;
    while (first < qMin(oldCount, newCount) && sameRow(m_results.at(first), results.at(first))) {
        ++first;
    }
    qsizetype oldLast = oldCount;
    qsizetype newLast = newCount;
    while (oldLast > first && newLast > first
           && sameRow(m_results.at(oldLast - 1), results.at(newLast - 1))) {
        --oldLast;
        --newLast;
    }

    if (oldLast > first) {
        beginRemoveRows(QModelIndex(), first, oldLast - 1);
        m_results.remove(first, oldLast - first);
        endRemoveRows();
    }
    if (newLast > first) {
        beginInsertRows(QModelIndex(), first, newLast - 1);
        for (qsizetype i = first; i < newLast; ++i) {
            m_results.insert(i, results.at(i));
        }
        endInsertRows();
    }
    emit countChanged();
}

void SearchModel::scheduleWebFallback()
{
    if (m_query.trimmed().isEmpty()) {
        return;
    }
    m_webFallbackTimer.start();
}

void SearchModel::showWebFallback()
{
    if (m_filter != Filter::All || m_query.trimmed().isEmpty() || !m_results.isEmpty()) {
        return;
    }
    if (m_index && m_index->isLoading()) {
        return;
    }

    const int row = static_cast<int>(m_results.size());
    beginInsertRows(QModelIndex(), row, row);
    Result result;
    result.kind = ResultKind::Web;
    result.section = ResultsSection;
    // Resolve the translated name and encoded URL once; data() then just returns them.
    result.auxName = tr("Search the web for “%1”").arg(m_query.trimmed());
    result.auxSubtitle = webSearchUrl(m_query);
    m_results.append(result);
    endInsertRows();
    emit countChanged();
}

void SearchModel::appendRunnerRows(QVector<Result> &results)
{
    results.reserve(results.size() + m_krunnerMatches.size());
    for (int i = 0; i < m_krunnerMatches.size(); ++i) {
        Result result;
        result.kind = ResultKind::Runner;
        result.runnerIndex = i;
        result.section = ResultsSection;
        results.append(result);
    }
}

void SearchModel::appendFileRows(QVector<Result> &results)
{
    if (m_fileMatches.isEmpty()) {
        return;
    }
    results.reserve(results.size() + m_fileMatches.size());
    for (int i = 0; i < m_fileMatches.size(); ++i) {
        Result result;
        result.kind = ResultKind::File;
        result.fileIndex = i;
        result.section = ResultsSection;
        results.append(result);
    }
}

void SearchModel::buildClipboardPreviews()
{
    m_clipboardPreviews.clear();
    m_clipboardPreviews.reserve(m_clipboardMatches.size());
    for (const QString &item : std::as_const(m_clipboardMatches)) {
        m_clipboardPreviews.append({clipboardPreview(item, 80), clipboardPreview(item, 160)});
    }
}

void SearchModel::appendClipboardRows(QVector<Result> &results)
{
    results.reserve(results.size() + m_clipboardMatches.size());
    for (int i = 0; i < m_clipboardMatches.size(); ++i) {
        Result result;
        result.kind = ResultKind::Clipboard;
        result.clipboardIndex = i;
        result.section = ResultsSection;
        results.append(result);
    }
}

void SearchModel::appendFileMatches(const QString &query, const QStringList &paths)
{
    if (query != m_query.trimmed() || query.isEmpty() || paths.isEmpty()) {
        return;
    }

    m_fileMatches = paths;
    m_fileNames.clear();
    m_fileNames.reserve(paths.size());
    for (const QString &path : paths) {
        m_fileNames.append(QFileInfo(path).fileName());
    }
    if (!m_results.isEmpty() && m_results.constLast().kind == ResultKind::Web) {
        const int row = static_cast<int>(m_results.size()) - 1;
        beginRemoveRows(QModelIndex(), row, row);
        m_results.removeLast();
        endRemoveRows();
    }

    const int first = static_cast<int>(m_results.size());
    beginInsertRows(QModelIndex(), first, first + paths.size() - 1);
    for (int i = 0; i < paths.size(); ++i) {
        Result result;
        result.kind = ResultKind::File;
        result.fileIndex = i;
        result.section = ResultsSection;
        m_results.append(result);
    }
    endInsertRows();
    emit countChanged();
}

void SearchModel::appendKRunnerMatches(const QString &query,
                                       const QVector<KRunnerMatch> &matches)
{
    if (query != m_query.trimmed() || query.isEmpty() || matches.isEmpty()) {
        return;
    }

    m_krunnerMatches = matches;
    m_webFallbackTimer.stop();
    if (m_filter != Filter::All && m_filter != Filter::KRunner) {
        return;
    }

    // KRunner just delivered local results, so the web fallback is no longer the last resort.
    if (!m_results.isEmpty() && m_results.constLast().kind == ResultKind::Web) {
        const int row = static_cast<int>(m_results.size()) - 1;
        beginRemoveRows(QModelIndex(), row, row);
        m_results.removeLast();
        endRemoveRows();
    }

    const int first = static_cast<int>(m_results.size());
    beginInsertRows(QModelIndex(), first, first + matches.size() - 1);
    appendRunnerRows(m_results);
    endInsertRows();
    emit countChanged();
}

QString SearchModel::webSearchUrl(const QString &query) const
{
    const QString encoded = QString::fromUtf8(QUrl::toPercentEncoding(query.trimmed()));
    return m_webSearchTemplate.arg(encoded);
}

bool SearchModel::copyToClipboard(const QString &text) const
{
    if (text.isEmpty()) {
        return false;
    }
    if (QClipboard *clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(text);
        return true;
    }
    return false;
}

} // namespace kestrel
