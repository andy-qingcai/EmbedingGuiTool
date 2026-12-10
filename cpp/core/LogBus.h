#pragma once

#include <QObject>
#include <QString>
#include <QtGlobal>

/// Qt message handler -> GUI log panel, queued so worker threads never touch widgets.
class LogBus : public QObject {
    Q_OBJECT
public:
    static LogBus *instance();
    static void install();
    void post(const QString &line);

signals:
    void message(const QString &line);

private:
    LogBus() = default;
};

void logMessage(QtMsgType type, const QString &text);
