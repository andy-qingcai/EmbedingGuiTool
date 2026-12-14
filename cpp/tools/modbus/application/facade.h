#pragma once

#include "tools/modbus/application/dtos.h"

#include <QString>

#include <functional>

namespace egt::modbus {

using Unsubscribe = std::function<void()>;

/// Observer of one Modbus connection. All methods run on the worker thread.
class ModbusListener {
public:
    virtual ~ModbusListener() = default;

    virtual void onSnapshot(const ModbusSnapshot &snapshot) = 0;
    virtual void onLog(const ModbusLogEvent &event) = 0;
};

/// Use cases of the Modbus master console, as seen by the display.
///
/// Threading contract: one modbus-worker thread owns the transport, the
/// in-flight transaction and all counters. The GUI only posts commands through
/// a bounded queue and reads the latest snapshot. Listener callbacks run on the
/// worker thread and must return quickly; the display bridges them to the GUI.
///
/// Nothing here opens TCP or serial on construction/activation: `connect` and
/// `submit` are reached only from explicit user actions. A TCP transaction is
/// correlated by transaction id; RTU transactions are serialized (one in
/// flight at a time) and matched by the configured unit id.
class ModbusApi {
public:
    virtual ~ModbusApi() = default;

    /// Open spaces currently offered for RTU attach. Never opens a port.
    virtual QList<ModbusSerialSession> serialSessions() const = 0;

    /// Open a TCP connection or attach/open the RTU session described by
    /// `config`. Throws synchronously for an invalid config or an active
    /// connection; asynchronous open failures arrive through `snapshot().error`.
    virtual void connect(const ModbusConnectionConfig &config) = 0;

    /// Close the connection. Idempotent.
    virtual void disconnect() = 0;

    /// Queue one request; the reply arrives through `onSnapshot`. Throws when
    /// not connected, when a request is still in flight, or when the request is
    /// invalid.
    virtual void submit(const ModbusRequest &request) = 0;

    virtual ModbusSnapshot snapshot() const = 0;

    virtual Unsubscribe subscribe(ModbusListener *listener) = 0;

    /// Stop the worker and close the connection. Idempotent.
    virtual void shutdown(double timeoutSeconds = 3.0) = 0;
};

} // namespace egt::modbus
