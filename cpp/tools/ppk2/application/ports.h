#pragma once

#include "tools/ppk2/application/dtos.h"

#include <QByteArray>
#include <QString>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <stdexcept>

namespace egt::ppk2::application {

/// An adapter behind one of the PPK2 ports failed.
class PortError : public std::runtime_error {
public:
    explicit PortError(const QString &message)
        : std::runtime_error(message.toStdString())
        , m_message(message)
    {
    }
    QString message() const { return m_message; }

private:
    QString m_message;
};

/// Why a gateway call failed.
enum class GatewayErrorKind {
    OpenFailed, ///< port missing, busy, no metadata reply
    Io,         ///< read/write failed
    Timeout,    ///< a bounded call gave up
    DeviceLost, ///< port vanished / stream died: not recoverable
};

QString gatewayErrorKindName(GatewayErrorKind kind);

/// A gateway operation failed. Always carries an explicit kind.
class GatewayError : public PortError {
public:
    GatewayError(GatewayErrorKind kind, const QString &message)
        : PortError(message)
        , m_kind(kind)
    {
    }
    GatewayErrorKind kind() const { return m_kind; }

private:
    GatewayErrorKind m_kind;
};

/// A capture could not be created, appended to or finalised.
class CaptureError : public PortError {
public:
    using PortError::PortError;
};

/// Failure kind raised by a byte channel (kept neutral: no pyserial/QSerialPort types).
enum class BytePortErrorKind { OpenFailed, Io, DeviceLost, Timeout };

class BytePortError : public std::runtime_error {
public:
    BytePortError(BytePortErrorKind kind, const QString &message)
        : std::runtime_error(message.toStdString())
        , m_kind(kind)
        , m_message(message)
    {
    }
    BytePortErrorKind kind() const { return m_kind; }
    QString message() const { return m_message; }

private:
    BytePortErrorKind m_kind;
    QString m_message;
};

/// Raw byte channel to one PPK2 serial port (USB CDC). No PPK2 semantics here.
class SerialBytePort {
public:
    virtual ~SerialBytePort() = default;

    virtual int write(const QByteArray &data) = 0;
    /// Blocking read bounded by the port timeout; returns what arrived (may be empty).
    virtual QByteArray read(int size) = 0;
    virtual int inWaiting() const = 0;
    virtual void resetInputBuffer() = 0;
    virtual void close() = 0;
    virtual void setTimeout(double seconds) = 0;
};

using SerialPortFactory =
    std::function<std::shared_ptr<SerialBytePort>(const QString &port, double timeout)>;

/// One PPK2: discovery, connection, commands and the raw measurement stream.
///
/// Ownership: after open() every method is called from the probe worker thread
/// only. The gateway moves bytes and command frames; it never converts samples.
class ProbeGateway {
public:
    virtual ~ProbeGateway() = default;

    virtual QList<QString> discover() = 0;
    virtual void open(const QString &port) = 0;
    virtual void close() = 0;
    virtual bool isConnected() const = 0;
    virtual std::optional<DeviceIdentity> identity() const = 0;
    virtual domain::CalibrationTable calibration() const = 0;

    virtual void setMode(MeasurementMode mode) = 0;
    virtual void setSourceVoltage(domain::SourceVoltage voltage) = 0;
    virtual void setDutPower(bool on) = 0;
    /// Lock range 0-4; nullopt returns to auto ranging (re-issues the mode).
    virtual void setResistorRange(std::optional<int> range) = 0;
    virtual void setSpikeFiltering(bool on) = 0;

    virtual void startStream() = 0;
    virtual void stopStream() = 0;
    /// Up to maxBytes of raw stream within timeout seconds (empty = nothing arrived).
    virtual QByteArray readStream(int maxBytes, double timeout) = 0;
};

/// One measurement's on-disk capture being written (probe worker thread only).
class CaptureWriter {
public:
    virtual ~CaptureWriter() = default;

    virtual QString captureId() const = 0;
    /// Metadata known so far (counts refreshed on every access).
    virtual domain::CaptureMeta meta() const = 0;
    /// Persist one batch immediately: a crash loses at most the last batch.
    virtual void append(const SampleBatch &batch) = 0;
    /// Adopt caller-authoritative metadata fields; unknown keys raise CaptureError.
    virtual void updateMeta(const QVariantMap &fields) = 0;
    /// Complete the capture and return the .npz path. Raises CaptureError.
    virtual QString finalize() = 0;
    /// Give up on this capture; partial data stays recoverable if possible.
    virtual void abort() = 0;
};

/// Creates captures under <baseDir>/ppk2_<timestamp>/.
class CaptureRepository {
public:
    virtual ~CaptureRepository() = default;
    /// Start a new capture. Raises CaptureError when nothing can be written.
    virtual std::unique_ptr<CaptureWriter> start(const domain::CaptureMeta &meta) = 0;
};

} // namespace egt::ppk2::application
