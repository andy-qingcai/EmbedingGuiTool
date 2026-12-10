"""Chinese user-facing messages of the automation context."""

from __future__ import annotations


def no_source() -> str:
    return "请先选择一条串口会话（或打开串口）"


def source_not_open(label: str) -> str:
    return f"串口会话「{label}」不是打开状态"


def already_running() -> str:
    return "产测正在运行，请先停止"


def not_running() -> str:
    return "当前没有正在运行的产测"


def open_failed(endpoint: str, reason: str) -> str:
    return f"打开串口 {endpoint} 失败：{reason}"


def close_failed(reason: str) -> str:
    return f"关闭串口失败：{reason}"


def send_failed(step: str, reason: str) -> str:
    return f"步骤「{step}」发送失败：{reason}"


def report_failed(reason: str) -> str:
    return f"产测报告写入失败：{reason}"


def response_too_large(step: str) -> str:
    return f"步骤「{step}」的回复超过 1 MiB，已截断匹配"


def finished(passed: int, failed: int, skipped: int) -> str:
    return f"产测结束：通过 {passed}，失败 {failed}，跳过 {skipped}"


def stopped(passed: int, failed: int, skipped: int) -> str:
    return f"产测已停止：通过 {passed}，失败 {failed}，跳过 {skipped}"
