#include "tools/socket/domain/mode.h"

namespace egt::socket {

QString netModeLabel(NetMode mode)
{
    switch (mode) {
    case NetMode::TcpClient:
        return QStringLiteral("TCP 客户端");
    case NetMode::TcpServer:
        return QStringLiteral("TCP 服务端");
    case NetMode::Udp:
        return QStringLiteral("UDP");
    }
    return {};
}

QString netModeActionLabel(NetMode mode)
{
    switch (mode) {
    case NetMode::TcpClient:
        return QStringLiteral("连接");
    case NetMode::TcpServer:
        return QStringLiteral("开始监听");
    case NetMode::Udp:
        return QStringLiteral("绑定");
    }
    return {};
}

bool netModeIsServer(NetMode mode)
{
    return mode == NetMode::TcpServer;
}

bool netModeBinds(NetMode mode)
{
    return mode != NetMode::TcpClient;
}

} // namespace egt::socket
