#include "tools/socket/domain/message.h"

#include <stdexcept>

namespace egt::socket {

QString directionLabel(Direction direction)
{
    switch (direction) {
    case Direction::Rx:
        return QStringLiteral("RX");
    case Direction::Tx:
        return QStringLiteral("TX");
    case Direction::Sys:
        return QStringLiteral("SYS");
    }
    return {};
}

NetMessage::NetMessage(Direction direction, qint64 timestampNs, QByteArray data)
    : m_direction(direction), m_timestampNs(timestampNs), m_data(std::move(data))
{
    if (m_timestampNs < 0) {
        throw std::invalid_argument("timestamp_ns must not be negative");
    }
}

QString NetMessage::text() const
{
    // fromUtf8 replaces undecodable sequences with U+FFFD instead of failing.
    return QString::fromUtf8(m_data);
}

QString NetMessage::hex() const
{
    return QString::fromLatin1(m_data.toHex(' ').toUpper());
}

NetMessage NetMessage::system(const QString &text, qint64 timestampNs)
{
    return NetMessage(Direction::Sys, timestampNs, text.toUtf8());
}

} // namespace egt::socket
