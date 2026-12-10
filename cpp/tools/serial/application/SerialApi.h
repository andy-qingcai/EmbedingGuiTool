#pragma once

#include "tools/serial/domain/SerialConfig.h"
#include "tools/serial/domain/Stream.h"

#include <QList>
#include <QMetaType>
#include <QString>

#include <optional>

namespace egt::serial {

enum class SessionState { Opening, Open, Closing, Closed, Error };

struct PortInfo {
    QString name;
    QString description;
    QString serialNumber;
    bool virtualEndpoint = false;
};

struct SessionSnapshot {
    QString id;
    SerialConfig config;
    SessionState state = SessionState::Closed;
    FramingMode framing = FramingMode::Chunk;
    bool capturing = false;
    QString capturePath;
    QString error;
    quint64 rxBytes = 0;
    quint64 txBytes = 0;
    quint64 droppedRecords = 0;
    int rateBytesPerSec = 0;
};

/// Everything that happens to sessions. `onRecords` and `onSessionChanged` are
/// called on session worker threads in the Python design; in this C++ port the
/// service emits them from the GUI thread through queued signals, and the
/// presentation bridge still batches them. Keep callbacks cheap.
class SerialListener {
public:
    virtual ~SerialListener() = default;
    virtual void onRecords(const QString &sessionId, const QList<StreamRecord> &records) = 0;
    virtual void onSessionChanged(const SessionSnapshot &snapshot) = 0;
    virtual void onStats(const SessionSnapshot &snapshot) { onSessionChanged(snapshot); }
};

/// The serial tool's own application facade. Synchronous validation failures
/// return an error string; transport outcomes arrive asynchronously through
/// listeners.
class ISerialApi {
public:
    virtual ~ISerialApi() = default;

    virtual QList<PortInfo> listPorts(QString *error) = 0;
    virtual QString openSession(const SerialConfig &config, bool capture, QString *error) = 0;
    virtual void closeSession(const QString &sessionId) = 0;
    virtual void closeAll() = 0;
    virtual qint64 send(const QString &sessionId, const QByteArray &payload, QString *error) = 0;
    virtual bool isEndpointBusy(const QString &endpoint) const = 0;
    virtual QList<SessionSnapshot> sessions() const = 0;
    virtual std::optional<SessionSnapshot> session(const QString &sessionId) const = 0;
    virtual void setFraming(const QString &sessionId, FramingMode mode) = 0;
    virtual void setCapture(const QString &sessionId, bool enabled) = 0;
    virtual void subscribe(SerialListener *listener) = 0;
    virtual void unsubscribe(SerialListener *listener) = 0;
    virtual void shutdown() = 0;
};

QString sessionStateText(SessionState state);

} // namespace egt::serial

Q_DECLARE_METATYPE(egt::serial::SessionSnapshot)
