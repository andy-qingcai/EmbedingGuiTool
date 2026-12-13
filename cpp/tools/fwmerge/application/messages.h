#pragma once

#include <QString>

namespace egt::fwmerge::messages {

inline QString pathRequired()
{
    return QStringLiteral("请先选择镜像文件");
}

inline QString resultMissing()
{
    return QStringLiteral("内部错误：没有可写入的结果对象");
}

inline QString exportPathRequired()
{
    return QStringLiteral("请选择导出文件");
}

inline QString exportFormatRequired()
{
    return QStringLiteral("请选择导出格式（HEX 或 BIN）");
}

inline QString imageEmpty()
{
    return QStringLiteral("镜像为空，无法导出");
}

inline QString loadFailed(const QString &path, const QString &detail)
{
    return QStringLiteral("加载 %1 失败：%2").arg(path, detail);
}

inline QString mergeFailed(const QString &detail)
{
    return QStringLiteral("合并失败：%1").arg(detail);
}

inline QString compareFailed(const QString &detail)
{
    return QStringLiteral("对比失败：%1").arg(detail);
}

inline QString exportFailed(const QString &path, const QString &detail)
{
    return QStringLiteral("导出 %1 失败：%2").arg(path, detail);
}

} // namespace egt::fwmerge::messages
