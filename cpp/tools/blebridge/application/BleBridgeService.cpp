#include "tools/blebridge/application/BleBridgeService.h"

#include "tools/blebridge/application/BleBridgeMessages.h"
#include "tools/blebridge/domain/FrameCodec.h"
#include "tools/blebridge/domain/Protocol.h"

#include <QTimer>
#include <QVector>

#include <algorithm>

namespace egt::blebridge {

BleBridgeService::BleBridgeService(std::shared_ptr<BleBridgeTransportPort> transport,
                                   BleBridgeRuntimeOptions options, QObject *parent)
    : QObject(parent),
      m_transport(std::move(transport)),
      m_runtime(std::make_unique<BleBridgeRuntime>(m_transport, options))
{
    m_pump = new QTimer(this);
    m_pump->setInterval(10);
    connect(m_pump, &QTimer::timeout, this, [this]() { pumpOutbound(); });
    m_pump->start();
}

BleBridgeService::~BleBridgeService()
{
    shutdown(3.0);
}

bool BleBridgeService::transportAvailable() const
{
    return !m_stopped && m_transport != nullptr && m_transport->available();
}

QList<BridgeSession> BleBridgeService::sessions() const
{
    if (m_transport == nullptr) {
        return {};
    }
    return m_transport->sessions();
}

bool BleBridgeService::attachSession(const QString &sessionId, QString *error)
{
    if (m_stopped) {
        if (error != nullptr) {
            *error = messages::serviceClosed();
        }
        return false;
    }
    if (m_transport == nullptr || !m_transport->available()) {
        if (error != nullptr) {
            *error = messages::transportUnavailable();
        }
        return false;
    }
    if (sessionId.isEmpty()) {
        if (error != nullptr) {
            *error = messages::sessionRequired();
        }
        return false;
    }
    if (m_transport->isAttached() && m_transport->attachedSession() == sessionId) {
        return true;
    }

    QString endpoint;
    bool known = false;
    bool usable = false;
    const QList<BridgeSession> available = m_transport->sessions();
    for (const BridgeSession &session : available) {
        if (session.id != sessionId) {
            continue;
        }
        known = true;
        usable = session.open || session.opening;
        endpoint = session.endpoint;
        break;
    }
    if (!known) {
        if (error != nullptr) {
            *error = messages::sessionNotFound(sessionId);
        }
        return false;
    }
    if (!usable) {
        if (error != nullptr) {
            *error = messages::sessionNotOpen(sessionId);
        }
        return false;
    }

    if (m_transport->isAttached()) {
        m_transport->detach();
        m_runtime->postDetach();
    }
    QString attachError;
    if (!m_transport->attach(sessionId, &attachError)) {
        if (error != nullptr) {
            *error = attachError.isEmpty() ? messages::workerFailed(QStringLiteral("attach"))
                                           : attachError;
        }
        return false;
    }
    m_lastSendError.clear();
    m_runtime->postAttach(sessionId, endpoint);
    return true;
}

void BleBridgeService::detachSession()
{
    if (m_transport != nullptr) {
        m_transport->detach();
    }
    if (m_runtime != nullptr) {
        m_runtime->postDetach();
    }
}

QString BleBridgeService::openSessionAtDefaultBaud(const QString &endpoint, QString *error)
{
    if (m_stopped) {
        if (error != nullptr) {
            *error = messages::serviceClosed();
        }
        return {};
    }
    if (m_transport == nullptr || !m_transport->available()) {
        if (error != nullptr) {
            *error = messages::transportUnavailable();
        }
        return {};
    }
    const QString trimmed = endpoint.trimmed();
    if (trimmed.isEmpty()) {
        if (error != nullptr) {
            *error = messages::openEndpointRequired();
        }
        return {};
    }
    QString openError;
    const QString sessionId = m_transport->openSession(trimmed, kDefaultBaudRate, &openError);
    if (sessionId.isEmpty()) {
        if (error != nullptr) {
            *error = openError.isEmpty() ? messages::openFailed(trimmed) : openError;
        }
        return {};
    }
    m_ownedSessionId = sessionId;
    m_ownedEndpoint = trimmed;
    QString attachError;
    if (!attachSession(sessionId, &attachError)) {
        m_transport->closeSession(sessionId);
        m_ownedSessionId.clear();
        m_ownedEndpoint.clear();
        if (error != nullptr) {
            *error = attachError;
        }
        return {};
    }
    return sessionId;
}

void BleBridgeService::closeOwnedSession()
{
    closeOwnedSessionImplicit();
}

void BleBridgeService::closeOwnedSessionImplicit()
{
    if (m_ownedSessionId.isEmpty() || m_transport == nullptr) {
        return;
    }
    if (m_transport->isAttached() && m_transport->attachedSession() == m_ownedSessionId) {
        m_transport->detach();
        if (m_runtime != nullptr) {
            m_runtime->postDetach();
        }
    }
    m_transport->closeSession(m_ownedSessionId);
    m_ownedSessionId.clear();
    m_ownedEndpoint.clear();
}

bool BleBridgeService::ownsSession() const
{
    return !m_ownedSessionId.isEmpty();
}

QString BleBridgeService::ownedSessionId() const
{
    return m_ownedSessionId;
}

bool BleBridgeService::requireAttached(QString *error) const
{
    if (m_stopped) {
        if (error != nullptr) {
            *error = messages::serviceClosed();
        }
        return false;
    }
    if (m_runtime == nullptr || m_runtime->snapshot()->link != BridgeLinkState::Attached) {
        if (error != nullptr) {
            *error = messages::notAttached();
        }
        return false;
    }
    return true;
}

bool BleBridgeService::postRequest(quint8 cmd, const QByteArray &payload, QString *error)
{
    if (!requireAttached(error)) {
        return false;
    }
    m_runtime->postRequest(cmd, payload);
    return true;
}

bool BleBridgeService::ping(QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::Ping), proto::pingPayload(), error);
}

