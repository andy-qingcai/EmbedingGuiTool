#include "core/RawSource.h"
#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "tools/modbus/application/dtos.h"
#include "tools/modbus/application/facade.h"
#include "tools/modbus/application/messages.h"
#include "tools/modbus/application/ports.h"
#include "tools/modbus/application/service.h"
#include "tools/modbus/domain/crc.h"
#include "tools/modbus/domain/errors.h"
#include "tools/modbus/domain/mbap.h"
#include "tools/modbus/domain/pdu.h"
#include "tools/modbus/domain/rtu.h"
#include "tools/modbus/infrastructure/rtu_transport.h"
#include "tools/modbus/infrastructure/tcp_transport.h"
#include "tools/modbus/module.h"
#include "tools/modbus/presentation/bridge.h"
#include "tools/modbus/presentation/pane.h"

#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDebug>
#include <QScopeGuard>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

using namespace egt;
using namespace egt::modbus;

namespace {

constexpr int kWaitMs = 4000;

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

template <typename Exception, typename Function>
bool throwsWith(Function function, const QString &fragment)
{
    try {
        function();
    } catch (const Exception &error) {
        return QString::fromUtf8(error.what()).contains(fragment);
    } catch (...) {
        return false;
    }
    return false;
}

QByteArray word16(quint16 value)
{
    QByteArray bytes;
    bytes.append(static_cast<char>((value >> 8) & 0xFF));
    bytes.append(static_cast<char>(value & 0xFF));
    return bytes;
}

quint16 readWord(const QByteArray &bytes, qsizetype offset)
{
    return static_cast<quint16>((static_cast<quint8>(bytes.at(offset)) << 8)
                                | static_cast<quint8>(bytes.at(offset + 1)));
}

int functionComboIndex(const QComboBox *combo, FunctionCode function)
{
    for (int index = 0; index < combo->count(); ++index) {
        if (combo->itemData(index).toInt() == static_cast<int>(functionCodeByte(function))) {
            return index;
        }
    }
    return -1;
}

class Recorder final : public ModbusListener {
public:
    void onSnapshot(const ModbusSnapshot &snapshot) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshots.push_back(snapshot);
    }

    void onLog(const ModbusLogEvent &event) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_logs.push_back(event);
    }

    ModbusSnapshot last() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_snapshots.empty() ? ModbusSnapshot{} : m_snapshots.back();
    }

    std::vector<ModbusSnapshot> snapshots() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_snapshots;
    }

    bool hasLog(const QString &fragment) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const ModbusLogEvent &event : m_logs) {
            if (event.text.contains(fragment)) {
                return true;
            }
        }
        return false;
    }

private:
    mutable std::mutex m_mutex;
    std::vector<ModbusSnapshot> m_snapshots;
    std::vector<ModbusLogEvent> m_logs;
};

/// Loopback Modbus TCP station. Lives in the GUI thread; QTest::qWait drives
/// its readyRead handlers. Never touches a non-loopback address.
class FakeStation final : public QObject {
public:
    enum class Behavior {
        Normal,
        Exception,
        Silent,
    };

    FakeStation()
    {
        if (!m_server.listen(QHostAddress::LocalHost, 0)) {
            return;
        }
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (m_server.hasPendingConnections()) {
                QTcpSocket *socket = m_server.nextPendingConnection();
                if (m_socket != nullptr) {
                    socket->disconnectFromHost();
                    socket->deleteLater();
                    continue;
                }
                m_socket = socket;
                connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                    process(socket);
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }

    bool isListening() const { return m_server.isListening(); }
    quint16 port() const { return m_server.serverPort(); }

    void setBehavior(Behavior behavior) { m_behavior = behavior; }
    void setExceptionCode(int code) { m_exceptionCode = code; }

    QList<QByteArray> requestPdus() const { return m_requestPdus; }
    QList<quint16> transactionIds() const { return m_transactionIds; }

private:
    QByteArray responseFor(const QByteArray &pdu) const
    {
        if (m_behavior == Behavior::Exception) {
            const auto function = static_cast<FunctionCode>(static_cast<quint8>(pdu.at(0)));
            return buildExceptionPdu(function, m_exceptionCode);
        }
        const quint8 function = static_cast<quint8>(pdu.at(0));
        if (function == 0x03 || function == 0x04) {
            const int address = readWord(pdu, 1);
            const int quantity = readWord(pdu, 3);
            QByteArray response;
            response.append(static_cast<char>(function));
            response.append(static_cast<char>(quantity * 2));
            for (int index = 0; index < quantity; ++index) {
                response.append(word16(static_cast<quint16>(100 + address + index)));
            }
            return response;
        }
        if (function == 0x01 || function == 0x02) {
            const int address = readWord(pdu, 1);
            const int quantity = readWord(pdu, 3);
            QList<bool> values;
            for (int index = 0; index < quantity; ++index) {
                values.append(((address + index) % 2) == 0);
            }
            QByteArray response;
            response.append(static_cast<char>(function));
            response.append(static_cast<char>(packCoils(values).size()));
            response.append(packCoils(values));
            return response;
        }
        // FC05/FC06 echo the whole PDU; FC0F/FC10 echo the first five bytes.
        if (function == 0x0F || function == 0x10) {
            return pdu.left(5);
        }
        return pdu;
    }

    void process(QTcpSocket *socket)
    {
        m_parser.append(socket->readAll());
        try {
            for (;;) {
                const std::optional<MbapFrame> frame = m_parser.next();
                if (!frame) {
                    return;
                }
                m_requestPdus.append(frame->pdu);
                m_transactionIds.append(frame->transactionId);
                if (m_behavior == Behavior::Silent) {
                    continue;
                }
                socket->write(buildMbapFrame(frame->transactionId, frame->unitId,
                                             responseFor(frame->pdu)));
                socket->flush();
            }
        } catch (...) {
            m_parser.reset();
        }
    }

    QTcpServer m_server;
    QTcpSocket *m_socket = nullptr;
    MbapStreamParser m_parser;
    Behavior m_behavior = Behavior::Normal;
    int m_exceptionCode = 2;
    QList<QByteArray> m_requestPdus;
    QList<quint16> m_transactionIds;
};

/// In-memory serial source. It never opens a port: `openSession` only records
/// the request and returns a fake id, and `send` synthesizes an RTU reply.
class FakeRawSource final : public IRawSource {
public:
    FakeRawSource()
    {
        SourceSessionInfo session;
        session.id = QStringLiteral("s1");
        session.endpoint = QStringLiteral("/dev/fake-s1");
        session.baudRate = 115200;
        session.state = SourceState::Open;
        m_sessions.append(session);
    }

    QList<SourceSessionInfo> sourceSessions() const override
    {
        QMutexLocker locker(&m_mutex);
        return m_sessions;
    }

    QString openSession(const SourceOpenRequest &request, QString *error) override
    {
        Q_UNUSED(error);
        QMutexLocker locker(&m_mutex);
        ++m_openCalls;
        m_lastOpen = request;
        SourceSessionInfo session;
        session.id = QStringLiteral("opened-%1").arg(m_openCalls);
        session.endpoint = request.endpoint;
        session.baudRate = request.baudRate;
        session.state = SourceState::Open;
        m_sessions.append(session);
        return session.id;
    }

    void closeSession(const QString &sessionId) override
    {
        QMutexLocker locker(&m_mutex);
        ++m_closeCalls;
        m_closedIds.append(sessionId);
        for (SourceSessionInfo &session : m_sessions) {
            if (session.id == sessionId) {
                session.state = SourceState::Closed;
            }
        }
    }

