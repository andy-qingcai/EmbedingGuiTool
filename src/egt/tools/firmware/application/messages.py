"""Chinese user-facing messages of the firmware application layer."""

from __future__ import annotations


def path_not_text(value: object) -> str:
    return f"文件路径必须是字符串，收到 {type(value).__name__}"


def path_required() -> str:
    return "请先选择要分析的文件"


def service_closed() -> str:
    return "固件分析服务已关闭"


def load_failed(path: str, detail: str) -> str:
    return f"读取 {path} 失败：{detail}"


def baseline_needs_current() -> str:
    return "请先加载当前固件，再选择基线"


def baseline_path_required() -> str:
    return "请选择基线文件"


def baseline_kind_mismatch(path: str, current: str, baseline: str) -> str:
    return (
        f"基线 {path} 的类型与当前固件不一致：当前是 {current}，基线看起来是 {baseline}；"
        "请选择同一类型的文件"
    )


def compare_failed(path: str, detail: str) -> str:
    return f"对比基线 {path} 失败：{detail}"
