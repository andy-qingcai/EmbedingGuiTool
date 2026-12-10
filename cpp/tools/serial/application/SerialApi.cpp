#include "tools/serial/application/SerialApi.h"

namespace egt::serial {

QString sessionStateText(SessionState state)
{
    switch (state) {
    case SessionState::Opening:
        return QStringLiteral("打开中");
    case SessionState::Open:
        return QStringLiteral("已打开");
    case SessionState::Closing:
        return QStringLiteral("关闭中");
    case SessionState::Closed:
        return QStringLiteral("已关闭");
    case SessionState::Error:
        return QStringLiteral("错误");
    }
    return QStringLiteral("未知");
}

} // namespace egt::serial