    qint64 send(const QString &sessionId, const QByteArray &bytes, QString *error) override
    {
        Q_UNUSED(error);
        QList<IRawSourceListener *> listeners;
        bool silent = false;
        bool exception = false;
        int exceptionCode = 2;
        {
            QMutexLocker locker(&m_mutex);
            m_lastSession = sessionId;
            m_sentFrames.append(bytes);
            silent = m_silent;
            exception = m_exception;
            exceptionCode = m_exceptionCode;
            listeners = m_listeners;
        }
        if (silent || bytes.size() < 4) {
            return bytes.size();
        }
        const int unitId = static_cast<quint8>(bytes.at(0));
        const QByteArray requestPdu = bytes.mid(1, bytes.size() - 3);
        QByteArray responsePdu;
        if (exception) {
            responsePdu = buildExceptionPdu(
                static_cast<FunctionCode>(static_cast<quint8>(requestPdu.at(0))), exceptionCode);
        } else {
            responsePdu = responseFor(requestPdu);
        }
        const QByteArray frame = buildRtuResponse(unitId, responsePdu);
        RawChunk chunk;
        chunk.sessionId = sessionId;
        chunk.sequence = ++m_sequence;
        chunk.monotonicNs = QDateTime::currentMSecsSinceEpoch() * 1'000'000;
        chunk.bytes = frame;
        for (IRawSourceListener *listener : listeners) {
            listener->onRawChunk(chunk);
        }
        return bytes.size();
    }

    bool isEndpointBusy(const QString &endpoint) const override
    {
        Q_UNUSED(endpoint);
        return false;
    }

    void subscribe(IRawSourceListener *listener) override
    {
        QMutexLocker locker(&m_mutex);
        if (!m_listeners.contains(listener)) {
            m_listeners.append(listener);
        }
    }

    void unsubscribe(IRawSourceListener *listener) override
    {
        QMutexLocker locker(&m_mutex);
        m_listeners.removeAll(listener);
    }

    void shutdown() override {}

    void setSilent(bool silent)
    {
        QMutexLocker locker(&m_mutex);
        m_silent = silent;
    }

    void setException(bool exception, int code = 2)
    {
        QMutexLocker locker(&m_mutex);
        m_exception = exception;
        m_exceptionCode = code;
    }

    int subscriberCount() const
    {
        QMutexLocker locker(&m_mutex);
        return static_cast<int>(m_listeners.size());
    }

    int openCalls() const
    {
        QMutexLocker locker(&m_mutex);
        return m_openCalls;
    }

    int closeCalls() const
    {
        QMutexLocker locker(&m_mutex);
        return m_closeCalls;
    }

    QList<QString> closedIds() const
    {
        QMutexLocker locker(&m_mutex);
        return m_closedIds;
    }

    QList<QByteArray> sentFrames() const
    {
        QMutexLocker locker(&m_mutex);
        return m_sentFrames;
    }

    SourceOpenRequest lastOpen() const
    {
        QMutexLocker locker(&m_mutex);
        return m_lastOpen;
    }

private:
    QByteArray responseFor(const QByteArray &requestPdu) const
    {
        const quint8 function = static_cast<quint8>(requestPdu.at(0));
        if (function == 0x03 || function == 0x04) {
            const int address = readWord(requestPdu, 1);
            const int quantity = readWord(requestPdu, 3);
            QByteArray response;
            response.append(static_cast<char>(function));
            response.append(static_cast<char>(quantity * 2));
            for (int index = 0; index < quantity; ++index) {
                response.append(word16(static_cast<quint16>(200 + address + index)));
            }
            return response;
        }
        if (function == 0x01 || function == 0x02) {
            const int address = readWord(requestPdu, 1);
            const int quantity = readWord(requestPdu, 3);
            QList<bool> values;
            for (int index = 0; index < quantity; ++index) {
                values.append(((address + index) % 2) == 0);
            }
            QByteArray response;
            response.append(static_cast<char>(function));
            response.append(static_cast<char>(packCoils(values).size()));
            response.append(packCoils(values));
            return response;
        }
        if (function == 0x0F || function == 0x10) {
            return requestPdu.left(5);
        }
        return requestPdu.left(5);
    }

    mutable QMutex m_mutex;
    QList<SourceSessionInfo> m_sessions;
    QList<IRawSourceListener *> m_listeners;
    QList<QByteArray> m_sentFrames;
    QList<QString> m_closedIds;
    SourceOpenRequest m_lastOpen;
    QString m_lastSession;
    quint64 m_sequence = 0;
    int m_openCalls = 0;
    int m_closeCalls = 0;
    bool m_silent = false;
    bool m_exception = false;
    int m_exceptionCode = 2;
};

class FakeModbusApi final : public ModbusApi {
public:
    QList<ModbusSerialSession> sessions;
    QString sessionsError;
    QString connectError;
    QString submitError;
    QList<ModbusConnectionConfig> connects;
    QList<ModbusRequest> submits;
    int disconnects = 0;
    int shutdowns = 0;
    ModbusSnapshot current;
    QList<ModbusListener *> listeners;

    QList<ModbusSerialSession> serialSessions() const override
    {
        if (!sessionsError.isEmpty()) {
            throw std::runtime_error(sessionsError.toStdString());
        }
        return sessions;
    }

    void connect(const ModbusConnectionConfig &config) override
    {
        if (!connectError.isEmpty()) {
            throw std::runtime_error(connectError.toStdString());
        }
        connects.append(config);
    }

    void disconnect() override { ++disconnects; }

    void submit(const ModbusRequest &request) override
    {
        if (!submitError.isEmpty()) {
            throw std::runtime_error(submitError.toStdString());
        }
        request.validate();
        submits.append(request);
    }

    ModbusSnapshot snapshot() const override { return current; }

    Unsubscribe subscribe(ModbusListener *listener) override
    {
        listeners.append(listener);
        return [this, listener]() { listeners.removeAll(listener); };
    }

    void shutdown(double timeoutSeconds) override
    {
        Q_UNUSED(timeoutSeconds);
        ++shutdowns;
    }

    void publish(const ModbusSnapshot &snapshot)
    {
        current = snapshot;
        const QList<ModbusListener *> copy = listeners;
        for (ModbusListener *listener : copy) {
            listener->onSnapshot(snapshot);
        }
    }
};

class TestHost final : public IToolHost {
public:
    struct Entry {
        PaneSpec spec;
        QWidget *widget = nullptr;
    };

    explicit TestHost(ServiceRegistry &registry) : m_registry(registry) {}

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
    QString idAt(int index) const
    {
        return index >= 0 && index < count() ? m_panes[static_cast<std::size_t>(index)].spec.id
                                             : QString();
    }
    QWidget *widgetAt(int index) const
    {
        return index >= 0 && index < count() ? m_panes[static_cast<std::size_t>(index)].widget
                                             : nullptr;
    }

    QStringList errors;
    QStringList logs;

private:
    ServiceRegistry &m_registry;
    std::vector<Entry> m_panes;
};

class FailingTransport final : public ModbusTransport {
public:
    void open(const ModbusConnectionConfig &config) override
    {
        Q_UNUSED(config);
        throw ModbusTransportError(TransportErrorKind::OpenFailed,
                                   QStringLiteral("假传输拒绝打开"));
    }
    void close() override {}
    std::optional<QByteArray> receive(double timeoutSeconds) override
    {
        Q_UNUSED(timeoutSeconds);
        return std::nullopt;
    }
    void send(const QByteArray &frame) override { Q_UNUSED(frame); }
    bool isOpen() const override { return false; }
    QString description() const override { return {}; }
};

void fakeSessions(FakeModbusApi &api)
{
    ModbusSerialSession session;
    session.id = QStringLiteral("s1");
    session.label = QStringLiteral("/dev/fake-s1 @ 115200 baud");
    session.baudRate = 115200;
    api.sessions = {session};
}

ModbusTransportFactory tcpFactory()
{
    return [](const ModbusConnectionConfig &) -> std::unique_ptr<ModbusTransport> {
        return std::make_unique<TcpModbusTransport>();
    };
}

} // namespace

class TestModbus : public QObject {
    Q_OBJECT

private slots:
    // domain: PDU
    void pduBuildsEverySupportedFunction();
    void pduParsesReadResponses();
    void pduParsesWriteEchoes();
    void pduRejectsInvalidArguments();
    void pduParsesExceptionResponses();
    void pduRejectsMalformedResponses();
    void coilPackingUsesLsbFirst();

    // domain: CRC / RTU
    void crcMatchesTheKnownVector();
    void rtuFramesRequestsAndResponses();
    void rtuRejectsBadCrcLengthAndUnitId();
    void rtuStreamParserHandlesSplitNoiseAndBound();
    void mbapParsesHeadersAndStream();
    void mbapRejectsMalformedHeaders();

