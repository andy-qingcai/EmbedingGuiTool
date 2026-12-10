#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "tools/socket/application/facade.h"
#include "tools/socket/application/messages.h"
#include "tools/socket/application/ports.h"
#include "tools/socket/application/service.h"
#include "tools/socket/domain/endpoint.h"
#include "tools/socket/domain/errors.h"
#include "tools/socket/domain/formatting.h"
#include "tools/socket/domain/message.h"
#include "tools/socket/domain/message_buffer.h"
#include "tools/socket/domain/mode.h"
#include "tools/socket/domain/state.h"
#include "tools/socket/infrastructure/qt_transport.h"
#include "tools/socket/module.h"
#include "tools/socket/presentation/bridge.h"
#include "tools/socket/presentation/socket_module.h"
#include "tools/socket/presentation/socket_pane.h"

#include <QAbstractSocket>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>
#include <QUdpSocket>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

using namespace egt;
using namespace egt::socket;

namespace {

constexpr int kWaitMs = 3000;

template <typename Predicate>
bool waitUntil(Predicate predicate, int timeoutMs = kWaitMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (predicate()) {
            return true;
        }
        QTest::qWait(5);
    }
    return predicate();
}

QString textOf(const std::exception &error)
{
    return QString::fromUtf8(error.what());
}

template <typename Exception, typename Function>
bool throwsWith(Function function, const QString &fragment)
{
    try {
        function();
    } catch (const Exception &error) {
        return textOf(error).contains(fragment);
    } catch (...) {
        return false;
    }
    return false;
}

QList<QByteArray> payloadsOf(const std::vector<NetMessage> &messages, Direction direction)
{
    QList<QByteArray> result;
    for (const NetMessage &message : messages) {
        if (message.direction() == direction) {
            result.append(message.data());
        }
    }
    return result;
}

class Recorder : public NetListener {
public:
    void onMessage(const NetMessage &message) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_messages.push_back(message);
    }

    void onSnapshot(const NetSnapshot &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshots.push_back(snapshot);
    }

    std::vector<NetMessage> messages() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_messages;
    }

    std::vector<NetSnapshot> snapshots() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_snapshots;
    }

    QList<QByteArray> payloads(Direction direction) const
    {
        return payloadsOf(messages(), direction);
    }

    bool hasText(const QString &fragment) const
    {
        for (const NetMessage &message : messages()) {
            if (message.text().contains(fragment)) {
                return true;
            }
        }
        return false;
    }

private:
    mutable std::mutex m_mutex;
    std::vector<NetMessage> m_messages;
    std::vector<NetSnapshot> m_snapshots;
};

// ---- fake transport ----------------------------------------------------------------

struct FakeStats {
    mutable std::mutex mutex;
    std::vector<std::pair<NetMode, Endpoint>> opens;
    std::vector<QByteArray> sent;
    int closes = 0;
    int created = 0;

    int closeCount() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return closes;
    }

    std::vector<std::pair<NetMode, Endpoint>> openList() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return opens;
    }

    std::vector<QByteArray> sentList() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return sent;
    }
};

struct FakeItem {
    enum class Kind { Data, Error };
    Kind kind = Kind::Data;
    QByteArray data;
    std::optional<QString> peer;
    TransportErrorKind errorKind = TransportErrorKind::ReceiveFailed;
    QString detail;
};

class FakeTransport final : public NetTransport {
public:
    explicit FakeTransport(std::shared_ptr<FakeStats> stats) : m_stats(std::move(stats)) {}

    void open(NetMode mode, const Endpoint &endpoint) override
    {
        {
            std::lock_guard<std::mutex> lock(m_stats->mutex);
            m_stats->opens.emplace_back(mode, endpoint);
        }
        std::unique_lock<std::mutex> lock(m_mutex);
        m_mode = mode;
        if (mode == NetMode::TcpClient) {
            m_peer = endpoint.toString();
        }
        if (m_gateEnabled) {
            m_cv.wait(lock, [this]() { return m_gateOpen; });
        }
        if (!m_openError.isEmpty()) {
            throw TransportError(TransportErrorKind::OpenFailed, m_openError);
        }
    }

    std::optional<QString> accept(double timeoutSeconds) override
    {
        FakeItem item;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (!m_cv.wait_for(lock, std::chrono::duration<double>(timeoutSeconds),
                               [this]() { return !m_accepts.empty(); })) {
                return std::nullopt;
            }
            item = m_accepts.front();
            m_accepts.pop_front();
            if (item.kind == FakeItem::Kind::Data) {
                ++m_clients;
                m_peer = item.peer;
            }
        }
        if (item.kind == FakeItem::Kind::Error) {
            throw TransportError(item.errorKind, item.detail);
        }
        return item.peer;
    }

    std::optional<ReceiveResult> receive(double timeoutSeconds) override
    {
        FakeItem item;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (!m_cv.wait_for(lock, std::chrono::duration<double>(timeoutSeconds),
                               [this]() { return !m_receives.empty(); })) {
                return std::nullopt;
            }
            item = m_receives.front();
            m_receives.pop_front();
            if (item.kind == FakeItem::Kind::Error
                && item.errorKind == TransportErrorKind::PeerClosed && m_clients > 0) {
                --m_clients;
            }
            if (item.peer) {
                m_peer = item.peer;
            }
        }
        if (item.kind == FakeItem::Kind::Error) {
            throw TransportError(item.errorKind, item.detail);
        }
        return ReceiveResult{item.data, item.peer};
    }

    qint64 send(const QByteArray &data) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_sendError) {
            throw TransportError(TransportErrorKind::SendFailed, m_sendDetail);
        }
        if (m_mode == NetMode::Udp && !m_peer) {
            throw TransportError(TransportErrorKind::NotReady,
                                 QStringLiteral("还没有收到对端数据，UDP 无法确定发送地址"));
        }
        {
            std::lock_guard<std::mutex> statsLock(m_stats->mutex);
            m_stats->sent.push_back(data);
        }
        return data.size();
    }

    void close() override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::lock_guard<std::mutex> statsLock(m_stats->mutex);
        ++m_stats->closes;
    }

    std::optional<QString> peer() const override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_peer;
    }

    int clientCount() const override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_clients;
    }

    // ---- test controls ----------------------------------------------------------
    void setGate(bool enabled)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_gateEnabled = enabled;
    }

    void openGate()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_gateOpen = true;
        }
        m_cv.notify_all();
    }

    void setOpenError(const QString &detail)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_openError = detail;
    }

    void setSendError(const QString &detail)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_sendError = true;
        m_sendDetail = detail;
    }

    void pushReceive(const QByteArray &data, const std::optional<QString> &peer = std::nullopt)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            FakeItem item;
            item.kind = FakeItem::Kind::Data;
            item.data = data;
            item.peer = peer;
            m_receives.push_back(item);
        }
        m_cv.notify_all();
    }

    void pushReceiveError(TransportErrorKind kind, const QString &detail)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            FakeItem item;
            item.kind = FakeItem::Kind::Error;
            item.errorKind = kind;
            item.detail = detail;
            m_receives.push_back(item);
        }
        m_cv.notify_all();
    }

    void pushAccept(const QString &peer)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            FakeItem item;
            item.kind = FakeItem::Kind::Data;
            item.peer = peer;
            m_accepts.push_back(item);
        }
        m_cv.notify_all();
    }

    void pushAcceptError(TransportErrorKind kind, const QString &detail)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            FakeItem item;
            item.kind = FakeItem::Kind::Error;
            item.errorKind = kind;
            item.detail = detail;
            m_accepts.push_back(item);
        }
        m_cv.notify_all();
    }

    std::shared_ptr<FakeStats> stats() const { return m_stats; }

private:
    std::shared_ptr<FakeStats> m_stats;
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<FakeItem> m_receives;
    std::deque<FakeItem> m_accepts;
    std::optional<NetMode> m_mode;
    std::optional<QString> m_peer;
    int m_clients = 0;
    bool m_gateEnabled = false;
    bool m_gateOpen = false;
    QString m_openError;
    bool m_sendError = false;
    QString m_sendDetail = QStringLiteral("broken pipe");
};

class FakeTransportFactory {
public:
    FakeTransportFactory() : m_stats(std::make_shared<FakeStats>()) {}

