#pragma once

#include <QString>

namespace egt::qlog {

/// User-visible Chinese messages of the QuickLog application layer. The
/// service and the worker put these into snapshots; the pane never builds
/// protocol sentences itself.
namespace messages {

inline QString dictionarySourceRequired()
{
    return QStringLiteral("请先选择固件 ELF 文件或字典 JSON 文件");
}

inline QString dictionaryJsonTakesPrecedence()
{
    return QStringLiteral("同时给了 ELF 与字典 JSON，已使用字典 JSON");
}

inline QString streamPathOptional()
{
    return QStringLiteral("未指定流文件：只加载字典，不解码");
}

inline QString elfReadFailed(const QString &path, const QString &reason)
{
    return QStringLiteral("无法读取 ELF 文件：%1（%2）").arg(path, reason);
}

inline QString elfTooLarge(const QString &path, qint64 size, qint64 limit)
{
    return QStringLiteral("ELF 文件太大：%1（%2 字节，上限 %3 字节）")
        .arg(path)
        .arg(size)
        .arg(limit);
}

inline QString dictionaryEmpty()
{
    return QStringLiteral("警告：ELF / 字典里没有 qlog 字符串，输出将全部是 <unknown id=…> 兜底");
}

inline QString dictionarySummary(const QString &source, const QString &elfType, int count,
                                 int blind)
{
    QString kind = source;
    if (source == QLatin1String("symtab")) {
        kind = QStringLiteral("符号表");
    } else if (source == QLatin1String("section")) {
        kind = QStringLiteral("段盲扫");
    } else if (source == QLatin1String("json")) {
        kind = QStringLiteral("字典 JSON");
    } else if (source == QLatin1String("none")) {
        kind = QStringLiteral("无");
    }
    QString text = QStringLiteral("字典来源：%1，%2 条").arg(kind).arg(count);
    if (blind > 0) {
        text += QStringLiteral("（盲扫 %1 条）").arg(blind);
    }
    if (!elfType.isEmpty()) {
        text += QStringLiteral("（%1）").arg(elfType);
    }
    return text;
}

inline QString dictionaryJsonInvalid(const QString &path, const QString &reason)
{
    return QStringLiteral("字典 JSON 无效：%1（%2）").arg(path, reason);
}

inline QString dictionaryJsonUnreadable(const QString &path)
{
    return QStringLiteral("无法读取字典 JSON：%1").arg(path);
}

inline QString dictionaryJsonTooLarge(const QString &path, qint64 size, qint64 limit)
{
    return QStringLiteral("字典 JSON 太大：%1（%2 字节，上限 %3 字节）")
        .arg(path)
        .arg(size)
        .arg(limit);
}

inline QString dictionaryExportEmpty()
{
    return QStringLiteral("当前没有字典可导出：先打开 ELF 或字典 JSON");
}

inline QString dictionaryExportFailed(const QString &path)
{
    return QStringLiteral("无法写入字典 JSON：%1").arg(path);
}

inline QString dictionaryExported(const QString &path, int count)
{
    return QStringLiteral("已导出 %1 条字典到 %2").arg(count).arg(path);
}

inline QString streamPathRequired()
{
    return QStringLiteral("流文件路径不能为空");
}

inline QString fileNotFound(const QString &path)
{
    return QStringLiteral("找不到文件：%1").arg(path);
}

inline QString notAFile(const QString &path)
{
    return QStringLiteral("不是普通文件（可能是目录）：%1").arg(path);
}

inline QString streamEmpty(const QString &path)
{
    return QStringLiteral("流文件是空的：%1").arg(path);
}

inline QString streamTooLarge(const QString &path, qint64 size, qint64 limit)
{
    return QStringLiteral("流文件太大：%1（%2 字节，上限 %3 字节）")
        .arg(path)
        .arg(size)
        .arg(limit);
}

inline QString streamUnreadable(const QString &path)
{
    return QStringLiteral("无法读取流文件：%1").arg(path);
}

inline QString configInvalid(const QString &reason)
{
    return QStringLiteral("协议配置无效：%1").arg(reason);
}

inline QString filterTextTooLong(qint64 length, qint64 limit)
{
    return QStringLiteral("筛选文字太长：%1 个字符（上限 %2）").arg(length).arg(limit);
}

inline QString filterSeverityUnknown(int severity)
{
    return QStringLiteral("不认识的严重级别筛选值：%1").arg(severity);
}

inline QString serviceClosed()
{
    return QStringLiteral("QuickLog 服务已关闭");
}

inline QString exportPathRequired()
{
    return QStringLiteral("导出路径不能为空");
}

inline QString workerBusy(double waitedSeconds)
{
    return QStringLiteral("退出时 QuickLog 线程未在 %1 秒内结束，已放弃等待").arg(waitedSeconds);
}

inline QString workerFailed(const QString &reason)
{
    return QStringLiteral("QuickLog 解码失败：%1").arg(reason);
}

inline QString noDictionaryPort()
{
    return QStringLiteral("没有字典加载器");
}

inline QString noFilePort()
{
    return QStringLiteral("没有文件读取器");
}

inline QString recordsTruncated(int kept, int total)
{
    return QStringLiteral("只保留前 %1 条记录（共解码 %2 条），筛选只作用于保留的记录")
        .arg(kept)
        .arg(total);
}

inline QString truncatedTail(quint64 bytes)
{
    return QStringLiteral("流结尾有 %1 字节未成帧（可能被截断）").arg(bytes);
}

} // namespace messages
} // namespace egt::qlog