    // application
    void configValidationRejectsBadFields();
    void submitBeforeConnectIsRefused();
    void asynchronousOpenFailureIsReported();
    void busyRequestIsRefused();
    void shutdownIsIdempotentAndSilencesListeners();

    // infrastructure: TCP loopback only
    void tcpReadAndWriteReachTheFakeStation();
    void tcpExceptionResponseKeepsConnection();
    void tcpTimeoutIsReportedAndConnectionRecovers();

    // infrastructure: fake serial source only
    void rtuAttachesToAnExistingSessionAndLeavesItOpen();
    void rtuOwnsOnlyTheSessionItOpened();

    // presentation
    void bridgeDeliversEventsInOrderOnTheGuiThread();
    void bridgeOverflowDropsLogsFirst();
    void paneBuildsRequestsForEveryShape();
    void paneConnectSendAndSettingsPersist();
    void paneRendersResponseTableAndHex();
    void paneShowsSynchronousAndAsynchronousErrors();
    void moduleActivateAddsOnePaneAndOpensNothing();
};

// ---- domain: PDU -------------------------------------------------------------------

void TestModbus::pduBuildsEverySupportedFunction()
{
    QCOMPARE(buildReadPdu(FunctionCode::ReadCoils, 0x0010, 9),
             QByteArray::fromHex("0100100009"));
    QCOMPARE(buildReadPdu(FunctionCode::ReadDiscreteInputs, 0, 8),
             QByteArray::fromHex("0200000008"));
    QCOMPARE(buildReadPdu(FunctionCode::ReadHoldingRegisters, 0, 10),
             QByteArray::fromHex("030000000A"));
    QCOMPARE(buildReadPdu(FunctionCode::ReadInputRegisters, 1, 2),
             QByteArray::fromHex("0400010002"));

    QCOMPARE(buildWriteSingleCoilPdu(0x0011, true), QByteArray::fromHex("050011FF00"));
    QCOMPARE(buildWriteSingleCoilPdu(0x0011, false), QByteArray::fromHex("0500110000"));
    QCOMPARE(buildWriteSingleRegisterPdu(0x0022, 0x1234),
             QByteArray::fromHex("0600221234"));
    QCOMPARE(buildWriteMultipleCoilsPdu(0, {true, false, true, true, false, false, true, true,
                                            true}),
             QByteArray::fromHex("0F0000000902CD01"));
    QCOMPARE(buildWriteMultipleRegistersPdu(0, {1, 2, 0x1234, 0xFFFF}),
             QByteArray::fromHex("100000000408000100021234FFFF"));

    QCOMPARE(ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 10).encodePdu(),
             QByteArray::fromHex("030000000A"));
    QCOMPARE(ModbusRequest::writeCoil(1, 0x11, true).encodePdu(),
             QByteArray::fromHex("050011FF00"));
    QCOMPARE(ModbusRequest::writeRegister(1, 0x22, 0x1234).encodePdu(),
             QByteArray::fromHex("0600221234"));
    QCOMPARE(ModbusRequest::writeCoils(1, 0, {true, false}).encodePdu(),
             QByteArray::fromHex("0F000000020101"));
    QCOMPARE(ModbusRequest::writeRegisters(1, 0, {0x0102, 0x0304}).encodePdu(),
             QByteArray::fromHex("10000000020401020304"));
}

void TestModbus::pduParsesReadResponses()
{
    const ModbusRequest coils =
        ModbusRequest::read(FunctionCode::ReadCoils, 1, 0x10, 9);
    const ModbusResponse coilResponse =
        parseResponse(coils, QByteArray::fromHex("0102CD01"));
    QCOMPARE(coilResponse.function, FunctionCode::ReadCoils);
    QCOMPARE(coilResponse.exception, false);
    QCOMPARE(coilResponse.address, 0x10);
    QCOMPARE(coilResponse.quantity, 9);
    QCOMPARE(coilResponse.coils,
             QList<bool>({true, false, true, true, false, false, true, true, true}));

    const ModbusRequest registers =
        ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 100, 3);
    const ModbusResponse registerResponse =
        parseResponse(registers, QByteArray::fromHex("0306000A000B000C"));
    QCOMPARE(registerResponse.address, 100);
    QCOMPARE(registerResponse.quantity, 3);
    QCOMPARE(registerResponse.registers, QList<quint16>({10, 11, 12}));

    const ModbusRequest input =
        ModbusRequest::read(FunctionCode::ReadInputRegisters, 1, 7, 1);
    const ModbusResponse inputResponse =
        parseResponse(input, QByteArray::fromHex("0402BEEF"));
    QCOMPARE(inputResponse.registers, QList<quint16>({0xBEEF}));

    const ModbusRequest discrete =
        ModbusRequest::read(FunctionCode::ReadDiscreteInputs, 1, 0, 3);
    const ModbusResponse discreteResponse =
        parseResponse(discrete, QByteArray::fromHex("020105"));
    QCOMPARE(discreteResponse.coils, QList<bool>({true, false, true}));
}

void TestModbus::pduParsesWriteEchoes()
{
    const ModbusRequest singleCoil = ModbusRequest::writeCoil(1, 0x11, true);
    const ModbusResponse coilEcho =
        parseResponse(singleCoil, QByteArray::fromHex("050011FF00"));
    QCOMPARE(coilEcho.address, 0x11);
    QCOMPARE(coilEcho.coils, QList<bool>({true}));

    const ModbusRequest singleRegister = ModbusRequest::writeRegister(1, 0x22, 0x1234);
    const ModbusResponse registerEcho =
        parseResponse(singleRegister, QByteArray::fromHex("0600221234"));
    QCOMPARE(registerEcho.registers, QList<quint16>({0x1234}));

    const ModbusRequest coils = ModbusRequest::writeCoils(1, 0x10, {true, false, true});
    const ModbusResponse coilsEcho =
        parseResponse(coils, QByteArray::fromHex("0F00100003"));
    QCOMPARE(coilsEcho.address, 0x10);
    QCOMPARE(coilsEcho.quantity, 3);
    QCOMPARE(coilsEcho.coils, QList<bool>({true, false, true}));

    const ModbusRequest registers =
        ModbusRequest::writeRegisters(1, 0x20, {0x0102, 0x0304});
    const ModbusResponse registersEcho =
        parseResponse(registers, QByteArray::fromHex("1000200002"));
    QCOMPARE(registersEcho.address, 0x20);
    QCOMPARE(registersEcho.quantity, 2);
    QCOMPARE(registersEcho.registers, QList<quint16>({0x0102, 0x0304}));
}

