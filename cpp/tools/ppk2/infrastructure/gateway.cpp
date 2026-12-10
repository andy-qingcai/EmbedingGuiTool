#include "tools/ppk2/infrastructure/gateway.h"

#include "tools/ppk2/domain/protocol.h"
#include "tools/ppk2/infrastructure/qserial_port.h"

#include <QDir>
#include <QFileInfo>

#include <algorithm>

namespace egt::ppk2::infrastructure {

namespace {

constexpr double kDiscoverOpenTimeoutS = 0.3;
constexpr int kChunk = 256;
constexpr qint64 kNsPerS = 1'000'000'000LL;

qint64 deadlineNs(application::Clock *clock, double seconds)
{
    return clock->monotonicNs() + static_cast<qint64>(std::max(0.0, seconds) * kNsPerS);
}

QString exceptionText(const std::exception &error)
{
    return QString::fromUtf8(error.what());
}

} // namespace

Ppk2Gateway::Ppk2Gateway(application::SerialPortFactory factory, double portTimeout,
                         std::function<QStringList()> candidates, application::Clock *clock,
                         double metadataTimeout, double probeBudget)
    : m_factory(std::move(factory))
    , m_portTimeout(portTimeout)
    , m_candidates(std::move(candidates))
    , m_clock(clock)
    , m_metadataTimeout(metadataTimeout)
    , m_probeBudget(probeBudget)
{
    if (!m_candidates) {
        m_candidates = [] { return ppk2CandidatePorts(); };
    }
    if (!m_clock) {
        m_ownedClock = std::make_unique<application::SystemClock>();
        m_clock = m_ownedClock.get();
    }
}

Ppk2Gateway::~Ppk2Gateway()
{
    close();
}

QList<QString> Ppk2Gateway::discover()
{
    QStringList names;
    try {
        names = m_candidates();
    } catch (const std::exception &error) {
        throw application::GatewayError(
            application::GatewayErrorKind::Io,
            QStringLiteral("枚举候选串口失败：%1").arg(exceptionText(error)));
    }
    QList<QString> found;
    for (const QString &name : names) {
        if (isSessionPort(name)) {
            found.append(name);
            continue;
        }
        std::shared_ptr<application::SerialBytePort> probe;
        try {
            probe = m_factory(name, kDiscoverOpenTimeoutS);
        } catch (const application::GatewayError &) {
            continue;
        } catch (const std::exception &) {
            continue;
        }
        try {
            if (probe && probeAnswers(probe.get())) {
                found.append(name);
            }
        } catch (const std::exception &) {
            // a probe failure skips the candidate, exactly like a silent port
        }
        if (probe) {
            closeQuietly(probe.get());
        }
    }
    return found;
}

void Ppk2Gateway::open(const QString &port)
{
    if (m_port) {
        close();
    }
    std::shared_ptr<application::SerialBytePort> device;
    try {
        device = m_factory(port, m_portTimeout);
    } catch (const application::GatewayError &) {
        throw;
    } catch (const std::exception &error) {
        throw openError(port, error);
    }
    if (!device) {
        throw application::GatewayError(
            application::GatewayErrorKind::OpenFailed,
            QStringLiteral("打开串口 %1 失败：工厂未返回端口").arg(port));
    }
    try {
        auto [identity, calibration] = readMetadata(device.get(), port);
        m_port = device;
        m_portName = port;
        m_identity = identity;
        m_calibration = calibration;
        m_mode.reset();
        m_vddMv.reset();
        m_streaming = false;
    } catch (const application::BytePortError &error) {
        closeQuietly(device.get());
        throw openError(port, error);
    } catch (...) {
        closeQuietly(device.get());
        throw;
    }
}

void Ppk2Gateway::close()
{
    if (m_streaming && m_port) {
        try {
            stopStream();
        } catch (const std::exception &) {
            // closing is the shutdown path: a stop failure is ignored
        }
    }
    auto port = std::move(m_port);
    m_port.reset();
    m_portName = QStringLiteral("session");
    m_identity.reset();
    m_calibration = domain::CalibrationTable();
    m_mode.reset();
    m_vddMv.reset();
    m_streaming = false;
    if (port) {
        closeQuietly(port.get());
    }
}

bool Ppk2Gateway::isConnected() const
{
    return m_port != nullptr && m_identity.has_value();
}

std::optional<domain::DeviceIdentity> Ppk2Gateway::identity() const
{
    return m_identity;
}

domain::CalibrationTable Ppk2Gateway::calibration() const
{
    return m_calibration;
}

void Ppk2Gateway::setMode(domain::MeasurementMode mode)
{
    auto *port = requirePort(QStringLiteral("切换模式"));
    if (m_streaming) {
        throw domain::InvalidSessionState(
            QStringLiteral("采样进行中，禁止切换模式：先 stopStream"));
    }
    writeFrame(port, domain::cmdSetMode(mode), QStringLiteral("切换模式"));
    m_mode = mode;
}

void Ppk2Gateway::setSourceVoltage(domain::SourceVoltage voltage)
{
    auto *port = requirePort(QStringLiteral("设置输出电压"));
    writeFrame(port, domain::cmdSetSourceVoltage(voltage), QStringLiteral("设置输出电压"));
    m_vddMv = voltage.millivolts;
}

void Ppk2Gateway::setDutPower(bool on)
{
    auto *port = requirePort(QStringLiteral("设置 DUT 电源"));
    writeFrame(port, domain::cmdSetDutPower(on), QStringLiteral("设置 DUT 电源"));
}

void Ppk2Gateway::setResistorRange(std::optional<int> range)
{
    auto *port = requirePort(QStringLiteral("设置量程"));
    if (!range.has_value()) {
        // The firmware has no explicit "auto" command: re-issue the current mode.
        if (!m_mode.has_value()) {
            throw domain::InvalidSessionState(
                QStringLiteral("未知当前模式，无法恢复自动量程：先 setMode"));
        }
        writeFrame(port, domain::cmdSetMode(*m_mode), QStringLiteral("恢复自动量程"));
        return;
    }
    writeFrame(port, domain::cmdSetResistorRange(*range), QStringLiteral("设置量程"));
}

void Ppk2Gateway::setSpikeFiltering(bool on)
{
    auto *port = requirePort(QStringLiteral("设置尖峰滤波"));
    writeFrame(port, domain::cmdSpikeFiltering(on), QStringLiteral("设置尖峰滤波"));
}

void Ppk2Gateway::startStream()
{
    auto *port = requirePort(QStringLiteral("开始采样"));
    try {
        port->resetInputBuffer();
    } catch (const application::BytePortError &error) {
        throw ioError(QStringLiteral("清空输入缓冲"), error);
    } catch (const std::exception &error) {
        throw application::GatewayError(
            application::GatewayErrorKind::Io,
            QStringLiteral("清空输入缓冲失败：%1").arg(exceptionText(error)));
    }
    writeFrame(port, domain::cmdStart(), QStringLiteral("开始采样"));
    m_streaming = true;
}

void Ppk2Gateway::stopStream()
{
    auto *port = requirePort(QStringLiteral("停止采样"));
    writeFrame(port, domain::cmdStop(), QStringLiteral("停止采样"));
    m_streaming = false;
    const qint64 deadline = deadlineNs(m_clock, 0.2); // drain bytes already in transit
    while (m_clock->monotonicNs() < deadline) {
        int waiting = 0;
        try {
            waiting = port->inWaiting();
        } catch (const application::BytePortError &error) {
            throw ioError(QStringLiteral("排空输入缓冲"), error);
        }
        if (waiting <= 0) {
            break;
        }
        try {
            port->read(waiting);
        } catch (const application::BytePortError &error) {
            throw ioError(QStringLiteral("排空输入缓冲"), error);
        }
    }
}

QByteArray Ppk2Gateway::readStream(int maxBytes, double timeout)
{
    auto *port = requirePort(QStringLiteral("读取采样流"));
    const int want = std::max(0, maxBytes);
    const qint64 deadline = deadlineNs(m_clock, timeout);
    QByteArray out;
    while (out.size() < want) {
        int waiting = 0;
        try {
            waiting = port->inWaiting();
        } catch (const application::BytePortError &error) {
            throw ioError(QStringLiteral("读取采样流"), error);
        }
        if (waiting <= 0 && m_clock->monotonicNs() >= deadline) {
            break;
        }
        const int size = std::min<int>(waiting > 0 ? waiting : kChunk, want - static_cast<int>(out.size()));
        QByteArray chunk;
        try {
            chunk = port->read(size);
        } catch (const application::BytePortError &error) {
            throw ioError(QStringLiteral("读取采样流"), error);
        }
        if (!chunk.isEmpty()) {
            out.append(chunk);
        }
    }
    return out;
}

application::SerialBytePort *Ppk2Gateway::requirePort(const QString &action) const
{
    if (!m_port) {
        throw domain::InvalidSessionState(
            QStringLiteral("%1失败：设备未连接，先调用 open(port)").arg(action));
    }
    return m_port.get();
}

void Ppk2Gateway::writeFrame(application::SerialBytePort *port, const QByteArray &frame,
                             const QString &action)
{
    try {
        port->write(frame);
    } catch (const application::BytePortError &error) {
        throw ioError(action, error);
    } catch (const std::exception &error) {
        throw application::GatewayError(
            application::GatewayErrorKind::Io,
            QStringLiteral("%1失败（%2）：%3").arg(action, m_portName, exceptionText(error)));
    }
}

bool Ppk2Gateway::probeAnswers(application::SerialBytePort *port)
{
    port->resetInputBuffer();
    port->write(domain::cmdGetMetadata());
    const qint64 deadline = deadlineNs(m_clock, m_probeBudget);
    QByteArray buffer;
    while (m_clock->monotonicNs() < deadline) {
        const QByteArray chunk = port->read(kChunk);
        if (!chunk.isEmpty()) {
            buffer.append(chunk);
            if (buffer.contains("END")) {
                return true;
            }
        }
    }
    return false;
}

std::pair<domain::DeviceIdentity, domain::CalibrationTable> Ppk2Gateway::readMetadata(
    application::SerialBytePort *port, const QString &portName)
{
    port->resetInputBuffer();
    port->write(domain::cmdGetMetadata());
    const qint64 deadline = deadlineNs(m_clock, m_metadataTimeout);
    QByteArray buffer;
    for (;;) {
        const QByteArray chunk = port->read(kChunk);
        if (!chunk.isEmpty()) {
            buffer.append(chunk);
            if (buffer.contains("END")) {
                const domain::MetadataParseResult parsed =
                    domain::parseMetadata(QString::fromUtf8(buffer));
                return {parsed.identity, parsed.calibration};
            }
        }
        if (m_clock->monotonicNs() >= deadline) {
            throw application::GatewayError(
                application::GatewayErrorKind::Timeout,
                QStringLiteral("读取元数据超时：端口 %1 未给出以 END 结尾的应答"
                               "（可能不是 PPK2 命令口）")
                    .arg(portName));
        }
    }
}

bool Ppk2Gateway::isSessionPort(const QString &name) const
{
    if (!m_port) {
        return false;
    }
    if (QDir::cleanPath(name).compare(QDir::cleanPath(m_portName), Qt::CaseInsensitive) == 0) {
        return true;
    }
    return QFileInfo(name).fileName().compare(QFileInfo(m_portName).fileName(),
                                              Qt::CaseInsensitive)
        == 0;
}

application::GatewayError Ppk2Gateway::openError(const QString &port,
                                                 const std::exception &error) const
{
    auto kind = application::GatewayErrorKind::OpenFailed;
    if (const auto *byteError = dynamic_cast<const application::BytePortError *>(&error)) {
        switch (byteError->kind()) {
        case application::BytePortErrorKind::DeviceLost:
            kind = application::GatewayErrorKind::DeviceLost;
            break;
        case application::BytePortErrorKind::Timeout:
            kind = application::GatewayErrorKind::Timeout;
            break;
        case application::BytePortErrorKind::OpenFailed:
        case application::BytePortErrorKind::Io:
            kind = application::GatewayErrorKind::OpenFailed;
            break;
        }
    }
    return application::GatewayError(
        kind, QStringLiteral("打开串口 %1 失败：%2").arg(port, exceptionText(error)));
}

application::GatewayError Ppk2Gateway::ioError(
    const QString &action, const application::BytePortError &error) const
{
    application::GatewayErrorKind kind = application::GatewayErrorKind::Io;
    switch (error.kind()) {
    case application::BytePortErrorKind::DeviceLost:
        kind = application::GatewayErrorKind::DeviceLost;
        break;
    case application::BytePortErrorKind::Timeout:
        kind = application::GatewayErrorKind::Timeout;
        break;
    case application::BytePortErrorKind::OpenFailed:
    case application::BytePortErrorKind::Io:
        kind = application::GatewayErrorKind::Io;
        break;
    }
    const QString text = kind == application::GatewayErrorKind::DeviceLost
        ? QStringLiteral("%1失败（%2）：设备已断开：%3")
              .arg(action, m_portName, error.message())
        : QStringLiteral("%1失败（%2）：%3").arg(action, m_portName, error.message());
    return application::GatewayError(kind, text);
}

void Ppk2Gateway::closeQuietly(application::SerialBytePort *port)
{
    if (!port) {
        return;
    }
    try {
        port->close();
    } catch (const std::exception &) {
        // the caller is on the shutdown path already
    }
}

} // namespace egt::ppk2::infrastructure
