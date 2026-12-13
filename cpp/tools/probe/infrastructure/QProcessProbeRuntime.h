#pragma once

#include "tools/probe/application/Ports.h"
#include "tools/probe/infrastructure/BoundedOutput.h"
#include "tools/probe/infrastructure/ProbeLogFile.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>

class QProcess;
class QTimer;

namespace egt::probe {

/// QProcess-based runtime for one GDB Server and one flash process.
///
/// QProcess is started with a program and an argument list (never a shell).
/// Output is merged, split into lines, capped in memory, written line by line
/// to the per-action log file and reported to the listener. The user's
/// pyOCD/OpenOCD process opens the probe; this class never touches USB, a
/// serial port or a socket.
///
/// Lives on the thread that creates it (the GUI thread in the workbench) and
/// uses that thread's event loop. `stopServer` is asynchronous: SIGTERM /
/// terminate, then kill after `TerminateGraceMs`.
class QProcessProbeRuntime final : public QObject, public ProbeRuntimePort {
    Q_OBJECT
public:
    static constexpr int TerminateGraceMs = 1500;
    static constexpr int MaxLineBytes = 8 * 1024;

    explicit QProcessProbeRuntime(QObject *parent = nullptr);
    ~QProcessProbeRuntime() override;

    void setListener(ProbeRuntimeListener *listener) override;
    QString prepareLogDirectory(const QString &workspaceRoot, QString *error) override;

    void startServer(const QString &program, const QStringList &arguments,
                     const QString &logPath) override;
    void stopServer() override;
    void startFlash(const QString &program, const QStringList &arguments,
                    const QString &logPath) override;

    bool serverRunning() const override;
    bool flashRunning() const override;

    void shutdown(int timeoutMs = 3000) override;

private:
    void connectProcess(QProcess *process, bool server);
    void drain(QProcess *process, bool server);
    void emitLine(bool server, const QString &line);
    void finishServer(int exitCode, int exitStatus);
    void finishFlash(int exitCode, int exitStatus);
    void failServerToStart(const QString &reason);
    void failFlashToStart(const QString &reason);
    void notify(ProbeRuntimeEvent event);
    ProbeProcessResult makeResult(int exitCode, int exitStatus, const QString &logPath,
                                  const BoundedOutput &captured) const;

    ProbeRuntimeListener *m_listener = nullptr;

    QProcess *m_server = nullptr;
    QProcess *m_flash = nullptr;
    QTimer *m_serverStopTimer = nullptr;

    ProbeLogFile m_serverLog;
    ProbeLogFile m_flashLog;
    BoundedOutput m_serverCaptured;
    BoundedOutput m_flashCaptured;
    QByteArray m_serverPending;
    QByteArray m_flashPending;

    QString m_serverLogPath;
    QString m_flashLogPath;
    bool m_shutDown = false;
};

} // namespace egt::probe
