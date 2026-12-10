#pragma once

#include <QString>

namespace egt::firmware::messages {

inline QString pathRequired()
{
    return QStringLiteral("请先选择要分析的文件");
}

inline QString pathEmpty()
{
    return QStringLiteral("文件路径为空");
}

inline QString serviceClosed()
{
    return QStringLiteral("固件分析服务已关闭");
}

inline QString requestQueueFull()
{
    return QStringLiteral("固件分析请求过多：队列已满，请稍后再试");
}

inline QString loadFailed(const QString &path, const QString &detail)
{
    return QStringLiteral("读取 %1 失败：%2").arg(path, detail);
}

inline QString baselineNeedsCurrent()
{
    return QStringLiteral("请先加载当前固件，再选择基线");
}

inline QString baselinePathRequired()
{
    return QStringLiteral("请选择基线文件");
}

inline QString baselineKindMismatch(const QString &path, const QString &current, const QString &baseline)
{
    return QStringLiteral("基线 %1 的类型与当前固件不一致：当前是 %2，基线看起来是 %3；"
                          "请选择同一类型的文件")
        .arg(path, current, baseline);
}

inline QString compareFailed(const QString &path, const QString &detail)
{
    return QStringLiteral("对比基线 %1 失败：%2").arg(path, detail);
}

} // namespace egt::firmware::messages
