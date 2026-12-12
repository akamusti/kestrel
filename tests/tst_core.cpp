#include <QAbstractItemModel>
#include <QDateTime>
#include <QDBusConnection>
#include <QDBusMetaType>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLocale>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "autostartmanager.h"
#include "calculator.h"
#include "desktopentry.h"
#include "kglobalaccelclient.h"
#include "krunnerclient.h"
#include "ranker.h"
#include "searchmodel.h"
#include "usagestore.h"

using namespace kestrel;

class TestKRunner : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.krunner1")

public:
    int runCount() const { return m_runCount; }

public slots:
    KRunnerRemoteMatches Match(const QString &query)
    {
        if (query != QStringLiteral("calc")) {
            return {};
        }

        KRunnerRemoteMatch match;
        match.id = QStringLiteral("calculator-result");
        match.text = QStringLiteral("Calculator result");
        match.iconName = QStringLiteral("accessories-calculator");
        match.categoryRelevance = 100;
        match.relevance = 0.9;
        match.properties.insert(QStringLiteral("subtext"), QStringLiteral("42"));
        return {match};
    }

    void Run(const QString &matchId, const QString &actionId)
    {
        if (matchId == QStringLiteral("calculator-result") && actionId.isEmpty()) {
            ++m_runCount;
        }
    }

private:
    int m_runCount = 0;
};

class TestCore : public QObject
{
    Q_OBJECT

private slots:
    void exactMatchScoresHighest();
    void subsequenceMatches();
    void nonMatchingQueryReturnsNoMatch();
    void incrementalFilteringOnlyOnSafeExtensions();
    void wordStartBeatsMidWord();
    void matchRangesLocateHighlightedCharacters();
    void thresholdRejectsWeakMatches();
    void frecencyDecaysOverTime();
    void frecencyRewardsLaunches();
    void searchTermTierClassifies();
    void calculatorEvaluatesExpressions();
    void calculatorConvertsUnits();
    void calculatorHandlesDates();
    void parsesDesktopEntry();
    void cachesFoldedDesktopEntryFields();
    void skipsHiddenAndNonApplicationEntries();
    void respectsTryExec();
    void respectsOnlyShowInAndNotShowIn();
    void localeModifiersSelectLocalizedNames();
    void expandsExecFieldCodes();
    void resolvesExecutableFileName();
    void globalShortcutIgnoresUnrelatedActions();
    void globalShortcutRequestsPaletteToggle();
    void autostartCanBeEnabledWithUserConsent();
    void autostartPromptCanBeDismissed();
    void searchModelFiltersIncrementally();
    void desktopMetadataIsSearchable();
    void benchmarkKeystrokeLatency();
    void searchModelShowsWebFallback();
    void searchModelFiltersResultSources();
    void searchModelAppliesTheme();
    void parsesKRunnerDbusRunnerMetadata();
    void ignoresDisabledAndNonDbusRunners();
    void krunnerResultsAreAddedAndRunOverDbus();
};

void TestCore::exactMatchScoresHighest()
{
    const int exact = fuzzyScore(QStringLiteral("firefox"), QStringLiteral("firefox"));
    const int partial = fuzzyScore(QStringLiteral("firefox"), QStringLiteral("fire"));
    QVERIFY(exact > partial);
    QVERIFY(partial > 0);
}

void TestCore::subsequenceMatches()
{
    const int score = fuzzyScore(QStringLiteral("visual studio code"), QStringLiteral("vsc"));
    QVERIFY(score != kNoMatch);
}

void TestCore::nonMatchingQueryReturnsNoMatch()
{
    QCOMPARE(fuzzyScore(QStringLiteral("dolphin"), QStringLiteral("zzz")), kNoMatch);
    QCOMPARE(fuzzyScore(QStringLiteral("ab"), QStringLiteral("abc")), kNoMatch);
}

void TestCore::incrementalFilteringOnlyOnSafeExtensions()
{
    QVERIFY(canFilterIncrementally(QStringLiteral("fi"), QStringLiteral("fir")));
    QVERIFY(!canFilterIncrementally(QString(), QStringLiteral("f")));
    QVERIFY(!canFilterIncrementally(QStringLiteral("fir"), QStringLiteral("fi")));
    QVERIFY(!canFilterIncrementally(QStringLiteral("fi"), QStringLiteral("fx")));
    QVERIFY(!canFilterIncrementally(QStringLiteral("f"), QStringLiteral("f ")));
    QVERIFY(!canFilterIncrementally(QStringLiteral("a b"), QStringLiteral("a bc")));
}

void TestCore::wordStartBeatsMidWord()
{
    const int wordStart = fuzzyScore(QStringLiteral("kate editor"), QStringLiteral("edit"));
    const int midWord = fuzzyScore(QStringLiteral("mediterranean"), QStringLiteral("edit"));
    QVERIFY(wordStart > midWord);
}

