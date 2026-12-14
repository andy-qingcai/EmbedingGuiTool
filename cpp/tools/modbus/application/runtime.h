#pragma once

#include "tools/modbus/application/dtos.h"
#include "tools/modbus/application/facade.h"
#include "tools/modbus/application/ports.h"
#include "tools/modbus/domain/mbap.h"
#include "tools/modbus/domain/rtu.h"

#include <QByteArray>
#include <QThread>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace egt::modbus {

class ModbusWorker;

/// The modbus-worker runtime: one thread owns the transport, the transaction
/// and the counters.
///
/// A single request is in flight at a time. TCP correlates the reply by the
/// transaction id encoded in MBAP; RTU relies on its single in-flight rule and
/// the configured unit id. State and the published snapshot are guarded by one
/// mutex; listeners are always called outside it so they may read `snapshot()`
/// or post another command.
///
/// The runtime never opens anything by itself: `requestConnect` and
/// `requestSubmit` are posted only by the facade after a user action.
class ModbusRuntime {
public:
    explicit ModbusRuntime(ModbusTransportFactory transportFactory, int commandCapacity = 32,
                           double pollIntervalSeconds = 0.01);
    ~ModbusRuntime();

    ModbusRuntime(const ModbusRuntime &) = delete;
    ModbusRuntime &operator=(const ModbusRuntime &) = delete;

    void requestConnect(const ModbusConnectionConfig &config);
    void requestDisconnect();
    void requestSubmit(const ModbusRequest &request);

    ModbusSnapshot snapshot() const;

    Unsubscribe addListener(ModbusListener *listener);
    void dropListeners();

    bool stop(double timeoutSeconds);

private:
    friend class ModbusWorker;

    struct Command {
        enum class Kind { Connect, Disconnect, Submit };
        Kind kind = Kind::Disconnect;
        ModbusConnectionConfig config;
        ModbusRequest request;
    };

    void kick();
    void drainCommands();
    void pollTick();
    void shutdownWorker();

    void handle(const Command &command);
    void handleConnect(const ModbusConnectionConfig &config);
    void handleDisconnect();
    void handleSubmit(const ModbusRequest &request);
    void handleIncoming(const QByteArray &bytes);
    void checkTimeout();
    void completeResponse(const ModbusResponse &response, const QByteArray &rawFrame,
                          quint16 transactionId);
    void failPendingProtocol(const QString &detail);
    void failOpen(const QString &detail);
    void failConnection(const QString &detail);
    void closeTransport();
    void noteParserNoise();

    ModbusSnapshot snapshotLocked() const;
    void publish(const std::optional<ModbusLogEvent> &log = std::nullopt);
    void publishLog(ModbusLogLevel level, const QString &text);

    ModbusTransportFactory m_transportFactory;
    int m_commandCapacity;
    double m_pollIntervalSeconds;

    mutable std::mutex m_mutex;
    std::condition_variable m_commandCv;
    std::condition_variable m_finishedCv;
    std::deque<Command> m_pendingCommands;
    std::vector<ModbusListener *> m_listeners;
    bool m_stop = false;
    bool m_finished = false;

    // Worker-owned, but mutated under m_mutex so snapshot() stays consistent.
    std::unique_ptr<ModbusTransport> m_transport;
    ModbusLinkState m_state = ModbusLinkState::Idle;
    std::optional<ModbusConnectionConfig> m_config;
    std::optional<QString> m_error;
    std::optional<ModbusRequest> m_lastRequest;
    std::optional<ModbusResponse> m_lastResponse;
    QByteArray m_lastTxFrame;
    QByteArray m_lastRxFrame;
    quint64 m_requests = 0;
    quint64 m_responses = 0;
    quint64 m_exceptions = 0;
    quint64 m_timeouts = 0;
    quint64 m_protocolErrors = 0;
    quint64 m_txBytes = 0;
    quint64 m_rxBytes = 0;
    quint16 m_nextTransactionId = 0;
    quint16 m_pendingTransactionId = 0;
    quint16 m_lastTransactionId = 0;
    bool m_busy = false;
    bool m_pending = false;
    std::chrono::steady_clock::time_point m_pendingSince;
    quint64 m_revision = 0;
    ModbusSnapshot m_snapshot;

    MbapStreamParser m_mbapParser;
    RtuStreamParser m_rtuParser;
    quint64 m_rtuInvalidSeen = 0;

    QThread m_thread;
    ModbusWorker *m_worker = nullptr;
};

} // namespace egt::modbus
