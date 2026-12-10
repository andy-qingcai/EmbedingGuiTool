#include "tools/autotest/application/Dtos.h"

namespace egt::autotest {

QString runStateText(RunState state)
{
    switch (state) {
    case RunState::Idle:
        return QStringLiteral("空闲");
    case RunState::Running:
        return QStringLiteral("正在运行…");
    case RunState::Stopping:
        return QStringLiteral("正在停止…");
    case RunState::Finished:
        return QStringLiteral("已完成");
    case RunState::Stopped:
        return QStringLiteral("已停止");
    case RunState::Error:
        return QStringLiteral("出错");
    }
    return QStringLiteral("空闲");
}

QString serialDirectionText(SerialDirection direction)
{
    switch (direction) {
    case SerialDirection::Tx:
        return QStringLiteral("TX");
    case SerialDirection::Rx:
        return QStringLiteral("RX");
    case SerialDirection::Sys:
        return QStringLiteral("SYS");
    }
    return QStringLiteral("SYS");
}

} // namespace egt::autotest