void TestCore::matchRangesLocateHighlightedCharacters()
{
    const auto prefix = fuzzyMatchRanges(QStringLiteral("Firefox"), QStringLiteral("fir"));
    QCOMPARE(prefix.size(), 1);
    QCOMPARE(prefix.first().first, 0);
    QCOMPARE(prefix.first().second, 3);

    const auto split = fuzzyMatchRanges(QStringLiteral("Kate Editor"), QStringLiteral("ke"));
    QCOMPARE(split.size(), 2);
    QCOMPARE(split.at(0).first, 0);
    QCOMPARE(split.at(1).first, 3);

    QVERIFY(fuzzyMatchRanges(QStringLiteral("dolphin"), QStringLiteral("zzz")).isEmpty());
}

void TestCore::thresholdRejectsWeakMatches()
{
    const QString target = QStringLiteral("kdenlive");
    const QString query = QStringLiteral("kdlv");
    int skipped = 0;
    const int score = fuzzyScore(target, query, &skipped);
    QVERIFY(score != kNoMatch);

    QVERIFY(!passesThreshold(kNoMatch, 4, 0, Sensitivity::Low));
    QVERIFY(passesThreshold(score, 4, skipped, Sensitivity::Low));
    QVERIFY(passesThreshold(fuzzyScore(target, target), 7, 0, Sensitivity::High));
}

void TestCore::frecencyDecaysOverTime()
{
    const qint64 now = 1'700'000'000;
    const double anchor = updatedAnchor(0.0, now);
    const double fresh = frecencyScore(anchor, now);
    const double tenDaysLater = frecencyScore(anchor, now + 10 * 86400LL);
    const double twentyDaysLater = frecencyScore(anchor, now + 20 * 86400LL);

    QVERIFY(fresh > tenDaysLater);
    // Half-life is 10 days: the score halves, but never drops below 1.
    QVERIFY(qAbs(tenDaysLater - fresh / 2.0) < 1.0);
    QVERIFY(twentyDaysLater >= 1.0);
}

void TestCore::frecencyRewardsLaunches()
{
    const qint64 now = 1'700'000'000;
    const double before = 1.0;
    const double anchor = updatedAnchor(0.0, now);
    const double after = frecencyScore(anchor, now);

    QVERIFY(after > before);
    QVERIFY(after > 100.0);

    const double second = frecencyScore(updatedAnchor(anchor, now), now);
    QVERIFY(second > after);
}

void TestCore::searchTermTierClassifies()
{
    QCOMPARE(searchTermTier(QStringLiteral("ff"), QStringLiteral("ff")), 3);
    QCOMPARE(searchTermTier(QStringLiteral("firefox"), QStringLiteral("fire")), 2);
    QCOMPARE(searchTermTier(QStringLiteral("fi"), QStringLiteral("fir")), 1);
    QCOMPARE(searchTermTier(QStringLiteral("ff"), QStringLiteral("chrom")), 0);
    QCOMPARE(searchTermTier(QString(), QStringLiteral("ff")), 0);
}

void TestCore::calculatorEvaluatesExpressions()
{
    const QDateTime now(QDate(2026, 11, 2), QTime(15, 30));

    CalculatorResult result = evaluateCalculator(QStringLiteral("2 + 3 * 4"), now);
    QVERIFY(result.isValid());
    QCOMPARE(result.kind, CalculatorResult::Kind::Expression);
    QCOMPARE(result.title, QStringLiteral("14"));
    QCOMPARE(result.value, QStringLiteral("14"));

    result = evaluateCalculator(QStringLiteral("(1 + 2) ^ 3"), now);
    QCOMPARE(result.title, QStringLiteral("27"));

    result = evaluateCalculator(QStringLiteral("20% of 50"), now);
    QCOMPARE(result.title, QStringLiteral("10"));

    result = evaluateCalculator(QStringLiteral("sqrt(81)"), now);
    QCOMPARE(result.title, QStringLiteral("9"));

    // A bare number is not an expression: typing "42" should not hijack the result list.
    QVERIFY(!evaluateCalculator(QStringLiteral("42"), now).isValid());
    QVERIFY(!evaluateCalculator(QStringLiteral("firefox"), now).isValid());
    QVERIFY(!evaluateCalculator(QString(), now).isValid());
}

void TestCore::calculatorConvertsUnits()
{
    const QDateTime now(QDate(2026, 11, 2), QTime(15, 30));

    CalculatorResult result = evaluateCalculator(QStringLiteral("10 km to mi"), now);
    QVERIFY(result.isValid());
    QCOMPARE(result.kind, CalculatorResult::Kind::Conversion);
    QCOMPARE(result.value, QStringLiteral("6.2137119224"));
    QCOMPARE(result.title, QStringLiteral("6.2137119224 mi"));

    result = evaluateCalculator(QStringLiteral("100 c to f"), now);
    QCOMPARE(result.value, QStringLiteral("212"));
    QCOMPARE(result.title, QStringLiteral("212 °F"));

    // Units may touch the number ("10km") and the keyword may be "in".
    result = evaluateCalculator(QStringLiteral("1kg in g"), now);
    QCOMPARE(result.value, QStringLiteral("1000"));

    QVERIFY(!evaluateCalculator(QStringLiteral("10 km to kg"), now).isValid());
    QVERIFY(!evaluateCalculator(QStringLiteral("10 zz to mi"), now).isValid());
}

