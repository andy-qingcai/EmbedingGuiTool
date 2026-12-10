#include "application/RttMessages.h"

namespace egt::rtt::messages {

QString connecting(const QString &host, int port)
{
    return QStringLiteral("正在连接 GDB Server %1:%2…").arg(host).arg(port);
}

QString connected(const QString &host, int port)
{
    return QStringLiteral("已连接 GDB Server %1:%2").arg(host).arg(port);
}

QString connectFailed(const QString &host, int port, const QString &reason)
{
    return QStringLiteral("连接 GDB Server %1:%2 失败：%3").arg(host).arg(port).arg(reason);
}

QString disconnected()
{
    return QStringLiteral("已断开 GDB Server");
}

QString scanning(quint64 start, int size)
{
    return QStringLiteral("正在扫描内存 0x%1..0x%2（%3 字节）…")
        .arg(QString::number(start, 16),
             QString::number(start + static_cast<quint64>(size), 16))
        .arg(size);
}

QString scanFound(quint64 address, int up, int down)
{
    return QStringLiteral("找到 RTT 控制块 0x%1：%2 个 up 通道，%3 个 down 通道")
        .arg(QString::number(address, 16))
        .arg(up)
        .arg(down);
}

QString scanSignatureMissing(quint64 start, int size)
{
    return QStringLiteral("在 0x%1..0x%2 里没有找到 \"SEGGER RTT\" 签名："
                          "确认固件已启用 RTT，并调整扫描起始地址 / 大小")
        .arg(QString::number(start, 16),
             QString::number(start + static_cast<quint64>(size), 16));
}

QString scanLayoutFailed(const QString &reason)
{
    return QStringLiteral("找到了 RTT 签名，但控制块无法解析：%1").arg(reason);
}

QString scanReadFailed(quint64 start, int size, const QString &reason)
{
    return QStringLiteral("读取待扫描内存 0x%1..0x%2 失败：%3")
        .arg(QString::number(start, 16),
             QString::number(start + static_cast<quint64>(size), 16), reason);
}

QString notConnected()
{
    return QStringLiteral("还没有连接 GDB Server");
}

QString notScanned()
{
    return QStringLiteral("还没有扫描到 RTT 控制块（先点「扫描」）");
}

QString noDownChannel(int index)
{
    return QStringLiteral("没有 down 通道 %1：控制块里没有这个通道").arg(index);
}

QString streamingStarted(int count)
{
    return QStringLiteral("开始接收：轮询 %1 个 up 通道").arg(count);
}

QString streamingStopped()
{
    return QStringLiteral("已停止接收");
}

QString writePartial(int channel, int written, int requested)
{
    return QStringLiteral("down 通道 %1 空间不足：只写入 %2/%3 字节"
                          "（目标端尚未读取，稍后再发）")
        .arg(channel)
        .arg(written)
        .arg(requested);
}

QString writeFailed(int channel, const QString &reason)
{
    return QStringLiteral("写 down 通道 %1 失败：%2").arg(channel).arg(reason);
}

QString pollFailed(const QString &reason)
{
    return QStringLiteral("读取 up 通道失败，接收已停止：%1（不会自动重连）").arg(reason);
}

QString internalError(const QString &reason)
{
    return QStringLiteral("RTT 工作线程内部的错误：%1").arg(reason);
}

QString workerBusy(double waitedSeconds)
{
    return QStringLiteral("退出时 RTT 线程未在 %1 秒内结束，已放弃等待").arg(waitedSeconds);
}

QString disconnectBusy(double waitedSeconds)
{
    return QStringLiteral("断开 GDB Server 超时（%1 秒）：工作线程没有响应").arg(waitedSeconds);
}

QString serviceClosed()
{
    return QStringLiteral("RTT 服务已关闭");
}

QString commandQueueFull()
{
    return QStringLiteral("RTT 工作队列已满，请求未入队");
}

} // namespace egt::rtt::messages
