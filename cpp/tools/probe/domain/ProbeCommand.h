#pragma once

#include "tools/probe/domain/ProbeTypes.h"

#include <QString>
#include <QStringList>

namespace egt::probe {

/// One external command as an argument vector. There is deliberately no
/// shell string: `program` and each argument are passed to QProcess verbatim,
/// so spaces or quotes inside a path cannot turn into extra arguments.
struct ProbeCommand {
    QString program;
    QStringList arguments;

    /// Human-readable rendering for logs and the pane. Never executed.
    QString displayText() const;
};

/// `pyocd gdbserver --target <target> --port <port>` /
/// `openocd -f <cfg> -c "gdb_port <port>"`.
/// Throws std::runtime_error (Chinese) when the configuration is invalid.
ProbeCommand buildServerCommand(const ProbeConfig &config);

/// `pyocd flash --target <target> <image>` /
/// `openocd -f <cfg> -c "program <image> verify reset exit"`.
/// Throws std::runtime_error (Chinese) when the configuration is invalid or
/// the image file does not exist.
ProbeCommand buildFlashCommand(const ProbeConfig &config);

} // namespace egt::probe