    TransportFactory factory()
    {
        return [this]() -> std::unique_ptr<NetTransport> {
            auto transport = std::make_unique<FakeTransport>(m_stats);
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_gateEnabled) {
                    transport->setGate(true);
                }
                if (!m_openError.isEmpty()) {
                    transport->setOpenError(m_openError);
                }
                if (m_sendError) {
                    transport->setSendError(m_sendDetail);
                }
                m_latest = transport.get();
                std::lock_guard<std::mutex> statsLock(m_stats->mutex);
                ++m_stats->created;
            }
            return transport;
        };
    }

    std::shared_ptr<FakeStats> stats() const { return m_stats; }

    FakeTransport *latest()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_latest;
    }

    void configureGate()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_gateEnabled = true;
    }

    void configureOpenError(const QString &detail)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_openError = detail;
    }

    void configureSendError(const QString &detail)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_sendError = true;
        m_sendDetail = detail;
    }

private:
    mutable std::mutex m_mutex;
    std::shared_ptr<FakeStats> m_stats;
    FakeTransport *m_latest = nullptr;
    bool m_gateEnabled = false;
    QString m_openError;
    bool m_sendError = false;
    QString m_sendDetail;
};

class ServiceRig {
public:
    explicit ServiceRig(int commandCapacity = 32)
        : m_factory(std::make_shared<FakeTransportFactory>()),
          m_service(m_factory->factory(), commandCapacity, 0.01)
    {
    }

    ~ServiceRig() { m_service.shutdown(2.0); }

    FakeTransportFactory &factory() { return *m_factory; }
    SocketService &service() { return m_service; }
    Recorder &recorder() { return m_recorder; }

    void subscribe() { m_service.subscribe(&m_recorder); }

private:
    std::shared_ptr<FakeTransportFactory> m_factory;
    SocketService m_service;
    Recorder m_recorder;
};

} // namespace

class TestSocket : public QObject {
    Q_OBJECT

private slots:
    // domain
    void endpointValidatesHostAndPort();
    void endpointDetectsLoopback();
    void endpointFormatsIpv6();
    void modeAndStateLabels();
    void messageRendersTextAndHex();
    void messageRejectsNegativeTimestamp();
    void formattingSwitchesFormats();
    void formattingTimestampHasMilliseconds();
    void hexParserIsTolerantAndStrict();
    void messageBufferEvictsAndCounts();

    // application
    void constructionOpensNothing();
    void connectReachesConnected();
    void connectPublishesConnectingFirst();
    void secondOpenWhileConnectingIsRefused();
    void listenAndBindRequireLoopback();
    void clientMayTargetARemoteHost();
    void failedDialReportsAndReturnsToIdle();
    void receivedBytesBecomeRx();
    void sentBytesReachTheTransport();
    void udpPeerUpdatesSnapshot();
    void sendIsRefusedWhileIdleOrListening();
    void emptyPayloadIsRefused();
    void sendFailureClosesTheConnection();
    void receiveFailureClosesTheConnection();
    void peerClosedIsANotice();
    void udpSendWithoutPeerFailsAsynchronously();
    void serverClientComesAndGoes();
    void serverKeepsMultipleClients();
    void acceptFailureClosesTheListener();
    void disconnectClosesAndIsIdempotent();
    void fullCommandQueueIsRefused();
    void shutdownClosesAndIsIdempotent();
    void subscribingAfterShutdownDeliversNothing();
    void listenerMayCallBackIntoTheService();

    // infrastructure (loopback only)
    void qtTcpClientEchoesThroughLoopback();
    void qtTcpServerAcceptsMultipleClients();
    void qtUdpLoopbackRoundTrip();
    void qtRefusedDialIsReported();
    void qtBusyPortIsReported();
    void qtDisconnectFreesTheListenerPort();

    // presentation
    void bridgeDeliversEventsInOrderOnTheGuiThread();
    void bridgeOverflowDropsMessagesFirst();
    void bridgeStopSilencesSignals();
    void paneDefaultsAndModeSwitch();
    void paneConnectCallsFacadeAndShowsConnected();
    void paneSyncRefusalIsShown();
    void paneAsyncFailureIsShown();
    void paneSendTextAndHex();
    void paneInvalidHexIsReported();
    void paneEmptyPayloadIsReported();
    void paneDisplayFormatsRerender();
    void paneOverflowIsMarked();
    void paneStatusShowsCounters();
    void paneClearEmptiesTheLog();
    void paneNewConnectionCallback();
    void moduleActivateAddsOnePaneAndOpensNothing();
    void moduleNewButtonAddsAnIndependentConnection();
    void moduleClosingOneConnectionKeepsTheOthers();
    void moduleDeactivateClosesEveryConnection();
    void moduleSnapshotReachesItsPane();
    void modulePaneSendUsesItsOwnApi();
    void moduleFactoryCreatesTheTool();
    void fakeFacadeMatchesTheServiceGuards();
};

// ---- domain ------------------------------------------------------------------------

