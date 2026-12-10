# 插件开发指南（给工具作者）

> 平台认识你，只需要两样东西：一张**身份卡**（`ToolDescriptor`）和一个
> **入口**（`ToolModule`）。其余一切——停靠、菜单、日志、布局、设置——外壳都替你做好。
> 相关：[平台设计](platform.md) · [架构总览](architecture.md) · 契约源码
> [`src/egt/platform/presentation/api.py`](../src/egt/platform/presentation/api.py)

## 1. 插件是什么

一个插件 = 一个**工具模块**（`ToolModule` 的实例或 duck-typed 等价物）：

* `descriptor`：`ToolDescriptor(id, name, version, description)`。`id` 是机器
  身份（小写字母开头，仅 `[a-z0-9._-]`），用于注册表、面板 id、布局与设置
  key——**永不本地化**；`name` 是用户看到的显示名。
* `activate(host)`：用户打开工具时被调用。在**GUI 线程**上运行；你在里面把
  面板加进壳（`host.add_pane(...)`）。激活结束时一个面板都没有视为缺陷：
  外壳会立即反激活你并报错。
* `deactivate()`：最后一个面板被关闭、或应用退出时被调用。之后 `activate`
  传给你的 `ToolHost` **作废**；下次激活会拿到一个全新的 host。

不必继承 ABC：外壳对插件做 duck-typing 校验（可调用的 `activate` + 合法的
`descriptor`），任何满足形状的对象都能注册。

## 2. 生命周期时序

```mermaid
sequenceDiagram
    autonumber
    participant S as 外壳（组合根 / MainWindow）
    participant T as 你的 ToolModule
    participant H as ToolHost（每次激活一个新的）

    Note over S,T: 启动期：发现 + 注册（见 §5）
    S->>S: registry.register(module)
    Note over S,T: 用户打开工具
    S->>T: activate(host)
    T->>H: add_pane(PaneSpec(widget, title, pane_id="crc.main", area, closable))
    H-->>T: PaneHandle
    T-->>S: activate 返回
    Note over S,T: 用户点面板 X / remove_pane / handle.close()
    S->>T: on_pane_closed(pane_id) 回调（订阅过的）
    S->>T: deactivate()  ←（最后一块面板关闭时）
    Note over T,H: host 作废；再次激活拿到新 host
```

## 3. ToolHost 能力表

`activate` 拿到的 `host`（GUI 线程专用）能做的一切：

| 能力 | 签名 | 说明 |
| --- | --- | --- |
| 面板 id | `host.tool_id: str` | 你的工具 id（= descriptor.id） |
| 加面板 | `add_pane(spec: PaneSpec) -> PaneHandle` | widget 归壳层所有；重复 `pane_id` → `ValueError` |
| 关面板 | `remove_pane(pane_id)` | 只能关自己的；不存在/别人的 → `KeyError`。语义与用户点 X 完全一致 |
| 找面板 | `focus_pane(pane_id) -> bool` | show/raise/activate；返回是否存在 |
| 查面板 | `has_pane(pane_id) -> bool` | 只统计**自己的**活面板 |
| 关闭通知 | `on_pane_closed(cb) -> unsubscribe` | `cb(pane_id)`；用户关、`remove_pane`、壳层拆都触发 |
| 状态栏 | `show_status_message(msg, timeout_ms=0)` | 0 = 保持到被替换 |
| 报错 | `report_error(msg, detail="")` | 非致命：状态栏 + 日志面板，不打断用户 |
| 设置 | `host.settings: SettingsService` | 见 §6 的 key 约定 |
| 事件 | `host.event_bus: EventBus` | 工具间解耦通信（同步分发） |
| 落盘 | `host.workspace_dir: Path` | 见 §7 的目录约定 |
| 服务 | `get_service(key) -> object \| None` | 查别的上下文发布的应用服务（串口工作室等按 well-known key 发布） |

`PaneSpec(widget, title, pane_id, area=LEFT, closable=True, placement=TAB)`：
`title` 是页签标题（可以中文）；`closable=False` 的页签不显示 ×；
`area` 决定落点——`LEFT` 进活动栏旁的侧栏，`BOTTOM` 进底部面板，
`TOP`/`RIGHT` 进中间编辑器；`placement` 决定编辑器里的位置——`TAB`（默认）
进主页签组，`SPLIT` 在次区域**新开一列**（串口会话与网络连接用它，每个面板都
保持可见、可并排）。工具不需要知道 QDockWidget / 具体布局控件。

