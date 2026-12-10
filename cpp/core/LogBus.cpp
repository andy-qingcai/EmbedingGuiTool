#include "core/LogBus.h"

#include <QDateTime>
#include <QMessageLogContext>
#include <QMetaObject>

#include <cstdio>

namespace {
LogBus *g_bus = nullptr;

const char *levelName(QtMsgType type)
{
    switch (type) {
    case QtDebugMsg:
        return "DEBUG";
    case QtInfoMsg:
        return "INFO";
    case QtWarningMsg:
        return "WARN";
    case QtCriticalMsg:
        return "ERROR";
    case QtFatalMsg:
        return "FATAL";
    }
    return "INFO";
}

void handler(QtMsgType type, const QMessageLogContext &, const QString &msg)
{
    const QString line = QStringLiteral("[%1] %2 %3")
                             .arg(QDateTime::currentDateTime().toString("HH:mm:ss.zzz"),
                                  QString::fromLatin1(levelName(type)), msg);
    if (g_bus != nullptr) {
        QMetaObject::invokeMethod(
            g_bus, [line]() { g_bus->post(line); }, Qt::QueuedConnection);
    }
    fprintf(stderr, "%s\n", line.toUtf8().constData());
}
} // namespace

LogBus *LogBus::instance()
{
    if (g_bus == nullptr) {
        g_bus = new LogBus();
    }
    return g_bus;
}

void LogBus::install()
{
    instance();
    qInstallMessageHandler(handler);
}

void LogBus::post(const QString &line)
{
    emit message(line);
}

void logMessage(QtMsgType, const QString &text)
{
    if (g_bus != nullptr) {
        QMetaObject::invokeMethod(
            g_bus, [text]() { g_bus->post(text); }, Qt::QueuedConnection);
    }
}