void TestModbus::pduRejectsInvalidArguments()
{
    QVERIFY(throwsWith<ModbusValidationError>(
        []() { buildReadPdu(FunctionCode::ReadHoldingRegisters, 0, 0); }, QStringLiteral("数量")));
    QVERIFY(throwsWith<ModbusValidationError>(
        []() { buildReadPdu(FunctionCode::ReadHoldingRegisters, 0, 126); },
        QStringLiteral("最多读 125")));
    QVERIFY(throwsWith<ModbusValidationError>(
        []() { buildReadPdu(FunctionCode::ReadCoils, 0, 2001); },
        QStringLiteral("最多读 2000")));
    QVERIFY(throwsWith<ModbusValidationError>(
        []() { buildReadPdu(FunctionCode::ReadHoldingRegisters, 65'535, 2); },
        QStringLiteral("65535")));
    QVERIFY(throwsWith<ModbusValidationError>(
        []() { buildReadPdu(FunctionCode::ReadCoils, -1, 1); }, QStringLiteral("地址")));
    QVERIFY(throwsWith<ModbusValidationError>(
        []() { buildWriteSingleCoilPdu(65'536, true); }, QStringLiteral("地址")));

    ModbusRequest request;
    request.unitId = -1;
    request.function = FunctionCode::ReadCoils;
    QVERIFY(throwsWith<ModbusValidationError>([&request]() { request.validate(); },
                                              QStringLiteral("单元 ID")));
    request.unitId = 256;
    QVERIFY(throwsWith<ModbusValidationError>([&request]() { request.validate(); },
                                              QStringLiteral("单元 ID")));

    QList<bool> tooManyCoils;
    for (int index = 0; index < 1969; ++index) {
        tooManyCoils.append(true);
    }
    QVERIFY(throwsWith<ModbusValidationError>(
        [&tooManyCoils]() { buildWriteMultipleCoilsPdu(0, tooManyCoils); },
        QStringLiteral("最多写 1968")));

    QList<quint16> tooManyRegisters;
    for (int index = 0; index < 124; ++index) {
        tooManyRegisters.append(static_cast<quint16>(index));
    }
    QVERIFY(throwsWith<ModbusValidationError>(
        [&tooManyRegisters]() { buildWriteMultipleRegistersPdu(0, tooManyRegisters); },
        QStringLiteral("最多写 123")));
    QVERIFY(throwsWith<ModbusValidationError>(
        []() { buildWriteMultipleCoilsPdu(0, {}); }, QStringLiteral("至少")));
    QVERIFY(throwsWith<ModbusValidationError>(
        []() { buildReadPdu(FunctionCode::WriteSingleCoil, 0, 1); },
        QStringLiteral("不是读功能")));
}

void TestModbus::pduParsesExceptionResponses()
{
    QCOMPARE(buildExceptionPdu(FunctionCode::ReadHoldingRegisters, 2),
             QByteArray::fromHex("8302"));
    const ModbusRequest request =
        ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 1);
    const ModbusResponse response = parseResponse(request, QByteArray::fromHex("8302"));
    QVERIFY(response.exception);
    QCOMPARE(response.exceptionCode, 2);
    QCOMPARE(response.function, FunctionCode::ReadHoldingRegisters);
    QCOMPARE(exceptionCodeLabel(2), QStringLiteral("非法数据地址"));
    QVERIFY(response.summary().contains(QStringLiteral("异常")));

    QVERIFY(throwsWith<ModbusProtocolError>(
        [&request]() { parseResponse(request, QByteArray::fromHex("8402")); },
        QStringLiteral("功能码")));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&request]() { parseResponse(request, QByteArray::fromHex("830200")); },
        QStringLiteral("2 字节")));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&request]() { parseResponse(request, QByteArray::fromHex("8300")); },
        QStringLiteral("不能为 0")));
}

void TestModbus::pduRejectsMalformedResponses()
{
    const ModbusRequest registers =
        ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 2);
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&registers]() { parseResponse(registers, QByteArray::fromHex("0404AABBCCDD")); },
        QStringLiteral("不一致")));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&registers]() { parseResponse(registers, QByteArray::fromHex("0302AABB")); },
        QStringLiteral("字节数")));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&registers]() { parseResponse(registers, QByteArray::fromHex("030400AA")); },
        QStringLiteral("长度")));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&registers]() { parseResponse(registers, QByteArray()); }, QStringLiteral("为空")));

    const ModbusRequest singleCoil = ModbusRequest::writeCoil(1, 1, true);
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&singleCoil]() { parseResponse(singleCoil, QByteArray::fromHex("0500010000")); },
        QStringLiteral("回显")));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&singleCoil]() { parseResponse(singleCoil, QByteArray::fromHex("0500011234")); },
        QStringLiteral("非法")));
    const ModbusRequest singleRegister = ModbusRequest::writeRegister(1, 1, 9);
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&singleRegister]() { parseResponse(singleRegister, QByteArray::fromHex("0600010008")); },
        QStringLiteral("回显")));
}

void TestModbus::coilPackingUsesLsbFirst()
{
    QCOMPARE(packCoils({true, false, true, true, false, false, true, true}),
             QByteArray::fromHex("CD"));
    QCOMPARE(packCoils({true, false, true}), QByteArray::fromHex("05"));
    QCOMPARE(packCoils({}), QByteArray());
    QCOMPARE(unpackCoils(QByteArray::fromHex("CD"), 8),
             QList<bool>({true, false, true, true, false, false, true, true}));
    QCOMPARE(unpackCoils(QByteArray::fromHex("CD01"), 9),
             QList<bool>({true, false, true, true, false, false, true, true, true}));
    QVERIFY(throwsWith<ModbusProtocolError>(
        []() { unpackCoils(QByteArray::fromHex("01"), 9); }, QStringLiteral("不足")));
    QCOMPARE(decodeRegisters(QByteArray::fromHex("1234FFFF")),
             QList<quint16>({0x1234, 0xFFFF}));
    QVERIFY(throwsWith<ModbusProtocolError>(
        []() { decodeRegisters(QByteArray::fromHex("12")); }, QStringLiteral("偶数")));
}

// ---- domain: CRC / RTU -------------------------------------------------------------

void TestModbus::crcMatchesTheKnownVector()
{
    const QByteArray body = QByteArray::fromHex("01030000000A");
    QCOMPARE(crc16(body), quint16(0xCDC5));
    QCOMPARE(appendCrc(body), QByteArray::fromHex("01030000000AC5CD"));
    QVERIFY(crcValid(QByteArray::fromHex("01030000000AC5CD")));
    QVERIFY(!crcValid(QByteArray::fromHex("01030000000AC5CE")));
    QVERIFY(!crcValid(QByteArray::fromHex("01")));
}

void TestModbus::rtuFramesRequestsAndResponses()
{
    const ModbusRequest request =
        ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 10);
    QCOMPARE(buildRtuRequest(request), QByteArray::fromHex("01030000000AC5CD"));

    const ModbusRequest responseRequest =
        ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 3);
    const ModbusResponse response =
        parseRtuResponse(buildRtuResponse(1, QByteArray::fromHex("0306000A000B000C")),
                         responseRequest);
    QCOMPARE(response.registers, QList<quint16>({10, 11, 12}));

    const QByteArray responseFrame =
        buildRtuResponse(1, QByteArray::fromHex("0306000A000B000C"));
    const RtuFrame parsed = parseRtuFrame(responseFrame, 1);
    QCOMPARE(parsed.unitId, 1);
    QCOMPARE(parsed.pdu, QByteArray::fromHex("0306000A000B000C"));

    const ModbusResponse exception =
        parseRtuResponse(buildRtuResponse(1, buildExceptionPdu(FunctionCode::ReadCoils, 2)),
                         ModbusRequest::read(FunctionCode::ReadCoils, 1, 0, 1));
    QVERIFY(exception.exception);
    QCOMPARE(exception.exceptionCode, 2);
}

void TestModbus::rtuRejectsBadCrcLengthAndUnitId()
{
    const QByteArray good = buildRtuResponse(1, QByteArray::fromHex("0306000A000B000C"));
    QByteArray badCrc = good;
    badCrc[badCrc.size() - 1] = static_cast<char>(badCrc.at(badCrc.size() - 1) ^ 0x01);
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&badCrc]() { parseRtuFrame(badCrc); }, QStringLiteral("CRC")));

    QVERIFY(throwsWith<ModbusProtocolError>(
        []() { parseRtuFrame(QByteArray::fromHex("0102")); }, QStringLiteral("至少")));
    QByteArray tooLong(257, '\0');
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&tooLong]() { parseRtuFrame(tooLong); }, QStringLiteral("超过")));

    const ModbusRequest request =
        ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 3);
    const QByteArray wrongUnit = buildRtuResponse(2, QByteArray::fromHex("0306000A000B000C"));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&request, &wrongUnit]() { parseRtuResponse(wrongUnit, request); },
        QStringLiteral("单元 ID")));

    const QByteArray broadcast = buildRtuResponse(0, QByteArray::fromHex("0306000A000B000C"));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&broadcast]() { parseRtuFrame(broadcast); }, QStringLiteral("广播")));

    const QByteArray unknownFunction =
        appendCrc(QByteArray::fromHex("010700000001"));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&unknownFunction]() { parseRtuFrame(unknownFunction); },
        QStringLiteral("不支持")));

    // An exception PDU must be exactly two bytes.
    const QByteArray longException =
        appendCrc(QByteArray::fromHex("01830200"));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&longException]() { parseRtuFrame(longException); }, QStringLiteral("2 字节")));

    // A read PDU whose byte count contradicts its length is refused.
    const QByteArray shortRead =
        appendCrc(QByteArray::fromHex("010304AA"));
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&shortRead]() { parseRtuFrame(shortRead); }, QStringLiteral("不一致")));
}

