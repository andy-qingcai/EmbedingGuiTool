#pragma once

#include <QString>

namespace egt::tsprof::messages {

inline QString pathRequired()
{
    return QStringLiteral("请先选择要剖析的 .tstr 文件");
}

inline QString serviceClosed()
{
    return QStringLiteral("时间戳剖析服务已关闭");
}

inline QString requestQueueFull()
{
    return QStringLiteral("解码请求过多：队列已满，请稍后再试");
}

inline QString fileNotFound(const QString &path)
{
    return QStringLiteral("文件不存在：%1").arg(path);
}

inline QString notAFile(const QString &path)
{
    return QStringLiteral("不是普通文件：%1").arg(path);
}

inline QString fileUnreadable(const QString &path)
{
    return QStringLiteral("文件无法读取：%1").arg(path);
}

inline QString fileTooLarge(const QString &path, qint64 size, qint64 limit)
{
    return QStringLiteral("文件 %1 有 %2 字节，超过 %3 字节上限；请先裁剪或分段剖析")
        .arg(path)
        .arg(size)
        .arg(limit);
}

inline QString decodeFailed(const QString &path, const QString &detail)
{
    return QStringLiteral("解码 %1 失败：%2").arg(path, detail);
}

inline QString loadCancelled(const QString &path)
{
    return QStringLiteral("已取消读取 %1").arg(path);
}

} // namespace egt::tsprof::messages
