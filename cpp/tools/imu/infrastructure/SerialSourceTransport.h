#pragma once

#include "core/RawSource.h"
#include "tools/imu/application/Ports.h"

#include <QMutex>
#include <QString>

namespace egt::imu::infrastructure {

/// `ImuSourcePort` over the serial tool's published `egt::IRawSource`.
///
/// The port never opens a socket by itself: `attach` picks an already-open
/// session, and `openAndAttach` is only reached from an explicit "open serial"
/// user action. `detach` closes the session only when this port opened it.
///
/// RX chunks arrive on the serial worker thread. `onRawChunk` filters by session
/// and forwards a copy to the application listener, which only enqueues.
class SerialSourceTransport final : public application::ImuSourcePort,
                                    public egt::IRawSourceListener {
public:
    explicit SerialSourceTransport(egt::IRawSource *source);
    ~SerialSourceTransport() override;

    SerialSourceTransport(const SerialSourceTransport &) = delete;
    SerialSourceTransport &operator=(const SerialSourceTransport &) = delete;

    QList<application::SourceChoice> choices() const override;
    QString activeLabel() const override;
    bool attach(const QString &choiceId, QString *error) override;
    bool isEndpointBusy(const QString &endpoint) const override;
    QString openAndAttach(const QString &endpoint, int baudRate, bool capture,
                          QString *error) override;
    void detach() override;
    qint64 send(const QByteArray &bytes, QString *error) override;
    void setListener(Listener *listener) override;

    // egt::IRawSourceListener (serial worker thread): copy and return.
    void onRawChunk(const egt::RawChunk &chunk) override;
    void onSourceSessions(const QList<egt::SourceSessionInfo> &) override {}

private:
    bool attachId(const QString &sessionId, const QString &label, bool owned,
                  QString *error);
    void subscribeSource();
    void unsubscribeSource();

    egt::IRawSource *m_source = nullptr;
    mutable QMutex m_mutex;
    QString m_sessionId;
    QString m_label;
    bool m_owned = false;
    Listener *m_listener = nullptr;
    bool m_subscribed = false;
};

} // namespace egt::imu::infrastructure
