#include "tools/serial/SerialWorker.h"

#include "core/LogBus.h"
#include "core/RingBuffer.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSerialPortInfo>
#include <QStandardPaths>

namespace {
constexpr qint64 kSimTickMs = 5;
constexpr int kSimChunkBytes = 32 * 1024; // ~6.5 MB/s
}

SerialWorker::SerialWorker(RingBuffer *ring, QObject *parent)
    : QObject(parent), m_ring(ring)
{
    m_simTimer = new QTimer(this);
    m_simTimer->setTimerType(Qt::PreciseTimer);
    m_simTimer->setInterval(kSimTickMs);
    connect(m_simTimer, &QTimer::timeout, this, &SerialWorker::onSimTick);

    m_statsTimer = new QTimer(this);
    m_statsTimer->setInterval(250);
    connect(m_statsTimer, &QTimer::timeout, this, &SerialWorker::publishStats);
}

SerialWorker::~SerialWorker()
{
    closeCapture();
}

bool SerialWorker::openCapture(const QString &workspace, const QString &portName)
{
    if (!m_capturing) {
        return true;
    }
    const QString stamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
    const QString safe = QString(portName).replace(QRegularExpression("[^A-Za-z0-9_.-]"), "_");
    const QDir root(workspace);
    const QString dir = root.filePath(QStringLiteral("sessions/serial_%1").arg(stamp));
    if (!QDir().mkpath(dir)) {
        logMessage(QtWarningMsg, QStringLiteral("无法创建落盘目录：%1").arg(dir));
        return false;
    }
    m_capture.setFileName(QDir(dir).filePath(QStringLiteral("%1.bin").arg(safe)));
    if (!m_capture.open(QIODevice::WriteOnly)) {
        logMessage(QtWarningMsg, QStringLiteral("无法打开落盘文件：%1").arg(m_capture.fileName()));
        return false;
    }
    return true;
}

void SerialWorker::closeCapture()
{
    if (m_capture.isOpen()) {
        m_capture.flush();
        m_capture.close();
    }
}

void SerialWorker::start(const QString &portName, int baudRate, bool capture, const QString &workspace)
{
    stop();
    m_portName = portName;
    m_rx = m_tx = 0;
    m_lastRxAtStats = 0;
    m_lastStatsMs = 0;
    m_capturing = capture;
    if (!openCapture(workspace, portName)) {
        emit opened(false, QStringLiteral("落盘文件创建失败"));
        return;
    }
    if (portName.startsWith(QStringLiteral("sim://"))) {
        m_simBlock = QByteArray(kSimChunkBytes, 'x');
        m_simBlock.replace(0, 16, "EGT-CPP SIM ");
        m_simTimer->start();
        m_statsTimer->start();
        emit opened(true, QStringLiteral("模拟性能源已启动（约 6.5 MB/s）"));
        return;
    }
    m_port = new QSerialPort(this);
    m_port->setPortName(portName);
    m_port->setBaudRate(baudRate);
    m_port->setDataBits(QSerialPort::Data8);
    m_port->setParity(QSerialPort::NoParity);
    m_port->setStopBits(QSerialPort::OneStop);
    m_port->setFlowControl(QSerialPort::NoFlowControl);
    m_port->setReadBufferSize(1024 * 1024);
    connect(m_port, &QSerialPort::readyRead, this, &SerialWorker::onReadyRead);
    connect(m_port, &QSerialPort::errorOccurred, this, &SerialWorker::onSerialError);
    if (!m_port->open(QIODevice::ReadWrite)) {
        const QString error = m_port->errorString();
        delete m_port;
        m_port = nullptr;
        closeCapture();
        emit opened(false, QStringLiteral("打开 %1 失败：%2").arg(portName, error));
        return;
    }
    m_statsTimer->start();
    emit opened(true, QStringLiteral("已打开 %1 @ %2").arg(portName).arg(baudRate));
}

void SerialWorker::stop()
{
    m_simTimer->stop();
    if (m_port != nullptr) {
        m_port->close();
        delete m_port;
        m_port = nullptr;
    }
    if (m_statsTimer->isActive()) {
        publishStats();
    }
    m_statsTimer->stop();
    closeCapture();
    emit closed();
}

void SerialWorker::write(const QByteArray &data)
{
    if (data.isEmpty()) {
        return;
    }
    if (m_port != nullptr && m_port->isOpen()) {
        const qint64 written = m_port->write(data);
        if (written > 0) {
            m_tx += static_cast<quint64>(written);
        }
        return;
    }
    if (m_simTimer->isActive()) {
        m_tx += static_cast<quint64>(data.size()); // simulate echo acceptance
    }
}

void SerialWorker::appendIncoming(const QByteArray &data)
{
    if (data.isEmpty()) {
        return;
    }
    m_rx += static_cast<quint64>(data.size());
    if (m_ring != nullptr) {
        m_ring->append(data.constData(), data.size());
    }
    if (m_capture.isOpen()) {
        m_capture.write(data);
    }
}

void SerialWorker::onReadyRead()
{
    if (m_port == nullptr) {
        return;
    }
    appendIncoming(m_port->readAll());
}

void SerialWorker::onSerialError(QSerialPort::SerialPortError error)
{
    if (error == QSerialPort::NoError || m_port == nullptr) {
        return;
    }
    if (error == QSerialPort::ResourceError || error == QSerialPort::DeviceNotFoundError) {
        const QString message = QStringLiteral("串口错误：%1").arg(m_port->errorString());
        emit failure(message);
        stop();
    }
}

void SerialWorker::onSimTick()
{
    // A cheap deterministic block: the first bytes carry a sequence number so a
    // UI reading it can see progress; the rest is a fill pattern.
    QByteArray chunk = m_simBlock;
    const QByteArray seq = QByteArray::number(m_simSeq++).rightJustified(12, '0');
    chunk.replace(16, seq.size(), seq);
    appendIncoming(chunk);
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
    const quint64 dropped = m_ring != nullptr ? m_ring->droppedBytes() : 0;
    emit stats(m_rx, m_tx, dropped, rate);
}
