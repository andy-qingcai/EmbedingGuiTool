"""User-visible Chinese sentences of the RTT application layer.

Everything the service puts into ``snapshot().error`` or sends as an
``RttLogEvent`` is built here, so the presentation layer never composes
protocol-level text of its own.
"""

from __future__ import annotations


def connecting(host: str, port: int) -> str:
    return f"正在连接 GDB Server {host}:{port}…"


def connected(host: str, port: int) -> str:
    return f"已连接 GDB Server {host}:{port}"


def connect_failed(host: str, port: int, reason: str) -> str:
    return f"连接 GDB Server {host}:{port} 失败：{reason}"


def disconnected() -> str:
    return "已断开 GDB Server"


def scanning(start: int, size: int) -> str:
    return f"正在扫描内存 {start:#x}..{start + size:#x}（{size} 字节）…"


def scan_found(address: int, up: int, down: int) -> str:
    return f"找到 RTT 控制块 {address:#x}：{up} 个 up 通道，{down} 个 down 通道"


def scan_signature_missing(start: int, size: int) -> str:
    return (
        f"在 {start:#x}..{start + size:#x} 里没有找到 \"SEGGER RTT\" 签名："
        "确认固件已启用 RTT，并调整扫描起始地址 / 大小"
    )


def scan_layout_failed(reason: str) -> str:
    return f"找到了 RTT 签名，但控制块无法解析：{reason}"


def scan_read_failed(start: int, size: int, reason: str) -> str:
    return f"读取待扫描内存 {start:#x}..{start + size:#x} 失败：{reason}"


def not_connected() -> str:
    return "还没有连接 GDB Server"


def not_scanned() -> str:
    return "还没有扫描到 RTT 控制块（先点「扫描」）"


def no_down_channel(index: int) -> str:
    return f"没有 down 通道 {index}：控制块里没有这个通道"


def streaming_started(count: int) -> str:
    return f"开始接收：轮询 {count} 个 up 通道"


def streaming_stopped() -> str:
    return "已停止接收"


def write_partial(channel: int, written: int, requested: int) -> str:
    return (
        f"down 通道 {channel} 空间不足：只写入 {written}/{requested} 字节"
        "（目标端尚未读取，稍后再发）"
    )


def write_failed(channel: int, reason: str) -> str:
    return f"写 down 通道 {channel} 失败：{reason}"


def poll_failed(reason: str) -> str:
    return f"读取 up 通道失败，接收已停止：{reason}（不会自动重连）"


def internal_error(reason: str) -> str:
    return f"RTT 工作线程内部的错误：{reason}"


def worker_busy(waited_s: float) -> str:
    return f"退出时 RTT 线程未在 {waited_s:g} 秒内结束，已放弃等待"


def disconnect_busy(waited_s: float) -> str:
    return f"断开 GDB Server 超时（{waited_s:g} 秒）：工作线程没有响应"


def service_closed() -> str:
    return "RTT 服务已关闭"
