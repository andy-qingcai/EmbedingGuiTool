#include "tools/probe/infrastructure/QProcessProbeRuntime.h"

#include "platform/ProcessUtils.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTimer>

#include <algorithm>

namespace egt::probe {

namespace {

constexpr qint64 NowNs = 1000000LL;

QString defaultHeader(const QString &what, const QString &program, const QStringList &arguments)
{
    QStringList parts;
    parts.reserve(arguments.size() + 1);
    parts.append(program);
    for (const QString &argument : arguments) {
        parts.append(argument);
    }
    return QStringLiteral("%1：%2（开始于 %3）")
        .arg(what, parts.join(QLatin1Char(' ')),
             QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
}

QString statusText(int exitStatus)
{
    return exitStatus == static_cast<int>(QProcess::NormalExit) ? QStringLiteral("正常退出")
                                                                : QStringLiteral("异常结束");
}

} // namespace

QProcessProbeRuntime::QProcessProbeRuntime(QObject *parent) : QObject(parent)
{
    m_serverStopTimer = new QTimer(this);
    m_serverStopTimer->setSingleShot(true);
    connect(m_serverStopTimer, &QTimer::timeout, this, [this] {
        if (m_server != nullptr && m_server->state() != QProcess::NotRunning) {
            m_server->kill();
        }
    });
}

QProcessProbeRuntime::~QProcessProbeRuntime()
{
    shutdown(2000);
}

void QProcessProbeRuntime::setListener(ProbeRuntimeListener *listener)
{
    m_listener = listener;
}

QString QProcessProbeRuntime::prepareLogDirectory(const QString &workspaceRoot, QString *error)
{
    const QString root = workspaceRoot.trimmed();
    if (root.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("未设置工作区，无法写入探针日志。");
        }
        return {};
    }
    QDir workspace(root);
    if (!workspace.mkpath(QStringLiteral("sessions"))) {
        if (error != nullptr) {
            *error = QStringLiteral("无法创建 sessions 目录：%1")
                         .arg(workspace.filePath(QStringLiteral("sessions")));
        }
        return {};
    }
    const QDir sessions(workspace.filePath(QStringLiteral("sessions")));
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    QString name = QStringLiteral("probe_%1").arg(stamp);
    int suffix = 2;
    while (QFileInfo::exists(sessions.filePath(name))) {
        name = QStringLiteral("probe_%1_%2").arg(stamp).arg(suffix);
        ++suffix;
    }
    const QString path = sessions.filePath(name);
    if (!QDir().mkpath(path)) {
        if (error != nullptr) {
            *error = QStringLiteral("无法创建探针日志目录：%1").arg(path);
        }
        return {};
    }
    return path;
}

void QProcessProbeRuntime::startServer(const QString &program, const QStringList &arguments,
                                       const QString &logPath)
{
    if (m_shutDown) {
        return;
    }
    if (m_server != nullptr) {
        if (m_server->state() != QProcess::NotRunning) {
            ProbeRuntimeEvent event;
            event.kind = ProbeRuntimeEvent::Kind::ServerFailed;
            event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
            event.level = QStringLiteral("error");
            event.message = QStringLiteral("GDB Server 已在运行，请先停止。");
            notify(event);
            return;
        }
        m_server->deleteLater();
        m_server = nullptr;
    }

    m_serverLogPath = logPath;
    QString error;
    if (!m_serverLog.open(logPath,
                          defaultHeader(QStringLiteral("GDB Server 命令"), program, arguments),
                          &error)) {
        ProbeRuntimeEvent event;
        event.kind = ProbeRuntimeEvent::Kind::ServerFailed;
        event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
        event.level = QStringLiteral("error");
        event.message = QStringLiteral("GDB Server 启动失败：%1").arg(error);
        event.result.logPath = logPath;
        notify(event);
        return;
    }

    m_serverCaptured.clear();
    m_serverPending.clear();

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    egt::hideChildConsole(process);
    m_server = process;
    connectProcess(process, true);
    process->start(program, arguments);
}

void QProcessProbeRuntime::stopServer()
{
    if (m_server == nullptr || m_server->state() == QProcess::NotRunning) {
        return;
    }
    m_server->terminate();
    m_serverStopTimer->start(TerminateGraceMs);
}

void QProcessProbeRuntime::startFlash(const QString &program, const QStringList &arguments,
                                      const QString &logPath)
{
    if (m_shutDown) {
        return;
    }
    if (m_flash != nullptr) {
        if (m_flash->state() != QProcess::NotRunning) {
            ProbeRuntimeEvent event;
            event.kind = ProbeRuntimeEvent::Kind::FlashFinished;
            event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
            event.level = QStringLiteral("error");
            event.result.ok = false;
            event.result.status = ProbeExitStatus::FailedToStart;
            event.result.summary = QStringLiteral("烧录进程已在运行。");
            event.result.logPath = m_flashLogPath;
            notify(event);
            return;
        }
        m_flash->deleteLater();
        m_flash = nullptr;
    }

    m_flashLogPath = logPath;
    QString error;
    if (!m_flashLog.open(logPath,
                         defaultHeader(QStringLiteral("烧录命令"), program, arguments), &error)) {
        ProbeRuntimeEvent event;
        event.kind = ProbeRuntimeEvent::Kind::FlashFinished;
        event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
        event.level = QStringLiteral("error");
        event.result.ok = false;
        event.result.status = ProbeExitStatus::FailedToStart;
        event.result.summary = QStringLiteral("无法写入烧录日志：%1").arg(error);
        event.result.logPath = logPath;
        notify(event);
        return;
    }

    m_flashCaptured.clear();
    m_flashPending.clear();

    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    egt::hideChildConsole(process);
    m_flash = process;
    connectProcess(process, false);
    process->start(program, arguments);
}

bool QProcessProbeRuntime::serverRunning() const
{
    return m_server != nullptr && m_server->state() != QProcess::NotRunning;
}

bool QProcessProbeRuntime::flashRunning() const
{
    return m_flash != nullptr && m_flash->state() != QProcess::NotRunning;
}

void QProcessProbeRuntime::connectProcess(QProcess *process, bool server)
{
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process, server] {
        drain(process, server);
    });
    connect(process, &QProcess::started, this, [this, process, server] {
        if (server && m_server == process) {
            ProbeRuntimeEvent event;
            event.kind = ProbeRuntimeEvent::Kind::ServerStarted;
            event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
            event.level = QStringLiteral("info");
            event.message = QStringLiteral("GDB Server 进程已启动。");
            event.result.logPath = m_serverLogPath;
            notify(event);
        }
    });
    connect(process, &QProcess::finished, this,
            [this, process, server](int exitCode, QProcess::ExitStatus status) {
                if (server && m_server == process) {
                    finishServer(exitCode, static_cast<int>(status));
                } else if (!server && m_flash == process) {
                    finishFlash(exitCode, static_cast<int>(status));
                }
            });
    connect(process, &QProcess::errorOccurred, this,
            [this, process, server](QProcess::ProcessError error) {
                if (error != QProcess::FailedToStart) {
                    return;
                }
                if (server && m_server == process) {
                    failServerToStart(process->errorString());
                } else if (!server && m_flash == process) {
                    failFlashToStart(process->errorString());
                }
            });
}

