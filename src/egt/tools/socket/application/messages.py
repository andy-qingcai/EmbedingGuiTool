"""User-facing sentences of the socket tool (Chinese; the pane shows them)."""

from __future__ import annotations

from egt.tools.socket.domain.endpoint import Endpoint
from egt.tools.socket.domain.mode import NetMode


def endpoint_required() -> str:
    return "请先填写地址和端口"


def endpoint_not_an_endpoint(value: object) -> str:
    return f"地址参数必须是 Endpoint（host/port），收到 {type(value).__name__}"


def payload_not_bytes(value: object) -> str:
    return f"发送内容必须是字节，收到 {type(value).__name__}"


def empty_payload() -> str:
    return "发送内容为空"


def already_active(mode: NetMode | None, endpoint: Endpoint | None) -> str:
    if mode is None or endpoint is None:
        return "已有连接在使用，请先断开"
    return f"已有 {mode.label} 在使用（{endpoint}），请先断开"


def not_connected() -> str:
    return "尚未连接（或正在监听），现在不能发送"


def queue_full(limit: int) -> str:
    return f"命令队列已满（{limit} 条），请稍后再试"


def listen_loopback_only(host: str) -> str:
    return (
        "服务端监听只允许本机回环地址（127.0.0.1 / localhost / ::1），"
        f"收到 {host!r}；要调试外部设备请改用 TCP 客户端"
    )


def bind_loopback_only(host: str) -> str:
    return (
        "UDP 绑定只允许本机回环地址（127.0.0.1 / localhost / ::1），"
        f"收到 {host!r}"
    )


def connected(endpoint: Endpoint) -> str:
    return f"已连接 {endpoint}"


def listening(endpoint: Endpoint) -> str:
    return f"正在监听 {endpoint}，等待客户端连接"


def bound(endpoint: Endpoint) -> str:
    return f"已绑定 UDP {endpoint}，收到对端数据后即可回复"


def disconnected() -> str:
    return "已断开"


def open_failed(mode: NetMode, endpoint: Endpoint, reason: str) -> str:
    return f"{mode.label} {endpoint} 打开失败：{reason}"


def accept_failed(reason: str) -> str:
    return f"接受客户端连接失败：{reason}"


def receive_failed(reason: str) -> str:
    return f"接收失败：{reason}"


def send_failed(reason: str) -> str:
    return f"发送失败：{reason}"


def peer_connected(peer: str) -> str:
    return f"客户端已连接：{peer}"


def peer_left(peer: str) -> str:
    return f"客户端已断开：{peer}，继续监听"


def closed_by_peer(peer: str) -> str:
    return f"对端已关闭连接：{peer}"


def service_closed() -> str:
    return "网络调试服务已关闭"
