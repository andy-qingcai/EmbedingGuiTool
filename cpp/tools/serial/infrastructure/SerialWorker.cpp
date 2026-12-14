#include "tools/serial/infrastructure/SerialWorker.h"

#include "core/LogBus.h"

#include <QDateTime>
#include <QDir>
#include <QRegularExpression>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QStringDecoder>

#include <algorithm>
#include <cmath>

namespace egt::serial {
namespace {
constexpr int kSimTickMs = 5;
constexpr int kSimChunkBytes = 32 * 1024;
constexpr int kMaxPendingRecords = 5000;
constexpr int kMaxPendingBytes = 1024 * 1024;
constexpr int kCaptureLineBytes = 2048;

Direction directionForKind(RecordKind kind)
{
    return kind == RecordKind::Notice ? Direction::Sys : Direction::Rx;
}

QString safeFileName(const QString &value)
{
    QString safe = value;
    safe.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")), QStringLiteral("_"));
    return safe;
}

QSerialPort::DataBits dataBitsValue(int bits)
{
    switch (bits) {
    case 5:
        return QSerialPort::Data5;
    case 6:
        return QSerialPort::Data6;
    case 7:
        return QSerialPort::Data7;
    default:
        return QSerialPort::Data8;
    }
}

QSerialPort::Parity parityValue(Parity parity)
{
    switch (parity) {
    case Parity::Even:
        return QSerialPort::EvenParity;
    case Parity::Odd:
        return QSerialPort::OddParity;
    case Parity::Mark:
        return QSerialPort::MarkParity;
    case Parity::Space:
        return QSerialPort::SpaceParity;
    case Parity::None:
        break;
    }
    return QSerialPort::NoParity;
}

QSerialPort::StopBits stopBitsValue(double bits)
{
    if (bits == 1.5) {
        return QSerialPort::OneAndHalfStop;
    }
    if (bits == 2.0) {
        return QSerialPort::TwoStop;
    }
    return QSerialPort::OneStop;
}

QSerialPort::FlowControl flowValue(FlowControl flow)
{
    switch (flow) {
    case FlowControl::XonXoff:
        return QSerialPort::SoftwareControl;
    case FlowControl::RtsCts:
        return QSerialPort::HardwareControl;
    case FlowControl::DsrDtr:
        // Qt has no DSR/DTR flow-control mode; opening with the closest mode
        // would silently change semantics. The UI therefore only offers this
        // in the config model and validation rejects it at open time.
        return QSerialPort::NoFlowControl;
    case FlowControl::None:
        break;
    }
    return QSerialPort::NoFlowControl;
}
} // namespace

SerialWorker::SerialWorker(const QString &sessionId, QObject *parent)
    : QObject(parent), m_sessionId(sessionId)
{
    m_framer = createFramer(m_framing);
    m_simTimer = new QTimer(this);
    m_simTimer->setTimerType(Qt::PreciseTimer);
    connect(m_simTimer, &QTimer::timeout, this, &SerialWorker::onSimTick);

    m_statsTimer = new QTimer(this);
    m_statsTimer->setInterval(250);
    connect(m_statsTimer, &QTimer::timeout, this, &SerialWorker::publishStats);

    m_flushTimer = new QTimer(this);
    m_flushTimer->setInterval(16);
    connect(m_flushTimer, &QTimer::timeout, this, &SerialWorker::flushRecords);
}

SerialWorker::~SerialWorker()
{
    closeCapture();
}

bool SerialWorker::openCapture(const QString &workspace)
{
    if (!m_capturing) {
        return true;
    }
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    m_captureDir = QDir(workspace).filePath(QStringLiteral("sessions/serial_%1").arg(stamp));
    if (!QDir().mkpath(m_captureDir)) {
        m_captureDir.clear();
        return false;
    }
    const QString safe = safeFileName(m_sessionId);
    m_binFile.setFileName(QDir(m_captureDir).filePath(safe + QStringLiteral(".bin")));
    m_logFile.setFileName(QDir(m_captureDir).filePath(safe + QStringLiteral(".log")));
    if (!m_binFile.open(QIODevice::WriteOnly) || !m_logFile.open(QIODevice::WriteOnly)) {
        closeCapture();
        return false;
    }
    // EGTS binlog header: magic, version 1, flags 0, two reserved bytes.
    m_binFile.write("EGTS", 4);
    m_binFile.write(QByteArray::fromHex("01000000"));
    m_capturePath = m_captureDir;
    emit capturePathChanged(m_capturePath);
    return true;
}

void SerialWorker::writeBinlogRecord(Direction direction, const QByteArray &payload)
{
    if (!m_binFile.isOpen()) {
        return;
    }
    QByteArray header;
    header.append(char(direction == Direction::Tx ? 1 : 0));
    const quint64 wallNs = static_cast<quint64>(
        QDateTime::currentDateTimeUtc().toMSecsSinceEpoch()) * 1000000ULL;
    for (int shift = 56; shift >= 0; shift -= 8) {
        header.append(char((wallNs >> shift) & 0xFF));
    }
    const quint32 length = static_cast<quint32>(payload.size());
    for (int shift = 24; shift >= 0; shift -= 8) {
        header.append(char((length >> shift) & 0xFF));
    }
    m_binFile.write(header);
    m_binFile.write(payload);
    // Flush per record so a crash loses at most the record being written.
    m_binFile.flush();
}

void SerialWorker::writeLogLine(Direction direction, const QString &text)
{
    if (!m_logFile.isOpen()) {
        return;
    }
    QString escaped = text;
    escaped.replace(QStringLiteral("\r"), QStringLiteral("\\r"));
    escaped.replace(QStringLiteral("\n"), QStringLiteral("\\n"));
    const QString directionText = direction == Direction::Rx
        ? QStringLiteral("RX")
        : (direction == Direction::Tx ? QStringLiteral("TX") : QStringLiteral("SYS"));
    m_logFile.write(QStringLiteral("[%1] %2 %3\n")
                        .arg(QDateTime::currentDateTime().toString(
                                 QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")),
                             directionText, escaped)
                        .toUtf8());
    m_logFile.flush();
}

void SerialWorker::closeCapture()
{
    for (QFile *file : {&m_binFile, &m_logFile}) {
        if (file->isOpen()) {
            file->flush();
            file->close();
        }
    }
}

void SerialWorker::start(const SerialConfig &config, bool capture, const QString &workspace)
{
    if (m_running) {
        stop();
    }
    m_config = config;
    m_workspace = workspace;
    m_capturing = capture;
    m_rx = m_tx = m_droppedRecords = 0;
    m_chunkSeq = 0;
    m_seq = 0;
    m_lastRxAtStats = 0;
    m_lastStatsMs = 0;
    m_simCounter = 0;
    m_closedEmitted = false;
    m_pendingRecords.clear();
    m_pendingBytes = 0;
    m_capturePath.clear();
    m_captureDir.clear();
    m_framer = createFramer(m_framing);
    m_decoder = std::make_unique<QStringDecoder>(config.encoding.toUtf8().constData());
    if (!m_decoder->isValid()) {
        m_decoder.reset();
    }

    if (!openCapture(workspace)) {
        emit opened(false, QStringLiteral("落盘文件创建失败：%1").arg(m_captureDir));
        return;
    }
    m_running = true;
    m_flushTimer->start();

    if (config.isVirtual()) {
        startVirtual(config);
        return;
    }
    if (config.flowControl == FlowControl::DsrDtr) {
        emit opened(false, QStringLiteral("DSR/DTR 流控在 Qt 中没有对应实现"));
        stop();
        return;
    }

    m_port = new QSerialPort(this);
    m_port->setPortName(config.endpoint);
    m_port->setBaudRate(config.baudRate);
    m_port->setDataBits(dataBitsValue(config.dataBits));
    m_port->setParity(parityValue(config.parity));
    m_port->setStopBits(stopBitsValue(config.stopBits));
    m_port->setFlowControl(flowValue(config.flowControl));
    m_port->setReadBufferSize(1024 * 1024);
    connect(m_port, &QSerialPort::readyRead, this, &SerialWorker::onReadyRead);
    connect(m_port, &QSerialPort::errorOccurred, this, &SerialWorker::onSerialError);
    m_opening = true;
    const bool portOpened = m_port->open(QIODevice::ReadWrite);
    m_opening = false;
    if (!portOpened) {
        const QString message =
            QStringLiteral("打开 %1 失败：%2").arg(config.endpoint, m_port->errorString());
        delete m_port;
        m_port = nullptr;
        m_running = false;
        m_flushTimer->stop();
        closeCapture();
        emit opened(false, message);
        return;
    }
    m_statsTimer->start();
    emit opened(true, QStringLiteral("已打开 %1 @ %2").arg(config.endpoint).arg(config.baudRate));
}

void SerialWorker::startVirtual(const SerialConfig &config)
{
    m_virtualKind = config.scheme();
    if (m_virtualKind == QStringLiteral("sim")) {
        m_virtualKind = config.endpoint.mid(QStringLiteral("sim://").size());
    }
    if (!(m_virtualKind == QStringLiteral("perf") || m_virtualKind == QStringLiteral("echo")
          || m_virtualKind == QStringLiteral("sensor") || m_virtualKind == QStringLiteral("binary")
          || m_virtualKind == QStringLiteral("matrix"))) {
        m_running = false;
        m_flushTimer->stop();
        closeCapture();
        emit opened(false, QStringLiteral("未知的虚拟端点：%1").arg(config.endpoint));
        return;
    }
    m_simTimer->start(kSimTickMs);
    m_statsTimer->start();
    emit opened(true, QStringLiteral("虚拟端点已启动：%1").arg(config.endpoint));
}

void SerialWorker::stop()
{
    if (m_closedEmitted) {
        return;
    }
    m_stopping = true;
    m_simTimer->stop();
    m_statsTimer->stop();
    m_flushTimer->stop();
    flushRecords();
    if (m_port != nullptr) {
        m_port->close();
        delete m_port;
        m_port = nullptr;
    }
    closeCapture();
    m_running = false;
    m_closedEmitted = true;
    emit closed();
    m_stopping = false;
}

void SerialWorker::write(const QByteArray &payload)
{
    if (payload.isEmpty() || !m_running) {
        return;
    }
    appendTx(payload);
    if (m_port != nullptr && m_port->isOpen()) {
        const qint64 written = m_port->write(payload);
        if (written > 0) {
            m_tx += static_cast<quint64>(written);
        }
        return;
    }
    if (m_simTimer->isActive()) {
        m_tx += static_cast<quint64>(payload.size());
        if (m_virtualKind == QStringLiteral("echo")) {
            appendIncoming(payload, monotonicNowNs());
        }
    }
}

void SerialWorker::setFraming(FramingMode mode)
{
    if (m_framing == mode) {
        return;
    }
    flushRecords();
    m_framing = mode;
    m_framer = createFramer(mode);
}

void SerialWorker::setCapture(bool enabled)
{
    if (!m_running || enabled == m_capturing) {
        return;
    }
    if (enabled) {
        m_capturing = true;
        if (!openCapture(m_workspace)) {
            m_capturing = false;
            m_capturePath.clear();
            emit capturePathChanged(QString());
            emit failure(QStringLiteral("开启落盘失败：无法创建文件"));
        }
    } else {
        m_capturing = false;
        closeCapture();
        m_capturePath.clear();
        emit capturePathChanged(QString());
    }
}

void SerialWorker::appendIncoming(const QByteArray &bytes, qint64 timestampNs)
{
    if (bytes.isEmpty()) {
        return;
    }
    m_rx += static_cast<quint64>(bytes.size());
    RawChunk chunk;
    chunk.sessionId = m_sessionId;
    chunk.sequence = m_chunkSeq++;
    chunk.monotonicNs = timestampNs;
    chunk.bytes = bytes;
    emit rawChunk(chunk);
    if (m_capturing) {
        writeBinlogRecord(Direction::Rx, bytes);
    }

    const QList<FramedRecord> framed = m_framer->feed(bytes, timestampNs);
    for (const FramedRecord &record : framed) {
        appendRecord(record);
    }
}

void SerialWorker::appendRecord(const FramedRecord &framed)
{
    StreamRecord record;
    record.seq = m_seq++;
    record.sessionId = m_sessionId;
    record.direction = Direction::Rx;
    record.timestampNs = framed.timestampNs;
    record.kind = framed.kind;
    record.data = framed.data;
    record.text = framed.text.isEmpty() ? decode(framed.data) : framed.text;
    record.truncated = framed.truncated;
    if (m_capturing) {
        writeLogLine(directionForKind(framed.kind), record.text);
    }
    if (m_pendingBytes + record.data.size() > kMaxPendingBytes
        || m_pendingRecords.size() >= kMaxPendingRecords) {
        flushRecords();
    }
    m_pendingBytes += record.data.size();
    m_pendingRecords.append(record);
}

void SerialWorker::appendNotice(const QString &text)
{
    FramedRecord framed;
    framed.kind = RecordKind::Notice;
    framed.timestampNs = monotonicNowNs();
    framed.text = text;
    appendRecord(framed);
}

void SerialWorker::appendTx(const QByteArray &bytes)
{
    StreamRecord record;
    record.seq = m_seq++;
    record.sessionId = m_sessionId;
    record.direction = Direction::Tx;
    record.timestampNs = monotonicNowNs();
    record.kind = RecordKind::Data;
    record.data = bytes;
    record.text = decode(bytes);
    if (m_capturing) {
        writeBinlogRecord(Direction::Tx, bytes);
        writeLogLine(Direction::Tx, record.text);
    }
    if (m_pendingBytes + record.data.size() > kMaxPendingBytes
        || m_pendingRecords.size() >= kMaxPendingRecords) {
        flushRecords();
    }
    m_pendingBytes += record.data.size();
    m_pendingRecords.append(record);
}

QString SerialWorker::decode(const QByteArray &bytes)
{
    if (m_decoder == nullptr) {
        return QString::fromUtf8(bytes);
    }
    return m_decoder->decode(bytes);
}

void SerialWorker::flushRecords()
{
    if (m_pendingRecords.isEmpty()) {
        return;
    }
    const QList<StreamRecord> batch = m_pendingRecords;
    m_pendingRecords.clear();
    m_pendingBytes = 0;
    emit recordsReady(batch);
}

void SerialWorker::onReadyRead()
{
    if (m_port == nullptr) {
        return;
    }
    const QByteArray bytes = m_port->readAll();
    appendIncoming(bytes, monotonicNowNs());
}

void SerialWorker::onSerialError(QSerialPort::SerialPortError error)
{
    if (error == QSerialPort::NoError || m_port == nullptr) {
        return;
    }
    if (m_opening) {
        // open() reports a synchronous errorOccurred before returning false;
        // start() still owns m_port and reports the failure itself.
        return;
    }
    if (error == QSerialPort::ResourceError || error == QSerialPort::DeviceNotFoundError
        || error == QSerialPort::PermissionError) {
        const QString message = QStringLiteral("串口错误：%1").arg(m_port->errorString());
        emit failure(message);
        stop();
    }
}

void SerialWorker::onSimTick()
{
    if (!m_running) {
        return;
    }
    QByteArray chunk;
    if (m_virtualKind == QStringLiteral("perf")) {
        chunk = makePerfChunk();
    } else if (m_virtualKind == QStringLiteral("sensor")) {
        chunk = makeSensorLine();
    } else if (m_virtualKind == QStringLiteral("binary")) {
        chunk = makeBinaryFrame();
    } else if (m_virtualKind == QStringLiteral("matrix")) {
        chunk = makeMatrixFrame();
    }
    if (!chunk.isEmpty()) {
        appendIncoming(chunk, monotonicNowNs());
    }
}

QByteArray SerialWorker::makePerfChunk()
{
    QByteArray chunk(kSimChunkBytes, 'x');
    chunk.replace(0, 16, "EGT-CPP SIM ");
    const QByteArray seq = QByteArray::number(m_simCounter++).rightJustified(12, '0');
    chunk.replace(16, seq.size(), seq);
    return chunk;
}

QByteArray SerialWorker::makeSensorLine()
{
    // One sample every 200 ms (the worker ticks at 5 ms).
    if (m_simCounter % 40 != 0 && m_simCounter != 0) {
        ++m_simCounter;
        return {};
    }
    const double t = static_cast<double>(m_simCounter) * (kSimTickMs / 1000.0);
    ++m_simCounter;
    return QStringLiteral("t=%1 temp=%2 hum=%3\n")
        .arg(t, 0, 'f', 1)
        .arg(20.0 + 2.0 * std::sin(t / 3.0), 0, 'f', 3)
        .arg(50.0 + 5.0 * std::sin(t / 5.0), 0, 'f', 3)
        .toUtf8();
}

QByteArray SerialWorker::makeBinaryFrame()
{
    QByteArray frame;
    frame.append(char(0xAA));
    frame.append(char(0x55));
    const quint16 seq = static_cast<quint16>(m_simCounter++);
    frame.append(char((seq >> 8) & 0xFF));
    frame.append(char(seq & 0xFF));
    float values[8];
    for (int i = 0; i < 8; ++i) {
        values[i] = static_cast<float>(std::sin(0.1 * seq + i * 0.5));
    }
    frame.append(reinterpret_cast<const char *>(values), sizeof(values));
    char checksum = 0;
    for (char byte : frame) {
        checksum ^= byte;
    }
    frame.append(checksum);
    return frame;
}

QByteArray SerialWorker::makeMatrixFrame()
{
    QByteArray frame;
    frame.append(char(0xAA));
    frame.append(char(0x55));
    const quint8 seq = static_cast<quint8>(m_simCounter++);
    frame.append(char(seq));
    const int rows = 24;
    const int cols = 32;
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            const double phase = static_cast<double>(seq) / 10.0;
            const double cx = 16.0 + 9.0 * std::sin(phase);
            const double cy = 12.0 + 7.0 * std::cos(phase * 1.3);
            const double dx = col - cx;
            const double dy = row - cy;
            const double value = 255.0 * std::exp(-(dx * dx + dy * dy) / 80.0);
            frame.append(static_cast<char>(std::clamp(static_cast<int>(value), 0, 255)));
        }
    }
    char checksum = 0;
    for (char byte : frame) {
        checksum ^= byte;
    }
    frame.append(checksum);
    return frame;
}

void SerialWorker::publishStats()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    int rate = 0;
    if (m_lastStatsMs > 0 && now > m_lastStatsMs) {
        rate = static_cast<int>((m_rx - m_lastRxAtStats) * 1000 / (now - m_lastStatsMs));
    }
    m_lastStatsMs = now;
    m_lastRxAtStats = m_rx;
    emit stats(m_rx, m_tx, m_droppedRecords, rate);
}

} // namespace egt::serial
