#pragma once

#include <QByteArray>
#include <QString>

namespace egt::socket {

/// Where a logged message came from.
enum class Direction {
    Rx,
    Tx,
    Sys,
};

/// Short tag shown in front of the payload (RX / TX / SYS).
QString directionLabel(Direction direction);

/// One line of the network log: received, sent, or a tool notice.
///
/// The payload is always bytes; rendering to text/hex is a pure operation so
/// the display can switch formats without re-reading the stream.
class NetMessage {
public:
    NetMessage() = default;
    NetMessage(Direction direction, qint64 timestampNs, QByteArray data);

    Direction direction() const { return m_direction; }
    qint64 timestampNs() const { return m_timestampNs; }
    const QByteArray &data() const { return m_data; }
    qsizetype size() const { return m_data.size(); }

    /// Payload as text (undecodable bytes become U+FFFD; never throws).
    QString text() const;

    /// Payload as separated uppercase hex pairs.
    QString hex() const;

    /// A tool notice (connection state, failure, ...) as a log line.
    static NetMessage system(const QString &text, qint64 timestampNs);

private:
    Direction m_direction = Direction::Rx;
    qint64 m_timestampNs = 0;
    QByteArray m_data;
};

} // namespace egt::socket