void TestSocket::endpointValidatesHostAndPort()
{
    const Endpoint endpoint(QStringLiteral("example.test"), 9000);
    QCOMPARE(endpoint.host(), QStringLiteral("example.test"));
    QCOMPARE(endpoint.port(), 9000);
    QCOMPARE(endpoint.toString(), QStringLiteral("example.test:9000"));

    for (int port : {1, 80, 65'535}) {
        QCOMPARE(Endpoint(QStringLiteral("127.0.0.1"), port).port(), port);
    }
    for (int port : {0, -1, 65'536, 100'000}) {
        QVERIFY(throwsWith<EndpointError>(
            [port]() { Endpoint(QStringLiteral("127.0.0.1"), port); }, QStringLiteral("1–65535")));
    }
    for (const QString &host :
         {QString(), QStringLiteral("   "), QStringLiteral("  127.0.0.1"),
          QStringLiteral("127.0.0.1 "), QStringLiteral("local host")}) {
        QVERIFY(throwsWith<EndpointError>([&host]() { Endpoint(host, 9000); },
                                          QStringLiteral("地址")));
    }
}

void TestSocket::endpointDetectsLoopback()
{
    for (const QString &host :
         {QStringLiteral("127.0.0.1"), QStringLiteral("127.1.2.3"), QStringLiteral("localhost"),
          QStringLiteral("LOCALHOST"), QStringLiteral("app.localhost"), QStringLiteral("::1"),
          QStringLiteral("0:0:0:0:0:0:0:1")}) {
        QVERIFY2(Endpoint(host, 9000).isLoopback(), qPrintable(host));
    }
    for (const QString &host :
         {QStringLiteral("192.168.1.10"), QStringLiteral("0.0.0.0"),
          QStringLiteral("example.test"), QStringLiteral("::2"), QStringLiteral("10.0.0.1")}) {
        QVERIFY2(!Endpoint(host, 9000).isLoopback(), qPrintable(host));
    }
}

void TestSocket::endpointFormatsIpv6()
{
    QCOMPARE(Endpoint(QStringLiteral("::1"), 9000).toString(), QStringLiteral("[::1]:9000"));
    QVERIFY(Endpoint(QStringLiteral("::1"), 9000).isIpv6Literal());
    QVERIFY(!Endpoint(QStringLiteral("127.0.0.1"), 9000).isIpv6Literal());
    QVERIFY(Endpoint(QStringLiteral("127.0.0.1"), 9000)
            == Endpoint(QStringLiteral("127.0.0.1"), 9000));
}

void TestSocket::modeAndStateLabels()
{
    QCOMPARE(netModeLabel(NetMode::TcpClient), QStringLiteral("TCP 客户端"));
    QCOMPARE(netModeLabel(NetMode::TcpServer), QStringLiteral("TCP 服务端"));
    QCOMPARE(netModeLabel(NetMode::Udp), QStringLiteral("UDP"));
    QCOMPARE(netModeActionLabel(NetMode::TcpClient), QStringLiteral("连接"));
    QCOMPARE(netModeActionLabel(NetMode::TcpServer), QStringLiteral("开始监听"));
    QCOMPARE(netModeActionLabel(NetMode::Udp), QStringLiteral("绑定"));
    QVERIFY(!netModeBinds(NetMode::TcpClient));
    QVERIFY(netModeBinds(NetMode::TcpServer));
    QVERIFY(netModeBinds(NetMode::Udp));
    QVERIFY(netModeIsServer(NetMode::TcpServer));

    QCOMPARE(netStateLabel(NetState::Idle), QStringLiteral("未连接"));
    QCOMPARE(netStateLabel(NetState::Connecting), QStringLiteral("连接中…"));
    QCOMPARE(netStateLabel(NetState::Listening), QStringLiteral("监听中"));
    QCOMPARE(netStateLabel(NetState::Connected), QStringLiteral("已连接"));
    QVERIFY(!netStateIsActive(NetState::Idle));
    QVERIFY(netStateIsActive(NetState::Connecting));
    QVERIFY(netStateCanSend(NetState::Connected));
    QVERIFY(!netStateCanSend(NetState::Listening));
}

void TestSocket::messageRendersTextAndHex()
{
    const NetMessage message(Direction::Rx, 1, QByteArray("hi\xff", 3));
    QCOMPARE(message.text(), QString::fromUtf8("hi\uFFFD"));
    QCOMPARE(message.hex(), QStringLiteral("68 69 FF"));
    QCOMPARE(message.size(), 3);
    QCOMPARE(directionLabel(Direction::Rx), QStringLiteral("RX"));
    QCOMPARE(directionLabel(Direction::Tx), QStringLiteral("TX"));
    QCOMPARE(directionLabel(Direction::Sys), QStringLiteral("SYS"));

    const NetMessage system = NetMessage::system(QStringLiteral("已连接"), 3);
    QCOMPARE(system.direction(), Direction::Sys);
    QCOMPARE(system.text(), QStringLiteral("已连接"));
}

void TestSocket::messageRejectsNegativeTimestamp()
{
    QVERIFY(throwsWith<std::invalid_argument>(
        []() { NetMessage(Direction::Rx, -1, QByteArray("x")); }, QStringLiteral("negative")));
}

void TestSocket::formattingSwitchesFormats()
{
    const NetMessage message(Direction::Rx, 0, QByteArray("\x01\xA0\xFF", 3));
    QCOMPARE(formatMessage(message, DisplayFormat::Text, false),
             QStringLiteral("RX  \u0001\uFFFD\uFFFD"));
    QCOMPARE(formatMessage(message, DisplayFormat::Hex, false), QStringLiteral("RX  01 A0 FF"));
    QCOMPARE(formatMessage(message, DisplayFormat::Mixed, false),
             QStringLiteral("RX  \u0001\uFFFD\uFFFD  |  01 A0 FF"));

    const NetMessage sys = NetMessage::system(QStringLiteral("提示"), 0);
    QCOMPARE(formatMessage(sys, DisplayFormat::Hex, false), QStringLiteral("SYS 提示"));

    QVERIFY(formatMessage(message, DisplayFormat::Text, true).startsWith(QStringLiteral("[")));
    QVERIFY(!formatMessage(message, DisplayFormat::Text, false).startsWith(QStringLiteral("[")));
}

void TestSocket::formattingTimestampHasMilliseconds()
{
    const QString stamp = formatTimestamp(1'700'000'000'123'000'000LL);
    QVERIFY2(QRegularExpression(QStringLiteral("^\\d{2}:\\d{2}:\\d{2}\\.\\d{3}$"))
                 .match(stamp)
                 .hasMatch(),
             qPrintable(stamp));
    QCOMPARE(formatTimestamp(-5), formatTimestamp(0));
}

void TestSocket::hexParserIsTolerantAndStrict()
{
    QCOMPARE(parseHex(QStringLiteral("01 A0 ff")), QByteArray("\x01\xA0\xFF", 3));
    QCOMPARE(parseHex(QStringLiteral("0x01,0xA0;FF")), QByteArray("\x01\xA0\xFF", 3));
    QCOMPARE(parseHex(QStringLiteral("01:02-03\t04")), QByteArray("\x01\x02\x03\x04", 4));
    QCOMPARE(parseHex(QString()), QByteArray());
    QCOMPARE(parseHex(QStringLiteral(" ,;:- ")), QByteArray());
    QVERIFY(throwsWith<HexFormatError>([]() { parseHex(QStringLiteral("zz")); },
                                       QStringLiteral("invalid hex")));
    QVERIFY(throwsWith<HexFormatError>([]() { parseHex(QStringLiteral("ABC")); },
                                       QStringLiteral("odd number")));
    QCOMPARE(formatHex(QByteArray("\x01\xA0\xFF", 3)), QStringLiteral("01 A0 FF"));
    QCOMPARE(formatHex(QByteArray("\x01\xA0", 2), QLatin1Char('-')), QStringLiteral("01-A0"));
}

void TestSocket::messageBufferEvictsAndCounts()
{
    MessageBuffer buffer(2);
    const NetMessage one(Direction::Rx, 0, QByteArray("1"));
    const NetMessage two(Direction::Rx, 0, QByteArray("2"));
    const NetMessage three(Direction::Rx, 0, QByteArray("3"));
    buffer.append(one);
    buffer.append(two);
    QCOMPARE(buffer.size(), 2);
    QCOMPARE(buffer.dropped(), 0);
    buffer.append(three);
    QCOMPARE(buffer.size(), 2);
    QCOMPARE(buffer.dropped(), 1);
    QCOMPARE(buffer.messages().front().data(), QByteArray("2"));
    QCOMPARE(buffer.messages().back().data(), QByteArray("3"));
    buffer.clear();
    QCOMPARE(buffer.size(), 0);
    QCOMPARE(buffer.dropped(), 0);
    QVERIFY(throwsWith<std::invalid_argument>([]() { MessageBuffer zero(0); },
                                              QStringLiteral(">= 1")));
}

// ---- application -------------------------------------------------------------------

void TestSocket::constructionOpensNothing()
{
    ServiceRig rig;
    QCOMPARE(rig.factory().stats()->created, 0);
    QCOMPARE(rig.service().snapshot().state, NetState::Idle);
    QVERIFY(!rig.service().snapshot().isActive());
}

void TestSocket::connectReachesConnected()
{
    ServiceRig rig;
    rig.subscribe();
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    const auto opens = rig.factory().stats()->openList();
    QCOMPARE(opens.size(), std::size_t(1));
    QCOMPARE(opens.front().first, NetMode::TcpClient);
    QCOMPARE(opens.front().second, Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(rig.recorder().hasText(QStringLiteral("已连接 127.0.0.1:9000")));
    QCOMPARE(rig.service().snapshot().peer.value_or(QString()),
             QStringLiteral("127.0.0.1:9000"));
}

void TestSocket::connectPublishesConnectingFirst()
{
    ServiceRig rig;
    rig.factory().configureGate();
    rig.subscribe();
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return !rig.recorder().snapshots().empty(); }));
    QCOMPARE(rig.recorder().snapshots().front().state, NetState::Connecting);
    rig.factory().latest()->openGate();
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    const auto snapshots = rig.recorder().snapshots();
    QVERIFY(snapshots.size() >= 2);
    QCOMPARE(snapshots.at(0).state, NetState::Connecting);
    QCOMPARE(snapshots.at(1).state, NetState::Connected);
}

void TestSocket::secondOpenWhileConnectingIsRefused()
{
    ServiceRig rig;
    rig.factory().configureGate();
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return !rig.factory().stats()->openList().empty(); }));
    QVERIFY(throwsWith<AlreadyActiveError>(
        [&]() { rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000)); },
        QStringLiteral("请先断开")));
    QVERIFY(throwsWith<AlreadyActiveError>(
        [&]() { rig.service().listen(Endpoint(QStringLiteral("127.0.0.1"), 9001)); },
        QStringLiteral("请先断开")));
    QVERIFY(throwsWith<AlreadyActiveError>(
        [&]() { rig.service().bind(Endpoint(QStringLiteral("127.0.0.1"), 9002)); },
        QStringLiteral("请先断开")));
    rig.factory().latest()->openGate();
}

void TestSocket::listenAndBindRequireLoopback()
{
    ServiceRig rig;
    for (const QString &host :
         {QStringLiteral("192.168.1.10"), QStringLiteral("example.test"),
          QStringLiteral("0.0.0.0")}) {
        QVERIFY(throwsWith<LoopbackRequiredError>(
            [&]() { rig.service().listen(Endpoint(host, 9000)); }, QStringLiteral("回环")));
        QVERIFY(throwsWith<LoopbackRequiredError>(
            [&]() { rig.service().bind(Endpoint(host, 9000)); }, QStringLiteral("回环")));
    }
    QCOMPARE(rig.factory().stats()->created, 0);
    QCOMPARE(rig.service().snapshot().state, NetState::Idle);
}

