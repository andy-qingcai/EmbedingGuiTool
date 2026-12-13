#pragma once

#include <QString>

namespace egt::blebridge {

/// User-visible Chinese sentences of the bridge application layer. The worker
/// and the service build their errors from here; the pane shows them verbatim
/// and never invents protocol diagnostics.
namespace messages {

inline QString notAttached()
{
    return QStringLiteral("未接入串口会话");
}

inline QString transportUnavailable()
{
    return QStringLiteral("串口服务不可用（请先在串口调试工具里启用）");
}

inline QString sessionRequired()
{
    return QStringLiteral("请选择一个已打开的串口会话");
}

inline QString sessionNotFound(const QString &sessionId)
{
    return QStringLiteral("找不到串口会话：%1").arg(sessionId);
}

inline QString sessionNotOpen(const QString &sessionId)
{
    return QStringLiteral("串口会话未打开：%1").arg(sessionId);
}

inline QString openEndpointRequired()
{
    return QStringLiteral("串口端口不能为空（例如 /dev/cu.usbmodemXXXX）");
}

inline QString openFailed(const QString &reason)
{
    return QStringLiteral("打开串口失败：%1").arg(reason);
}

inline QString requestQueueFull()
{
    return QStringLiteral("请求队列已满，命令未发送（等待响应后重试）");
}

inline QString requestTimesOut(const QString &command, quint8 seq)
{
    return QStringLiteral("%1 超时（SEQ %2）：桥未在限定时间内响应").arg(command).arg(seq);
}

inline QString sessionLost()
{
    return QStringLiteral("串口会话已关闭或出错，桥已断开；请重新接入");
}

inline QString sendFailed(const QString &reason)
{
    return QStringLiteral("发送失败：%1").arg(reason);
}

inline QString workerFailed(const QString &reason)
{
    return QStringLiteral("BLE 桥线程失败：%1").arg(reason);
}

inline QString workerBusy(double waitedSeconds)
{
    return QStringLiteral("退出时 BLE 桥线程未在 %1 秒内结束，已放弃等待").arg(waitedSeconds);
}

inline QString malformedFrame(quint8 cmd, quint8 seq)
{
    return QStringLiteral("收到格式错误的数据（CMD 0x%1，SEQ %2）")
        .arg(QString::number(cmd, 16).rightJustified(2, QLatin1Char('0')).toUpper())
        .arg(seq);
}

inline QString badAddress(const QString &text)
{
    return QStringLiteral("地址格式错误：%1（应形如 AA:BB:CC:DD:EE:FF）").arg(text);
}

inline QString connectNameRequired()
{
    return QStringLiteral("广播名不能为空");
}

inline QString nameTooLong(int limit)
{
    return QStringLiteral("广播名太长（UTF-8 最多 %1 字节）").arg(limit);
}

inline QString payloadTooLong(int limit)
{
    return QStringLiteral("载荷太长（上限 %1 字节）").arg(limit);
}

inline QString serviceClosed()
{
    return QStringLiteral("BLE 桥服务已关闭");
}

/// Chinese meaning of a bridge response status byte (protocol contract §1).
inline QString statusText(quint8 status)
{
    switch (status) {
    case 0x00:
        return QStringLiteral("成功");
    case 0x71:
        return QStringLiteral("未知命令");
    case 0x72:
        return QStringLiteral("载荷无效");
    case 0x73:
        return QStringLiteral("忙");
    case 0x74:
        return QStringLiteral("未就绪");
    case 0x75:
        return QStringLiteral("配对失败");
    default:
        return QStringLiteral("未知状态");
    }
}

} // namespace messages
} // namespace egt::blebridge
