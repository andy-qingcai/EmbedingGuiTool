#pragma once

#include <QString>

namespace egt::bus::messages {

inline QString pathRequired()
{
    return QStringLiteral("请先选择要分析的逻辑 CSV 文件");
}

inline QString serviceClosed()
{
    return QStringLiteral("总线分析服务已关闭");
}

inline QString requestQueueFull()
{
    return QStringLiteral("请求过多：队列已满，请稍后再试");
}

inline QString alreadyLoading()
{
    return QStringLiteral("正在读取 CSV，请稍后再解码");
}

inline QString alreadyDecoding()
{
    return QStringLiteral("已有解码任务正在进行");
}

inline QString notLoaded()
{
    return QStringLiteral("尚未加载 CSV。请先点「打开 CSV…」");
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
    return QStringLiteral("文件 %1 有 %2 字节，超过 %3 字节上限；请先裁剪 CSV")
        .arg(path)
        .arg(size)
        .arg(limit);
}

inline QString csvFailed(const QString &path, const QString &detail)
{
    return QStringLiteral("解析 %1 失败：%2").arg(path, detail);
}

inline QString decodeFailed(const QString &detail)
{
    return QStringLiteral("解码失败：%1").arg(detail);
}

inline QString workerFailed(const QString &reason)
{
    return QStringLiteral("总线分析工作线程发生异常：%1").arg(reason);
}

} // namespace egt::bus::messages