void TestSocket::clientMayTargetARemoteHost()
{
    ServiceRig rig;
    const Endpoint remote(QStringLiteral("192.0.2.1"), 9000);
    rig.service().connect(remote);
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    const auto opens = rig.factory().stats()->openList();
    QCOMPARE(opens.size(), std::size_t(1));
    QCOMPARE(opens.front().second, remote);
}

void TestSocket::failedDialReportsAndReturnsToIdle()
{
    ServiceRig rig;
    rig.factory().configureOpenError(QStringLiteral("连接被拒绝"));
    rig.subscribe();
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().error.has_value(); }));
    const QString error = *rig.service().snapshot().error;
    QVERIFY(error.contains(QStringLiteral("打开失败")));
    QVERIFY(error.contains(QStringLiteral("连接被拒绝")));
    QCOMPARE(rig.service().snapshot().state, NetState::Idle);
    QVERIFY(rig.recorder().hasText(QStringLiteral("打开失败")));
    QVERIFY(rig.factory().stats()->closeCount() >= 1);
}

void TestSocket::receivedBytesBecomeRx()
{
    ServiceRig rig;
    rig.subscribe();
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    rig.factory().latest()->pushReceive(QByteArray("hello"));
    QVERIFY(waitUntil([&]() {
        return rig.recorder().payloads(Direction::Rx) == QList<QByteArray>{QByteArray("hello")};
    }));
    QCOMPARE(rig.service().snapshot().rxBytes, quint64(5));
}

void TestSocket::sentBytesReachTheTransport()
{
    ServiceRig rig;
    rig.subscribe();
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    rig.service().send(QByteArray("ping"));
    QVERIFY(waitUntil([&]() {
        return rig.recorder().payloads(Direction::Tx) == QList<QByteArray>{QByteArray("ping")};
    }));
    QCOMPARE(rig.factory().stats()->sentList(), std::vector<QByteArray>{QByteArray("ping")});
    QCOMPARE(rig.service().snapshot().txBytes, quint64(4));
}

void TestSocket::udpPeerUpdatesSnapshot()
{
    ServiceRig rig;
    rig.service().bind(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    rig.factory().latest()->pushReceive(QByteArray("dgram"), QStringLiteral("127.0.0.1:5000"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().rxBytes == quint64(5); }));
    QCOMPARE(*rig.service().snapshot().peer, QStringLiteral("127.0.0.1:5000"));
    QCOMPARE(rig.service().snapshot().rxBytes, quint64(5));
}

void TestSocket::sendIsRefusedWhileIdleOrListening()
{
    ServiceRig rig;
    QVERIFY(throwsWith<NotConnectedError>([&]() { rig.service().send(QByteArray("x")); },
                                          QStringLiteral("不能发送")));
    rig.service().listen(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Listening; }));
    QVERIFY(throwsWith<NotConnectedError>([&]() { rig.service().send(QByteArray("x")); },
                                          QStringLiteral("不能发送")));
}

void TestSocket::emptyPayloadIsRefused()
{
    ServiceRig rig;
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    QVERIFY(throwsWith<SocketToolError>([&]() { rig.service().send(QByteArray()); },
                                        QStringLiteral("为空")));
}

void TestSocket::sendFailureClosesTheConnection()
{
    ServiceRig rig;
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    rig.factory().latest()->setSendError(QStringLiteral("broken pipe"));
    rig.service().send(QByteArray("x"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Idle; }));
    QVERIFY(
        rig.service().snapshot().error.value_or(QString()).contains(QStringLiteral("发送失败")));
    QVERIFY(rig.factory().stats()->closeCount() >= 1);
}

void TestSocket::receiveFailureClosesTheConnection()
{
    ServiceRig rig;
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    rig.factory().latest()->pushReceiveError(TransportErrorKind::ReceiveFailed,
                                             QStringLiteral("reset"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Idle; }));
    QVERIFY(
        rig.service().snapshot().error.value_or(QString()).contains(QStringLiteral("接收失败")));
}

void TestSocket::peerClosedIsANotice()
{
    ServiceRig rig;
    rig.subscribe();
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    rig.factory().latest()->pushReceiveError(TransportErrorKind::PeerClosed,
                                             QStringLiteral("closed"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Idle; }));
    QVERIFY(!rig.service().snapshot().error.has_value());
    QVERIFY(rig.recorder().hasText(QStringLiteral("对端已关闭连接")));
}

void TestSocket::udpSendWithoutPeerFailsAsynchronously()
{
    ServiceRig rig;
    rig.service().bind(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    rig.service().send(QByteArray("x"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().error.has_value(); }));
    QVERIFY(rig.service().snapshot().error->contains(QStringLiteral("发送失败")));
}

void TestSocket::serverClientComesAndGoes()
{
    ServiceRig rig;
    rig.subscribe();
    rig.service().listen(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Listening; }));
    FakeTransport *transport = rig.factory().latest();
    transport->pushAccept(QStringLiteral("127.0.0.1:50001"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    QVERIFY(rig.recorder().hasText(QStringLiteral("客户端已连接：127.0.0.1:50001")));
    transport->pushReceiveError(TransportErrorKind::PeerClosed, QStringLiteral("closed"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Listening; }));
    QVERIFY(rig.recorder().hasText(QStringLiteral("继续监听")));
    QVERIFY(!rig.service().snapshot().peer.has_value());
    QCOMPARE(rig.factory().stats()->closeCount(), 0);
    transport->pushAccept(QStringLiteral("127.0.0.1:50002"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().peer.has_value(); }));
    QCOMPARE(*rig.service().snapshot().peer, QStringLiteral("127.0.0.1:50002"));
}

void TestSocket::serverKeepsMultipleClients()
{
    ServiceRig rig;
    rig.subscribe();
    rig.service().listen(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Listening; }));
    FakeTransport *transport = rig.factory().latest();
    transport->pushAccept(QStringLiteral("127.0.0.1:50001"));
    transport->pushAccept(QStringLiteral("127.0.0.1:50002"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().clients == 2; }));
    QCOMPARE(rig.service().snapshot().state, NetState::Connected);
    transport->pushReceiveError(TransportErrorKind::PeerClosed, QStringLiteral("closed"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().clients == 1; }));
    QCOMPARE(rig.service().snapshot().state, NetState::Connected);
    QVERIFY(rig.recorder().hasText(QStringLiteral("保持连接")));
    transport->pushReceiveError(TransportErrorKind::PeerClosed, QStringLiteral("closed"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Listening; }));
}

void TestSocket::acceptFailureClosesTheListener()
{
    ServiceRig rig;
    rig.service().listen(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Listening; }));
    rig.factory().latest()->pushAcceptError(TransportErrorKind::AcceptFailed,
                                            QStringLiteral("accept broke"));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Idle; }));
    QVERIFY(rig.service().snapshot().error->contains(QStringLiteral("接受客户端连接失败")));
}

void TestSocket::disconnectClosesAndIsIdempotent()
{
    ServiceRig rig;
    rig.subscribe();
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    rig.service().disconnect();
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Idle; }));
    QVERIFY(rig.recorder().hasText(QStringLiteral("已断开")));
    QVERIFY(!rig.service().snapshot().peer.has_value());
    QVERIFY(rig.factory().stats()->closeCount() >= 1);
    rig.service().disconnect();
}

void TestSocket::fullCommandQueueIsRefused()
{
    ServiceRig rig(1);
    rig.factory().configureGate();
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return !rig.factory().stats()->openList().empty(); }));
    rig.service().disconnect(); // queued behind the blocked dial
    QVERIFY(throwsWith<SocketToolError>([&]() { rig.service().disconnect(); },
                                        QStringLiteral("队列已满")));
    rig.factory().latest()->openGate();
}

void TestSocket::shutdownClosesAndIsIdempotent()
{
    ServiceRig rig;
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() { return rig.service().snapshot().state == NetState::Connected; }));
    rig.service().shutdown(2.0);
    QCOMPARE(rig.service().snapshot().state, NetState::Idle);
    QVERIFY(rig.factory().stats()->closeCount() >= 1);
    rig.service().shutdown(2.0);
    QVERIFY(throwsWith<std::runtime_error>(
        [&]() { rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000)); },
        QStringLiteral("已关闭")));
    QVERIFY(throwsWith<std::runtime_error>([&]() { rig.service().send(QByteArray("x")); },
                                           QStringLiteral("已关闭")));
    QVERIFY(throwsWith<std::runtime_error>([&]() { rig.service().disconnect(); },
                                           QStringLiteral("已关闭")));
}