void QProcessProbeRuntime::drain(QProcess *process, bool server)
{
    QByteArray chunk = process->readAllStandardOutput();
    QByteArray &pending = server ? m_serverPending : m_flashPending;
    pending += chunk;

    for (;;) {
        const int index = pending.indexOf('\n');
        if (index < 0) {
            break;
        }
        QByteArray line = pending.left(index);
        pending.remove(0, index + 1);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        emitLine(server, QString::fromUtf8(line));
    }
    // A child that never emits a newline must not grow the pending buffer.
    while (pending.size() > MaxLineBytes) {
        const QByteArray line = pending.left(MaxLineBytes);
        pending.remove(0, MaxLineBytes);
        emitLine(server, QString::fromUtf8(line) + QStringLiteral("…"));
    }
}

void QProcessProbeRuntime::emitLine(bool server, const QString &rawLine)
{
    const QString line = rawLine.trimmed();
    if (line.isEmpty()) {
        return;
    }
    BoundedOutput &captured = server ? m_serverCaptured : m_flashCaptured;
    ProbeLogFile &log = server ? m_serverLog : m_flashLog;
    captured.appendLine(line);
    log.writeLine(QStringLiteral("info"), line);

    ProbeRuntimeEvent event;
    event.kind = ProbeRuntimeEvent::Kind::Log;
    event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
    event.level = QStringLiteral("info");
    event.message = line;
    event.result.logPath = server ? m_serverLogPath : m_flashLogPath;
    notify(event);
}

void QProcessProbeRuntime::finishServer(int exitCode, int exitStatus)
{
    QProcess *process = m_server;
    if (process == nullptr) {
        return;
    }
    drain(process, true);
    if (!m_serverPending.isEmpty()) {
        emitLine(true, QString::fromUtf8(m_serverPending));
        m_serverPending.clear();
    }
    m_serverLog.writeLine(QStringLiteral("info"),
                          QStringLiteral("进程结束：%1（退出码 %2）")
                              .arg(statusText(exitStatus))
                              .arg(exitCode));
    ProbeProcessResult result = makeResult(exitCode, exitStatus, m_serverLogPath, m_serverCaptured);
    result.logPath = m_serverLogPath;
    m_serverLog.close();

    m_server = nullptr;
    m_serverStopTimer->stop();
    process->deleteLater();

    ProbeRuntimeEvent event;
    event.kind = ProbeRuntimeEvent::Kind::ServerStopped;
    event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
    event.level = result.ok ? QStringLiteral("info") : QStringLiteral("warning");
    event.message = statusText(exitStatus);
    event.result = result;
    notify(event);
}

