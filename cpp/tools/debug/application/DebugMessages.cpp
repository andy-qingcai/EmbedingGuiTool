#include "application/DebugMessages.h"

#include "domain/RspCodec.h"

#include <QStringLiteral>

namespace egt::debug::messages {

namespace {

QString addressText(quint64 address)
{
    return QStringLiteral("0x%1").arg(QString::number(address, 16));
}

QString kindText(bool hardware)
{
    return hardware ? QStringLiteral("硬件断点") : QStringLiteral("软件断点");
}

} // namespace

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

QString notConnected()
{
    return QStringLiteral("还没有连接 GDB Server");
}

QString targetRunning(const QString &what)
{
    return QStringLiteral("目标正在运行：先点「暂停」再%1").arg(what);
}

QString alreadyHalted()
{
    return QStringLiteral("目标已经暂停，无需再次暂停");
}

QString alreadyRunning()
{
    return QStringLiteral("目标已经在运行");
}

QString commandQueueFull()
{
    return QStringLiteral("调试工作队列已满，请求未入队");
}

QString serviceClosed()
{
    return QStringLiteral("GDB 调试服务已关闭");
}

QString disconnectBusy(double waitedSeconds)
{
    return QStringLiteral("断开 GDB Server 超时（%1 秒）：工作线程没有响应").arg(waitedSeconds);
}

QString workerBusy(double waitedSeconds)
{
    return QStringLiteral("退出时调试线程未在 %1 秒内结束，已放弃等待").arg(waitedSeconds);
}

QString internalError(const QString &reason)
{
    return QStringLiteral("调试工作线程内部的错误：%1").arg(reason);
}

QString registersRead(int count)
{
    return QStringLiteral("已读取 %1 个寄存器").arg(count);
}

QString registersShort(int count)
{
    return QStringLiteral("只收到 %1 个寄存器（Cortex-M 通常是 %2 个；表格只显示已收到的部分）")
        .arg(count)
        .arg(CortexMRegisterCount);
}

QString memoryRead(quint64 address, int bytes)
{
    return QStringLiteral("读取 %1 处 %2 字节").arg(addressText(address)).arg(bytes);
}

QString memoryWrite(quint64 address, int bytes)
{
    return QStringLiteral("写入 %1 处 %2 字节并回读").arg(addressText(address)).arg(bytes);
}

QString breakpointSet(quint64 address, bool hardware)
{
    return QStringLiteral("已设置%1 %2").arg(kindText(hardware), addressText(address));
}

QString breakpointCleared(quint64 address, bool hardware)
{
    return QStringLiteral("已清除%1 %2").arg(kindText(hardware), addressText(address));
}

QString breakpointExists(quint64 address, bool hardware)
{
    return QStringLiteral("%1 %2 已经在列表里").arg(kindText(hardware), addressText(address));
}

QString monitorSent(const QString &command)
{
    return QStringLiteral("monitor %1").arg(command);
}

QString monitorNoOutput()
{
    return QStringLiteral("monitor 命令没有输出");
}

QString resetDone(const QString &note)
{
    return QStringLiteral("复位完成：%1").arg(note);
}

QString elfLoaded(const QString &path, int count, const QString &table)
{
    return QStringLiteral("已加载 ELF %1：%2 个符号（%3）").arg(path).arg(count).arg(table);
}

QString elfLoadFailed(const QString &path, const QString &reason)
{
    return QStringLiteral("加载 ELF %1 失败：%2").arg(path, reason);
}

QString elfCleared()
{
    return QStringLiteral("已清除 ELF 符号表");
}

QString elfTruncated(int limit)
{
    return QStringLiteral("符号表超过 %1 项，只加载了前 %2 项").arg(limit).arg(limit);
}

} // namespace egt::debug::messages
