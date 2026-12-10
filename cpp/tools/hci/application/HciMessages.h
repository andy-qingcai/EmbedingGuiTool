#pragma once

#include <QString>

namespace egt::hci {

/// User-visible Chinese messages of the HCI-log application layer.
/// Everything the service puts into a snapshot's error or logs on the worker's
/// behalf comes from here; the display never builds these sentences.
namespace messages {

inline QString filePathRequired()
{
    return QStringLiteral("日志文件路径不能为空");
}

inline QString fileNotFound(const QString &path)
{
    return QStringLiteral("找不到日志文件：%1").arg(path);
}

inline QString notAFile(const QString &path)
{
    return QStringLiteral("不是普通文件（可能是目录）：%1").arg(path);
}

inline QString notADirectory(const QString &path)
{
    return QStringLiteral("不是文件夹：%1").arg(path);
}

inline QString folderEmpty(const QString &path)
{
    return QStringLiteral("文件夹里没有可读取的文件：%1").arg(path);
}

inline QString folderTooLarge(qint64 size, qint64 limit)
{
    return QStringLiteral("文件夹总大小太大：%1 字节（上限 %2 字节）").arg(size).arg(limit);
}

inline QString fileUnreadable(const QString &path)
{
    return QStringLiteral("无法读取日志文件：%1").arg(path);
}

inline QString fileEmpty(const QString &path)
{
    return QStringLiteral("日志文件是空的：%1").arg(path);
}

inline QString fileTooLarge(const QString &path, qint64 size, qint64 limit)
{
    return QStringLiteral("日志文件太大：%1（%2 字节，上限 %3 字节）").arg(path).arg(size).arg(limit);
}

inline QString filterTextTooLong(qint64 length, qint64 limit)
{
    return QStringLiteral("筛选文字太长：%1 个字符（上限 %2）").arg(length).arg(limit);
}

inline QString filterKindUnknown(const QString &kind)
{
    return QStringLiteral("不认识的包类型筛选值：%1").arg(kind);
}

inline QString filterDirectionUnknown(const QString &direction)
{
    return QStringLiteral("不认识的方向筛选值：%1").arg(direction);
}

inline QString serviceClosed()
{
    return QStringLiteral("HCI 日志服务已关闭");
}

inline QString workerBusy(double waitedSeconds)
{
    return QStringLiteral("退出时 HCI 日志线程未在 %1 秒内结束，已放弃等待").arg(waitedSeconds);
}

inline QString workerFailed(const QString &reason)
{
    return QStringLiteral("HCI 日志处理失败：%1").arg(reason);
}

} // namespace messages
} // namespace egt::hci