## 4. 面板 id 约定

```
pane_id = "<tool_id>.<name>"
```

* `<name>` 在你的工具内唯一即可，例如 `crc.main`、`serial.session1`、
  `serial.session2`。
* `pane_id` 是页签的稳定身份（保存在 widget 属性里，用于关闭/聚焦/布局恢复）；
  **激活后不要改它**。
* 需要多个同类面板（多个串口会话、多个网络连接）就在 `<name>` 上编号；
  `PaneSpec.placement` 决定进主页签组（`TAB`）还是各占一个编辑器列（`SPLIT`），
  用户可以拖拽页签调整同一组内的顺序。

## 5. 两种注册方式

**方式 A：入口点（自足工具）**——不需要注入应用服务的工具，在
`pyproject.toml` 声明：

```toml
[project.entry-points."egt.tools"]
crc = "egt.plugins.crc.module:CrcToolModule"
```

`importlib.metadata` 会加载该目标：可以是**类**（无参构造）或**零参工厂函数**。
加载失败（模块缺失、构造抛异常、不是合法工具模块）只产生一条发现 issue 并
出现在日志面板，不影响其它工具——但你的工具就没了，启动后先查日志。

**方式 B：组合根显式注册（需要注入应用服务的工具）**——比如串口工作室需要
传输/采集接线。在 `egt.app` 的组合根里构造模块、注入服务，然后
`registry.register(module)`（可连同 `CompositeDiscovery` 的结果一起注册）。
重复 id → `DuplicateToolError`。

## 6. 设置 key 约定

所有你写进 `host.settings` 的 key 必须以 `<tool_id>.` 前缀开头：
`crc.last_model`、`serial.last_baudrate`。设置是扁平的点分 key 文档，改变更
即时落盘（原子写）并支持 `subscribe(key, listener)` 订阅。

## 7. 线程铁律与落盘约定

**线程铁律**：`activate` / `deactivate` / `ToolHost` 全部**只准在 GUI 线程用**。
你自己的工作线程（读串口、算校验、采集）产生的数据，必须经**信号桥接**回 GUI
线程再动任何 widget：

```python
class Worker(QtCore.QObject):
    data_ready = QtCore.pyqtSignal(bytes)   # 工作线程 emit，GUI 线程收

# Qt 自动用排队连接跨线程投递；GUI 线程里 connect，绝不直接改 widget
worker.data_ready.connect(self._on_data)
```

高频数据流（串口记录）不要走 `event_bus`（它要求 handler 快速返回），用工具
上下文自己的流端口 + 有界队列。

**落盘约定**：采样数据一律落盘，目录用共享内核现成的帮助函数：

```python
from egt.shared.paths import run_sessions_dir

out_dir = run_sessions_dir(host.workspace_dir, host.tool_id)   # <workspace>/sessions/<tool>_<YYYYmmdd_HHMMSS>
out_dir.mkdir(parents=True, exist_ok=True)
```

`workspace_dir` 由组合根解析（`EGT_WORKSPACE` > 可写 cwd > `~/egt_workspace`），
状态栏永久标签上能看到当前值。

## 8. 最小完整示例

一个自足工具（入口点注册），单个编辑器页签 + 关闭通知 + 设置：

```python
# src/egt/plugins/hello/module.py
from __future__ import annotations

from PyQt6.QtWidgets import QLabel

from egt.platform.domain.tools import ToolDescriptor
from egt.platform.presentation.api import PaneArea, PaneSpec, ToolHost, ToolModule

_DESCRIPTOR = ToolDescriptor(id="hello", name="你好", version="0.1.0")


class HelloWidget(QLabel):
    def __init__(self, host: ToolHost) -> None:
        super().__init__("你好，EGT！")
        host.show_status_message("hello 工具已激活")


class HelloToolModule(ToolModule):
    """最小示例：一块面板，激活即显示，最后一次关闭即反激活。"""

    def __init__(self) -> None:          # 入口点要求：无参构造
        self._host: ToolHost | None = None

    @property
    def descriptor(self) -> ToolDescriptor:
        return _DESCRIPTOR

    def activate(self, host: ToolHost) -> None:
        self._host = host
        self._unsubscribe = host.on_pane_closed(
            lambda pane_id: host.show_status_message(f"面板 {pane_id} 已关闭")
        )
        host.add_pane(
            PaneSpec(
                widget=HelloWidget(host),
                title="你好",
                pane_id="hello.main",       # <tool_id>.<name>
                area=PaneArea.RIGHT,
            )
        )

    def deactivate(self) -> None:        # 幂等；面板通常已由壳层拆除
        self._host = None

# pyproject.toml：
# [project.entry-points."egt.tools"]
# hello = "egt.plugins.hello.module:HelloToolModule"
```

