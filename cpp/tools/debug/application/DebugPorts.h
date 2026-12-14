#pragma once

#include "domain/ElfSymbols.h"
#include "domain/RspCodec.h"

#include <QByteArray>
#include <QString>

#include <memory>

namespace egt::debug {

/// Result of resuming: the server either accepted the continue (it is running)
/// or the target stopped before the acknowledgement window expired.
struct ContinueOutcome {
    bool stopped = false;
    StopReply stop;
};

/// One open GDB Server connection as the application needs it: typed RSP
/// operations only, no sockets, no state machine, no UI.
///
/// Every method may throw DebugError. Remote errors (``E NN``) leave the
/// connection usable; Connection/Protocol/Timeout errors mean the stream can
/// no longer be trusted and the service closes it.
class DebugSessionPort {
public:
    virtual ~DebugSessionPort() = default;

    virtual StopReply queryStop() = 0;
    virtual RegisterSet readRegisters() = 0;

    virtual QByteArray readMemory(quint64 address, int length) = 0;
    virtual void writeMemory(quint64 address, const QByteArray &data) = 0;

    virtual void setBreakpoint(bool hardware, quint64 address, int size) = 0;
    virtual void clearBreakpoint(bool hardware, quint64 address, int size) = 0;

    /// Continue execution. The call returns as soon as the server accepts the
    /// continue; a stop that happens within the acknowledgement window is
    /// reported in the outcome.
    virtual ContinueOutcome resume() = 0;
    /// Interrupt a running target (0x03, with a vCont;t fallback) and wait for
    /// its stop reply.
    virtual StopReply halt() = 0;
    /// Single-step one instruction and wait for its stop reply.
    virtual StopReply step() = 0;

    /// Reset the target; the returned text is a human-readable note for the log.
    virtual QString reset() = 0;
    /// Run a monitor command through qRcmd; returns its console output.
    virtual QString monitor(const QString &command) = 0;

    /// Close the connection; idempotent.
    virtual void close() = 0;
};

/// Opens a session to a GDB Server; throws DebugError when unreachable.
class DebugSessionFactory {
public:
    virtual ~DebugSessionFactory() = default;

    virtual std::unique_ptr<DebugSessionPort> open(const QString &host, int port) = 0;
};

// ---- symbols and source locations ---------------------------------------------

/// One ``addr2line`` answer for a code address.
///
/// ``lookupOk`` distinguishes "the tool ran" from "the tool was missing or
/// failed"; ``hasFunction``/``hasSource`` say what the tool actually knew.
struct SourceLocation {
    bool lookupOk = false;
    bool hasFunction = false;
    bool hasSource = false;
    quint64 address = 0;
    QString function;
    QString file;
    int line = 0;
    QString error;
};

/// Loads an ELF symbol table from a local file. Implementations must bound the
/// read; a missing or malformed file returns an invalid table with ``error``.
class SymbolLoaderPort {
public:
    virtual ~SymbolLoaderPort() = default;

    virtual ElfSymbolTable load(const QString &path) = 0;
};

/// Turns a code address into function/file:line. Implementations run a
/// configurable external tool; they must bound its output and runtime.
class SourceLocatorPort {
public:
    virtual ~SourceLocatorPort() = default;

    virtual SourceLocation locate(quint64 address) = 0;
};

/// Creates a locator bound to one ELF image and one tool path.
class SourceLocatorFactoryPort {
public:
    virtual ~SourceLocatorFactoryPort() = default;

    virtual std::unique_ptr<SourceLocatorPort> create(const QString &elfPath,
                                                      const QString &toolPath) = 0;
};

} // namespace egt::debug
