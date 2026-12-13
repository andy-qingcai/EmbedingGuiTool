#pragma once

#include "tools/blebridge/application/BleBridgeApi.h"
#include "tools/blebridge/application/BleBridgePorts.h"
#include "tools/blebridge/application/BleBridgeRuntime.h"

#include <QObject>

#include <memory>

class QTimer;

namespace egt::blebridge {

/// GUI-thread facade over the bridge worker.
///
/// It owns the transport adapter and the runtime: incoming bytes are drained by
/// the worker, encoded frames are handed back through a bounded outbound queue
/// and written here on a 10 ms timer (the serial source is a GUI-thread API).
/// Every method is called on the GUI thread; the pane sees this class only as
/// `BleBridgeApi`.
class BleBridgeService final : public QObject, public BleBridgeApi {
public:
    explicit BleBridgeService(std::shared_ptr<BleBridgeTransportPort> transport,
                              BleBridgeRuntimeOptions options = {},
                              QObject *parent = nullptr);
    ~BleBridgeService() override;

    BleBridgeService(const BleBridgeService &) = delete;
    BleBridgeService &operator=(const BleBridgeService &) = delete;

    // ---- BleBridgeApi --------------------------------------------------------
    bool transportAvailable() const override;
    QList<BridgeSession> sessions() const override;

    bool attachSession(const QString &sessionId, QString *error) override;
    void detachSession() override;

    QString openSessionAtDefaultBaud(const QString &endpoint, QString *error) override;
    void closeOwnedSession() override;
    bool ownsSession() const override;
    QString ownedSessionId() const override;

    bool ping(QString *error) override;
    bool info(QString *error) override;
    bool scanStart(quint16 durationMs, QString *error) override;
    bool scanStop(QString *error) override;
    bool connectAddress(const QString &address, bool random, QString *error) override;
    bool connectName(const QString &name, QString *error) override;
    bool disconnect(QString *error) override;
    bool gattRead(quint16 uuid16, QString *error) override;
    bool gattWrite(quint16 uuid16, const QByteArray &value, bool withResponse,
                   QString *error) override;
    bool subscribe(quint16 uuid16, QString *error) override;
    bool unsubscribe(quint16 uuid16, QString *error) override;
    bool discoverServices(quint16 svcUuid16, QString *error) override;
    bool reset(QString *error) override;

    BleBridgeSnapshotPtr snapshot() const override;

    void addListener(BleBridgeListener *listener) override;
    void removeListener(BleBridgeListener *listener) override;

    void shutdown(double timeoutSeconds = 3.0) override;

private:
    bool requireAttached(QString *error) const;
    bool postRequest(quint8 cmd, const QByteArray &payload, QString *error);
    void pumpOutbound();
    void closeOwnedSessionImplicit();

    std::shared_ptr<BleBridgeTransportPort> m_transport;
    std::unique_ptr<BleBridgeRuntime> m_runtime;
    QTimer *m_pump = nullptr;
    QString m_ownedSessionId;
    QString m_ownedEndpoint;
    QString m_lastSendError;
    bool m_stopped = false;
};

} // namespace egt::blebridge