void TestModbus::rtuStreamParserHandlesSplitNoiseAndBound()
{
    const QByteArray frame = buildRtuResponse(1, QByteArray::fromHex("0306000A000B000C"));
    RtuStreamParser parser;
    for (int index = 0; index < frame.size() - 1; ++index) {
        parser.append(frame.mid(index, 1));
        QVERIFY(!parser.nextFrame().has_value());
    }
    parser.append(frame.right(1));
    const std::optional<QByteArray> complete = parser.nextFrame();
    QVERIFY(complete.has_value());
    QCOMPARE(*complete, frame);

    RtuStreamParser noisy;
    noisy.append(QByteArray::fromHex("FF") + frame);
    const std::optional<QByteArray> recovered = noisy.nextFrame();
    QVERIFY(recovered.has_value());
    QCOMPARE(*recovered, frame);
    QVERIFY(noisy.invalidFrames() >= 1);

    QByteArray broken = frame;
    broken[broken.size() - 1] = static_cast<char>(broken.at(broken.size() - 1) ^ 0xFF);
    RtuStreamParser resync;
    resync.append(broken + frame);
    const std::optional<QByteArray> afterBroken = resync.nextFrame();
    QVERIFY(afterBroken.has_value());
    QCOMPARE(*afterBroken, frame);
    QVERIFY(resync.invalidFrames() >= 1);

    RtuStreamParser bounded;
    bounded.append(QByteArray(2000, '\x7F'));
    QVERIFY(bounded.buffered() <= MaxRtuBufferBytes);
    QVERIFY(bounded.droppedBytes() > 0);
}

void TestModbus::mbapParsesHeadersAndStream()
{
    const QByteArray frame =
        buildMbapFrame(0x1234, 1, QByteArray::fromHex("030000000A"));
    QCOMPARE(frame, QByteArray::fromHex("12340000000601030000000A"));
    const MbapFrame parsed = parseMbapFrame(frame);
    QCOMPARE(parsed.transactionId, quint16(0x1234));
    QCOMPARE(parsed.protocolId, quint16(0));
    QCOMPARE(parsed.unitId, 1);
    QCOMPARE(parsed.pdu, QByteArray::fromHex("030000000A"));

    MbapStreamParser parser;
    parser.append(frame.left(3));
    QVERIFY(!parser.next().has_value());
    parser.append(frame.mid(3));
    const std::optional<MbapFrame> first = parser.next();
    QVERIFY(first.has_value());
    QCOMPARE(first->transactionId, quint16(0x1234));
    QVERIFY(!parser.next().has_value());

    const QByteArray second =
        buildMbapFrame(0x1235, 2, QByteArray::fromHex("0600010002"));
    parser.append(frame + second.left(4));
    const std::optional<MbapFrame> repeated = parser.next();
    QVERIFY(repeated.has_value());
    QCOMPARE(repeated->transactionId, quint16(0x1234));
    QVERIFY(!parser.next().has_value());
    parser.append(second.mid(4));
    const std::optional<MbapFrame> next = parser.next();
    QVERIFY(next.has_value());
    QCOMPARE(next->transactionId, quint16(0x1235));
    QCOMPARE(next->unitId, 2);

    MbapStreamParser bounded;
    bounded.append(QByteArray(10'000, '\0'));
    QVERIFY(bounded.buffered() <= MaxMbapBufferBytes);
    QVERIFY(bounded.droppedBytes() > 0);
}

void TestModbus::mbapRejectsMalformedHeaders()
{
    QByteArray badProtocol = QByteArray::fromHex("00010001000601030000000A");
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&badProtocol]() { parseMbapFrame(badProtocol); }, QStringLiteral("协议 ID")));
    QByteArray zeroLength = QByteArray::fromHex("00010000000001");
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&zeroLength]() { parseMbapFrame(zeroLength); }, QStringLiteral("长度字段")));
    QByteArray tooLong = buildMbapFrame(1, 1, QByteArray::fromHex("0300000001"));
    tooLong[5] = static_cast<char>(0xFF);
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&tooLong]() { parseMbapFrame(tooLong); }, QStringLiteral("长度字段")));
    QByteArray extra = buildMbapFrame(1, 1, QByteArray::fromHex("0300000001"));
    extra.append('\0');
    QVERIFY(throwsWith<ModbusProtocolError>(
        [&extra]() { parseMbapFrame(extra); }, QStringLiteral("不一致")));
    QVERIFY(throwsWith<ModbusProtocolError>(
        []() { parseMbapFrame(QByteArray::fromHex("0001")); }, QStringLiteral("7 字节")));

    MbapStreamParser parser;
    parser.append(QByteArray::fromHex("00010001000601030000000A"));
    QVERIFY(throwsWith<ModbusProtocolError>([&parser]() { parser.next(); },
                                            QStringLiteral("协议 ID")));
}

// ---- application -------------------------------------------------------------------

void TestModbus::configValidationRejectsBadFields()
{
    ModbusConnectionConfig config;
    config.host.clear();
    QVERIFY(throwsWith<ModbusValidationError>(
        [&config]() { validateConnectionConfig(config); }, QStringLiteral("不能为空")));
    config.host = QStringLiteral(" 127.0.0.1");
    QVERIFY(throwsWith<ModbusValidationError>(
        [&config]() { validateConnectionConfig(config); }, QStringLiteral("空格")));
    config.host = QStringLiteral("127.0.0.1");
    config.port = 0;
    QVERIFY(throwsWith<ModbusValidationError>(
        [&config]() { validateConnectionConfig(config); }, QStringLiteral("端口")));
    config.port = 65'536;
    QVERIFY(throwsWith<ModbusValidationError>(
        [&config]() { validateConnectionConfig(config); }, QStringLiteral("端口")));
    config.port = 502;
    config.timeoutMs = 50;
    QVERIFY(throwsWith<ModbusValidationError>(
        [&config]() { validateConnectionConfig(config); }, QStringLiteral("超时")));

    ModbusConnectionConfig rtu;
    rtu.mode = ModbusMode::Rtu;
    rtu.timeoutMs = 1000;
    QVERIFY(throwsWith<ModbusValidationError>(
        [&rtu]() { validateConnectionConfig(rtu); }, QStringLiteral("RTU")));
    rtu.endpoint = QStringLiteral("/dev/fake");
    rtu.baudRate = 10;
    QVERIFY(throwsWith<ModbusValidationError>(
        [&rtu]() { validateConnectionConfig(rtu); }, QStringLiteral("波特率")));
    rtu.baudRate = 115200;
    rtu.endpoint = QStringLiteral("/dev/fake ");
    QVERIFY(throwsWith<ModbusValidationError>(
        [&rtu]() { validateConnectionConfig(rtu); }, QStringLiteral("空格")));
    rtu.endpoint.clear();
    rtu.sessionId = QStringLiteral("s1");
    QVERIFY(!throwsWith<ModbusValidationError>(
        [&rtu]() { validateConnectionConfig(rtu); }, QString()));
}

void TestModbus::submitBeforeConnectIsRefused()
{
    ModbusService service(tcpFactory(), {}, 32, 0.01);
    QVERIFY(throwsWith<ModbusError>(
        [&service]() { service.submit(ModbusRequest::read(FunctionCode::ReadCoils, 1, 0, 1)); },
        QStringLiteral("尚未连接")));
    service.shutdown(1.0);
}

void TestModbus::asynchronousOpenFailureIsReported()
{
    ModbusService service(
        [](const ModbusConnectionConfig &) -> std::unique_ptr<ModbusTransport> {
            return std::make_unique<FailingTransport>();
        },
        {}, 32, 0.01);
    Recorder recorder;
    service.subscribe(&recorder);
    ModbusConnectionConfig config;
    config.timeoutMs = 500;
    service.connect(config);
    QVERIFY(waitUntil([&]() {
        const ModbusSnapshot snapshot = service.snapshot();
        return snapshot.state == ModbusLinkState::Idle && snapshot.error.has_value();
    }));
    QVERIFY(service.snapshot().error->contains(QStringLiteral("假传输")));
    QVERIFY(recorder.hasLog(QStringLiteral("假传输")));
    service.shutdown(1.0);
}

