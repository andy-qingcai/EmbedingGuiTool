#include "tools/blebridge/application/BleBridgeRuntime.h"

#include "tools/blebridge/application/BleBridgeMessages.h"
#include "tools/blebridge/domain/Protocol.h"

#include <QDebug>
#include <QDateTime>
#include <QHash>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>

namespace egt::blebridge {
namespace {

using Clock = std::chrono::steady_clock;
constexpr qint64 kNsPerMs = 1000 * 1000;

qint64 steadyNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

qint64 wallMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

QString elided(const QString &text, int maxCharacters)
{
    if (text.size() <= maxCharacters) {
        return text;
    }
    return text.left(std::max(maxCharacters, 0)) + QStringLiteral("…");
}

QString elidedHex(const QByteArray &data, int maxBytes = 48)
{
    if (data.size() <= maxBytes) {
        return proto::formatHexBytes(data);
    }
    return proto::formatHexBytes(data.left(maxBytes))
        + QStringLiteral(" …（共 %1 字节）").arg(data.size());
}

bool printableAscii(const QByteArray &data)
{
    for (char raw : data) {
        const quint8 byte = static_cast<quint8>(raw);
        if (byte == 0x09 || byte == 0x0A || byte == 0x0D) {
            continue;
        }
        if (byte < 0x20 || byte > 0x7E) {
            return false;
        }
    }
    return true;
}

QString describeBody(const QByteArray &body)
{
    if (body.isEmpty()) {
        return {};
    }
    if (printableAscii(body)) {
        return QStringLiteral("「%1」（%2 字节）")
            .arg(elided(QString::fromLatin1(body), 80))
            .arg(body.size());
    }
    return QStringLiteral("%1（%2 字节）").arg(elidedHex(body, 24)).arg(body.size());
}

QString roleText(quint8 role)
{
    return role == proto::kRolePeripheral ? QStringLiteral("外设") : QStringLiteral("中心");
}

struct Command {
    enum class Type { Attach, Detach, Request, TransportError };

    Type type = Type::Request;
    QString sessionId;
    QString endpoint;
    QString message;
    quint8 cmd = 0;
    QByteArray payload;
};

} // namespace

struct BleBridgeRuntimeState {
    std::shared_ptr<BleBridgeTransportPort> transport;
    BleBridgeRuntimeOptions options;

    std::mutex mutex;
    std::condition_variable commandCv;
    std::condition_variable idleCv;
    std::condition_variable doneCv;

    std::deque<Command> pending;
    QVector<QByteArray> outbound;
    std::vector<BleBridgeListener *> listeners;
    int dispatching = 0;
    int droppedCommands = 0;
    bool stop = false;
    bool finished = false;
    BleBridgeSnapshotPtr published;
    quint64 revision = 0;
    qint64 lastPublishNs = 0;
    bool dirty = false;

    // Worker-owned data; no other thread reads these (only `published`).
    proto::StreamParser parser;
    proto::RequestTracker tracker;
    BridgeLinkState link = BridgeLinkState::Detached;
    QString sessionId;
    QString endpoint;
    QString error;
    bool scanning = false;
    QVector<ScanDevice> devices;
    QHash<QString, int> deviceIndex;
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
    quint64 eventSerial = 0;
    quint64 notificationSerial = 0;
    int lastEventWireSeq = -1;
    BridgeCounters counters;

