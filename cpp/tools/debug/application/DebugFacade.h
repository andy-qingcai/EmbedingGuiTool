#pragma once

#include "application/DebugDtos.h"

#include <QString>
#include <QVector>

#include <functional>
#include <optional>

namespace egt::debug {

/// pyOCD gdbserver's default address; J-Link and OpenOCD accept any port.
inline constexpr char DefaultHost[] = "127.0.0.1";
inline constexpr int DefaultPort = 3333;

/// A mistaken memory-length input must not ask the server for gigabytes.
inline constexpr int MaxMemoryBytes = 64 * 1024;
/// Monitor commands are short ASCII text; qRcmd hex doubles the packet size.
inline constexpr int MaxMonitorBytes = 512;
/// Console output per monitor command, kept bounded.
inline constexpr int MaxMonitorOutput = 64 * 1024;
/// Breakpoint sizes Cortex-M GDB Servers accept (Thumb 16-bit and word).
inline constexpr int DefaultBreakpointSize = 4;
/// A user can create these one at a time; cap the list so it stays bounded.
inline constexpr int MaxBreakpoints = 256;
/// Symbol rows a single query may return; the table stays responsive.
inline constexpr int MaxSymbolRows = 500;
/// The ELF path and the addr2line tool path are filesystem strings.
inline constexpr int MaxElfPathBytes = 4096;
inline constexpr int MaxToolPathBytes = 4096;

/// Observer of the debug session. All methods run on the debug-worker thread.
/// Callbacks must return quickly, must not touch widgets and must not block on
/// a synchronous request (``disconnect`` / ``shutdown``).
class DebugListener {
public:
    virtual ~DebugListener() = default;

    /// State, registers, memory, breakpoints or the last error changed.
    virtual void onSnapshot(const DebugSnapshot &snapshot) = 0;

    /// One human-readable line about what the worker did or failed to do.
    virtual void onLog(const DebugLogEvent &event) = 0;
};

using DebugUnsubscribe = std::function<void()>;

/// Outcome of a synchronous facade request. A refusal is returned, never
/// thrown out of the facade: a Qt slot must not let an exception escape.
struct DebugRequestResult {
    enum class Status {
        Ok,
        InvalidArgument,
        NotConnected,
        Running,
        Shutdown,
        Failed,
    };

    Status status = Status::Ok;
    QString message;

    bool ok() const { return status == Status::Ok; }
    explicit operator bool() const { return ok(); }

    static DebugRequestResult success() { return {}; }
    static DebugRequestResult failure(Status status, QString message)
    {
        return DebugRequestResult{status, std::move(message)};
    }
    static DebugRequestResult failure(QString message)
    {
        return DebugRequestResult{Status::Failed, std::move(message)};
    }
};

/// Use cases of the GDB debug context, as seen by the display.
///
/// Threading contract:
/// * One ``debug-worker`` thread owns the QTcpSocket, the RSP request loop and
///   the current session. Nothing else reads or writes the socket.
/// * Every request below validates its arguments synchronously, enqueues a
///   bounded command and returns at once; the outcome arrives through the
///   listener and the snapshot. ``disconnect`` is synchronous (it waits
///   briefly for the worker to close the socket).
/// * ``snapshot`` / ``subscribe`` / ``shutdown`` are safe from any thread.
///
/// Nothing here touches a debug probe: the tool only opens a TCP connection to
/// a GDB Server the user is already running, and only on a user action.
class DebugApi {
public:
    virtual ~DebugApi() = default;

    // ---- connection ---------------------------------------------------------
    virtual DebugRequestResult connect(const QString &host, int port) = 0;
    /// Close the GDB session and wait briefly for the worker. Idempotent.
    virtual DebugRequestResult disconnect() = 0;

    // ---- execution ----------------------------------------------------------
    virtual DebugRequestResult halt() = 0;
    virtual DebugRequestResult resume() = 0;
    virtual DebugRequestResult step() = 0;
    /// R00 with a ``monitor reset halt`` fallback.
    virtual DebugRequestResult reset() = 0;

    // ---- registers / memory -------------------------------------------------
    virtual DebugRequestResult readRegisters() = 0;
    virtual DebugRequestResult readMemory(quint64 address, int length) = 0;
    virtual DebugRequestResult writeMemory(quint64 address, const QByteArray &data) = 0;

    // ---- breakpoints / monitor ---------------------------------------------
    virtual DebugRequestResult setBreakpoint(quint64 address, bool hardware,
                                             int size = DefaultBreakpointSize) = 0;
    virtual DebugRequestResult clearBreakpoint(quint64 address, bool hardware,
                                               int size = DefaultBreakpointSize) = 0;
    virtual DebugRequestResult monitor(const QString &command) = 0;

    // ---- ELF symbols / source locations ------------------------------------
    /// Load an ELF symbol table and configure its ``addr2line`` companion.
    /// Only a user action calls this; the worker reads the file (bounded) and
    /// never touches the target. Symbols survive disconnect.
    virtual DebugRequestResult loadElf(const QString &path,
                                       const QString &addr2linePath = QString()) = 0;
    /// Forget the loaded symbols and source locator. Does not touch any file
    /// or the target; idempotent.
    virtual DebugRequestResult clearElf() = 0;

    /// Metadata of the currently loaded table (path, count, revision, error).
    virtual DebugSymbolInfo symbolInfo() const = 0;
    /// Case-insensitive substring search over symbol names. An empty filter
    /// lists from the beginning. ``limit`` is clamped to MaxSymbolRows.
    virtual QVector<ElfSymbol> symbols(const QString &filter = QString(),
                                       int limit = MaxSymbolRows) const = 0;
    /// The function-like symbol covering ``address``, if any.
    virtual std::optional<ElfSymbol> functionAt(quint64 address) const = 0;

    // ---- observation --------------------------------------------------------
    virtual DebugSnapshot snapshot() const = 0;
    virtual DebugUnsubscribe subscribe(DebugListener *listener) = 0;

    /// Stop the worker, close the session and drop every listener. Idempotent
    /// and safe to call again; a shut-down service is not restartable.
    virtual void shutdown(int timeoutMs = 3000) = 0;
};

} // namespace egt::debug