void TestCore::calculatorHandlesDates()
{
    const QDateTime now(QDate(2026, 11, 2), QTime(15, 30));

    const CalculatorResult today = evaluateCalculator(QStringLiteral("today"), now);
    QVERIFY(today.isValid());
    QCOMPARE(today.kind, CalculatorResult::Kind::DateTime);
    QCOMPARE(today.value, QLocale().toString(QDate(2026, 11, 2), QLocale::LongFormat));

    const CalculatorResult tomorrow = evaluateCalculator(QStringLiteral("tomorrow"), now);
    QCOMPARE(tomorrow.value, QLocale().toString(QDate(2026, 11, 3), QLocale::LongFormat));

    const CalculatorResult friday = evaluateCalculator(QStringLiteral("friday"), now);
    QCOMPARE(friday.value, QLocale().toString(QDate(2026, 11, 6), QLocale::LongFormat));

    const CalculatorResult later = evaluateCalculator(QStringLiteral("in 3 hours"), now);
    QCOMPARE(later.value,
             QLocale().toString(now.addSecs(3 * 3600), QLocale::ShortFormat));

    const CalculatorResult earlier = evaluateCalculator(QStringLiteral("2 days ago"), now);
    QCOMPARE(earlier.value,
             QLocale().toString(now.addDays(-2), QLocale::ShortFormat));
}