    explicit BleBridgeRuntimeState(const BleBridgeRuntimeOptions &opts)
        : options(opts), tracker(std::max(opts.maxPendingRequests, 1))
    {
    }
};

namespace {

using State = BleBridgeRuntimeState;

void addEventRow(State &state, const QString &kind, const QString &detail)
{
    BridgeEventRow row;
    row.index = ++state.eventSerial;
    row.wallClockMs = wallMs();
    row.kind = kind;
    row.detail = detail;
    state.events.append(row);
    const int limit = std::max(state.options.maxEventRows, 1);
    while (state.events.size() > limit) {
        state.events.removeFirst();
    }
    state.dirty = true;
}

void addNotification(State &state, const proto::GattxEvent &event)
{
    NotificationRow row;
    row.index = ++state.notificationSerial;
    row.wallClockMs = wallMs();
    row.subtype = event.subtype;
    row.uuid16 = event.uuid16;
    row.handle = event.handle;
    row.data = event.data;
    state.notifications.append(row);
    const int limit = std::max(state.options.maxNotificationRows, 1);
    while (state.notifications.size() > limit) {
        state.notifications.removeFirst();
        ++state.counters.notificationsDropped;
    }
    state.dirty = true;
}

QString knownDeviceName(const State &state, const QString &address)
{
    const int index = state.deviceIndex.value(address, -1);
    if (index >= 0 && index < state.devices.size()) {
        return state.devices.at(index).name;
    }
    return {};
}

void updateScanDevice(State &state, const proto::ScanReport &report)
{
    const QString address = proto::formatAddress(report.address);
    if (address.isEmpty()) {
        ++state.counters.malformedEvents;
        return;
    }
    int index = state.deviceIndex.value(address, -1);
    if (index < 0) {
        if (state.devices.size() >= std::max(state.options.maxScanDevices, 1)) {
            ++state.counters.scanDevicesDropped;
            state.dirty = true;
            return;
        }
        index = state.devices.size();
        state.deviceIndex.insert(address, index);
        ScanDevice device;
        device.address = address;
        state.devices.append(device);
    }
    ScanDevice &device = state.devices[index];
    device.addrType = report.addrType;
    device.rssi = report.rssi;
    device.advType = report.advType;
    if (!report.name.isEmpty()) {
        device.name = report.name;
    }
    if (!report.serviceUuids.isEmpty()) {
        device.serviceUuids = report.serviceUuids;
    }
    if (!report.flags.isEmpty()) {
        device.flags = report.flags;
    }
    if (report.hasManufacturerData) {
        device.hasManufacturerData = true;
        device.manufacturerId = report.manufacturerId;
        device.manufacturerData = report.manufacturerData;
    }
    device.lastSeenWallMs = wallMs();
    ++device.seenCount;
    state.dirty = true;
}

void applyEventFrame(State &state, const proto::Frame &frame)
{
    ++state.counters.events;
    if (state.lastEventWireSeq >= 0) {
        const int expected = (state.lastEventWireSeq + 1) & 0xFF;
        if (frame.seq != expected) {
            const int gap = (frame.seq - expected) & 0xFF;
            state.counters.eventSeqGaps += static_cast<quint64>(gap);
            addEventRow(state, QStringLiteral("事件"),
                        QStringLiteral("事件序号跳变：SEQ %1 → %2（约 %3 个事件缺失，设备侧可能丢弃）")
                            .arg(state.lastEventWireSeq)
                            .arg(frame.seq)
                            .arg(gap));
        }
    }
    state.lastEventWireSeq = frame.seq;

    switch (static_cast<proto::Evt>(frame.cmd)) {
    case proto::Evt::Scan: {
        const auto report = proto::parseScanEvent(frame.payload);
        if (!report.has_value()) {
            ++state.counters.malformedEvents;
            addEventRow(state, QStringLiteral("错误"),
                        QStringLiteral("扫描事件格式错误（%1 字节）").arg(frame.payload.size()));
            return;
        }
        ++state.counters.scanReports;
        updateScanDevice(state, *report);
        return;
    }
    case proto::Evt::Conn: {
        const auto event = proto::parseConnEvent(frame.payload);
        if (!event.has_value()) {
            ++state.counters.malformedEvents;
            addEventRow(state, QStringLiteral("错误"),
                        QStringLiteral("连接事件格式错误（%1 字节）").arg(frame.payload.size()));
            return;
        }
        state.connection.connected = true;
        state.connection.role = event->role;
        state.connection.addrType = event->addrType;
        state.connection.address = proto::formatAddress(event->address);
        state.connection.peerName = knownDeviceName(state, state.connection.address);
        state.connection.mtu = 0;
        addEventRow(state, QStringLiteral("连接"),
                    QStringLiteral("%1角色链路已建立：%2%3")
                        .arg(roleText(event->role), state.connection.address,
                             state.connection.peerName.isEmpty()
                                 ? QString()
                                 : QStringLiteral("（%1）").arg(state.connection.peerName)));
        return;
    }
    case proto::Evt::Disc: {
        const auto event = proto::parseDiscEvent(frame.payload);
        if (!event.has_value()) {
            ++state.counters.malformedEvents;
            addEventRow(state, QStringLiteral("错误"),
                        QStringLiteral("断开事件格式错误（%1 字节）").arg(frame.payload.size()));
            return;
        }
        state.connection.connected = false;
        state.connection.mtu = 0;
        addEventRow(state, QStringLiteral("断开"),
                    QStringLiteral("%1角色链路已断开（原因 0x%2）")
                        .arg(roleText(event->role))
                        .arg(QString::number(event->reason, 16).rightJustified(2, QLatin1Char('0')).toUpper()));
        return;
    }
    case proto::Evt::Gattx: {
        const auto event = proto::parseGattxEvent(frame.payload);
        if (!event.has_value()) {
            ++state.counters.malformedEvents;
            addEventRow(state, QStringLiteral("错误"),
                        QStringLiteral("GATT 事件格式错误（%1 字节）").arg(frame.payload.size()));
            return;
        }
        ++state.counters.notifications;
        addNotification(state, *event);
        return;
    }
    case proto::Evt::Mtu: {
        const auto mtu = proto::parseMtuEvent(frame.payload);
        if (!mtu.has_value()) {
            ++state.counters.malformedEvents;
            addEventRow(state, QStringLiteral("错误"),
                        QStringLiteral("MTU 事件格式错误（%1 字节）").arg(frame.payload.size()));
            return;
        }
        state.connection.mtu = *mtu;
        addEventRow(state, QStringLiteral("MTU"),
                    QStringLiteral("已协商 MTU %1（有效载荷 %2 字节）")
                        .arg(*mtu)
                        .arg(*mtu > 3 ? int(*mtu) - 3 : 0));
        return;
    }
    case proto::Evt::Debug: {
        const auto event = proto::parseDebugEvent(frame.payload);
        if (!event.has_value()) {
            ++state.counters.malformedEvents;
            addEventRow(state, QStringLiteral("错误"),
                        QStringLiteral("调试事件格式错误（%1 字节）").arg(frame.payload.size()));
            return;
        }
        addEventRow(state, QStringLiteral("调试"),
                    event->tag.isEmpty()
                        ? elided(event->message, 300)
                        : QStringLiteral("[%1] %2").arg(event->tag, elided(event->message, 300)));
        return;
    }
    case proto::Evt::Suota:
        ++state.counters.unsupportedEvents;
        addEventRow(state, QStringLiteral("SUOTA"),
                    QStringLiteral("SUOTA 事件（首版未解析）：%1").arg(elidedHex(frame.payload)));
        return;
    }
    ++state.counters.unsupportedEvents;
    addEventRow(state, QStringLiteral("事件"),
                QStringLiteral("未登记的事件 0x%1：%2")
                    .arg(QString::number(frame.cmd, 16).rightJustified(2, QLatin1Char('0')).toUpper(),
                         elidedHex(frame.payload)));
}

void applyResponseFrame(State &state, const proto::Frame &frame)
{
    const proto::Response response = proto::parseResponse(frame);
    if (!response.valid) {
        ++state.counters.malformedFrames;
        addEventRow(state, QStringLiteral("错误"), messages::malformedFrame(frame.cmd, frame.seq));
        return;
    }
    const auto pending = state.tracker.match(response.cmd, response.seq);
    if (!pending.has_value()) {
        ++state.counters.orphanResponses;
        return;
    }

    const quint8 command = pending->cmd;
    QString text = proto::commandName(command);
    if (response.status == proto::kStatusOk) {
        ++state.counters.responsesOk;
        text += QStringLiteral("：成功");
    } else {
        ++state.counters.responsesError;
        text += QStringLiteral("：失败（status 0x%1，%2）")
                    .arg(QString::number(response.status, 16)
                             .rightJustified(2, QLatin1Char('0'))
                             .toUpper(),
                         messages::statusText(response.status));
    }

    if (response.status == proto::kStatusOk) {
        switch (static_cast<proto::Cmd>(command)) {
        case proto::Cmd::Info:
            state.hasInfo = true;
            state.infoJson = QString::fromUtf8(response.body);
            text += QStringLiteral("：已更新桥信息");
            break;
        case proto::Cmd::ScanStart:
            state.scanning = true;
            state.devices.clear();
            state.deviceIndex.clear();
            break;
        case proto::Cmd::ScanStop:
            state.scanning = false;
            break;
        case proto::Cmd::Connect:
            if (response.body.size() >= 7) {
                state.connection.connected = true;
                state.connection.role = proto::kRoleCentral;
                state.connection.addrType = static_cast<quint8>(response.body.at(0));
                state.connection.address = proto::formatAddress(response.body.mid(1, 6));
                state.connection.peerName = knownDeviceName(state, state.connection.address);
                state.connection.mtu = 0;
                text += QStringLiteral("：%1").arg(state.connection.address);
            }
            break;
        case proto::Cmd::Disconnect:
            state.connection.connected = false;
            state.connection.mtu = 0;
            state.scanning = false;
            break;
        case proto::Cmd::GattRead:
            text += QStringLiteral("：%1").arg(describeBody(response.body));
            break;
        case proto::Cmd::DiscSvc:
            if (response.body.size() >= 2) {
                const quint16 count = static_cast<quint16>(
                    static_cast<quint8>(response.body.at(0))
                    | (static_cast<quint16>(static_cast<quint8>(response.body.at(1))) << 8));
                text += QStringLiteral("：发现 %1 个特征").arg(count);
            }
            break;
        case proto::Cmd::Reset:
            state.connection = BridgeConnection{};
            state.scanning = false;
            state.devices.clear();
            state.deviceIndex.clear();
            break;
        case proto::Cmd::Ping:
        case proto::Cmd::Mtu:
        case proto::Cmd::GattWrite:
        case proto::Cmd::Subscribe:
        case proto::Cmd::Unsubscribe:
            break;
        }
    } else {
        addEventRow(state, QStringLiteral("命令失败"), text);
    }

    state.hasResponse = true;
    state.lastStatus = response.status;
    state.lastResponseCommand = static_cast<quint8>(response.cmd & 0x7F);
    state.lastResponseSeq = response.seq;
    state.lastResponseText = text;
    state.error.clear();
    state.dirty = true;
}

void applyFrame(State &state, const proto::Frame &frame)
{
    if (frame.isEvent()) {
        applyEventFrame(state, frame);
        return;
    }
    if (proto::isResponseCommand(frame.cmd)) {
        applyResponseFrame(state, frame);
        return;
    }
    ++state.counters.malformedFrames;
    addEventRow(state, QStringLiteral("错误"), messages::malformedFrame(frame.cmd, frame.seq));
}

void sendRequest(State &state, quint8 cmd, const QByteArray &payload)
{
    if (state.link != BridgeLinkState::Attached) {
        ++state.counters.rejectedRequests;
        state.error = messages::notAttached();
        state.dirty = true;
        return;
    }
    const auto seq = state.tracker.allocate();
    if (!seq.has_value()) {
        ++state.counters.rejectedRequests;
        state.error = messages::requestQueueFull();
        addEventRow(state, QStringLiteral("错误"), state.error);
        state.dirty = true;
        return;
    }
    QByteArray frame;
    QString error;
    if (!proto::encodeFrame(cmd, *seq, payload, &frame, &error)) {
        ++state.counters.rejectedRequests;
        state.error = messages::workerFailed(error);
        state.dirty = true;
        return;
    }
    if (state.outbound.size() >= std::max(state.options.maxOutboundFrames, 1)) {
        ++state.counters.outboundDropped;
        ++state.counters.rejectedRequests;
        state.error = messages::requestQueueFull();
        addEventRow(state, QStringLiteral("错误"), state.error);
        state.dirty = true;
        return;
    }
    if (!state.tracker.add(*seq, cmd, steadyNs())) {
        ++state.counters.rejectedRequests;
        state.error = messages::requestQueueFull();
        state.dirty = true;
        return;
    }
    state.outbound.append(frame);
    ++state.counters.requestsSent;
    state.error.clear();
    state.dirty = true;
}

bool applyCommand(const std::shared_ptr<State> &state, const Command &command)
{
    State &current = *state;
    switch (command.type) {
    case Command::Type::Attach:
        current.link = BridgeLinkState::Attached;
        current.sessionId = command.sessionId;
        current.endpoint = command.endpoint;
        current.error.clear();
        current.parser.reset();
        current.tracker.clear();
        current.outbound.clear();
        current.scanning = false;
        current.devices.clear();
        current.deviceIndex.clear();
        current.connection = BridgeConnection{};
        current.hasInfo = false;
        current.infoJson.clear();
        current.hasResponse = false;
        current.lastStatus = 0;
        current.lastResponseCommand = 0;
        current.lastResponseSeq = 0;
        current.lastResponseText.clear();
        current.events.clear();
        current.notifications.clear();
        current.eventSerial = 0;
        current.notificationSerial = 0;
        current.lastEventWireSeq = -1;
        current.counters = BridgeCounters{};
        current.dirty = true;
        return true;

    case Command::Type::Detach:
        current.link = BridgeLinkState::Detached;
        current.sessionId.clear();
        current.endpoint.clear();
        current.error.clear();
        current.parser.reset();
        current.tracker.clear();
        current.outbound.clear();
        current.scanning = false;
        current.connection = BridgeConnection{};
        current.dirty = true;
        return true;

    case Command::Type::Request:
        sendRequest(current, command.cmd, command.payload);
        return true;

    case Command::Type::TransportError:
        current.error = command.message;
        addEventRow(current, QStringLiteral("错误"), command.message);
        return true;
    }
    return false;
}

void resetStateAfterLoss(State &state, const QString &message)
{
    state.link = BridgeLinkState::Failed;
    state.error = message;
    state.tracker.clear();
    state.outbound.clear();
    state.scanning = false;
    addEventRow(state, QStringLiteral("错误"), message);
}

void applyIncoming(State &state)
{
    QVector<QByteArray> chunks;
    if (state.transport != nullptr) {
        state.transport->drain(&chunks);
    }
    if (state.link != BridgeLinkState::Attached) {
        return; // old bytes from a previous session are discarded
    }
    for (const QByteArray &chunk : chunks) {
        if (chunk.isEmpty()) {
            continue;
        }
        const QVector<proto::Frame> frames = state.parser.feed(chunk);
        for (const proto::Frame &frame : frames) {
            applyFrame(state, frame);
        }
    }
}

QVector<proto::PendingRequest> expireRequests(State &state)
{
    return state.tracker.expire(steadyNs(), state.options.requestTimeoutMs * kNsPerMs);
}

BridgeLinkState linkStateLocked(const State &state)
{
    return state.link;
}

BleBridgeSnapshotPtr buildSnapshotLocked(State &state, quint64 droppedBytes, int queuedChunks)
{
    auto snapshot = std::make_shared<BleBridgeSnapshot>();
    snapshot->revision = ++state.revision;
    snapshot->link = state.link;
    snapshot->sessionId = state.sessionId;
    snapshot->endpoint = state.endpoint;
    snapshot->error = state.error;
    snapshot->scanning = state.scanning;
    snapshot->devices = state.devices;
    snapshot->connection = state.connection;
    snapshot->hasInfo = state.hasInfo;
    snapshot->infoJson = state.infoJson;
    snapshot->hasResponse = state.hasResponse;
    snapshot->lastStatus = state.lastStatus;
    snapshot->lastResponseCommand = state.lastResponseCommand;
    snapshot->lastResponseSeq = state.lastResponseSeq;
    snapshot->lastResponseText = state.lastResponseText;
    snapshot->events = state.events;
    snapshot->notifications = state.notifications;

    BridgeCounters counters = state.counters;
    const proto::StreamParser::Counters &frames = state.parser.counters();
    counters.framesOk = frames.framesOk;
    counters.crcErrors = frames.crcErrors;
    counters.resyncs = frames.resyncs;
    counters.bytesDropped = frames.bytesDropped;
    counters.transportDroppedBytes = droppedBytes;
    snapshot->counters = counters;

    snapshot->pendingRequests = state.tracker.pending();
    snapshot->queuedChunks = std::max(queuedChunks, 0);
    snapshot->outboundPending = int(state.outbound.size());
    return snapshot;
}

void dispatch(const std::shared_ptr<State> &state, const BleBridgeSnapshotPtr &snapshot)
{
    std::vector<BleBridgeListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        listeners = state->listeners;
        if (listeners.empty()) {
            return;
        }
        ++state->dispatching;
    }
    for (BleBridgeListener *listener : listeners) {
        try {
            listener->onSnapshot(snapshot);
        } catch (const std::exception &error) {
            qWarning() << "blebridge worker: listener failed:" << error.what();
        } catch (...) {
            qWarning() << "blebridge worker: listener failed with an unknown exception";
        }
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        --state->dispatching;
        if (state->dispatching == 0) {
            state->idleCv.notify_all();
        }
    }
}

/// Build and publish a snapshot. `force` bypasses the coalescing interval and
/// is used for request outcomes, attach/detach and errors.
void publish(const std::shared_ptr<State> &state, bool force)
{
    const quint64 droppedBytes =
        state->transport != nullptr ? state->transport->droppedBytes() : 0;
    const int queuedChunks =
        state->transport != nullptr ? state->transport->queuedChunks() : 0;

    BleBridgeSnapshotPtr snapshot;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop) {
            return;
        }
        const qint64 now = steadyNs();
        if (!force && !state->dirty) {
            return;
        }
        if (!force
            && now - state->lastPublishNs
                < qint64(std::max(state->options.publishIntervalMs, 0)) * kNsPerMs) {
            return; // still dirty; the next poll publishes
        }
        state->lastPublishNs = now;
        state->dirty = false;
        snapshot = buildSnapshotLocked(*state, droppedBytes, queuedChunks);
        state->published = snapshot;
    }
    dispatch(state, snapshot);
}

