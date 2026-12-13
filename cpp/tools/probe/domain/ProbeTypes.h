#pragma once

#include <QString>

namespace egt::probe {

/// The external GDB Server / flash tool this context drives. The probe itself
/// is never opened by EGT: pyOCD or OpenOCD owns the USB debug probe.
enum class ProbeBackend {
    PyOcd,
    OpenOcd,
};

/// pyOCD gdbserver's default; OpenOCD also accepts any free TCP port.
inline constexpr int DefaultGdbPort = 3333;

QString backendId(ProbeBackend backend);
QString backendDisplayName(ProbeBackend backend);
ProbeBackend backendFromId(const QString &id, ProbeBackend fallback = ProbeBackend::PyOcd);

/// The command name used when the user has not typed an executable path.
QString defaultExecutable(ProbeBackend backend);

/// Everything needed to start a GDB Server or flash an image.
///
/// Only the fields of the selected backend are meaningful: `target` for
/// pyOCD, `openocdConfig` for OpenOCD. `executable` is a bare command name
/// (resolved through PATH) or an absolute path; it is handed to QProcess as
/// a program, never through a shell.
struct ProbeConfig {
    ProbeBackend backend = ProbeBackend::PyOcd;
    QString executable;
    QString target;
    QString openocdConfig;
    int gdbPort = DefaultGdbPort;
    QString image;
};

/// What the backend is told to talk to: the pyOCD target/board name or the
/// OpenOCD config file. Empty when the user has not filled it in yet.
QString configTargetText(const ProbeConfig &config);

/// Empty when the configuration can start a GDB Server; otherwise one
/// Chinese sentence naming the first problem.
QString validateServerConfig(const ProbeConfig &config);

/// Empty when the configuration can flash/verify an image; otherwise one
/// Chinese sentence naming the first problem. An image must exist.
QString validateFlashConfig(const ProbeConfig &config);

} // namespace egt::probe