void TestCore::benchmarkKeystrokeLatency()
{
    const QByteArray oldDataHome = qgetenv("XDG_DATA_HOME");
    const auto restoreEnv = qScopeGuard([&oldDataHome] {
        if (oldDataHome.isEmpty()) {
            qunsetenv("XDG_DATA_HOME");
        } else {
            qputenv("XDG_DATA_HOME", oldDataHome);
        }
    });

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString appDir = dir.path() + QStringLiteral("/applications");
    QVERIFY(QDir().mkpath(appDir));
    for (int i = 0; i < 300; ++i) {
        const QString name = QStringLiteral("Application%1").arg(i, 3, 10, QLatin1Char('0'));
        QFile file(appDir + QLatin1Char('/') + name + QStringLiteral(".desktop"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        file.write(("[Desktop Entry]\nType=Application\nName=" + name
                    + "\nExec=app\n").toUtf8());
        file.close();
    }

    qputenv("XDG_DATA_HOME", dir.path().toUtf8());
    AppIndex index;
    QTRY_VERIFY(!index.isLoading());
    SearchModel model;
    model.setIndex(&index);

    // "application12" narrows the 300 entries to ~11 candidates; compare one more keystroke
    // with and without the candidate reuse.
    const QString narrowed = QStringLiteral("application12");
    const QString extended = narrowed + QStringLiteral("3");
    constexpr int kIterations = 20;
    QElapsedTimer timer;

    qint64 fullNs = 0;
    for (int i = 0; i < kIterations; ++i) {
        model.setQuery(QString());
        timer.start();
        model.setQuery(extended);
        fullNs += timer.nsecsElapsed();
    }

    qint64 incrementalNs = 0;
    for (int i = 0; i < kIterations; ++i) {
        model.setQuery(narrowed);
        timer.start();
        model.setQuery(extended);
        incrementalNs += timer.nsecsElapsed();
    }

    qInfo("keystroke benchmark over 300 apps: full %.3f ms, incremental %.3f ms",
          fullNs / (kIterations * 1e6), incrementalNs / (kIterations * 1e6));
}

void TestCore::searchModelFiltersIncrementally()
{
    const QByteArray oldDataHome = qgetenv("XDG_DATA_HOME");
    const auto restoreEnv = qScopeGuard([&oldDataHome] {
        if (oldDataHome.isEmpty()) {
            qunsetenv("XDG_DATA_HOME");
        } else {
            qputenv("XDG_DATA_HOME", oldDataHome);
        }
    });

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString appDir = dir.path() + QStringLiteral("/applications");
    QVERIFY(QDir().mkpath(appDir));

    const auto writeApp = [&appDir](const QString &name) {
        QFile file(appDir + QLatin1Char('/') + name + QStringLiteral(".desktop"));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            return false;
        }
        file.write(("[Desktop Entry]\nType=Application\nName=" + name
                    + "\nExec=" + name.toLower() + "\n").toUtf8());
        return true;
    };
    QVERIFY(writeApp(QStringLiteral("Firefox")));
    QVERIFY(writeApp(QStringLiteral("Foot")));

    qputenv("XDG_DATA_HOME", dir.path().toUtf8());
    AppIndex index;
    QTRY_VERIFY(!index.isLoading());
    QVERIFY(index.count() >= 2);

    SearchModel model;
    model.setIndex(&index);
    QSignalSpy resetSpy(&model, &QAbstractItemModel::modelReset);
    QSignalSpy insertedSpy(&model, &QAbstractItemModel::rowsInserted);
    QSignalSpy removedSpy(&model, &QAbstractItemModel::rowsRemoved);

    model.setQuery(QStringLiteral("fo"));
    const int countBefore = model.count();
    QVERIFY(countBefore >= 2);

    bool highlighted = false;
    for (int row = 0; row < model.count(); ++row) {
        const QModelIndex modelIndex =
            static_cast<const QAbstractItemModel *>(&model)->index(row, 0);
        const QString html = model.data(modelIndex, SearchModel::HighlightedNameRole).toString();
        if (html.contains(QStringLiteral("<b>Fo</b>"))) {
            highlighted = true;
            break;
        }
    }
    QVERIFY(highlighted);

    // A one-character extension re-scores cached candidates and patches rows, never resets.
    model.setQuery(QStringLiteral("foo"));
    QVERIFY(model.count() >= 1);
    QVERIFY(insertedSpy.count() + removedSpy.count() > 0);
    QCOMPARE(resetSpy.count(), 0);

    // Deleting a character falls back to a full scan, but still patches rows in place.
    model.setQuery(QStringLiteral("fo"));
    QCOMPARE(model.count(), countBefore);
    QCOMPARE(resetSpy.count(), 0);
}

void TestCore::desktopMetadataIsSearchable()
{
    const QByteArray oldDataHome = qgetenv("XDG_DATA_HOME");
    const auto restoreEnv = qScopeGuard([&oldDataHome] {
        if (oldDataHome.isEmpty()) {
            qunsetenv("XDG_DATA_HOME");
        } else {
            qputenv("XDG_DATA_HOME", oldDataHome);
        }
    });

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString appDir = dir.path() + QStringLiteral("/applications");
    QVERIFY(QDir().mkpath(appDir));
    QFile file(appDir + QStringLiteral("/org.example.unicorntest.desktop"));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("[Desktop Entry]\n"
               "Type=Application\n"
               "Name=Weather Widget\n"
               "Exec=unicornexec %U\n"
               "Categories=Unicorncategory;\n");
    file.close();

    qputenv("XDG_DATA_HOME", dir.path().toUtf8());
    AppIndex index;
    QTRY_VERIFY(!index.isLoading());
    SearchModel model;
    model.setIndex(&index);

    const auto firstResultName = [&model](const QString &query) {
        model.setQuery(query);
        return model.count() == 0 ? QString() : model.nameAt(0);
    };

    // Each query matches only the new metadata field, never the Name.
    QCOMPARE(firstResultName(QStringLiteral("unicorntest")), QStringLiteral("Weather Widget"));
    QCOMPARE(firstResultName(QStringLiteral("unicornexec")), QStringLiteral("Weather Widget"));
    QCOMPARE(firstResultName(QStringLiteral("unicorncategory")),
             QStringLiteral("Weather Widget"));
}

void TestCore::searchModelShowsWebFallback()
{
    SearchModel model;

    // Pin the Google template for this test and restore the user's choice afterwards:
    // the row's URL is built from the configured template, whatever machine this runs on.
    const QString previousTemplate = model.webSearchUrl();
    model.setWebSearchUrl(QStringLiteral("https://www.google.com/search?q=%1"));
    const auto restoreTemplate = qScopeGuard([&model, previousTemplate] {
        model.setWebSearchUrl(previousTemplate);
    });

    model.setQuery(QStringLiteral("zzzz no local match"));

    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 1, 2000);
    const QAbstractItemModel *modelBase = &model;
    const QModelIndex row = modelBase->index(0, 0);
    QCOMPARE(model.data(row, SearchModel::SourceRole).toString(), QStringLiteral("web"));
    QVERIFY(model.data(row, SearchModel::NameRole).toString().contains(
        QStringLiteral("zzzz no local match")));
    QCOMPARE(model.data(row, SearchModel::SubtitleRole).toString(),
             QStringLiteral("https://www.google.com/search?q=zzzz%20no%20local%20match"));
    QCOMPARE(model.data(row, SearchModel::IdRole).toString(),
             QStringLiteral("https://www.google.com/search?q=zzzz%20no%20local%20match"));

    // Filters other than "All" never show the web fallback.
    model.setFilter(SearchModel::Filter::Applications);
    QCOMPARE(model.count(), 0);
    model.setFilter(SearchModel::Filter::All);
    QTRY_COMPARE_WITH_TIMEOUT(model.count(), 1, 2000);
}