void post(const std::shared_ptr<State> &state, Command command)
{
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->stop) {
            return;
        }
        if (int(state->pending.size()) >= std::max(state->options.maxQueuedCommands, 1)) {
            ++state->droppedCommands;
        } else {
            state->pending.push_back(std::move(command));
        }
    }
    state->commandCv.notify_all();
}

void run(const std::shared_ptr<State> &state)
{
    const int pollMs = std::max(state->options.pollIntervalMs, 1);
    for (;;) {
        std::deque<Command> commands;
        int dropped = 0;
        {
            std::unique_lock<std::mutex> lock(state->mutex);
            state->commandCv.wait_for(lock, std::chrono::milliseconds(pollMs), [&state]() {
                return !state->pending.empty() || state->stop;
            });
            if (state->stop) {
                break;
            }
            commands.swap(state->pending);
            dropped = state->droppedCommands;
            state->droppedCommands = 0;
        }

        bool force = false;
        if (dropped > 0) {
            state->error = messages::requestQueueFull();
            addEventRow(*state, QStringLiteral("错误"),
                        QStringLiteral("命令队列已满，丢弃 %1 条命令").arg(dropped));
            force = true;
        }
        for (const Command &command : commands) {
            force = applyCommand(state, command) || force;
        }
        applyIncoming(*state);
        const QVector<proto::PendingRequest> expired = expireRequests(*state);
        for (const proto::PendingRequest &request : expired) {
            ++state->counters.requestTimeouts;
            const QString text =
                messages::requestTimesOut(proto::commandName(request.cmd), request.seq);
            state->error = text;
            addEventRow(*state, QStringLiteral("超时"), text);
            force = true;
        }
        if (linkStateLocked(*state) == BridgeLinkState::Attached && state->transport != nullptr
            && !state->transport->sessionAlive()) {
            resetStateAfterLoss(*state, messages::sessionLost());
            force = true;
        }
        publish(state, force);
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->finished = true;
    }
    state->doneCv.notify_all();
}

} // namespace