void TestSocket::subscribingAfterShutdownDeliversNothing()
{
    ServiceRig rig;
    rig.service().shutdown(2.0);
    Recorder recorder;
    const Unsubscribe unsubscribe = rig.service().subscribe(&recorder);
    unsubscribe();
    QVERIFY(recorder.messages().empty());
    QVERIFY(recorder.snapshots().empty());
}

void TestSocket::listenerMayCallBackIntoTheService()
{
    class Reentrant : public Recorder {
    public:
        SocketService *service = nullptr;
        std::atomic<bool> acted{false};

        void onSnapshot(const NetSnapshot &snapshot) override
        {
            Recorder::onSnapshot(snapshot);
            if (snapshot.state == NetState::Connected && !acted.exchange(true)) {
                service->snapshot();
                service->disconnect(); // takes the service lock; must not deadlock
            }
        }
    };

    ServiceRig rig;
    Reentrant recorder;
    recorder.service = &rig.service();
    rig.service().subscribe(&recorder);
    rig.service().connect(Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QVERIFY(waitUntil([&]() {
        return recorder.acted.load() && rig.service().snapshot().state == NetState::Idle;
    }));
}

// ---- presentation helpers -----------------------------------------------------------

namespace {

struct FakeApiStats {
    int connectCalls = 0;
    int listenCalls = 0;
    int bindCalls = 0;
    int disconnectCalls = 0;
    int shutdownCalls = 0;
    QByteArray lastPayload;
    std::optional<Endpoint> lastEndpoint;
};

class FakeNetApi final : public NetApi {
public:
    explicit FakeNetApi(std::shared_ptr<FakeApiStats> stats) : stats(std::move(stats)) {}

    void connect(const Endpoint &endpoint) override
    {
        requireRunning();
        if (m_snapshot.isActive()) {
            throw AlreadyActiveError(
                messages::alreadyActive(m_snapshot.mode, m_snapshot.endpoint).toStdString());
        }
        if (!connectError.isEmpty()) {
            throw SocketToolError(connectError.toStdString());
        }
        ++stats->connectCalls;
        stats->lastEndpoint = endpoint;
        m_snapshot.mode = NetMode::TcpClient;
        m_snapshot.endpoint = endpoint;
        m_snapshot.state = NetState::Connecting;
        m_snapshot.peer.reset();
        m_snapshot.error.reset();
        notify();
        m_snapshot.state = NetState::Connected;
        m_snapshot.peer = endpoint.toString();
        notify();
    }

    void listen(const Endpoint &endpoint) override
    {
        requireRunning();
        if (!endpoint.isLoopback()) {
            throw LoopbackRequiredError(
                messages::listenLoopbackOnly(endpoint.host()).toStdString());
        }
        if (m_snapshot.isActive()) {
            throw AlreadyActiveError(
                messages::alreadyActive(m_snapshot.mode, m_snapshot.endpoint).toStdString());
        }
        if (!listenError.isEmpty()) {
            throw SocketToolError(listenError.toStdString());
        }
        ++stats->listenCalls;
        stats->lastEndpoint = endpoint;
        m_snapshot.mode = NetMode::TcpServer;
        m_snapshot.endpoint = endpoint;
        m_snapshot.state = NetState::Listening;
        m_snapshot.peer.reset();
        m_snapshot.error.reset();
        m_snapshot.clients = 0;
        notify();
    }

    void bind(const Endpoint &endpoint) override
    {
        requireRunning();
        if (!endpoint.isLoopback()) {
            throw LoopbackRequiredError(messages::bindLoopbackOnly(endpoint.host()).toStdString());
        }
        if (m_snapshot.isActive()) {
            throw AlreadyActiveError(
                messages::alreadyActive(m_snapshot.mode, m_snapshot.endpoint).toStdString());
        }
        if (!bindError.isEmpty()) {
            throw SocketToolError(bindError.toStdString());
        }
        ++stats->bindCalls;
        stats->lastEndpoint = endpoint;
        m_snapshot.mode = NetMode::Udp;
        m_snapshot.endpoint = endpoint;
        m_snapshot.state = NetState::Connected;
        m_snapshot.peer.reset();
        m_snapshot.error.reset();
        notify();
    }

    void disconnect() override
    {
        requireRunning();
        ++stats->disconnectCalls;
        if (m_snapshot.state == NetState::Idle) {
            return;
        }
        m_snapshot.state = NetState::Idle;
        m_snapshot.peer.reset();
        m_snapshot.error.reset();
        m_snapshot.clients = 0;
        notify();
    }

    void send(const QByteArray &data) override
    {
        requireRunning();
        if (data.isEmpty()) {
            throw SocketToolError(messages::emptyPayload().toStdString());
        }
        if (!m_snapshot.canSend()) {
            throw NotConnectedError(messages::notConnected().toStdString());
        }
        stats->lastPayload = data;
        m_snapshot.txBytes += static_cast<quint64>(data.size());
        notify();
    }

    NetSnapshot snapshot() const override { return m_snapshot; }

    Unsubscribe subscribe(NetListener *listener) override
    {
        if (shutDown) {
            return []() {};
        }
        listeners.push_back(listener);
        return [this, listener]() {
            const auto it = std::find(listeners.begin(), listeners.end(), listener);
            if (it != listeners.end()) {
                listeners.erase(it);
            }
        };
    }

    void shutdown(double timeoutSeconds = 3.0) override
    {
        Q_UNUSED(timeoutSeconds);
        ++stats->shutdownCalls;
        if (shutDown) {
            return;
        }
        shutDown = true;
        listeners.clear();
        m_snapshot.state = NetState::Idle;
        m_snapshot.peer.reset();
        m_snapshot.clients = 0;
    }

    void pushSnapshot(const NetSnapshot &snapshot)
    {
        m_snapshot = snapshot;
        notify();
    }

    void pushMessage(const NetMessage &message)
    {
        for (NetListener *listener : listeners) {
            listener->onMessage(message);
        }
    }

    void notify()
    {
        const NetSnapshot snapshot = m_snapshot;
        for (NetListener *listener : listeners) {
            listener->onSnapshot(snapshot);
        }
    }

    std::shared_ptr<FakeApiStats> stats;
    QString connectError;
    QString listenError;
    QString bindError;
    std::vector<NetListener *> listeners;
    bool shutDown = false;

private:
    void requireRunning() const
    {
        if (shutDown) {
            throw std::runtime_error(messages::serviceClosed().toStdString());
        }
    }

    NetSnapshot m_snapshot;
};

struct FakeApiFactory {
    std::vector<FakeNetApi *> created;
    std::vector<std::shared_ptr<FakeApiStats>> stats;

    SocketToolModule::ApiFactory factory()
    {
        return [this]() -> std::unique_ptr<NetApi> {
            auto counters = std::make_shared<FakeApiStats>();
            stats.push_back(counters);
            auto api = std::make_unique<FakeNetApi>(counters);
            created.push_back(api.get());
            return api;
        };
    }
};

class FakeHost final : public IToolHost {
public:
    struct Entry {
        PaneSpec spec;
        QWidget *widget = nullptr;
    };

    void addPane(const PaneSpec &pane) override
    {
        QWidget *widget = pane.create(nullptr);
        m_panes.push_back(Entry{pane, widget});
    }

    void removePane(const QString &id) override
    {
        const auto it = std::find_if(m_panes.begin(), m_panes.end(),
                                     [&id](const Entry &entry) { return entry.spec.id == id; });
        if (it == m_panes.end()) {
            return;
        }
        QWidget *widget = it->widget;
        m_panes.erase(it);
        if (widget != nullptr) {
            widget->deleteLater();
        }
    }

    void setPaneTitle(const QString &id, const QString &title) override
    {
        for (Entry &entry : m_panes) {
            if (entry.spec.id == id) {
                entry.spec.title = title;
            }
        }
    }

    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &message) override { logs.append(message); }
    QString workspace() const override { return QStringLiteral("."); }
    ServiceRegistry &services() override { return m_registry; }

    int count() const { return static_cast<int>(m_panes.size()); }

    QWidget *widgetAt(int index) const
    {
        return index >= 0 && index < count() ? m_panes[static_cast<std::size_t>(index)].widget
                                             : nullptr;
    }

    QStringList errors;
    QStringList logs;

private:
    std::vector<Entry> m_panes;
    ServiceRegistry m_registry;
};

class EchoServer : public QObject {
public:
    EchoServer()
    {
        m_server.listen(QHostAddress::LocalHost, 0);
        QObject::connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (m_server.hasPendingConnections()) {
                QTcpSocket *socket = m_server.nextPendingConnection();
                m_clients.push_back(socket);
                QObject::connect(socket, &QTcpSocket::readyRead, this,
                                 [socket]() { socket->write(socket->readAll()); });
            }
        });
    }

    quint16 port() const { return m_server.serverPort(); }