void TestCore::searchModelFiltersResultSources()
{
    SearchModel model;
    model.setQuery(QStringLiteral("2 + 2"));

    QCOMPARE(model.count(), 1);
    const QAbstractItemModel *modelBase = &model;
    const QModelIndex row = modelBase->index(0, 0);
    QCOMPARE(model.data(row, SearchModel::SourceRole).toString(), QStringLiteral("calculator"));
    QCOMPARE(model.data(row, SearchModel::NameRole).toString(), QStringLiteral("4"));
    QCOMPARE(model.data(row, SearchModel::KindRole).toString(), QStringLiteral("Calculator"));

    const QVariantList actions = model.actionsAt(0);
    QCOMPARE(actions.size(), 1);
    QCOMPARE(actions.constFirst().toMap().value(QStringLiteral("id")).toString(),
             QStringLiteral("copy-result"));

    model.setFilter(SearchModel::Filter::Applications);
    QCOMPARE(model.count(), 0);

    model.setFilter(SearchModel::Filter::Calculator);
    QCOMPARE(model.count(), 1);

    model.nextFilter();
    QCOMPARE(model.filter(), SearchModel::Filter::All);
}

void TestCore::parsesDesktopEntry()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath(QStringLiteral("org.example.App.desktop"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("[Desktop Entry]\n"
               "Type=Application\n"
               "Name=Example App\n"
               "GenericName=Example\n"
               "Comment=Does example things\n"
               "Icon=example\n"
               "Exec=example --flag %U\n"
               "Terminal=true\n"
               "DBusActivatable=true\n"
               "Keywords=ex;demo;\n"
               "Categories=Utility;\n");
    file.close();

    bool ok = false;
    const DesktopEntry entry = parseDesktopFile(path, &ok);
    QVERIFY(ok);
    QCOMPARE(entry.name, QStringLiteral("Example App"));
    QCOMPARE(entry.iconName, QStringLiteral("example"));
    QCOMPARE(entry.id, QStringLiteral("org.example.App.desktop"));
    QVERIFY(entry.terminal);
    QVERIFY(entry.dbusActivatable);
    QCOMPARE(entry.keywords, QStringList({QStringLiteral("ex"), QStringLiteral("demo")}));
}

void TestCore::cachesFoldedDesktopEntryFields()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath(QStringLiteral("org.example.Folded.desktop"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("[Desktop Entry]\n"
               "Type=Application\n"
               "Name=Örnek Uygulama\n"
               "GenericName=GÖRÜNTÜLE\n"
               "Comment=Kütüphane Yöneticisi\n"
               "Exec=ornek --flag %U\n"
               "Keywords=Kütüphane;Dosya;\n"
               "Categories=Utility;Graphics;\n");
    file.close();

    bool ok = false;
    const DesktopEntry parsed = parseDesktopFile(path, &ok);
    QVERIFY(ok);
    QCOMPARE(parsed.nameFolded, foldText(parsed.name));
    QCOMPARE(parsed.genericNameFolded, foldText(parsed.genericName));
    QCOMPARE(parsed.commentFolded, foldText(parsed.comment));
    QCOMPARE(parsed.keywordsFolded, QStringList({foldText(QStringLiteral("Kütüphane")),
                                                 foldText(QStringLiteral("Dosya"))}));
    // The file name is matched without its .desktop suffix, and %U is not searchable text.
    QCOMPARE(parsed.idFolded, QStringLiteral("org.example.folded"));
    QCOMPARE(parsed.execFolded, foldText(QStringLiteral("ornek --flag")));
    QCOMPARE(parsed.categoriesFolded, QStringList({foldText(QStringLiteral("Utility")),
                                                   foldText(QStringLiteral("Graphics"))}));

    // Entries built outside the scanner are folded once before they reach the search path.
    DesktopEntry manual;
    manual.name = QStringLiteral("Firefox");
    manual.keywords = QStringList({QStringLiteral("Browser")});
    ensureFoldedFields(manual);
    QCOMPARE(manual.nameFolded, QStringLiteral("firefox"));
    QCOMPARE(manual.keywordsFolded, QStringList({QStringLiteral("browser")}));
}

void TestCore::skipsHiddenAndNonApplicationEntries()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString hidden = dir.filePath(QStringLiteral("hidden.desktop"));
    QFile hiddenFile(hidden);
    QVERIFY(hiddenFile.open(QIODevice::WriteOnly | QIODevice::Text));
    hiddenFile.write("[Desktop Entry]\nType=Application\nName=Hidden\nExec=hidden\nNoDisplay=true\n");
    hiddenFile.close();

    const QString link = dir.filePath(QStringLiteral("link.desktop"));
    QFile linkFile(link);
    QVERIFY(linkFile.open(QIODevice::WriteOnly | QIODevice::Text));
    linkFile.write("[Desktop Entry]\nType=Link\nName=Link\nURL=https://example.com\n");
    linkFile.close();

    bool ok = false;
    parseDesktopFile(hidden, &ok);
    QVERIFY(!ok);
    parseDesktopFile(link, &ok);
    QVERIFY(!ok);
}

void TestCore::respectsTryExec()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("tryexec.desktop"));

    const auto write = [&path](const QString &tryExec) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            return false;
        }
        file.write(("[Desktop Entry]\nType=Application\nName=TryExec\nExec=tryexec\nTryExec="
                    + tryExec + "\n").toUtf8());
        return true;
    };

    bool ok = false;
    QVERIFY(write(QStringLiteral("kestrel-definitely-missing-binary")));
    parseDesktopFile(path, &ok);
    QVERIFY(!ok);

    // An absolute path to an existing executable is accepted.
    QVERIFY(write(QCoreApplication::applicationFilePath()));
    parseDesktopFile(path, &ok);
    QVERIFY(ok);

    // A bare name is resolved through $PATH.
    QVERIFY(write(QStringLiteral("sh")));
    parseDesktopFile(path, &ok);
    QVERIFY(ok);
}

