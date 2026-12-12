#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QProcess>
#include <QTimer>

namespace kestrel {

class FileSearchClient : public QObject
{
    Q_OBJECT

public:
    explicit FileSearchClient(QObject *parent = nullptr);
    ~FileSearchClient() override;

    void search(const QString &query);

signals:
    void resultsReady(const QString &query, const QStringList &paths);

private:
    void start(const QString &query);

    QString m_query;
    QProcess *m_process = nullptr;
    /// Coalesces rapid keystrokes so fd/find is spawned once per pause, not once per key.
    QTimer m_debounceTimer;
};

} // namespace kestrel