private:
    QTcpServer m_server;
    std::vector<QTcpSocket *> m_clients;
};

quint16 freeTcpPort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0)) {
        return 0;
    }
    return probe.serverPort();
}

quint16 freeUdpPort()
{
    QUdpSocket probe;
    if (!probe.bind(QHostAddress::LocalHost, 0)) {
        return 0;
    }
    return probe.localPort();
}

NetSnapshot connectedSnapshot(const Endpoint &endpoint, quint64 rx = 0, quint64 tx = 0)
{
    NetSnapshot snapshot;
    snapshot.state = NetState::Connected;
    snapshot.mode = NetMode::TcpClient;
    snapshot.endpoint = endpoint;
    snapshot.peer = endpoint.toString();
    snapshot.rxBytes = rx;
    snapshot.txBytes = tx;
    return snapshot;
}

} // namespace

// ---- infrastructure (loopback only) -------------------------------------------------

void TestSocket::qtTcpClientEchoesThroughLoopback()
{
    EchoServer server;
    QVERIFY(server.port() != 0);
    SocketService service(qtTransportFactory(), 32, 0.01);
    Recorder recorder;
    service.subscribe(&recorder);
    service.connect(Endpoint(QStringLiteral("127.0.0.1"), server.port()));
    QVERIFY(waitUntil([&]() { return service.snapshot().state == NetState::Connected; }));
    service.send(QByteArray("hello"));
    QVERIFY(waitUntil([&]() {
        return recorder.payloads(Direction::Rx) == QList<QByteArray>{QByteArray("hello")};
    }));
    QCOMPARE(service.snapshot().rxBytes, quint64(5));
    QCOMPARE(service.snapshot().txBytes, quint64(5));
    service.shutdown(2.0);
}

void TestSocket::qtTcpServerAcceptsMultipleClients()
{
    const quint16 port = freeTcpPort();
    QVERIFY(port != 0);
    SocketService service(qtTransportFactory(), 32, 0.01);
    Recorder recorder;
    service.subscribe(&recorder);
    service.listen(Endpoint(QStringLiteral("127.0.0.1"), port));
    QVERIFY(waitUntil([&]() { return service.snapshot().state == NetState::Listening; }));

    QTcpSocket first;
    first.connectToHost(QStringLiteral("127.0.0.1"), port);
    QVERIFY(first.waitForConnected(3000));
    QTcpSocket second;
    second.connectToHost(QStringLiteral("127.0.0.1"), port);
    QVERIFY(second.waitForConnected(3000));
    QVERIFY(waitUntil([&]() { return service.snapshot().clients == 2; }));

    auto containsPayload = [&recorder](const QByteArray &needle) {
        for (const QByteArray &payload : recorder.payloads(Direction::Rx)) {
            if (payload.contains(needle)) {
                return true;
            }
        }
        return false;
    };

    QCOMPARE(first.write("one"), qint64(3));
    QVERIFY(first.waitForBytesWritten(3000));
    QVERIFY(waitUntil([&]() { return containsPayload("one"); }));

    QCOMPARE(second.write("two"), qint64(3));
    QVERIFY(second.waitForBytesWritten(3000));
    QVERIFY(waitUntil([&]() { return containsPayload("two"); }));

    // The peer that last delivered data is the send target.
    service.send(QByteArray("pong"));
    QVERIFY(second.waitForReadyRead(3000));
    QCOMPARE(second.readAll(), QByteArray("pong"));

    second.disconnectFromHost();
    QVERIFY(waitUntil([&]() {
        return second.state() == QAbstractSocket::UnconnectedState;
    }));
    QVERIFY(waitUntil([&]() { return service.snapshot().clients == 1; }));
    QCOMPARE(service.snapshot().state, NetState::Connected);
    QVERIFY(recorder.hasText(QStringLiteral("保持连接")));

    service.send(QByteArray("again"));
    QVERIFY(first.waitForReadyRead(3000));
    QCOMPARE(first.readAll(), QByteArray("again"));

    first.disconnectFromHost();
    QVERIFY(waitUntil([&]() {
        return first.state() == QAbstractSocket::UnconnectedState;
    }));
    QVERIFY(waitUntil([&]() { return service.snapshot().state == NetState::Listening; }));
    QCOMPARE(service.snapshot().clients, 0);
    service.shutdown(2.0);
}

void TestSocket::qtUdpLoopbackRoundTrip()
{
    const quint16 port = freeUdpPort();
    QVERIFY(port != 0);
    SocketService service(qtTransportFactory(), 32, 0.01);
    Recorder recorder;
    service.subscribe(&recorder);
    service.bind(Endpoint(QStringLiteral("127.0.0.1"), port));
    QVERIFY(waitUntil([&]() { return service.snapshot().state == NetState::Connected; }));

    QUdpSocket probe;
    QVERIFY(probe.bind(QHostAddress::LocalHost, 0));
    QCOMPARE(probe.writeDatagram(QByteArray("ping"), QHostAddress::LocalHost, port), qint64(4));
    QVERIFY(waitUntil([&]() {
        return recorder.payloads(Direction::Rx) == QList<QByteArray>{QByteArray("ping")};
    }));

    service.send(QByteArray("pong"));
    QVERIFY(probe.waitForReadyRead(3000));
    QByteArray received;
    received.resize(64);
    QHostAddress sender;
    quint16 senderPort = 0;
    const qint64 size = probe.readDatagram(received.data(), received.size(), &sender, &senderPort);
    QVERIFY(size > 0);
    received.truncate(size);
    QCOMPARE(received, QByteArray("pong"));
    QCOMPARE(service.snapshot().txBytes, quint64(4));
    service.shutdown(2.0);
}

void TestSocket::qtRefusedDialIsReported()
{
    // Reserve the port with a socket that never listens: connecting to it is
    // refused, and the reservation also keeps the kernel from picking that same
    // port as the client's ephemeral source (a TCP self-connect).
    QTcpSocket reserved;
    QVERIFY(reserved.bind(QHostAddress::LocalHost, 0));
    const quint16 port = reserved.localPort();
    SocketService service(qtTransportFactory(), 32, 0.01);
    service.connect(Endpoint(QStringLiteral("127.0.0.1"), port));
    QVERIFY(waitUntil([&]() { return service.snapshot().error.has_value(); }, 6000));
    QVERIFY(service.snapshot().error->contains(QStringLiteral("打开失败")));
    QCOMPARE(service.snapshot().state, NetState::Idle);
    service.shutdown(2.0);
}

void TestSocket::qtBusyPortIsReported()
{
    QTcpServer blocker;
    QVERIFY(blocker.listen(QHostAddress::LocalHost, 0));
    const quint16 port = blocker.serverPort();
    SocketService service(qtTransportFactory(), 32, 0.01);
    service.listen(Endpoint(QStringLiteral("127.0.0.1"), port));
    QVERIFY(waitUntil([&]() { return service.snapshot().error.has_value(); }));
    QVERIFY(service.snapshot().error->contains(QStringLiteral("打开失败")));
    service.shutdown(2.0);
}

void TestSocket::qtDisconnectFreesTheListenerPort()
{
    const quint16 port = freeTcpPort();
    QVERIFY(port != 0);
    SocketService service(qtTransportFactory(), 32, 0.01);
    service.listen(Endpoint(QStringLiteral("127.0.0.1"), port));
    QVERIFY(waitUntil([&]() { return service.snapshot().state == NetState::Listening; }));
    service.disconnect();
    QVERIFY(waitUntil([&]() { return service.snapshot().state == NetState::Idle; }));
    QTcpServer probe;
    QVERIFY(probe.listen(QHostAddress::LocalHost, port));
    service.shutdown(2.0);
}

// ---- presentation ------------------------------------------------------------------