void TestCore::respectsOnlyShowInAndNotShowIn()
{
    const QByteArray oldDesktop = qgetenv("XDG_CURRENT_DESKTOP");
    const auto restoreEnv = qScopeGuard([&oldDesktop] {
        if (oldDesktop.isEmpty()) {
            qunsetenv("XDG_CURRENT_DESKTOP");
        } else {
            qputenv("XDG_CURRENT_DESKTOP", oldDesktop);
        }
    });

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("showin.desktop"));

    const auto write = [&path](const QString &line) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            return false;
        }
        file.write(("[Desktop Entry]\nType=Application\nName=ShowIn\nExec=showin\n" + line
                    + "\n").toUtf8());
        return true;
    };

    qputenv("XDG_CURRENT_DESKTOP", "KDE");
    bool ok = false;
    QVERIFY(write(QStringLiteral("OnlyShowIn=KDE;")));
    parseDesktopFile(path, &ok);
    QVERIFY(ok);
    QVERIFY(write(QStringLiteral("OnlyShowIn=GNOME;")));
    parseDesktopFile(path, &ok);
    QVERIFY(!ok);
    QVERIFY(write(QStringLiteral("NotShowIn=KDE;")));
    parseDesktopFile(path, &ok);
    QVERIFY(!ok);
    QVERIFY(write(QStringLiteral("NotShowIn=GNOME;")));
    parseDesktopFile(path, &ok);
    QVERIFY(ok);

    // XDG_CURRENT_DESKTOP is a colon-separated list.
    qputenv("XDG_CURRENT_DESKTOP", "ubuntu:GNOME");
    QVERIFY(write(QStringLiteral("OnlyShowIn=GNOME;")));
    parseDesktopFile(path, &ok);
    QVERIFY(ok);

    // Unknown session: OnlyShowIn cannot be satisfied, NotShowIn cannot fire.
    qunsetenv("XDG_CURRENT_DESKTOP");
    QVERIFY(write(QStringLiteral("OnlyShowIn=KDE;")));
    parseDesktopFile(path, &ok);
    QVERIFY(!ok);
    QVERIFY(write(QStringLiteral("NotShowIn=KDE;")));
    parseDesktopFile(path, &ok);
    QVERIFY(ok);
}

void TestCore::localeModifiersSelectLocalizedNames()
{
    const QByteArray oldLcAll = qgetenv("LC_ALL");
    const auto restoreEnv = qScopeGuard([&oldLcAll] {
        if (oldLcAll.isEmpty()) {
            qunsetenv("LC_ALL");
        } else {
            qputenv("LC_ALL", oldLcAll);
        }
    });

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("localized.desktop"));

    const auto write = [&path](const QString &names) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            return false;
        }
        file.write(("[Desktop Entry]\nType=Application\nExec=localized\n" + names).toUtf8());
        return true;
    };

    // Encoding is ignored, the modifier is not.
    qputenv("LC_ALL", "de_DE.UTF-8@euro");
    bool ok = false;

    QVERIFY(write(QStringLiteral("Name=English\n"
                                 "Name[de]=Deutsch\n"
                                 "Name[de@euro]=Deutsch Modifier\n"
                                 "Name[de_DE]=Deutsch Deutschland\n"
                                 "Name[de_DE@euro]=Deutsch Deutschland Modifier\n")));
    QCOMPARE(parseDesktopFile(path, &ok).name,
             QStringLiteral("Deutsch Deutschland Modifier"));
    QVERIFY(ok);

    QVERIFY(write(QStringLiteral("Name=English\n"
                                 "Name[de]=Deutsch\n"
                                 "Name[de@euro]=Deutsch Modifier\n")));
    QCOMPARE(parseDesktopFile(path, &ok).name, QStringLiteral("Deutsch Modifier"));

    QVERIFY(write(QStringLiteral("Name=English\nName[de]=Deutsch\n")));
    QCOMPARE(parseDesktopFile(path, &ok).name, QStringLiteral("Deutsch"));
}