BleBridgeRuntime::BleBridgeRuntime(std::shared_ptr<BleBridgeTransportPort> transport,
                                   BleBridgeRuntimeOptions options)
    : m_state(std::make_shared<BleBridgeRuntimeState>(options))
{
    m_state->transport = std::move(transport);
    m_state->options.requestTimeoutMs = std::max<qint64>(m_state->options.requestTimeoutMs, 1);
    m_state->options.pollIntervalMs = std::max(m_state->options.pollIntervalMs, 1);
    m_state->options.publishIntervalMs = std::max(m_state->options.publishIntervalMs, 0);
    m_state->options.maxPendingRequests = std::max(m_state->options.maxPendingRequests, 1);
    m_state->options.maxQueuedCommands = std::max(m_state->options.maxQueuedCommands, 1);
    m_state->options.maxOutboundFrames = std::max(m_state->options.maxOutboundFrames, 1);
    m_state->options.maxScanDevices = std::max(m_state->options.maxScanDevices, 1);
    m_state->options.maxEventRows = std::max(m_state->options.maxEventRows, 1);
    m_state->options.maxNotificationRows = std::max(m_state->options.maxNotificationRows, 1);
    m_thread = std::thread([state = m_state]() { run(state); });
}

BleBridgeRuntime::~BleBridgeRuntime()
{
    if (!m_thread.joinable()) {
        return;
    }
    if (!stop(3.0)) {
        // The worker is blocked in a transport call; detaching is safe because
        // the thread function owns a shared reference to the state, not this.
        m_thread.detach();
    }
}