void TestSocket::bridgeDeliversEventsInOrderOnTheGuiThread()
{
    SocketBridge bridge(256, 10);
    QStringList order;
    QThread *const guiThread = QThread::currentThread();
    std::vector<QThread *> callbackThreads;
    QObject::connect(&bridge, &SocketBridge::messageReady, this,
                     [&](const NetMessage &message) {
                         callbackThreads.push_back(QThread::currentThread());
                         order.append(QStringLiteral("m:") + message.text());
                     });
    QObject::connect(&bridge, &SocketBridge::snapshotChanged, this,
                     [&](const NetSnapshot &) {
                         callbackThreads.push_back(QThread::currentThread());
                         order.append(QStringLiteral("s"));
                     });
    bridge.start();

    std::thread producer([&bridge]() {
        bridge.onMessage(NetMessage(Direction::Rx, 1, QByteArray("one")));
        bridge.onSnapshot(NetSnapshot());
        bridge.onMessage(NetMessage(Direction::Rx, 2, QByteArray("two")));
    });
    producer.join();

    QVERIFY(waitUntil([&]() { return order.size() == 3; }));
    const QStringList expectedOrder{QStringLiteral("m:one"), QStringLiteral("s"),
                                    QStringLiteral("m:two")};
    QCOMPARE(order, expectedOrder);
    for (QThread *thread : callbackThreads) {
        QCOMPARE(thread, guiThread);
    }
    bridge.stop();
}

void TestSocket::bridgeOverflowDropsMessagesFirst()
{
    SocketBridge bridge(2, 60'000); // not started: events stay queued
    bridge.onSnapshot(NetSnapshot());
    bridge.onMessage(NetMessage(Direction::Rx, 1, QByteArray("1")));
    bridge.onMessage(NetMessage(Direction::Rx, 2, QByteArray("2")));
    QCOMPARE(bridge.pending(), 2);
    QCOMPARE(bridge.dropped(), 1); // the oldest message went first

    bridge.onMessage(NetMessage(Direction::Rx, 3, QByteArray("3")));
    QCOMPARE(bridge.pending(), 2);
    QCOMPARE(bridge.dropped(), 2);

    bridge.onSnapshot(NetSnapshot());
    QCOMPARE(bridge.pending(), 2);
    QCOMPARE(bridge.dropped(), 3); // only the remaining message could go
}

void TestSocket::bridgeStopSilencesSignals()
{
    SocketBridge bridge(256, 10);
    int messages = 0;
    QObject::connect(&bridge, &SocketBridge::messageReady, this,
                     [&](const NetMessage &) { ++messages; });
    bridge.start();
    bridge.onMessage(NetMessage(Direction::Rx, 1, QByteArray("late")));
    bridge.stop();
    QTest::qWait(60);
    QCOMPARE(messages, 0);
    QCOMPARE(bridge.pending(), 1);
}

void TestSocket::paneDefaultsAndModeSwitch()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    QCOMPARE(pane.hostEdit()->text(), QStringLiteral("127.0.0.1"));
    QCOMPARE(pane.portSpin()->value(), 9000);
    QCOMPARE(pane.actionButton()->text(), QStringLiteral("连接"));
    QCOMPARE(pane.modeCombo()->currentData().toInt(), static_cast<int>(NetMode::TcpClient));

    pane.modeCombo()->setCurrentIndex(1);
    QCOMPARE(pane.actionButton()->text(), QStringLiteral("开始监听"));
    QVERIFY(pane.hostEdit()->toolTip().contains(QStringLiteral("127.0.0.1")));
    pane.modeCombo()->setCurrentIndex(2);
    QCOMPARE(pane.actionButton()->text(), QStringLiteral("绑定"));
}

void TestSocket::paneConnectCallsFacadeAndShowsConnected()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    pane.actionButton()->click();
    pane.applySnapshot(api.snapshot());
    QCOMPARE(counters->connectCalls, 1);
    QVERIFY(counters->lastEndpoint == Endpoint(QStringLiteral("127.0.0.1"), 9000));
    QCOMPARE(pane.badge()->text(), QStringLiteral("已连接"));
    QVERIFY(pane.sendButton()->isEnabled());
    QVERIFY(pane.disconnectButton()->isEnabled());
    QVERIFY(!pane.actionButton()->isEnabled());
}

void TestSocket::paneSyncRefusalIsShown()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    pane.modeCombo()->setCurrentIndex(1);
    pane.hostEdit()->setText(QStringLiteral("192.168.1.10"));
    pane.actionButton()->click();
    QCOMPARE(counters->listenCalls, 0);
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("回环")));
}

void TestSocket::paneAsyncFailureIsShown()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    NetSnapshot failure;
    failure.state = NetState::Idle;
    failure.error = QStringLiteral("TCP 客户端 127.0.0.1:9000 打开失败：连接被拒绝");
    pane.applySnapshot(failure);
    QCOMPARE(pane.badge()->text(), QStringLiteral("失败"));
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("打开失败")));
}

void TestSocket::paneSendTextAndHex()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    pane.actionButton()->click();
    pane.applySnapshot(api.snapshot());

    pane.sendEdit()->setPlainText(QStringLiteral("hello"));
    pane.endingCombo()->setCurrentIndex(1); // LF
    pane.sendButton()->click();
    QCOMPARE(counters->lastPayload, QByteArray("hello\n"));

    pane.sendFormatCombo()->setCurrentIndex(1); // HEX
    pane.endingCombo()->setCurrentIndex(0);
    pane.sendEdit()->setPlainText(QStringLiteral("01 0x0A ff"));
    pane.sendButton()->click();
    QCOMPARE(counters->lastPayload, QByteArray("\x01\x0A\xFF", 3));
}

void TestSocket::paneInvalidHexIsReported()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    pane.actionButton()->click();
    pane.applySnapshot(api.snapshot());
    pane.sendFormatCombo()->setCurrentIndex(1);
    pane.sendEdit()->setPlainText(QStringLiteral("zz"));
    pane.sendButton()->click();
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("HEX 格式错误")));
    QVERIFY(counters->lastPayload.isEmpty());
}

void TestSocket::paneEmptyPayloadIsReported()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    pane.actionButton()->click();
    pane.applySnapshot(api.snapshot());
    pane.sendEdit()->setPlainText(QString());
    pane.sendButton()->click();
    QCOMPARE(pane.errorLabel()->text(), QStringLiteral("发送内容为空"));
}

void TestSocket::paneDisplayFormatsRerender()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    pane.timestampCheckbox()->setChecked(false);
    pane.applyMessage(NetMessage(Direction::Rx, 1, QByteArray("hi\xff", 3)));
    QVERIFY(pane.receiveView()->toPlainText().contains(QStringLiteral("hi")));

    pane.displayCombo()->setCurrentIndex(1); // HEX
    QVERIFY(pane.receiveView()->toPlainText().contains(QStringLiteral("68 69 FF")));

    pane.displayCombo()->setCurrentIndex(2); // MIXED
    QVERIFY(pane.receiveView()->toPlainText().contains(QStringLiteral("|")));
    QVERIFY(pane.receiveView()->toPlainText().contains(QStringLiteral("68 69 FF")));
}

void TestSocket::paneOverflowIsMarked()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    pane.showOverflow(3);
    QVERIFY(pane.receiveView()->toPlainText().contains(QStringLiteral("丢失 3")));
}

void TestSocket::paneStatusShowsCounters()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    pane.applySnapshot(connectedSnapshot(Endpoint(QStringLiteral("127.0.0.1"), 9000), 12, 34));
    const QString status = pane.statusLabel()->text();
    QVERIFY(status.contains(QStringLiteral("RX 12 B")));
    QVERIFY(status.contains(QStringLiteral("TX 34 B")));
    QVERIFY(status.contains(QStringLiteral("对端 127.0.0.1:9000")));
    QVERIFY(status.contains(QStringLiteral("TCP 客户端")));
}

void TestSocket::paneClearEmptiesTheLog()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    pane.applyMessage(NetMessage(Direction::Rx, 1, QByteArray("one")));
    pane.applyMessage(NetMessage(Direction::Rx, 2, QByteArray("two")));
    QVERIFY(!pane.receiveView()->toPlainText().isEmpty());
    pane.clearLog();
    QVERIFY(pane.receiveView()->toPlainText().isEmpty());
    pane.applyMessage(NetMessage(Direction::Rx, 3, QByteArray("three")));
    QVERIFY(pane.receiveView()->toPlainText().contains(QStringLiteral("three")));
}

