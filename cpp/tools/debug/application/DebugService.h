#pragma once

#include "application/DebugFacade.h"
#include "application/DebugPorts.h"

#include "domain/ElfSymbols.h"

#include <QByteArray>
#include <QString>
#include <QVector>

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace egt::debug {

/// The GDB debug application service: synchronous checks, one worker, one
/// session.
///
/// One ``debug-worker`` thread owns the QTcpSocket and runs every RSP request;
/// the GUI only enqueues commands. The mutex guards the published snapshot,
/// the session handle and the listener list. It is never held while a socket
/// is read or a listener runs, so a listener may call ``snapshot()`` freely.
class DebugService final : public DebugApi {
public:
    /// ``symbolLoader`` / ``locatorFactory`` are optional: without them the
    /// session, registers, memory and breakpoints still work, while the ELF
    /// layer reports that it is not configured (it never guesses).
    explicit DebugService(std::unique_ptr<DebugSessionFactory> factory,
                          std::unique_ptr<SymbolLoaderPort> symbolLoader = nullptr,
                          std::unique_ptr<SourceLocatorFactoryPort> locatorFactory = nullptr);
    ~DebugService() override;

    DebugRequestResult connect(const QString &host, int port) override;
    DebugRequestResult disconnect() override;

    DebugRequestResult halt() override;
    DebugRequestResult resume() override;
    DebugRequestResult step() override;
    DebugRequestResult reset() override;

    DebugRequestResult readRegisters() override;
    DebugRequestResult readMemory(quint64 address, int length) override;
    DebugRequestResult writeMemory(quint64 address, const QByteArray &data) override;

    DebugRequestResult setBreakpoint(quint64 address, bool hardware,
                                     int size = DefaultBreakpointSize) override;
    DebugRequestResult clearBreakpoint(quint64 address, bool hardware,
                                       int size = DefaultBreakpointSize) override;
    DebugRequestResult monitor(const QString &command) override;

    DebugRequestResult loadElf(const QString &path,
                               const QString &addr2linePath = QString()) override;
    DebugRequestResult clearElf() override;
    DebugSymbolInfo symbolInfo() const override;
    QVector<ElfSymbol> symbols(const QString &filter = QString(),
                               int limit = MaxSymbolRows) const override;
    std::optional<ElfSymbol> functionAt(quint64 address) const override;

    DebugSnapshot snapshot() const override;
    DebugUnsubscribe subscribe(DebugListener *listener) override;

    void shutdown(int timeoutMs = 3000) override;

private:
    struct DisconnectSignal {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };

    struct Command {
        enum class Kind {
            Connect,
            Disconnect,
            Halt,
            Resume,
            Step,
            Reset,
            ReadRegisters,
            ReadMemory,
            WriteMemory,
            SetBreakpoint,
            ClearBreakpoint,
            Monitor,
            LoadElf,
            ClearElf,
            StopWorker,
        };

        Kind kind = Kind::Connect;
        QString host;
        int port = 0;
        quint64 address = 0;
        int length = 0;
        QByteArray data;
        bool hardware = true;
        int size = DefaultBreakpointSize;
        QString monitor;
        QString path;
        QString tool;
        std::shared_ptr<DisconnectSignal> disconnectSignal;
    };

    enum class PostResult { Accepted, Full, Shutdown };

    PostResult post(Command command);
    DebugRequestResult postRequest(Command command);
    void postStop();
    bool waitFinished(int timeoutMs);
    void joinWorker();
    bool onWorkerThread() const;

    void run();
    void execute(const Command &command);

    void handleConnect(const QString &host, int port);
    void handleDisconnect();
    void handleHalt();
    void handleResume();
    void handleStep();
    void handleReset();
    void handleReadRegisters();
    void handleReadMemory(quint64 address, int length);
    void handleWriteMemory(quint64 address, const QByteArray &data);
    void handleSetBreakpoint(quint64 address, bool hardware, int size);
    void handleClearBreakpoint(quint64 address, bool hardware, int size);
    void handleMonitor(const QString &command);
    void handleLoadElf(const QString &path, const QString &tool);
    void handleClearElf();

    std::shared_ptr<DebugSessionPort> sessionLocked() const;
    void refreshRegisters(const std::shared_ptr<DebugSessionPort> &session, QString *warning);
    /// Resolve the PC in the published registers against the loaded ELF and
    /// the addr2line locator. Worker thread only; no mutex is held while the
    /// external tool runs.
    DebugPcInfo makePcInfo();
    void clearPcInfoLocked();
    void disconnectNow();

    void publish();
    void log(const QString &level, const QString &message);
    /// Record a failure; ``fatal`` closes the session and sets state Error.
    void fail(const QString &message, bool fatal);
    void closeSession();
    /// Close from a non-worker thread without destroying the session there.
    void abortSession();
    void resetAfterStop();
    void clearErrorLocked();


    std::unique_ptr<DebugSessionFactory> m_factory;
    std::unique_ptr<SymbolLoaderPort> m_symbolLoader;
    std::unique_ptr<SourceLocatorFactoryPort> m_locatorFactory;

    mutable std::mutex m_mutex;
    std::condition_variable m_commandReady;
    std::condition_variable m_finishedCv;
    std::deque<Command> m_commands;
    static constexpr int MaxCommands = 256;

    std::thread m_worker;
    bool m_finished = false;
    bool m_shutDown = false;
    std::shared_ptr<bool> m_alive;

    QVector<DebugListener *> m_listeners;
    DebugSnapshot m_snapshot;
    std::shared_ptr<DebugSessionPort> m_session;

    /// Guarded by m_mutex: the loaded table is read by GUI symbol queries.
    ElfSymbolTable m_elf;
    DebugSymbolInfo m_symbolInfo;
    /// Worker-only: the locator built for the loaded ELF.
    std::unique_ptr<SourceLocatorPort> m_locator;
    /// Worker-only one-entry cache keyed by symbol revision and PC.
    bool m_locationCacheValid = false;
    quint64 m_locationCacheRevision = 0;
    quint64 m_locationCacheAddress = 0;
    SourceLocation m_locationCache;
};

} // namespace egt::debug