void TestCore::expandsExecFieldCodes()
{
    DesktopEntry entry;
    entry.name = QStringLiteral("Example");
    entry.desktopFile = QStringLiteral("/usr/share/applications/example.desktop");
    entry.execRaw = QStringLiteral("example --open %f %i");
    entry.terminal = false;

    const QStringList command = expandExec(entry);
    QCOMPARE(command, QStringList({QStringLiteral("example"), QStringLiteral("--open")}));

    entry.terminal = true;
    const QStringList wrapped = launchCommand(entry);
    QVERIFY(wrapped.size() >= 3);
    QCOMPARE(wrapped.at(0), QStringLiteral("konsole"));
    QCOMPARE(wrapped.at(1), QStringLiteral("-e"));
    QCOMPARE(wrapped.at(2), QStringLiteral("example"));
}

void TestCore::resolvesExecutableFileName()
{
    QCOMPARE(executableFileName(QStringLiteral("/usr/bin/kate")), QStringLiteral("kate"));
    QCOMPARE(executableFileName(QStringLiteral("env DESKTOPINTEGRATION=1 /opt/app.AppImage")),
             QStringLiteral("app.AppImage"));
    QCOMPARE(executableFileName(QStringLiteral("SERVER=1 /opt/app %F")),
             QStringLiteral("app"));
    QCOMPARE(executableFileName(QString()), QString());
}

void TestCore::globalShortcutIgnoresUnrelatedActions()
{
    KGlobalAccelClient client;
    QSignalSpy toggleSpy(&client, &KGlobalAccelClient::toggleRequested);
    constexpr qlonglong timestamp = 0;

    QVERIFY(QMetaObject::invokeMethod(
        &client, "handleShortcutPressed", Qt::DirectConnection,
        Q_ARG(QString, QStringLiteral("Kestrel")),
        Q_ARG(QString, QStringLiteral("anotherAction")), Q_ARG(qlonglong, timestamp)));
    QVERIFY(QMetaObject::invokeMethod(
        &client, "handleShortcutPressed", Qt::DirectConnection,
        Q_ARG(QString, QStringLiteral("anotherComponent")),
        Q_ARG(QString, QStringLiteral("togglePalette")), Q_ARG(qlonglong, timestamp)));
    QCOMPARE(toggleSpy.count(), 0);
}

void TestCore::globalShortcutRequestsPaletteToggle()
{
    KGlobalAccelClient client;
    QSignalSpy toggleSpy(&client, &KGlobalAccelClient::toggleRequested);
    constexpr qlonglong timestamp = 0;

    QVERIFY(QMetaObject::invokeMethod(
        &client, "handleShortcutPressed", Qt::DirectConnection,
        Q_ARG(QString, QStringLiteral("Kestrel")),
        Q_ARG(QString, QStringLiteral("togglePalette")), Q_ARG(qlonglong, timestamp)));
    QCOMPARE(toggleSpy.count(), 1);
}

void TestCore::autostartCanBeEnabledWithUserConsent()
{
    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
    const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME");
    qputenv("XDG_CONFIG_HOME", configDir.path().toLocal8Bit());

    {
        AutostartManager manager;
        QVERIFY(manager.setupPromptRequired());
        QVERIFY(manager.enableAtLogin());
        QVERIFY(!manager.setupPromptRequired());

        const QString entryPath =
            configDir.filePath(QStringLiteral("autostart/dev.kestrel.Kestrel.desktop"));
        QFile entry(entryPath);
        QVERIFY(entry.open(QIODevice::ReadOnly | QIODevice::Text));
        const QByteArray contents = entry.readAll();
        QVERIFY(contents.contains("Exec=\""));
        QVERIFY(contents.contains("--start-hidden"));

        AutostartManager secondManager;
        QVERIFY(!secondManager.setupPromptRequired());
    }

    if (previousConfig.isNull()) {
        qunsetenv("XDG_CONFIG_HOME");
    } else {
        qputenv("XDG_CONFIG_HOME", previousConfig);
    }
}

void TestCore::autostartPromptCanBeDismissed()
{
    QTemporaryDir configDir;
    QVERIFY(configDir.isValid());
    const QByteArray previousConfig = qgetenv("XDG_CONFIG_HOME");
    qputenv("XDG_CONFIG_HOME", configDir.path().toLocal8Bit());

    {
        AutostartManager manager;
        QVERIFY(manager.setupPromptRequired());
        manager.dismissSetupPrompt();
        QVERIFY(!manager.setupPromptRequired());

        AutostartManager secondManager;
        QVERIFY(!secondManager.setupPromptRequired());
        QVERIFY(!QFileInfo::exists(
            configDir.filePath(QStringLiteral("autostart/dev.kestrel.Kestrel.desktop"))));
    }

    if (previousConfig.isNull()) {
        qunsetenv("XDG_CONFIG_HOME");
    } else {
        qputenv("XDG_CONFIG_HOME", previousConfig);
    }
}