void TestModbus::busyRequestIsRefused()
{
    FakeStation station;
    QVERIFY(station.isListening());
    station.setBehavior(FakeStation::Behavior::Silent);
    ModbusService service(tcpFactory(), {}, 32, 0.01);
    ModbusConnectionConfig config;
    config.port = station.port();
    config.timeoutMs = 5000;
    service.connect(config);
    QVERIFY(waitUntil([&]() { return service.snapshot().isConnected(); }));

    const ModbusRequest request =
        ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 1);
    service.submit(request);
    QVERIFY(throwsWith<ModbusError>([&service, &request]() { service.submit(request); },
                                    QStringLiteral("尚未完成")));
    service.disconnect();
    QVERIFY(waitUntil([&]() { return service.snapshot().state == ModbusLinkState::Idle; }));
    service.shutdown(1.0);
}

void TestModbus::shutdownIsIdempotentAndSilencesListeners()
{
    ModbusService service(tcpFactory(), {}, 32, 0.01);
    Recorder recorder;
    service.subscribe(&recorder);
    service.shutdown(1.0);
    service.shutdown(1.0);
    QVERIFY(throwsWith<std::runtime_error>(
        [&service]() { service.connect(ModbusConnectionConfig{}); },
        QStringLiteral("已关闭")));
    const std::size_t before = recorder.snapshots().size();
    QTest::qWait(30);
    QCOMPARE(recorder.snapshots().size(), before);
}

// ---- infrastructure: TCP loopback only ---------------------------------------------

void TestModbus::tcpReadAndWriteReachTheFakeStation()
{
    FakeStation station;
    QVERIFY(station.isListening());
    ModbusService service(tcpFactory(), {}, 32, 0.01);
    Recorder recorder;
    service.subscribe(&recorder);
    const auto cleanup = qScopeGuard([&service]() { service.shutdown(1.0); });

    ModbusConnectionConfig config;
    config.host = QStringLiteral("127.0.0.1");
    config.port = station.port();
    config.timeoutMs = 1000;
    service.connect(config);
    QVERIFY(waitUntil([&]() { return service.snapshot().isConnected(); }));

    const ModbusRequest read =
        ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 5, 3);
    service.submit(read);
    const bool completed = waitUntil([&]() {
        const ModbusSnapshot snapshot = service.snapshot();
        return snapshot.responses == 1 && snapshot.lastResponse.has_value() && !snapshot.busy;
    });
    if (!completed) {
        const ModbusSnapshot diagnostic = service.snapshot();
        qWarning() << "tcp read diagnostic: state" << static_cast<int>(diagnostic.state)
                   << "error" << diagnostic.error.value_or(QStringLiteral("<none>"))
                   << "requests" << diagnostic.requests << "responses" << diagnostic.responses
                   << "tx" << diagnostic.txBytes << "rx" << diagnostic.rxBytes
                   << "station requests" << station.requestPdus().size();
    }
    QVERIFY(completed);
    const ModbusSnapshot afterRead = service.snapshot();
    QCOMPARE(afterRead.lastResponse->registers, QList<quint16>({105, 106, 107}));
    QCOMPARE(afterRead.requests, quint64(1));
    QCOMPARE(afterRead.txBytes, quint64(afterRead.lastTxFrame.size()));
    QCOMPARE(afterRead.lastTxFrame.left(2), word16(afterRead.lastTransactionId));
    QVERIFY(afterRead.lastRxFrame.size() >= 7);

    const ModbusRequest write =
        ModbusRequest::writeRegister(1, 9, 0x4321);
    service.submit(write);
    QVERIFY(waitUntil([&]() {
        const ModbusSnapshot snapshot = service.snapshot();
        return snapshot.responses == 2 && snapshot.lastResponse.has_value() && !snapshot.busy;
    }));
    QCOMPARE(service.snapshot().lastResponse->registers, QList<quint16>({0x4321}));
    QVERIFY(waitUntil([&]() { return station.requestPdus().size() == 2; }));
    QCOMPARE(station.requestPdus().at(1), write.encodePdu());

    service.disconnect();
    QVERIFY(waitUntil([&]() { return service.snapshot().state == ModbusLinkState::Idle; }));
    service.shutdown(1.0);
}

void TestModbus::tcpExceptionResponseKeepsConnection()
{
    FakeStation station;
    QVERIFY(station.isListening());
    station.setBehavior(FakeStation::Behavior::Exception);
    station.setExceptionCode(3);
    ModbusService service(tcpFactory(), {}, 32, 0.01);
    ModbusConnectionConfig config;
    config.port = station.port();
    config.timeoutMs = 1000;
    service.connect(config);
    QVERIFY(waitUntil([&]() { return service.snapshot().isConnected(); }));

    service.submit(ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 1));
    QVERIFY(waitUntil([&]() {
        const ModbusSnapshot snapshot = service.snapshot();
        return snapshot.responses == 1 && snapshot.lastResponse.has_value() && !snapshot.busy;
    }));
    const ModbusSnapshot snapshot = service.snapshot();
    QVERIFY(snapshot.lastResponse->exception);
    QCOMPARE(snapshot.lastResponse->exceptionCode, 3);
    QCOMPARE(snapshot.exceptions, quint64(1));
    QCOMPARE(snapshot.state, ModbusLinkState::Connected);

    station.setBehavior(FakeStation::Behavior::Normal);
    service.submit(ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 1));
    QVERIFY(waitUntil([&]() {
        const ModbusSnapshot current = service.snapshot();
        return current.responses == 2 && current.lastResponse.has_value()
               && !current.lastResponse->exception && !current.busy;
    }));
    QCOMPARE(service.snapshot().state, ModbusLinkState::Connected);
    service.shutdown(1.0);
}

void TestModbus::tcpTimeoutIsReportedAndConnectionRecovers()
{
    FakeStation station;
    QVERIFY(station.isListening());
    station.setBehavior(FakeStation::Behavior::Silent);
    ModbusService service(tcpFactory(), {}, 32, 0.01);
    Recorder recorder;
    service.subscribe(&recorder);
    ModbusConnectionConfig config;
    config.port = station.port();
    config.timeoutMs = 300;
    service.connect(config);
    QVERIFY(waitUntil([&]() { return service.snapshot().isConnected(); }));

    service.submit(ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 0, 1));
    QVERIFY(waitUntil([&]() {
        const ModbusSnapshot snapshot = service.snapshot();
        return snapshot.timeouts == 1 && !snapshot.busy;
    }));
    QCOMPARE(service.snapshot().responses, quint64(0));
    QCOMPARE(service.snapshot().state, ModbusLinkState::Connected);
    QVERIFY(service.snapshot().error->contains(QStringLiteral("超时")));
    QVERIFY(recorder.hasLog(QStringLiteral("超时")));

    station.setBehavior(FakeStation::Behavior::Normal);
    service.submit(ModbusRequest::writeRegister(1, 3, 0x2222));
    QVERIFY(waitUntil([&]() {
        const ModbusSnapshot snapshot = service.snapshot();
        return snapshot.responses == 1 && snapshot.lastResponse.has_value() && !snapshot.busy;
    }));
    QCOMPARE(service.snapshot().lastResponse->registers, QList<quint16>({0x2222}));
    service.shutdown(1.0);
}

// ---- infrastructure: fake serial source only ---------------------------------------