void QProcessProbeRuntime::finishFlash(int exitCode, int exitStatus)
{
    QProcess *process = m_flash;
    if (process == nullptr) {
        return;
    }
    drain(process, false);
    if (!m_flashPending.isEmpty()) {
        emitLine(false, QString::fromUtf8(m_flashPending));
        m_flashPending.clear();
    }
    m_flashLog.writeLine(QStringLiteral("info"),
                         QStringLiteral("进程结束：%1（退出码 %2）")
                             .arg(statusText(exitStatus))
                             .arg(exitCode));
    ProbeProcessResult result = makeResult(exitCode, exitStatus, m_flashLogPath, m_flashCaptured);
    result.logPath = m_flashLogPath;
    m_flashLog.close();

    m_flash = nullptr;
    process->deleteLater();

    ProbeRuntimeEvent event;
    event.kind = ProbeRuntimeEvent::Kind::FlashFinished;
    event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
    event.level = result.ok ? QStringLiteral("info") : QStringLiteral("error");
    event.message = result.summary;
    event.result = result;
    notify(event);
}

void QProcessProbeRuntime::failServerToStart(const QString &reason)
{
    QProcess *process = m_server;
    if (process == nullptr) {
        return;
    }
    m_server = nullptr;
    m_serverStopTimer->stop();
    process->deleteLater();
    m_serverLog.writeLine(QStringLiteral("error"), QStringLiteral("启动失败：%1").arg(reason));
    m_serverLog.close();

    ProbeRuntimeEvent event;
    event.kind = ProbeRuntimeEvent::Kind::ServerFailed;
    event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
    event.level = QStringLiteral("error");
    event.message = QStringLiteral("GDB Server 启动失败：%1").arg(reason);
    event.result.status = ProbeExitStatus::FailedToStart;
    event.result.summary = reason;
    event.result.logPath = m_serverLogPath;
    notify(event);
}

void QProcessProbeRuntime::failFlashToStart(const QString &reason)
{
    QProcess *process = m_flash;
    if (process == nullptr) {
        return;
    }
    m_flash = nullptr;
    process->deleteLater();
    m_flashLog.writeLine(QStringLiteral("error"), QStringLiteral("启动失败：%1").arg(reason));
    m_flashLog.close();

    ProbeRuntimeEvent event;
    event.kind = ProbeRuntimeEvent::Kind::FlashFinished;
    event.timestampNs = QDateTime::currentMSecsSinceEpoch() * NowNs;
    event.level = QStringLiteral("error");
    event.result.ok = false;
    event.result.status = ProbeExitStatus::FailedToStart;
    event.result.summary = reason;
    event.result.logPath = m_flashLogPath;
    event.message = reason;
    notify(event);
}

ProbeProcessResult QProcessProbeRuntime::makeResult(int exitCode, int exitStatus,
                                                    const QString &logPath,
                                                    const BoundedOutput &captured) const
{
    ProbeProcessResult result;
    result.exitCode = exitCode;
    result.status = exitStatus == static_cast<int>(QProcess::NormalExit)
                        ? ProbeExitStatus::Normal
                        : ProbeExitStatus::Crashed;
    result.ok = result.status == ProbeExitStatus::Normal && exitCode == 0;
    result.logPath = logPath;
    if (!result.ok) {
        QStringList tail;
        const QStringList lines = captured.lines();
        for (int index = static_cast<int>(lines.size()) - 1; index >= 0; --index) {
            const QString &line = lines.at(index);
            if (line.trimmed().isEmpty()) {
                continue;
            }
            tail.prepend(line);
            if (tail.size() >= 5) {
                break;
            }
        }
        result.summary = tail.join(QStringLiteral(" | "));
        if (result.summary.isEmpty()) {
            result.summary = QStringLiteral("退出码 %1").arg(exitCode);
        }
        if (result.summary.size() > 400) {
            result.summary.truncate(400);
            result.summary += QStringLiteral("…");
        }
    }
    return result;
}

void QProcessProbeRuntime::notify(ProbeRuntimeEvent event)
{
    if (m_listener == nullptr || m_shutDown) {
        return;
    }
    m_listener->onRuntimeEvent(event);
}

void QProcessProbeRuntime::shutdown(int timeoutMs)
{
    m_shutDown = true;
    if (m_serverStopTimer != nullptr) {
        m_serverStopTimer->stop();
    }

    const auto stop = [timeoutMs](QProcess *&process, ProbeLogFile &log) {
        if (process == nullptr) {
            log.close();
            return;
        }
        QObject::disconnect(process, nullptr, nullptr, nullptr);
        if (process->state() != QProcess::NotRunning) {
            process->terminate();
            if (!process->waitForFinished(std::max(timeoutMs, 1))) {
                process->kill();
                process->waitForFinished(1000);
            }
        }
        log.close();
        delete process;
        process = nullptr;
    };

    stop(m_server, m_serverLog);
    stop(m_flash, m_flashLog);
    m_serverPending.clear();
    m_flashPending.clear();
}

} // namespace egt::probe
