#pragma once

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVector>

#include "appindex.h"
#include "clipboardstore.h"
#include "filesearchclient.h"
#include "calculator.h"
#include "krunnerclient.h"
#include "usagestore.h"

namespace kestrel {

/// Ranked, sectioned result list for one query.
///
/// Ranking ports Raycast's model (see docs/re/raycast-findings.md):
/// match classes first, then score, then frecency, then type priority, then collation.
class SearchModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(kestrel::AppIndex *index READ index WRITE setIndex NOTIFY indexChanged)
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(Filter filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(QString filterLabel READ filterLabel NOTIFY filterChanged)
    Q_PROPERTY(bool filterActive READ filterActive NOTIFY filterChanged)
    Q_PROPERTY(QString webSearchUrl READ webSearchUrl WRITE setWebSearchUrl NOTIFY webSearchUrlChanged)
    Q_PROPERTY(QString theme READ theme WRITE setTheme NOTIFY themeChanged)

public:
    enum Roles {
        IdRole = Qt::UserRole + 1,
        NameRole,
        SubtitleRole,
        IconRole,
        SectionRole,
        KindRole,
        TerminalRole,
        SourceRole,
        HighlightedNameRole,
    };
    Q_ENUM(Roles)

    /// Result-source filter cycled with Ctrl+P.
    enum class Filter { All, Applications, KRunner, Calculator };
    Q_ENUM(Filter)

    explicit SearchModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    AppIndex *index() const { return m_index; }
    void setIndex(AppIndex *indexed);

    QString query() const { return m_query; }
    void setQuery(const QString &query);

    int count() const { return static_cast<int>(m_results.size()); }

    Filter filter() const { return m_filter; }
    void setFilter(Filter filter);
    QString filterLabel() const;
    bool filterActive() const { return m_filter != Filter::All; }
    Q_INVOKABLE void nextFilter();
    QString webSearchUrl() const { return m_webSearchTemplate; }
    void setWebSearchUrl(const QString &url);
    QString theme() const { return m_theme; }
    void setTheme(const QString &theme);

    /// Launches the row and records applications for frecency + learned terms.
    Q_INVOKABLE bool launch(int row);

    /// Human-readable name of a row (used for copy actions).
    Q_INVOKABLE QString nameAt(int row) const;

    /// Stable source key of a row: `application`, `krunner`, `calculator` or `web`.
    Q_INVOKABLE QString sourceAt(int row) const;

    /// Actions available for a row, in display order. Each entry is
    /// `{ id, title, shortcut }` and is executed with runAction().
    Q_INVOKABLE QVariantList actionsAt(int row) const;
    Q_INVOKABLE bool runAction(int row, const QString &actionId);

signals:
    void indexChanged();
    void queryChanged();
    void countChanged();
    void filterChanged();
    void webSearchUrlChanged();
    void themeChanged();
    void launched(const QString &id);

private:
    enum class ResultKind { Entry, Runner, Calculator, Web, File, Clipboard };

    struct Result
    {
        ResultKind kind = ResultKind::Entry;
        int entryIndex = -1;
        int runnerIndex = -1;
        int fileIndex = -1;
        int clipboardIndex = -1;
        int score = 0;
        double frecency = 1.0;
        int section = 0;
        QString highlightedName;
        /// Display strings resolved once when the row is built (web name/URL, file name),
        /// so data() never re-derives them (tr(), percent-encoding, QFileInfo) per call.
        QString auxName;
        QString auxSubtitle;
    };

    void rebuild(bool incremental = false);
    void applyResults(QVector<Result> &&results);
    void appendRunnerRows(QVector<Result> &results);
    void appendFileRows(QVector<Result> &results);
    void appendClipboardRows(QVector<Result> &results);
    /// Rebuilds the parallel name/subtitle previews for m_clipboardMatches.
    void buildClipboardPreviews();
    void appendFileMatches(const QString &query, const QStringList &paths);
    void scheduleWebFallback();
    void showWebFallback();
    void appendKRunnerMatches(const QString &query, const QVector<KRunnerMatch> &matches);
    QString webSearchUrl(const QString &query) const;
    bool copyToClipboard(const QString &text) const;

    AppIndex *m_index = nullptr;
    UsageStore *m_usage = nullptr;
    KRunnerClient *m_krunnerClient = nullptr;
    FileSearchClient *m_fileSearch = nullptr;
    ClipboardStore *m_clipboardStore = nullptr;
    QVector<DesktopEntry> m_entries;
    QVector<KRunnerMatch> m_krunnerMatches;
    QStringList m_fileMatches;
    QStringList m_fileNames; ///< parallel to m_fileMatches, resolved once per match
    QStringList m_clipboardMatches;
    /// Parallel to m_clipboardMatches: flattened (name, subtitle) previews, built once
    /// per rebuild instead of simplified() allocations inside every data() call.
    QVector<QPair<QString, QString>> m_clipboardPreviews;
    QString m_query;
    QString m_webSearchTemplate;
    CalculatorResult m_calculator;
    QVector<Result> m_results;
    /// Application indices that matched the previous query. Re-scored on a safe extension.
    QVector<int> m_applicationCandidates;
    QTimer m_webFallbackTimer;
    Filter m_filter = Filter::All;
    QString m_theme = QStringLiteral("dark");
};

} // namespace kestrel