void BleBridgeRuntime::postAttach(const QString &sessionId, const QString &endpoint)
{
    Command command;
    command.type = Command::Type::Attach;
    command.sessionId = sessionId;
    command.endpoint = endpoint;
    post(m_state, std::move(command));
}

void BleBridgeRuntime::postDetach()
{
    Command command;
    command.type = Command::Type::Detach;
    post(m_state, std::move(command));
}

void BleBridgeRuntime::postRequest(quint8 cmd, const QByteArray &payload)
{
    Command command;
    command.type = Command::Type::Request;
    command.cmd = cmd;
    command.payload = payload;
    post(m_state, std::move(command));
}

void BleBridgeRuntime::postTransportError(const QString &message)
{
    Command command;
    command.type = Command::Type::TransportError;
    command.message = message;
    post(m_state, std::move(command));
}

BleBridgeSnapshotPtr BleBridgeRuntime::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (m_state->published != nullptr) {
        return m_state->published;
    }
    auto empty = std::make_shared<BleBridgeSnapshot>();
    empty->revision = m_state->revision;
    return empty;
}

void BleBridgeRuntime::takeOutbound(QVector<QByteArray> *frames)
{
    if (frames == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_state->mutex);
    for (const QByteArray &frame : m_state->outbound) {
        frames->append(frame);
    }
    m_state->outbound.clear();
}

