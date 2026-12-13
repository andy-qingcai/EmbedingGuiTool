#pragma once

#include "tools/imu/application/Dtos.h"

#include <QByteArray>
#include <QList>
#include <QString>

namespace egt::imu::application {

/// Byte channel feeding the IMU worker.
///
/// `SerialSourceTransport` implements it over the serial tool's published
/// `egt::IRawSource`; the worker never sees a port or a widget. Implementations
/// call `onSourceBytes` on their own thread (for a serial session that is the
/// serial worker thread), and the receiver only enqueues, so the callback must
/// not block.
class ImuSourcePort {
public:
    class Listener {
    public:
        virtual ~Listener() = default;
        virtual void onSourceBytes(const QByteArray &bytes) = 0;
    };

    virtual ~ImuSourcePort() = default;

    /// Sessions this port can attach to. Read-only: enumerating never opens a
    /// port.
    virtual QList<SourceChoice> choices() const = 0;
    virtual QString activeLabel() const = 0;

    /// Attach to an already-open session. Succeeds only for a session the
    /// source reports as open/opening.
    virtual bool attach(const QString &choiceId, QString *error) = 0;

    /// True when the endpoint already has a session (read-only query).
    virtual bool isEndpointBusy(const QString &endpoint) const = 0;

    /// Open a new session (explicit user action; flips DTR/RTS) and attach.
    /// Returns the session id, or an empty string on failure.
    virtual QString openAndAttach(const QString &endpoint, int baudRate, bool capture,
                                  QString *error) = 0;

    /// Stop receiving. Closes the session only when this port opened it.
    virtual void detach() = 0;

    virtual qint64 send(const QByteArray &bytes, QString *error) = 0;
    virtual void setListener(Listener *listener) = 0;
};

/// Offline AMSP frame generator used for demos and tests.
class SimulatorPort {
public:
    virtual ~SimulatorPort() = default;

    virtual void setListener(ImuSourcePort::Listener *listener) = 0;
    virtual void start(int rateHz) = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;
    /// Consumes a host command frame and answers with ACK/CAL_RESULT frames.
    virtual qint64 send(const QByteArray &bytes) = 0;
    virtual QString label() const = 0;
};

} // namespace egt::imu::application
