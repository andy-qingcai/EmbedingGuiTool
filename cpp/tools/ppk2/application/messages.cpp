#include "tools/ppk2/application/messages.h"

namespace egt::ppk2::application::messages {

QString openFailed(const QString &port, const QString &reason)
{
    return QStringLiteral("打开失败：%1（%2）").arg(port, reason);
}

QString commandFailed(const QString &action, const QString &reason)
{
    return QStringLiteral("%1失败：%2").arg(action, reason);
}

QString readFailed(const QString &reason)
{
    return QStringLiteral("读取采样流失败：%1").arg(reason);
}

QString deviceLost(const QString &reason)
{
    return QStringLiteral("设备已断开：%1").arg(reason);
}

QString internalError(const QString &reason)
{
    return QStringLiteral("内部错误：%1").arg(reason);
}

QString captureFailed(const QString &reason)
{
    return QStringLiteral("落盘失败，已自动停止落盘（测量继续）：%1").arg(reason);
}

QString captureStartFailed(const QString &reason)
{
    return QStringLiteral("落盘创建失败，测量未开始：%1").arg(reason);
}

QString serviceClosed()
{
    return QStringLiteral("PPK2 服务已关闭，无法再执行该操作");
}

QString connectWrongState(const QString &state)
{
    return QStringLiteral("当前状态为 %1，无法连接（仅断开或错误状态可连接）").arg(state);
}

QString configWrongState(const QString &action, const QString &state)
{
    return QStringLiteral("设备未连接，无法%1（当前状态：%2，需先连接）").arg(action, state);
}

QString vddWrongState(const QString &state)
{
    return QStringLiteral("当前状态为 %1，无法修改 VDD（需已连接或测量中）").arg(state);
}

QString stopWrongState()
{
    return QStringLiteral("当前没有进行中的测量，无法停止");
}

QString modeRequired()
{
    return QStringLiteral("未设置测量模式：请先选择电流表 (AMPERE) 或源表 (SOURCE)");
}

QString sourceVoltageRequired()
{
    return QStringLiteral("SOURCE 模式需先设置输出电压（800-5000 mV）");
}

QString dutPowerNeedsConfirmation()
{
    return QStringLiteral(
        "DUT 上电属硬件供电操作：需要 confirmed=true（界面应先向用户确认端口与电压）");
}

QString powerOffUnconfirmed(const QString &reason)
{
    return QStringLiteral("断电命令未能送达 PPK2（%1）；被测设备可能仍带电，请重新连接后断电")
        .arg(reason);
}

QString sourceVoltageNeedsConfirmation(int millivolts)
{
    return QStringLiteral("DUT 已上电，带电修改输出电压到 %1 mV："
                          "需要 confirmed=true（界面应先向用户确认）")
        .arg(millivolts);
}

QString resistorRangeInvalid(int range)
{
    return QStringLiteral("量程取值非法：%1（应为 None 或 0-4）").arg(range);
}

QString discoverTimeout()
{
    return QStringLiteral("设备发现超时：工作线程未在时限内应答");
}

QString discoverFailed(const QString &reason)
{
    return QStringLiteral("设备发现失败：%1").arg(reason);
}

QString discoverWhileMeasuring()
{
    return QStringLiteral(
        "测量进行中，无法刷新设备列表：设备发现会占用采样线程（请先停止测量再刷新）");
}

QString captureUnavailable()
{
    return QStringLiteral("落盘不可用：未配置存储后端，无法开始测量");
}

QString shutdownCaptureUnfinished(double waitedS)
{
    return QStringLiteral("退出时采集未完结（已等待 %1 秒）。进程退出后中转文件（.ppk2spool）"
                          "仍保留在 sessions/ppk2_* 目录下：样本还在（定长记录，格式见文档），"
                          "但没有生成 npz，原型也没有提供恢复命令")
        .arg(waitedS);
}

QString shutdownWorkerBusy(double waitedS)
{
    return QStringLiteral("PPK2 工作线程在 %1 秒内未结束；它将随进程退出，设备可能仍处于连接状态")
        .arg(waitedS);
}

} // namespace egt::ppk2::application::messages