## 9. 调试方法

1. **日志面板**（底部停靠，「视图 → 调试日志」打开 DEBUG 级）：你的
   `logging.getLogger(__name__)` 输出会直接出现在面板里，跨线程安全。
2. **发现失败**：入口点装不上时，`EntryPointDiscovery` 把每个失败候选记成
   WARNING issue（名字 + 原因 + 异常），同样出现在日志面板。典型原因：
   包没重装（entry point 未注册）、模块 import 抛异常、构造函数要求参数。
3. **激活失败**：`activate` 抛异常或零面板 → 状态栏「错误：工具 <id> 出错」
   + 日志面板详细原因；壳层不崩，其它工具照常。
4. 单元测试参考：`tests/gui/platform/fake_tool.py` 是一个现成的 duck-typed
   测试替身。

## 10. 参考实现

内置 CRC 计算插件是最小真实样例：[`src/egt/plugins/crc/`](../src/egt/plugins/crc/)——

* `presentation/module.py`：`CrcToolModule`，无参构造、一块面板
  （`pane_id="crc.main"`）、幂等 `deactivate`，是入口点注册的范本；
* `domain/crc.py`：纯 Python 的 CRC 模型与计算（无 Qt、无 I/O）——领域层
  与表示层分家的样例；
* `pyproject.toml` 的 `[project.entry-points."egt.tools"] crc = ...` 声明，
  配合 `module.py` 薄 shim 保持 import 路径稳定。

### 消费另一个工具发布的服务：参考实现是绘图工具

内置的绘图工具（[`src/egt/tools/plot/`](../src/egt/tools/plot/)）是"一个工具读取另一个工具的数据"的范本，
热图工具（[`src/egt/tools/heatmap/`](../src/egt/tools/heatmap/)）是同一模式的第二个实例（细节见
[plot-infrastructure.md](plot-infrastructure.md) 与 [heatmap-infrastructure.md](heatmap-infrastructure.md)）：

* **只认发布语言**。它要读串口会话，于是使用串口工具**发布**的适配器
  （`egt.tools.serial.application.serial_source.SerialFacadeSource`）：把 `SerialToolApi` 适配成共享的
  `SerialSourcePort`，绘图只给它加上自己的名字。适配器只 import 串口工具的 `application`
  与 `domain`，从不进对方的 `infrastructure` / `presentation`——`tests/architecture/test_layering.py::test_context_boundaries`
  在真实代码上强制这条边界，`::test_rule_examples` 里有它的正反例。
* **不占有对方的硬件**。绘图工具"自己开串口"也只是调用 `SerialToolApi.open_session`，端口自始至终归串口服务；
  会话照常出现在串口工具的会话表里。换成别的工具也是同一条原则：要动硬件，走拥有它的那个工具的用例门面。
* **由组合根注入**。`PlotService` 需要一个已经建好的串口门面，所以绘图模块在 `egt/app/bootstrap.py` 里显式构造并
  注册（方式 B），不走 entry point（方式 A）。运行期也可以用 `host.get_service("egt.serial.api")`
  拿到同一个对象。
* **回调在别人的线程上**。串口服务在它自己的会话工作线程上同步调用监听器。订阅方必须"入队即返回"：
  绘图的 `PlotRuntime.on_chunks` 只把字节放进有界队列，解析在自己的线程上做。
* **测试用共享的替身**。`tests/support/fake_serial_api.py` 是串口门面的替身，串口工具与绘图工具的测试共用一份。
* **关机顺序跟着依赖走**。读别人服务的那一方先停（`AppServices.shutdown()`：绘图 → 热图 → 串口 → PPK2），
  否则它想在退出前关掉自己开的会话时，串口服务已经没了。
