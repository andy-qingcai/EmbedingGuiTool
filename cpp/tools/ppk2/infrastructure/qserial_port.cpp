#include "tools/ppk2/infrastructure/qserial_port.h"

#include <QSerialPort>
#include <QSerialPortInfo>

#include <algorithm>

namespace egt::ppk2::infrastructure {

namespace {

constexpr qint32 kNordicVid = 0x1915;
constexpr int kBaudRate = 9600;

application::BytePortErrorKind classifyOpenError(QSerialPort::SerialPortError error)
{
    switch (error) {
    case QSerialPort::DeviceNotFoundError:
    case QSerialPort::PermissionError:
    case QSerialPort::OpenError:
    case QSerialPort::UnsupportedOperationError:
        return application::BytePortErrorKind::OpenFailed;
    case QSerialPort::ResourceError:
        return application::BytePortErrorKind::DeviceLost;
    default:
        return application::BytePortErrorKind::Io;
    }
}

application::BytePortErrorKind classifyIoError(QSerialPort::SerialPortError error)
{
    switch (error) {
    case QSerialPort::ResourceError:
    case QSerialPort::DeviceNotFoundError:
        return application::BytePortErrorKind::DeviceLost;
    case QSerialPort::TimeoutError:
        return application::BytePortErrorKind::Timeout;
    default:
        return application::BytePortErrorKind::Io;
    }
}

QString portErrorText(const QString &portName, QSerialPort::SerialPortError error)
{
    return QStringLiteral("串口 %1 输入/输出失败（QSerialPort 错误 %2）")
        .arg(portName)
        .arg(static_cast<int>(error));
}

bool isPpk2Candidate(const QSerialPortInfo &info)
{
    const QString description = info.description();
    const QString manufacturer = info.manufacturer();
    if (description.toUpper().contains(QStringLiteral("PPK2"))) {
        return true;
    }
    if (manufacturer.toUpper().contains(QStringLiteral("NORDIC"))) {
        return true;
    }
    return info.hasVendorIdentifier() && info.vendorIdentifier() == kNordicVid;
}

bool isUsbPort(const QSerialPortInfo &info)
{
    return info.hasVendorIdentifier();
}

} // namespace

struct QSerialPortBytePort::Impl {
    QSerialPort port;
    double timeoutSeconds = 0.2;
};

QSerialPortBytePort::QSerialPortBytePort(const QString &portName, double timeoutSeconds)
    : m_impl(std::make_unique<Impl>())
{
    m_impl->timeoutSeconds = std::max(0.0, timeoutSeconds);
    m_impl->port.setPortName(portName);
    m_impl->port.setBaudRate(kBaudRate);
    m_impl->port.setDataBits(QSerialPort::Data8);
    m_impl->port.setParity(QSerialPort::NoParity);
    m_impl->port.setStopBits(QSerialPort::OneStop);
    m_impl->port.setFlowControl(QSerialPort::NoFlowControl);
    if (!m_impl->port.open(QIODevice::ReadWrite)) {
        const QSerialPort::SerialPortError error = m_impl->port.error();
        throw application::BytePortError(
            classifyOpenError(error),
            QStringLiteral("打开串口 %1 失败：%2").arg(portName, m_impl->port.errorString()));
    }
}

QSerialPortBytePort::~QSerialPortBytePort()
{
    close();
}

int QSerialPortBytePort::write(const QByteArray &data)
{
    const qint64 written = m_impl->port.write(data);
    if (written != data.size()) {
        throw application::BytePortError(
            classifyIoError(m_impl->port.error()),
            portErrorText(m_impl->port.portName(), m_impl->port.error()));
    }
    return static_cast<int>(written);
}

QByteArray QSerialPortBytePort::read(int size)
{
    if (size <= 0) {
        return {};
    }
    if (m_impl->port.bytesAvailable() == 0) {
        const int timeoutMs = static_cast<int>(m_impl->timeoutSeconds * 1000.0);
        if (!m_impl->port.waitForReadyRead(timeoutMs)) {
            const auto error = m_impl->port.error();
            if (error == QSerialPort::ResourceError) {
                throw application::BytePortError(
                    application::BytePortErrorKind::DeviceLost,
                    portErrorText(m_impl->port.portName(), error));
            }
            if (error == QSerialPort::TimeoutError) {
                m_impl->port.clearError(); // a bounded poll is not a sticky failure
            }
            return {};
        }
    }
    const QByteArray data = m_impl->port.read(size);
    if (data.isEmpty() && m_impl->port.error() == QSerialPort::ResourceError) {
        throw application::BytePortError(
            application::BytePortErrorKind::DeviceLost,
            portErrorText(m_impl->port.portName(), m_impl->port.error()));
    }
    return data;
}

int QSerialPortBytePort::inWaiting() const
{
    return static_cast<int>(m_impl->port.bytesAvailable());
}

void QSerialPortBytePort::resetInputBuffer()
{
    m_impl->port.clear(QSerialPort::Input);
}

void QSerialPortBytePort::close()
{
    if (m_impl->port.isOpen()) {
        m_impl->port.close();
    }
}

void QSerialPortBytePort::setTimeout(double seconds)
{
    m_impl->timeoutSeconds = std::max(0.0, seconds);
}

application::SerialPortFactory makeQSerialPortFactory()
{
    return [](const QString &port, double timeout) -> std::shared_ptr<application::SerialBytePort> {
        return std::make_shared<QSerialPortBytePort>(port, timeout);
    };
}

QStringList ppk2CandidatePorts()
{
    QStringList ports;
    const auto infos = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo &info : infos) {
        if (!info.portName().isEmpty() && isPpk2Candidate(info)) {
            ports.append(info.systemLocation());
        }
    }
    return ports;
}

QList<QPair<QString, QString>> otherUsbSerialPorts()
{
    QList<QPair<QString, QString>> ports;
    const auto infos = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo &info : infos) {
        if (info.portName().isEmpty() || !isUsbPort(info) || isPpk2Candidate(info)) {
            continue;
        }
        ports.append({info.systemLocation(), info.description()});
    }
    return ports;
}

} // namespace egt::ppk2::infrastructure
