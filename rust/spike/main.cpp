// Phase 1 spike harness: loads the Kestrel.Spike QML module, polls the
// root item's passed/failed properties, and exits 0/1 accordingly.
// A 15 s watchdog turns a hung spike into a failure instead of a hang.

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTimer>

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);

    QQmlApplicationEngine engine;
    QObject::connect(
        &engine, &QQmlApplicationEngine::warnings, [](const QList<QQmlError> &warnings) {
            for (const QQmlError &error : warnings)
                fprintf(stderr, "QML: %s\n", qPrintable(error.toString()));
        });
    engine.loadFromModule(QStringLiteral("Kestrel.Spike"), QStringLiteral("Main"));
    if (engine.rootObjects().isEmpty()) {
        fprintf(stderr, "SPIKE FAIL: could not load Kestrel.Spike/Main\n");
        return 1;
    }

    QObject *root = engine.rootObjects().constFirst();

    auto *poll = new QTimer(&app);
    QObject::connect(poll, &QTimer::timeout, &app, [root]() {
        if (root->property("failed").toBool()) {
            fprintf(stderr, "SPIKE FAIL: %s\n",
                    qPrintable(root->property("failureReason").toString()));
            QCoreApplication::exit(1);
        } else if (root->property("passed").toBool()) {
            printf("SPIKE PASS (harness)\n");
            QCoreApplication::exit(0);
        }
    });
    poll->start(100);

    QTimer::singleShot(15000, &app, []() {
        fprintf(stderr, "SPIKE FAIL: watchdog timeout\n");
        QCoreApplication::exit(1);
    });

    return app.exec();
}
