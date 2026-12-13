#pragma once

#include "tools/probe/domain/ProbeTypes.h"

#include <QMetaType>
#include <QString>

namespace egt::probe {

/// What the tool is doing right now. `serverRunning` / `flashRunning` in the
/// snapshot are authoritative for the process state; this enum drives labels.
enum class ProbeState {
    Idle,
    ServerStarting,
    ServerRunning,
    ServerStopping,
    FlashRunning,
    Error,
};

/// One line for the pane's log view.
struct ProbeLogEvent {
    qint64 timestampNs = 0;
    QString level; // "info", "warning", "error"
    QString message;
};

/// Immutable view of the probe tool at a moment in time.
struct ProbeSnapshot {
    quint64 revision = 0;
    ProbeState state = ProbeState::Idle;
    ProbeBackend backend = ProbeBackend::PyOcd;

    bool serverRunning = false;
    bool flashRunning = false;

    bool hasFlashResult = false;
    bool lastFlashOk = false;
    int lastExitCode = 0;

    /// Last human-readable status sentence (Chinese).
    QString lastMessage;

    /// Session directory under <workspace>/sessions/probe_<timestamp>/.
    /// Empty until the first start/flash action created it.
    QString logDirectory;
    QString serverLogPath;
    QString flashLogPath;

    bool hasError = false;
    QString error;
};

} // namespace egt::probe

Q_DECLARE_METATYPE(egt::probe::ProbeLogEvent)
Q_DECLARE_METATYPE(egt::probe::ProbeSnapshot)
