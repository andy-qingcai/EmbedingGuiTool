#pragma once

#include "core/RawSource.h"
#include "tools/autotest/application/Ports.h"

#include <QMutex>
#include <QString>

namespace egt::autotest {

/// Serial-tool adapter for the automation context. This is the only module of
/// the context that knows the serial tool: it opens sessions through the
/// published `egt::IRawSource`, sends bytes, and forwards RX chunks as
/// automation events. TX chunks are not delivered by IRawSource; the runtime
/// logs the bytes it sent itself.
class SerialSourceAdapter final : public SerialAutomationPort, public egt::IRawSourceListener {
public:
    explicit SerialSourceAdapter(egt::IRawSource *source, QString toolName = QString());
    ~SerialSourceAdapter() override;

    QList<SourceChoice> sessions() override;
    bool isEndpointBusy(const QString &endpoint) override;
    QString open(const QString &endpoint, int baudRate, const QString &label) override;
    void close(const QString &sessionId) override;
    int send(const QString &sessionId, const QByteArray &payload) override;
    void subscribe(SerialEventListener *listener) override;
    void unsubscribe(SerialEventListener *listener) override;

    // egt::IRawSourceListener (serial worker thread): enqueue only.
    void onRawChunk(const egt::RawChunk &chunk) override;
    void onSourceSessions(const QList<egt::SourceSessionInfo> &) override {}

    /// Unsubscribe from the source and forget every listener. Idempotent.
    void shutdown();

private:
    egt::IRawSource *m_source = nullptr;
    QString m_toolName;
    mutable QMutex m_mutex;
    QList<SerialEventListener *> m_listeners;
    bool m_subscribed = false;
};

} // namespace egt::autotest