void TestCore::searchModelAppliesTheme()
{
    SearchModel model;
    QSignalSpy themeSpy(&model, &SearchModel::themeChanged);

    model.setTheme(QStringLiteral("light"));
    QCOMPARE(model.theme(), QStringLiteral("light"));
    QCOMPARE(themeSpy.count(), 1);

    model.setTheme(QStringLiteral("light"));
    QCOMPARE(themeSpy.count(), 1);

    model.setTheme(QStringLiteral("nord"));
    QCOMPARE(model.theme(), QStringLiteral("nord"));
    QCOMPARE(themeSpy.count(), 2);

    // Unknown themes fall back to dark.
    model.setTheme(QStringLiteral("unknown"));
    QCOMPARE(model.theme(), QStringLiteral("dark"));
}

void TestCore::parsesKRunnerDbusRunnerMetadata()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("runner.desktop"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("[Desktop Entry]\n"
               "X-KDE-ServiceTypes=Plasma/Runner\n"
               "X-Plasma-API=DBus\n"
               "X-Plasma-DBusRunner-Service=org.example.runner\n"
               "X-Plasma-DBusRunner-Path=/runner\n");
    file.close();

    const KRunnerDescriptor descriptor = parseKRunnerDescriptor(path);
    QCOMPARE(descriptor.service, QStringLiteral("org.example.runner"));
    QCOMPARE(descriptor.objectPath, QStringLiteral("/runner"));
}

void TestCore::ignoresDisabledAndNonDbusRunners()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("runner.desktop"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("[Desktop Entry]\n"
               "X-Plasma-API=DBus\n"
               "X-Plasma-DBusRunner-Service=org.example.runner\n"
               "X-KDE-PluginInfo-EnabledByDefault=false\n");
    file.close();
    QVERIFY(parseKRunnerDescriptor(path).service.isEmpty());

    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    file.write("[Desktop Entry]\n"
               "X-Plasma-API=Command\n"
               "X-Plasma-DBusRunner-Service=org.example.runner\n");
    file.close();
    QVERIFY(parseKRunnerDescriptor(path).service.isEmpty());
}

void TestCore::krunnerResultsAreAddedAndRunOverDbus()
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
        QSKIP("Session D-Bus is unavailable");
    }

    QTemporaryDir dataDir;
    QVERIFY(dataDir.isValid());
    const QByteArray previousData = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", dataDir.path().toLocal8Bit());

    QTemporaryDir homeDir;
    QVERIFY(homeDir.isValid());
    const QByteArray previousHome = qgetenv("HOME");
    qputenv("HOME", homeDir.path().toLocal8Bit());

    const QString serviceName =
        QStringLiteral("org.example.KestrelTestRunner%1").arg(QCoreApplication::applicationPid());
    const QString runnerDirectory = dataDir.filePath(QStringLiteral("kservices6"));
    QVERIFY(QDir().mkpath(runnerDirectory));
    QFile descriptor(QDir(runnerDirectory).filePath(QStringLiteral("test-runner.desktop")));
    QVERIFY(descriptor.open(QIODevice::WriteOnly | QIODevice::Text));
    descriptor.write(QStringLiteral("[Desktop Entry]\n"
                                    "X-Plasma-API=DBus\n"
                                    "X-Plasma-DBusRunner-Service=%1\n"
                                    "X-Plasma-DBusRunner-Path=/runner\n")
                         .arg(serviceName)
                         .toUtf8());
    descriptor.close();

    qDBusRegisterMetaType<KRunnerRemoteMatch>();
    qDBusRegisterMetaType<KRunnerRemoteMatches>();
    QVERIFY(bus.registerService(serviceName));
    TestKRunner runner;
    QVERIFY(bus.registerObject(QStringLiteral("/runner"), &runner,
                               QDBusConnection::ExportAllSlots));

    {
        SearchModel model;
        model.setQuery(QStringLiteral("calc"));
        const QAbstractItemModel *modelBase = &model;
        QTRY_COMPARE_WITH_TIMEOUT(
            model.data(modelBase->index(0, 0), SearchModel::SourceRole).toString(),
            QStringLiteral("krunner"), 5000);
        QCOMPARE(model.data(modelBase->index(0, 0), SearchModel::NameRole).toString(),
                 QStringLiteral("Calculator result"));
        QCOMPARE(model.data(modelBase->index(0, 0), SearchModel::SubtitleRole).toString(),
                 QStringLiteral("42"));
        QVERIFY(model.launch(0));
        QTRY_COMPARE_WITH_TIMEOUT(runner.runCount(), 1, 5000);
    }

    bus.unregisterObject(QStringLiteral("/runner"));
    bus.unregisterService(serviceName);
    if (previousData.isNull()) {
        qunsetenv("XDG_DATA_HOME");
    } else {
        qputenv("XDG_DATA_HOME", previousData);
    }
    if (previousHome.isNull()) {
        qunsetenv("HOME");
    } else {
        qputenv("HOME", previousHome);
    }
}

QTEST_GUILESS_MAIN(TestCore)
#include "tst_core.moc"
