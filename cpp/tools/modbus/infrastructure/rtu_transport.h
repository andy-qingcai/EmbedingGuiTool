#pragma once

#include "core/RawSource.h"
#include "tools/modbus/application/ports.h"

#include <QByteArray>
#include <QMutex>
#include <QString>
#include <QWaitCondition>

#include <memory>
#include <optional>

namespace egt::modbus {

/// One RTU byte feed over the serial tool's published `egt::IRawSource`.
///
/// The link is created and subscribed on the GUI thread (activation only
/// subscribes; it never opens a port). `onRawChunk` runs on the serial worker
/// thread and only copies bytes into a bounded buffer. The modbus worker takes
/// them with `takeBytes`. `setFilter` never opens or closes a session.
class RtuLink final : public egt::IRawSourceListener {
public:
    explicit RtuLink(egt::IRawSource *source);
    ~RtuLink() override;

    RtuLink(const RtuLink &) = delete;
    RtuLink &operator=(const RtuLink &) = delete;

    egt::IRawSource *source() const { return m_source; }

    /// Follow `sessionId`; an empty id stops collecting. Switching sessions
    /// drops buffered bytes from the previous one.
    void setFilter(const QString &sessionId);
    QString filter() const;

    /// Wait at most `timeoutSeconds` for bytes; nullopt on timeout.
    std::optional<QByteArray> takeBytes(double timeoutSeconds);
    void clear();

    quint64 droppedBytes() const;

    // egt::IRawSourceListener (serial worker thread): copy and return.
    void onRawChunk(const egt::RawChunk &chunk) override;
    void onSourceSessions(const QList<egt::SourceSessionInfo> &) override {}

    static constexpr int MaxPendingBytes = 64 * 1024;

private:
    egt::IRawSource *m_source = nullptr;
    bool m_subscribed = false;
    mutable QMutex m_mutex;
    QWaitCondition m_wait;
    QString m_sessionId;
    QByteArray m_bytes;
    quint64 m_droppedBytes = 0;
};

/// RTU transport over an RtuLink.
///
/// `open` attaches to `config.sessionId` when set, otherwise it asks the serial
/// service to open `config.endpoint`. The call is reached only from the user's
/// 连接 action. `close` closes the session only when this transport opened it;
/// a session the user opened in the serial tool stays up.
class RtuModbusTransport final : public ModbusTransport {
public:
    explicit RtuModbusTransport(std::shared_ptr<RtuLink> link);
    ~RtuModbusTransport() override;

    RtuModbusTransport(const RtuModbusTransport &) = delete;
    RtuModbusTransport &operator=(const RtuModbusTransport &) = delete;

    void open(const ModbusConnectionConfig &config) override;
    void close() override;
    std::optional<QByteArray> receive(double timeoutSeconds) override;
    void send(const QByteArray &frame) override;
    bool isOpen() const override;
    QString description() const override;

private:
    void verifySession();

    std::shared_ptr<RtuLink> m_link;
    QString m_sessionId;
    QString m_description;
    bool m_owned = false;
    bool m_open = false;
    qint64 m_lastSessionCheckMs = 0;
};

} // namespace egt::modbus
