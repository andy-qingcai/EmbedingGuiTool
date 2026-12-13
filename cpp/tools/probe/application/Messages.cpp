#include "tools/probe/application/Messages.h"

namespace egt::probe::messages {

namespace {

QString shortText(QString text, int limit = 400)
{
    text = text.simplified();
    if (text.size() > limit) {
        text.truncate(limit);
        text += QStringLiteral("…");
    }
    return text;
}

} // namespace

QString serverStarting(ProbeBackend backend, const ProbeCommand &command)
{
    return QStringLiteral("正在启动 %1 GDB Server：%2")
        .arg(backendDisplayName(backend), command.displayText());
}

QString serverStarted(const QString &logPath)
{
    return QStringLiteral("GDB Server 已启动，日志：%1").arg(logPath);
}

QString serverStopping()
{
    return QStringLiteral("正在停止 GDB Server…");
}

QString serverStopped(int exitCode)
{
    return QStringLiteral("GDB Server 已停止（退出码 %1）。").arg(exitCode);
}

QString serverExitedUnexpectedly(int exitCode, const QString &summary)
{
    const QString detail = summary.isEmpty() ? QStringLiteral("无输出摘要") : shortText(summary);
    return QStringLiteral("GDB Server 异常退出（退出码 %1）：%2").arg(exitCode).arg(detail);
}

QString flashStarting(const ProbeCommand &command)
{
    return QStringLiteral("正在烧录/校验：%1").arg(command.displayText());
}

QString flashSucceeded(const QString &logPath)
{
    return QStringLiteral("烧录/校验完成，日志：%1").arg(logPath);
}

QString flashFailed(int exitCode, const QString &summary)
{
    const QString detail = summary.isEmpty() ? QStringLiteral("无输出摘要") : shortText(summary);
    return QStringLiteral("烧录/校验失败（退出码 %1）：%2").arg(exitCode).arg(detail);
}

QString flashFailedToStart(const QString &reason)
{
    return QStringLiteral("烧录进程启动失败：%1").arg(shortText(reason));
}

QString serviceClosed()
{
    return QStringLiteral("调试探针服务已关闭。");
}

QString serverAlreadyRunning()
{
    return QStringLiteral("GDB Server 已在运行，请先停止。");
}

QString serverNotRunning()
{
    return QStringLiteral("GDB Server 未运行。");
}

QString flashAlreadyRunning()
{
    return QStringLiteral("烧录已在进行中，请等待完成。");
}

QString stopServerBeforeFlash()
{
    return QStringLiteral("请先停止 GDB Server 再烧录：同一个探针不能被两个进程同时占用。");
}

} // namespace egt::probe::messages
