#pragma once

#include <QString>
#include <QStringList>

namespace egt::probe {

/// How an external process ended.
enum class ProbeExitStatus {
    Normal,       // QProcess::NormalExit
    Crashed,      // QProcess::CrashExit (a signal or kill)
    FailedToStart, // the executable could not be launched
};

/// Outcome of one flash invocation, or the final state of a server process.
struct ProbeProcessResult {
    bool ok = false;
    int exitCode = 0;
    ProbeExitStatus status = ProbeExitStatus::Normal;
    /// Last non-empty output lines (bounded); empty on success.
    QString summary;
    QString logPath;
};

/// Event the runtime reports to its single listener. All events are delivered
/// on the runtime's thread; the presentation bridge marshals them to the GUI.
struct ProbeRuntimeEvent {
    enum class Kind {
        Log,
        ServerStarted,
        ServerStopped,
        ServerFailed,
        FlashFinished,
    };

    Kind kind = Kind::Log;
    qint64 timestampNs = 0;
    QString level;
    QString message;
    ProbeProcessResult result;
};

/// Observer of the process runtime. Callbacks must return quickly and must
/// not call back into the runtime synchronously.
class ProbeRuntimeListener {
public:
    virtual ~ProbeRuntimeListener() = default;
    virtual void onRuntimeEvent(const ProbeRuntimeEvent &event) = 0;
};

/// External process/file adapter as the application layer sees it.
///
/// The production implementation is QProcess-based; tests inject a fake. The
/// runtime never opens a debug probe or a serial port: it only launches the
/// user's pyOCD/OpenOCD command line and writes its output to a log file.
class ProbeRuntimePort {
public:
    virtual ~ProbeRuntimePort() = default;

    /// There is one listener; pass nullptr to detach.
    virtual void setListener(ProbeRuntimeListener *listener) = 0;

    /// Create <workspace>/sessions/probe_<timestamp>/ and return its path.
    /// Returns an empty string and fills `error` on failure.
    virtual QString prepareLogDirectory(const QString &workspaceRoot, QString *error) = 0;

    virtual void startServer(const QString &program, const QStringList &arguments,
                             const QString &logPath) = 0;
    /// Terminate the server, then kill it after a short grace period.
    virtual void stopServer() = 0;
    virtual void startFlash(const QString &program, const QStringList &arguments,
                            const QString &logPath) = 0;

    virtual bool serverRunning() const = 0;
    virtual bool flashRunning() const = 0;

    /// Stop both processes (terminate, then kill) and close the logs.
    virtual void shutdown(int timeoutMs = 3000) = 0;
};

} // namespace egt::probe
