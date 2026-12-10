#include "tools/socket/application/messages.h"

namespace egt::socket::messages {

QString endpointRequired()
{
    return QStringLiteral("请先填写地址和端口");
}

QString emptyPayload()
{
    return QStringLiteral("发送内容为空");
}

QString alreadyActive(const std::optional<NetMode> &mode, const std::optional<Endpoint> &endpoint)
{
    if (!mode || !endpoint) {
        return QStringLiteral("已有连接在使用，请先断开");
    }
    return QStringLiteral("已有 %1 在使用（%2），请先断开")
        .arg(netModeLabel(*mode), endpoint->toString());
}

QString notConnected()
{
    return QStringLiteral("尚未连接（或正在监听），现在不能发送");
}

QString queueFull(int limit)
{
    return QStringLiteral("命令队列已满（%1 条），请稍后再试").arg(limit);
}

QString listenLoopbackOnly(const QString &host)
{
    return QStringLiteral(
               "服务端监听只允许本机回环地址（127.0.0.1 / localhost / ::1），"
               "收到 '%1'；要调试外部设备请改用 TCP 客户端")
        .arg(host);
}

QString bindLoopbackOnly(const QString &host)
{
    return QStringLiteral("UDP 绑定只允许本机回环地址（127.0.0.1 / localhost / ::1），收到 '%1'")
        .arg(host);
}

QString connected(const Endpoint &endpoint)
{
    return QStringLiteral("已连接 %1").arg(endpoint.toString());
}

QString listening(const Endpoint &endpoint)
{
    return QStringLiteral("正在监听 %1，等待客户端连接").arg(endpoint.toString());
}

QString bound(const Endpoint &endpoint)
{
    return QStringLiteral("已绑定 UDP %1，收到对端数据后即可回复").arg(endpoint.toString());
}

QString disconnected()
{
    return QStringLiteral("已断开");
}

QString openFailed(NetMode mode, const Endpoint &endpoint, const QString &reason)
{
    return QStringLiteral("%1 %2 打开失败：%3")
        .arg(netModeLabel(mode), endpoint.toString(), reason);
}

QString acceptFailed(const QString &reason)
{
    return QStringLiteral("接受客户端连接失败：%1").arg(reason);
}

QString receiveFailed(const QString &reason)
{
    return QStringLiteral("接收失败：%1").arg(reason);
}

QString sendFailed(const QString &reason)
{
    return QStringLiteral("发送失败：%1").arg(reason);
}

QString peerConnected(const QString &peer)
{
    return QStringLiteral("客户端已连接：%1").arg(peer);
}

QString peerLeft(const QString &peer)
{
    return QStringLiteral("客户端已断开：%1，继续监听").arg(peer);
}

QString peerLeftWithRemaining(const QString &peer, int remaining)
{
    return QStringLiteral("客户端已断开：%1，当前 %2 个客户端保持连接").arg(peer).arg(remaining);
}

QString closedByPeer(const QString &peer)
{
    return QStringLiteral("对端已关闭连接：%1").arg(peer);
}

QString serviceClosed()
{
    return QStringLiteral("网络调试服务已关闭");
}

} // namespace egt::socket::messages
