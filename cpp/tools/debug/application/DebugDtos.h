#pragma once

#include "domain/RspCodec.h"

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QVector>

namespace egt::debug {

/// Where the session is; the pane maps each value to a badge.
enum class DebugState {
    Disconnected,
    Connecting,
    Halted,
    Running,
    Error,
};

/// The latest memory read (or write read-back) the pane should display.
struct DebugMemoryView {
    bool valid = false;
    quint64 address = 0;
    QByteArray data;
    QString error;
};

/// A breakpoint this tool set through the GDB Server.
struct DebugBreakpoint {
    quint64 address = 0;
    bool hardware = true;
    int size = 4;
};

/// One line for the pane's monitor/log area; ``level`` is info/warning/error.
struct DebugLogEvent {
    qint64 timestampNs = 0;
    QString level;
    QString message;
};

/// Immutable view of the GDB session at a moment in time.
struct DebugSnapshot {
    quint64 revision = 0;
    DebugState state = DebugState::Disconnected;
    QString host = QStringLiteral("127.0.0.1");
    int port = 3333;
    bool connected = false;
    bool running = false;

    bool hasStop = false;
    StopReply stop;

    bool registersValid = false;
    QVector<RegisterValue> registers;

    DebugMemoryView memory;
    QVector<DebugBreakpoint> breakpoints;
    QString lastMonitorOutput;

    bool hasError = false;
    QString error;

    /// Requests posted and replies observed; useful in logs and tests.
    quint64 commandsSent = 0;
    quint64 repliesReceived = 0;
};

} // namespace egt::debug

Q_DECLARE_METATYPE(egt::debug::DebugLogEvent)
Q_DECLARE_METATYPE(egt::debug::DebugSnapshot)
