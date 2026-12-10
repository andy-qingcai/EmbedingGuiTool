#include "tools/autotest/application/Messages.h"

namespace egt::autotest::messages {

QString noSource()
{
    return QStringLiteral("请先选择一条串口会话（或打开串口）");
}

QString sourceNotOpen(const QString &label)
{
    return QStringLiteral("串口会话「%1」不是打开状态").arg(label);
}

QString alreadyRunning()
{
    return QStringLiteral("产测正在运行，请先停止");
}

QString notRunning()
{
    return QStringLiteral("当前没有正在运行的产测");
}

QString openFailed(const QString &endpoint, const QString &reason)
{
    return QStringLiteral("打开串口 %1 失败：%2").arg(endpoint, reason);
}

QString closeFailed(const QString &reason)
{
    return QStringLiteral("关闭串口失败：%1").arg(reason);
}

QString sendFailed(const QString &step, const QString &reason)
{
    return QStringLiteral("步骤「%1」发送失败：%2").arg(step, reason);
}

QString reportFailed(const QString &reason)
{
    return QStringLiteral("产测报告写入失败：%1").arg(reason);
}

QString responseTooLarge(const QString &step)
{
    return QStringLiteral("步骤「%1」的回复超过 1 MiB，已截断匹配").arg(step);
}

QString finished(int passed, int failed, int skipped)
{
    return QStringLiteral("产测结束：通过 %1，失败 %2，跳过 %3")
        .arg(passed)
        .arg(failed)
        .arg(skipped);
}

QString stopped(int passed, int failed, int skipped)
{
    return QStringLiteral("产测已停止：通过 %1，失败 %2，跳过 %3")
        .arg(passed)
        .arg(failed)
        .arg(skipped);
}

} // namespace egt::autotest::messages
