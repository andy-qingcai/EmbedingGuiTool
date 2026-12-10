#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QVector>

namespace egt::rtt {

/// Where the session is; the pane maps each value to a badge.
enum class RttState {
    Disconnected,
    Connecting,
    Connected,
    Scanning,
    Streaming,
    Error,
};

/// One channel as the display lists it.
struct RttChannelInfo {
    int index = 0;
    QString direction;
    QString name;
    int size = 0;

    bool isUp() const { return direction == QLatin1String("up"); }
    bool isDown() const { return direction == QLatin1String("down"); }
};

/// Bytes read from one up channel in one poll (raw, not decoded).
struct RttDataEvent {
    int channel = 0;
    qint64 timestampNs = 0;
    QByteArray data;
};

/// A line for the pane's status area; ``level`` is ``info``/``warning``/``error``.
struct RttLogEvent {
    qint64 timestampNs = 0;
    QString level;
    QString message;
};

/// Immutable view of the RTT session at a moment in time.
struct RttSnapshot {
    quint64 revision = 0;
    RttState state = RttState::Disconnected;
    QString host = QStringLiteral("127.0.0.1");
    int port = 2331;
    bool connected = false;
    /// Address of the control block and the pointer width the parser chose.
    bool hasControlBlock = false;
    quint64 controlBlock = 0;
    int pointerSize = 0;
    QVector<RttChannelInfo> upChannels;
    QVector<RttChannelInfo> downChannels;
    bool streaming = false;
    quint64 rxBytes = 0;
    quint64 txBytes = 0;
    quint64 polls = 0;
    /// Last failure; cleared by the next request that succeeds.
    bool hasError = false;
    QString error;

    QVector<RttChannelInfo> channels() const
    {
        QVector<RttChannelInfo> all = upChannels;
        all.append(downChannels);
        return all;
    }
};

} // namespace egt::rtt

Q_DECLARE_METATYPE(egt::rtt::RttDataEvent)
Q_DECLARE_METATYPE(egt::rtt::RttLogEvent)
Q_DECLARE_METATYPE(egt::rtt::RttSnapshot)