void TestModbus::rtuAttachesToAnExistingSessionAndLeavesItOpen()
{
    FakeRawSource source;
    auto link = std::make_shared<RtuLink>(&source);
    QCOMPARE(source.subscriberCount(), 1);
    ModbusService service(
        [link](const ModbusConnectionConfig &) -> std::unique_ptr<ModbusTransport> {
            return std::make_unique<RtuModbusTransport>(link);
        },
        {}, 32, 0.01);
    Recorder recorder;
    service.subscribe(&recorder);

    ModbusConnectionConfig config;
    config.mode = ModbusMode::Rtu;
    config.sessionId = QStringLiteral("s1");
    config.timeoutMs = 1000;
    service.connect(config);
    QVERIFY(waitUntil([&]() { return service.snapshot().isConnected(); }));
    QCOMPARE(source.openCalls(), 0);

    const ModbusRequest read =
        ModbusRequest::read(FunctionCode::ReadHoldingRegisters, 1, 2, 3);
    service.submit(read);
    QVERIFY(waitUntil([&]() {
        const ModbusSnapshot snapshot = service.snapshot();
        return snapshot.responses == 1 && snapshot.lastResponse.has_value() && !snapshot.busy;
    }));
    QCOMPARE(service.snapshot().lastResponse->registers, QList<quint16>({202, 203, 204}));
    QCOMPARE(service.snapshot().lastTxFrame, buildRtuRequest(read));
    QVERIFY(waitUntil([&]() { return source.sentFrames().size() == 1; }));

    service.disconnect();
    QVERIFY(waitUntil([&]() { return service.snapshot().state == ModbusLinkState::Idle; }));
    QCOMPARE(source.closeCalls(), 0);
    QVERIFY(!source.closedIds().contains(QStringLiteral("s1")));
    service.shutdown(1.0);
}

void TestModbus::rtuOwnsOnlyTheSessionItOpened()
{
    FakeRawSource source;
    auto link = std::make_shared<RtuLink>(&source);
    ModbusService service(
        [link](const ModbusConnectionConfig &) -> std::unique_ptr<ModbusTransport> {
            return std::make_unique<RtuModbusTransport>(link);
        },
        {}, 32, 0.01);

    ModbusConnectionConfig config;
    config.mode = ModbusMode::Rtu;
    config.endpoint = QStringLiteral("/dev/fake-open");
    config.baudRate = 19200;
    config.timeoutMs = 1000;
    service.connect(config);
    QVERIFY(waitUntil([&]() { return service.snapshot().isConnected(); }));
    QCOMPARE(source.openCalls(), 1);
    QCOMPARE(source.lastOpen().endpoint, QStringLiteral("/dev/fake-open"));
    QCOMPARE(source.lastOpen().baudRate, 19200);

    const ModbusRequest write = ModbusRequest::writeRegister(1, 8, 0xBEEF);
    service.submit(write);
    QVERIFY(waitUntil([&]() {
        const ModbusSnapshot snapshot = service.snapshot();
        return snapshot.responses == 1 && !snapshot.busy;
    }));
    QCOMPARE(service.snapshot().lastResponse->registers, QList<quint16>({0xBEEF}));

    service.disconnect();
    QVERIFY(waitUntil([&]() { return service.snapshot().state == ModbusLinkState::Idle; }));
    QCOMPARE(source.closeCalls(), 1);
    QCOMPARE(source.closedIds(), QList<QString>({QStringLiteral("opened-1")}));
    service.shutdown(1.0);
}

// ---- presentation ------------------------------------------------------------------

void TestModbus::bridgeDeliversEventsInOrderOnTheGuiThread()
{
    ModbusBridge bridge(16, 5);
    int snapshotCount = 0;
    int logCount = 0;
    ModbusSnapshot receivedSnapshot;
    QString receivedLog;
    QObject::connect(&bridge, &ModbusBridge::snapshotChanged, &bridge,
                     [&](const ModbusSnapshot &snapshot) {
                         receivedSnapshot = snapshot;
                         ++snapshotCount;
                     });
    QObject::connect(&bridge, &ModbusBridge::logReady, &bridge,
                     [&](const ModbusLogEvent &event) {
                         receivedLog = event.text;
                         ++logCount;
                     });
    bridge.start();

    ModbusLogEvent event;
    event.timestampNs = QDateTime::currentMSecsSinceEpoch() * 1'000'000;
    event.text = QStringLiteral("第一条");
    bridge.onLog(event);
    ModbusSnapshot snapshot;
    snapshot.state = ModbusLinkState::Connected;
    snapshot.revision = 7;
    bridge.onSnapshot(snapshot);

    QVERIFY(waitUntil([&]() { return snapshotCount == 1 && logCount == 1; }));
    QCOMPARE(receivedSnapshot.revision, quint64(7));
    QCOMPARE(receivedLog, QStringLiteral("第一条"));
    bridge.stop();
}

void TestModbus::bridgeOverflowDropsLogsFirst()
{
    ModbusBridge bridge(3, 5);
    QSignalSpy snapshots(&bridge, &ModbusBridge::snapshotChanged);
    QSignalSpy logs(&bridge, &ModbusBridge::logReady);
    QSignalSpy overflow(&bridge, &ModbusBridge::overflowNotice);

    ModbusLogEvent log;
    log.text = QStringLiteral("旧日志");
    bridge.onLog(log);
    bridge.onLog(log);
    ModbusSnapshot snapshot;
    snapshot.revision = 1;
    bridge.onSnapshot(snapshot);
    bridge.onLog(log);
    QCOMPARE(bridge.dropped(), 1);
    bridge.start();
    QVERIFY(waitUntil([&]() { return snapshots.count() == 1 && logs.count() == 2; }));
    QCOMPARE(overflow.count(), 1);
    bridge.stop();
}