bool BleBridgeService::info(QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::Info), {}, error);
}

bool BleBridgeService::scanStart(quint16 durationMs, QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::ScanStart),
                       proto::scanStartPayload(durationMs), error);
}

bool BleBridgeService::scanStop(QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::ScanStop), proto::scanStopPayload(), error);
}

bool BleBridgeService::connectAddress(const QString &address, bool random, QString *error)
{
    bool ok = false;
    const QByteArray bytes = proto::parseAddress(address, &ok);
    if (!ok || bytes.size() != 6) {
        if (error != nullptr) {
            *error = messages::badAddress(address);
        }
        return false;
    }
    return postRequest(static_cast<quint8>(proto::Cmd::Connect),
                       proto::connectPayload(random ? 0x01 : 0x00, bytes), error);
}

bool BleBridgeService::connectName(const QString &name, QString *error)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        if (error != nullptr) {
            *error = messages::connectNameRequired();
        }
        return false;
    }
    const QByteArray payload = proto::connectByNamePayload(trimmed);
    if (payload.isEmpty()) {
        if (error != nullptr) {
            *error = messages::nameTooLong(proto::kMaxPayload - 1);
        }
        return false;
    }
    return postRequest(static_cast<quint8>(proto::Cmd::Connect), payload, error);
}

bool BleBridgeService::disconnect(QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::Disconnect), proto::disconnectPayload(),
                       error);
}

bool BleBridgeService::gattRead(quint16 uuid16, QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::GattRead), proto::gattReadPayload(uuid16),
                       error);
}

bool BleBridgeService::gattWrite(quint16 uuid16, const QByteArray &value, bool withResponse,
                                 QString *error)
{
    if (value.size() > proto::kMaxPayload - 3) {
        if (error != nullptr) {
            *error = messages::payloadTooLong(proto::kMaxPayload - 3);
        }
        return false;
    }
    return postRequest(static_cast<quint8>(proto::Cmd::GattWrite),
                       proto::gattWritePayload(uuid16, value, withResponse), error);
}

bool BleBridgeService::subscribe(quint16 uuid16, QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::Subscribe), proto::subscribePayload(uuid16),
                       error);
}

bool BleBridgeService::unsubscribe(quint16 uuid16, QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::Unsubscribe),
                       proto::unsubscribePayload(uuid16), error);
}

bool BleBridgeService::discoverServices(quint16 svcUuid16, QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::DiscSvc), proto::discSvcPayload(svcUuid16),
                       error);
}

bool BleBridgeService::reset(QString *error)
{
    return postRequest(static_cast<quint8>(proto::Cmd::Reset), proto::resetPayload(), error);
}

BleBridgeSnapshotPtr BleBridgeService::snapshot() const
{
    if (m_runtime == nullptr) {
        return std::make_shared<const BleBridgeSnapshot>();
    }
    return m_runtime->snapshot();
}

void BleBridgeService::addListener(BleBridgeListener *listener)
{
    if (m_runtime != nullptr) {
        m_runtime->addListener(listener);
    }
}

void BleBridgeService::removeListener(BleBridgeListener *listener)
{
    if (m_runtime != nullptr) {
        m_runtime->removeListener(listener);
    }
}

void BleBridgeService::shutdown(double timeoutSeconds)
{
    if (m_stopped) {
        return;
    }
    m_stopped = true;
    if (m_pump != nullptr) {
        m_pump->stop();
    }
    if (m_transport != nullptr) {
        m_transport->detach();
    }
    if (m_runtime != nullptr) {
        m_runtime->postDetach();
        m_runtime->stop(timeoutSeconds);
    }
    closeOwnedSessionImplicit();
}

void BleBridgeService::pumpOutbound()
{
    if (m_stopped || m_transport == nullptr || m_runtime == nullptr) {
        return;
    }
    QVector<QByteArray> frames;
    m_runtime->takeOutbound(&frames);
    for (const QByteArray &frame : frames) {
        QString error;
        const qint64 written = m_transport->send(frame, &error);
        if (written < 0) {
            const QString text = messages::sendFailed(error);
            if (text != m_lastSendError) {
                m_lastSendError = text;
                m_runtime->postTransportError(text);
            }
            // The remaining frames are unsendable too; their requests will
            // time out honestly instead of being silently retried.
            break;
        }
    }
}

} // namespace egt::blebridge
