#include "tools/socket/domain/state.h"

namespace egt::socket {

QString netStateLabel(NetState state)
{
    switch (state) {
    case NetState::Idle:
        return QStringLiteral("未连接");
    case NetState::Connecting:
        return QStringLiteral("连接中…");
    case NetState::Listening:
        return QStringLiteral("监听中");
    case NetState::Connected:
        return QStringLiteral("已连接");
    }
    return {};
}

bool netStateIsActive(NetState state)
{
    return state != NetState::Idle;
}

bool netStateCanSend(NetState state)
{
    return state == NetState::Connected;
}

} // namespace egt::socket
