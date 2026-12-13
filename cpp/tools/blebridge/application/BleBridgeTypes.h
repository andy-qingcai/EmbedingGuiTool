#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

#include <memory>

namespace egt::blebridge {

/// The bridge firmware spells its CDC port at 921600 8N1; the tool only ever
/// opens a session at this rate.
inline constexpr int kDefaultBaudRate = 921600;

/// Bounds of everything the snapshot carries (the worker keeps history, the
/// snapshot only the newest rows).
inline constexpr int kMaxScanDevices = 256;
inline constexpr int kMaxEventRows = 200;
inline constexpr int kMaxNotificationRows = 500;

enum class BridgeLinkState {
    Detached, // no serial session attached
    Attached, // listening to a session, commands may be sent
    Failed,   // the session disappeared or the transport failed
};

/// Stable key of a link state ("detached"/"attached"/"failed").
QString linkStateKey(BridgeLinkState state);

/// One advertisement heard during a scan, folded by address.
struct ScanDevice {
    QString address; // display order, "E0:7A:CC:22:AC:90"
    quint8 addrType = 0; // 0 public, 1 random
    int rssi = 0;
    quint8 advType = 0;
    QString name;
    QVector<quint16> serviceUuids;
    QByteArray flags;
    quint16 manufacturerId = 0;
    QByteArray manufacturerData;
    bool hasManufacturerData = false;
    qint64 lastSeenWallMs = 0;
    int seenCount = 0;
};

/// One row of the bridge event log (connection, MTU, debug text, errors).
struct BridgeEventRow {
    quint64 index = 0;
    qint64 wallClockMs = 0;
    QString kind;
    QString detail;
};

/// One GATT notification or peripheral-role write.
struct NotificationRow {
    quint64 index = 0;
    qint64 wallClockMs = 0;
    quint8 subtype = 0; // 0x00 notification, 0x01 peripheral write
    quint16 uuid16 = 0;
    quint16 handle = 0; // only meaningful for 0x01
    QByteArray data;
};

struct BridgeConnection {
    bool connected = false;
    quint8 role = 0; // 0 central, 1 peripheral
    quint8 addrType = 0;
    QString address;
    QString peerName; // from the scan table when known
    quint16 mtu = 0;  // 0 until EVT.MTU arrives
};

struct BridgeCounters {
    // frame layer
    quint64 framesOk = 0;
    quint64 crcErrors = 0;
    quint64 resyncs = 0;
    quint64 bytesDropped = 0;
    // events
    quint64 events = 0;
    quint64 eventSeqGaps = 0;
    quint64 malformedEvents = 0;
    quint64 malformedFrames = 0;
    quint64 unsupportedEvents = 0;
    quint64 scanReports = 0;
    quint64 scanDevicesDropped = 0;
    quint64 notifications = 0;
    quint64 notificationsDropped = 0;
    // requests
    quint64 requestsSent = 0;
    quint64 responsesOk = 0;
    quint64 responsesError = 0;
    quint64 requestTimeouts = 0;
    quint64 orphanResponses = 0;
    quint64 rejectedRequests = 0;
    // transport
    quint64 transportDroppedBytes = 0;
    quint64 outboundDropped = 0;
};

/// The complete state the GUI draws; every field is immutable once published.
struct BleBridgeSnapshot {
    quint64 revision = 0;
    BridgeLinkState link = BridgeLinkState::Detached;
    QString sessionId;
    QString endpoint;
    QString error;

    bool scanning = false;
    QVector<ScanDevice> devices;
    BridgeConnection connection;

    bool hasInfo = false;
    QString infoJson;

    bool hasResponse = false;
    quint8 lastStatus = 0;
    quint8 lastResponseCommand = 0;
    quint8 lastResponseSeq = 0;
    QString lastResponseText;

    QVector<BridgeEventRow> events;
    QVector<NotificationRow> notifications;
    BridgeCounters counters;
    int pendingRequests = 0;
    int queuedChunks = 0;
    int outboundPending = 0;
};

using BleBridgeSnapshotPtr = std::shared_ptr<const BleBridgeSnapshot>;

} // namespace egt::blebridge