void TestSocket::paneNewConnectionCallback()
{
    auto counters = std::make_shared<FakeApiStats>();
    FakeNetApi api(counters);
    SocketPane pane(&api);
    int calls = 0;
    pane.setNewConnectionHandler([&calls]() { ++calls; });
    pane.newButton()->click();
    QCOMPARE(calls, 1);

    pane.setNewConnectionHandler([]() {
        throw std::runtime_error("无法创建");
    });
    pane.newButton()->click();
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("新建连接失败")));
}

void TestSocket::moduleActivateAddsOnePaneAndOpensNothing()
{
    FakeApiFactory factory;
    SocketToolModule module(factory.factory());
    FakeHost host;
    module.activate(host);
    QCOMPARE(module.connectionCount(), 1);
    QCOMPARE(factory.created.size(), std::size_t(1));
    QCOMPARE(host.count(), 1);
    QVERIFY(module.pane(QStringLiteral("socket.main")) != nullptr);
    QCOMPARE(factory.stats.front()->connectCalls, 0);
    QCOMPARE(factory.stats.front()->listenCalls, 0);
    QCOMPARE(factory.stats.front()->bindCalls, 0);
    module.deactivate();
    QCOMPARE(module.connectionCount(), 0);
    QCOMPARE(host.count(), 0);
}

void TestSocket::moduleNewButtonAddsAnIndependentConnection()
{
    FakeApiFactory factory;
    SocketToolModule module(factory.factory());
    FakeHost host;
    module.activate(host);
    SocketPane *first = module.pane(QStringLiteral("socket.main"));
    QVERIFY(first != nullptr);
    first->newButton()->click();
    QCOMPARE(module.connectionCount(), 2);
    QCOMPARE(factory.created.size(), std::size_t(2));
    QCOMPARE(host.count(), 2);
    SocketPane *second = module.pane(QStringLiteral("socket.session.2"));
    QVERIFY(second != nullptr);
    QVERIFY(second != first);
    QVERIFY(factory.created.at(0) != factory.created.at(1));
    module.deactivate();
}

void TestSocket::moduleClosingOneConnectionKeepsTheOthers()
{
    FakeApiFactory factory;
    SocketToolModule module(factory.factory());
    FakeHost host;
    module.activate(host);
    SocketPane *first = module.pane(QStringLiteral("socket.main"));
    QVERIFY(first != nullptr);
    first->newButton()->click();
    QCOMPARE(module.connectionCount(), 2);
    first->closeButton()->click();
    QVERIFY(waitUntil([&]() { return module.connectionCount() == 1; }));
    QCOMPARE(host.count(), 1);
    QCOMPARE(factory.stats.at(0)->shutdownCalls, 1);
    QCOMPARE(factory.stats.at(1)->shutdownCalls, 0);
    QVERIFY(module.pane(QStringLiteral("socket.session.2")) != nullptr);
    module.deactivate();
}

void TestSocket::moduleDeactivateClosesEveryConnection()
{
    FakeApiFactory factory;
    SocketToolModule module(factory.factory());
    FakeHost host;
    module.activate(host);
    module.pane(QStringLiteral("socket.main"))->newButton()->click();
    QCOMPARE(module.connectionCount(), 2);
    module.deactivate();
    QCOMPARE(module.connectionCount(), 0);
    QCOMPARE(host.count(), 0);
    for (const auto &apiStats : factory.stats) {
        QCOMPARE(apiStats->shutdownCalls, 1);
    }
    module.deactivate(); // idempotent
    QCOMPARE(host.count(), 0);
}

void TestSocket::moduleSnapshotReachesItsPane()
{
    FakeApiFactory factory;
    SocketToolModule module(factory.factory());
    FakeHost host;
    module.activate(host);
    SocketPane *pane = module.pane(QStringLiteral("socket.main"));
    QVERIFY(pane != nullptr);
    factory.created.front()->pushSnapshot(
        connectedSnapshot(Endpoint(QStringLiteral("127.0.0.1"), 9000)));
    QVERIFY(waitUntil([&]() { return pane->badge()->text() == QStringLiteral("已连接"); }));
    QVERIFY(pane->statusLabel()->text().contains(QStringLiteral("TCP 客户端")));
    module.deactivate();
}

void TestSocket::modulePaneSendUsesItsOwnApi()
{
    FakeApiFactory factory;
    SocketToolModule module(factory.factory());
    FakeHost host;
    module.activate(host);
    SocketPane *first = module.pane(QStringLiteral("socket.main"));
    first->newButton()->click();
    SocketPane *second = module.pane(QStringLiteral("socket.session.2"));
    QVERIFY(second != nullptr);

    first->actionButton()->click();
    second->actionButton()->click();
    QVERIFY(waitUntil([&]() {
        return first->sendButton()->isEnabled() && second->sendButton()->isEnabled();
    }));
    first->sendEdit()->setPlainText(QStringLiteral("one"));
    first->sendButton()->click();
    second->sendEdit()->setPlainText(QStringLiteral("two"));
    second->sendButton()->click();
    QCOMPARE(factory.stats.at(0)->lastPayload, QByteArray("one"));
    QCOMPARE(factory.stats.at(1)->lastPayload, QByteArray("two"));
    module.deactivate();
}

void TestSocket::moduleFactoryCreatesTheTool()
{
    const ToolModulePtr module = createSocketModule();
    QVERIFY(module != nullptr);
    QCOMPARE(module->id(), QStringLiteral("socket"));
    QCOMPARE(module->title(), QStringLiteral("网络调试"));
    QVERIFY(!module->glyph().isEmpty());
    // Destroying an inactive module must not start anything.
}

void TestSocket::fakeFacadeMatchesTheServiceGuards()
{
    FakeNetApi fake(std::make_shared<FakeApiStats>());
    FakeTransportFactory transportFactory;
    SocketService real(transportFactory.factory(), 32, 0.01);

    auto bothThrow = [&](const std::function<void(NetApi &)> &action, const QString &fragment) {
        const bool fakeThrows =
            throwsWith<std::exception>([&]() { action(fake); }, fragment);
        const bool realThrows =
            throwsWith<std::exception>([&]() { action(real); }, fragment);
        QVERIFY2(fakeThrows && realThrows,
                 qPrintable(QStringLiteral("fragment '%1': fake=%2 real=%3")
                                .arg(fragment)
                                .arg(fakeThrows)
                                .arg(realThrows)));
    };

    bothThrow([](NetApi &api) { api.send(QByteArray("x")); }, QStringLiteral("不能发送"));
    bothThrow(
        [](NetApi &api) { api.listen(Endpoint(QStringLiteral("192.168.1.10"), 9000)); },
        QStringLiteral("回环"));
    bothThrow([](NetApi &api) { api.bind(Endpoint(QStringLiteral("192.168.1.10"), 9000)); },
              QStringLiteral("回环"));

    const Endpoint loopback(QStringLiteral("127.0.0.1"), 9000);
    fake.connect(loopback);
    real.connect(loopback);
    QVERIFY(waitUntil([&]() { return real.snapshot().state == NetState::Connected; }));
    QCOMPARE(fake.snapshot().canSend(), real.snapshot().canSend());

    bothThrow([](NetApi &api) { api.send(QByteArray()); }, QStringLiteral("为空"));
    bothThrow([](NetApi &api) { api.connect(Endpoint(QStringLiteral("127.0.0.1"), 9000)); },
              QStringLiteral("请先断开"));

    fake.disconnect();
    real.disconnect();
    QVERIFY(waitUntil([&]() { return real.snapshot().state == NetState::Idle; }));
    QCOMPARE(fake.snapshot().state, NetState::Idle);
    fake.disconnect(); // idempotent in both
    real.disconnect();

    const Endpoint remote(QStringLiteral("192.0.2.1"), 9000);
    fake.connect(remote);
    real.connect(remote);
    QVERIFY(waitUntil([&]() { return real.snapshot().state == NetState::Connected; }));
    QCOMPARE(real.snapshot().peer.value_or(QString()), remote.toString());
    fake.disconnect();
    real.disconnect();
    QVERIFY(waitUntil([&]() { return real.snapshot().state == NetState::Idle; }));

    fake.shutdown();
    real.shutdown(2.0);
    bothThrow([](NetApi &api) { api.send(QByteArray("x")); }, QStringLiteral("已关闭"));
    bothThrow([](NetApi &api) { api.disconnect(); }, QStringLiteral("已关闭"));
}

QTEST_MAIN(TestSocket)
#include "tst_socket.moc"