void TestModbus::paneBuildsRequestsForEveryShape()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Settings settings(dir.filePath(QStringLiteral("egt.ini")));
    FakeModbusApi api;
    fakeSessions(api);
    ModbusPane pane(&api, &settings);
    QVERIFY(pane.tcpRowVisible());
    QVERIFY(!pane.rtuRowVisible());

    pane.modeCombo()->setCurrentIndex(1);
    QVERIFY(pane.rtuRowVisible());
    QVERIFY(!pane.tcpRowVisible());
    QVERIFY(pane.sessionCombo()->count() >= 2);
    QCOMPARE(pane.sessionCombo()->itemData(1).toString(), QStringLiteral("s1"));

    pane.modeCombo()->setCurrentIndex(0);
    pane.unitSpin()->setValue(7);
    pane.addressSpin()->setValue(100);
    pane.quantitySpin()->setValue(3);
    pane.functionCombo()->setCurrentIndex(
        functionComboIndex(pane.functionCombo(), FunctionCode::ReadHoldingRegisters));
    const ModbusRequest read = pane.requestFromFields();
    QCOMPARE(read.function, FunctionCode::ReadHoldingRegisters);
    QCOMPARE(read.unitId, 7);
    QCOMPARE(read.address, 100);
    QCOMPARE(read.quantity, 3);
    QCOMPARE(pane.writeHintLabel()->objectName(), QStringLiteral("modbus.writeHint"));
    QVERIFY(pane.writeHintLabel()->isHidden());

    pane.functionCombo()->setCurrentIndex(
        functionComboIndex(pane.functionCombo(), FunctionCode::WriteSingleCoil));
    QVERIFY(pane.coilValueRowVisible());
    QVERIFY(!pane.writeHintLabel()->isHidden());
    QVERIFY(pane.writeHintLabel()->text().contains(QStringLiteral("从站状态")));
    pane.coilValueCombo()->setCurrentIndex(1);
    QCOMPARE(pane.requestFromFields().coilValue, true);

    pane.functionCombo()->setCurrentIndex(
        functionComboIndex(pane.functionCombo(), FunctionCode::WriteSingleRegister));
    QVERIFY(pane.registerValueRowVisible());
    pane.registerValueSpin()->setValue(0xBEEF);
    QCOMPARE(pane.requestFromFields().registerValue, quint16(0xBEEF));

    pane.functionCombo()->setCurrentIndex(
        functionComboIndex(pane.functionCombo(), FunctionCode::WriteMultipleCoils));
    QVERIFY(pane.multiValueRowVisible());
    QVERIFY(!pane.coilValueRowVisible());
    pane.valuesEdit()->setText(QStringLiteral("1, 0 on"));
    const ModbusRequest coils = pane.requestFromFields();
    QCOMPARE(coils.coilValues, QList<bool>({true, false, true}));

    pane.functionCombo()->setCurrentIndex(
        functionComboIndex(pane.functionCombo(), FunctionCode::WriteMultipleRegisters));
    pane.valuesEdit()->setText(QStringLiteral("0 100,65535"));
    const ModbusRequest registers = pane.requestFromFields();
    QCOMPARE(registers.registerValues, QList<quint16>({0, 100, 65'535}));
    pane.valuesEdit()->setText(QStringLiteral("70000"));
    QVERIFY(throwsWith<ModbusValidationError>([&pane]() { pane.requestFromFields(); },
                                              QStringLiteral("0–65535")));
    pane.valuesEdit()->setText(QStringLiteral("x"));
    QVERIFY(throwsWith<ModbusValidationError>([&pane]() { pane.requestFromFields(); },
                                              QStringLiteral("非法")));
}

void TestModbus::paneConnectSendAndSettingsPersist()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString file = dir.filePath(QStringLiteral("egt.ini"));
    Settings settings(file);
    FakeModbusApi api;
    fakeSessions(api);
    ModbusPane pane(&api, &settings);

    QCOMPARE(pane.badge()->text(), QStringLiteral("未连接"));
    QVERIFY(!pane.sendButton()->isEnabled());

    pane.hostEdit()->setText(QStringLiteral("127.0.0.1"));
    pane.portSpin()->setValue(1502);
    pane.timeoutSpin()->setValue(1234);
    pane.connectButton()->click();
    QCOMPARE(api.connects.size(), 1);
    QCOMPARE(api.connects.at(0).host, QStringLiteral("127.0.0.1"));
    QCOMPARE(api.connects.at(0).port, 1502);
    QCOMPARE(api.connects.at(0).timeoutMs, 1234);
    QCOMPARE(settings.intValue(QStringLiteral("modbus/port")), 1502);
    QCOMPARE(settings.intValue(QStringLiteral("modbus/timeoutMs")), 1234);

    ModbusSnapshot connected;
    connected.state = ModbusLinkState::Connected;
    connected.config = api.connects.at(0);
    pane.applySnapshot(connected);
    QCOMPARE(pane.badge()->text(), QStringLiteral("已连接"));
    QVERIFY(pane.sendButton()->isEnabled());
    QVERIFY(!pane.connectButton()->isEnabled());
    QVERIFY(pane.disconnectButton()->isEnabled());

    pane.functionCombo()->setCurrentIndex(
        functionComboIndex(pane.functionCombo(), FunctionCode::ReadInputRegisters));
    pane.unitSpin()->setValue(3);
    pane.addressSpin()->setValue(11);
    pane.quantitySpin()->setValue(2);
    pane.sendButton()->click();
    QCOMPARE(api.submits.size(), 1);
    QCOMPARE(api.submits.at(0).function, FunctionCode::ReadInputRegisters);
    QCOMPARE(api.submits.at(0).unitId, 3);
    QCOMPARE(api.submits.at(0).address, 11);
    QCOMPARE(api.submits.at(0).quantity, 2);

    Settings secondSettings(file);
    ModbusPane restored(&api, &secondSettings);
    QCOMPARE(restored.hostEdit()->text(), QStringLiteral("127.0.0.1"));
    QCOMPARE(restored.portSpin()->value(), 1502);
    QCOMPARE(restored.timeoutSpin()->value(), 1234);
    QCOMPARE(restored.unitSpin()->value(), 3);
    QCOMPARE(restored.addressSpin()->value(), 11);
}

void TestModbus::paneRendersResponseTableAndHex()
{
    QTemporaryDir dir;
    Settings settings(dir.filePath(QStringLiteral("egt.ini")));
    FakeModbusApi api;
    fakeSessions(api);
    ModbusPane pane(&api, &settings);

    ModbusSnapshot snapshot;
    snapshot.state = ModbusLinkState::Connected;
    ModbusResponse response;
    response.function = FunctionCode::ReadHoldingRegisters;
    response.address = 100;
    response.quantity = 3;
    response.registers = {10, 20, 30};
    response.rawPdu = QByteArray::fromHex("0306000A0014001E");
    snapshot.lastResponse = response;
    snapshot.lastRxFrame = QByteArray::fromHex("000100000007010306000A0014001E");
    snapshot.responses = 1;
    pane.applySnapshot(snapshot);

    QCOMPARE(pane.responseTable()->rowCount(), 3);
    QCOMPARE(pane.responseTable()->item(0, 1)->text(), QStringLiteral("100"));
    QCOMPARE(pane.responseTable()->item(2, 1)->text(), QStringLiteral("102"));
    QVERIFY(pane.responseTable()->item(0, 2)->text().startsWith(QStringLiteral("10")));
    QVERIFY(pane.responseTable()->item(2, 2)->text().startsWith(QStringLiteral("30")));
    QVERIFY(pane.responseHexEdit()->toPlainText().contains(QStringLiteral("00 01 00 00 00 07")));

    ModbusSnapshot exceptionSnapshot = snapshot;
    ModbusResponse exceptionResponse;
    exceptionResponse.function = FunctionCode::ReadHoldingRegisters;
    exceptionResponse.exception = true;
    exceptionResponse.exceptionCode = 2;
    exceptionResponse.rawPdu = QByteArray::fromHex("8302");
    exceptionSnapshot.lastResponse = exceptionResponse;
    exceptionSnapshot.lastRxFrame = QByteArray::fromHex("000200000003018302");
    pane.applySnapshot(exceptionSnapshot);
    QCOMPARE(pane.responseTable()->rowCount(), 1);
    QVERIFY(pane.responseTable()->item(0, 1)->text().contains(QStringLiteral("0x02")));
    QCOMPARE(pane.responseTable()->item(0, 2)->text(), QStringLiteral("非法数据地址"));
}

void TestModbus::paneShowsSynchronousAndAsynchronousErrors()
{
    QTemporaryDir dir;
    Settings settings(dir.filePath(QStringLiteral("egt.ini")));
    FakeModbusApi api;
    fakeSessions(api);
    ModbusPane pane(&api, &settings);

    api.connectError = QStringLiteral("拒绝连接");
    pane.connectButton()->click();
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("拒绝连接")));

    ModbusSnapshot connected;
    connected.state = ModbusLinkState::Connected;
    pane.applySnapshot(connected);
    api.submitError = QStringLiteral("端口忙");
    pane.functionCombo()->setCurrentIndex(
        functionComboIndex(pane.functionCombo(), FunctionCode::ReadCoils));
    pane.sendButton()->click();
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("端口忙")));

    ModbusSnapshot failed;
    failed.state = ModbusLinkState::Idle;
    failed.error = QStringLiteral("对端已关闭");
    pane.applySnapshot(failed);
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("对端已关闭")));
    QCOMPARE(pane.badge()->text(), QStringLiteral("未连接"));

    api.sessionsError = QStringLiteral("串口服务不可用");
    pane.modeCombo()->setCurrentIndex(1);
    QVERIFY(pane.errorLabel()->text().contains(QStringLiteral("串口服务不可用")));
}

void TestModbus::moduleActivateAddsOnePaneAndOpensNothing()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto settings = std::make_shared<Settings>(dir.filePath(QStringLiteral("egt.ini")));
    FakeRawSource source;
    ServiceRegistry registry;
    registry.add<Settings>(settings);
    registry.add<IRawSource>(std::shared_ptr<IRawSource>(&source, [](IRawSource *) {}));
    TestHost host(registry);

    auto module = createModbusModule();
    QVERIFY(module != nullptr);
    QCOMPARE(module->id(), QStringLiteral("modbus"));
    QCOMPARE(module->title(), QStringLiteral("Modbus"));
    module->activate(host);

    QCOMPARE(host.count(), 1);
    QCOMPARE(host.idAt(0), QStringLiteral("modbus.main"));
    auto *pane = qobject_cast<ModbusPane *>(host.widgetAt(0));
    QVERIFY(pane != nullptr);
    QCOMPARE(pane->badge()->text(), QStringLiteral("未连接"));
    QVERIFY(!pane->sendButton()->isEnabled());
    QCOMPARE(source.openCalls(), 0);
    QVERIFY(source.sentFrames().isEmpty());
    QCOMPARE(source.subscriberCount(), 1);

    module->deactivate();
    QCOMPARE(host.count(), 0);
    QCOMPARE(source.subscriberCount(), 0);
    QCOMPARE(source.openCalls(), 0);
    module->deactivate();
}

QTEST_MAIN(TestModbus)
#include "tst_modbus.moc"
