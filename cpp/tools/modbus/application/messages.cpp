#include "tools/modbus/application/messages.h"

namespace egt::modbus::messages {

QString serviceClosed()
{
    return QStringLiteral("Modbus 服务已关闭");
}

QString alreadyActive()
{
    return QStringLiteral("已经有一个 Modbus 连接，请先断开");
}

QString notConnected()
{
    return QStringLiteral("尚未连接 Modbus 设备");
}

QString busy()
{
    return QStringLiteral("上一次请求尚未完成");
}

QString queueFull(int capacity)
{
    return QStringLiteral("Modbus 命令队列已满（上限 %1 条）").arg(capacity);
}

QString invalidConfig(const QString &detail)
{
    return QStringLiteral("连接参数无效：%1").arg(detail);
}

QString configLabel(const ModbusConnectionConfig &config)
{
    if (config.mode == ModbusMode::Tcp) {
        return QStringLiteral("TCP %1:%2").arg(config.host).arg(config.port);
    }
    if (!config.sessionId.isEmpty()) {
        return QStringLiteral("RTU 会话 %1").arg(config.sessionId);
    }
    return QStringLiteral("RTU %1 @ %2 baud").arg(config.endpoint).arg(config.baudRate);
}

QString connected(const ModbusConnectionConfig &config)
{
    return QStringLiteral("已连接 %1").arg(configLabel(config));
}

QString disconnected()
{
    return QStringLiteral("已断开 Modbus 连接");
}

QString openFailed(const ModbusConnectionConfig &config, const QString &detail)
{
    return QStringLiteral("打开 %1 失败：%2").arg(configLabel(config), detail);
}

QString sendFailed(const QString &detail)
{
    return QStringLiteral("发送失败：%1").arg(detail);
}

QString receiveFailed(const QString &detail)
{
    return QStringLiteral("接收失败：%1").arg(detail);
}

QString peerClosed()
{
    return QStringLiteral("对端已关闭 Modbus 连接");
}

QString timeout(const ModbusRequest &request, int timeoutMs)
{
    return QStringLiteral("请求超时（%1 ms）：%2").arg(timeoutMs).arg(request.summary());
}

QString protocolError(const QString &detail)
{
    return QStringLiteral("协议错误：%1").arg(detail);
}

QString requestSent(const ModbusRequest &request, int frameBytes, quint16 transactionId)
{
    return QStringLiteral("TX %1 · %2 字节 · 事务 %3")
        .arg(request.summary())
        .arg(frameBytes)
        .arg(transactionId);
}

QString responseReceived(const ModbusResponse &response)
{
    return QStringLiteral("RX %1").arg(response.summary());
}

QString exceptionReceived(const ModbusResponse &response)
{
    return QStringLiteral("从站异常响应：%1").arg(response.summary());
}

QString transactionMismatch(quint16 expected, quint16 actual)
{
    return QStringLiteral("事务 ID 不匹配：期望 %1，收到 %2").arg(expected).arg(actual);
}

QString strayResponse(quint16 transactionId)
{
    return QStringLiteral("忽略没有在途请求的响应（事务 %1）").arg(transactionId);
}

QString noiseDropped(int bytes)
{
    return QStringLiteral("丢弃 %1 字节无法组成完整帧的数据").arg(bytes);
}

QString invalidFrames(quint64 frames)
{
    return QStringLiteral("RTU 流中丢弃了 %1 个无法通过长度或 CRC 校验的帧").arg(frames);
}

QString rtuNoSource()
{
    return QStringLiteral("串口服务不可用，RTU 模式无法使用");
}

QString serialSessionMissing(const QString &sessionId)
{
    return QStringLiteral("找不到已打开的串口会话 %1").arg(sessionId);
}

QString serialOpenFailed(const QString &endpoint, const QString &detail)
{
    return QStringLiteral("打开串口 %1 失败：%2").arg(endpoint, detail);
}

} // namespace egt::modbus::messages