void BleBridgeRuntime::addListener(BleBridgeListener *listener)
{
    if (listener == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->listeners.push_back(listener);
}

void BleBridgeRuntime::removeListener(BleBridgeListener *listener)
{
    std::unique_lock<std::mutex> lock(m_state->mutex);
    const auto found =
        std::find(m_state->listeners.begin(), m_state->listeners.end(), listener);
    if (found != m_state->listeners.end()) {
        m_state->listeners.erase(found);
    }
    // Wait for a callback that already copied the listener list to finish; the
    // caller may destroy the listener as soon as this returns.
    m_state->idleCv.wait(lock, [this]() { return m_state->dispatching == 0; });
}

bool BleBridgeRuntime::stop(double timeoutSeconds)
{
    bool finished = false;
    {
        std::unique_lock<std::mutex> lock(m_state->mutex);
        m_state->stop = true;
        m_state->listeners.clear();
        m_state->pending.clear();
        m_state->outbound.clear();
        m_state->commandCv.notify_all();
        const auto timeout = std::chrono::milliseconds(
            static_cast<qint64>(std::max(timeoutSeconds, 0.0) * 1000.0));
        finished = m_state->doneCv.wait_for(lock, timeout,
                                            [this]() { return m_state->finished; });
    }
    if (finished && m_thread.joinable()) {
        m_thread.join();
    }
    return finished;
}

} // namespace egt::blebridge
