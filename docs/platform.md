# 平台上下文（egt.platform）设计与壳内架构

> 平台是工作台的"外壳"：它知道**有工具存在**，永远不知道**工具做什么**。
> 相关：[架构总览](architecture.md) · [限界上下文地图](ddd/01-context-map.md) · [插件开发指南](plugins.md)

## 1. 在限界上下文图中的位置

平台上下文 `egt.platform` 是**工具无关**的通用工作台。它与工具之间只通过
**插件契约**（`egt.platform.presentation.api`：`ToolModule` / `ToolHost` /
`PaneSpec` / `PaneHandle`）单向连接——平台定义契约，工具实现契约。平台内部
**禁止** `import egt.tools.*`、`egt.plugins.*`、`egt.app.*`；架构测试
（`tests/architecture/`）会把违规的 import 拒绝掉。

```
egt.app（组合根，唯一知道所有上下文的地方）
   │ 组装：注册表 + 设置 + 事件总线 + 工作目录 → MainWindow
   ▼
egt.platform（本文：注册 / 发现 / 激活 / VS Code 式工作台 / 日志 / 布局）
   │ 插件契约（唯一依赖方向）
   ▼
egt.tools.* / egt.plugins.*（工具，各自独立的限界上下文）
```

## 2. 四层职责

每个限界上下文严格分四层，平台也不例外：

| 层 | 模块 | 职责 | 禁止 |
| --- | --- | --- | --- |
| **domain** | `domain/tools.py` | `ToolDescriptor`：工具的身份卡（id/名称/版本），id 是稳定的机器标识（`^[a-z][a-z0-9._-]{0,63}$`），永不本地化 | 依赖任何外层 |
| **application** | `application/registry.py`、`discovery.py`、`activator.py`、`settings.py`、`ports.py` | 工具注册表、插件发现、**激活生命周期状态机**（纯 Python，可无 Qt 测试）、设置服务 | Qt、具体存储 |
| **infrastructure** | `infrastructure/json_store.py` | `KeyValueStore` 端口的 JSON 文件适配器（原子写：临时文件 + replace） | 被应用层 import |
| **presentation** | `presentation/api.py`（契约）、`shell.py` → `main_window.py`、`host_adapter.py`、`log_panel.py` | QMainWindow 壳、活动栏/侧栏/编辑器页签、日志面板、`ToolHost` 适配器、布局持久化 | —— **Qt 只允许出现在这一层** |

组合根（`egt.app`，别人实现）按固定签名构造 `MainWindow(registry, settings,
event_bus, *, workspace_dir, services=None, parent=None)`，随后可显式调用
`restore_layout()`。

## 3. 核心对象

### 3.1 ToolRegistry（注册表）

* `register(module)`：duck-typing 校验——对象有可调用的 `activate` 且
  `descriptor` 是合法 `ToolDescriptor`。外部插件**不必**继承我们的 ABC。
  重复 id → `DuplicateToolError`；非法模块 → `InvalidToolModuleError`。
* `unregister(tool_id)` / `get(tool_id)`：未知 id → `KeyError`。
* `all()`：按显示名（其次 id）**稳定排序**；`ids()` 同理。工具箱菜单顺序由此决定。

### 3.2 发现（discovery）

* `EntryPointDiscovery(group="egt.tools")`：经 `importlib.metadata.entry_points`
  加载。entry point 可解析为**类**（无参构造）或**零参工厂函数**（调用）。
* 每个候选独立 try/except：失败记入 `DiscoveryIssue`（名字 + 消息 + 异常），
  **绝不拖垮启动**；`DiscoveryReport(modules, issues)` 一次交付。
* `CompositeDiscovery(*discoverers)`：合并多个发现源（`egt.app` 用它把
  入口点发现与显式注册的清单合并）；发现器本身抛异常也被隔离成 issue。

### 3.3 ToolActivator（激活状态机，纯逻辑无 Qt）

实际调用 `module.activate(host)` / `module.deactivate()` 的动作由壳层注入
（构造参数 `on_activate` / `on_deactivate` / `on_error`）。规则：

* `activate(tool_id)` **幂等**：已激活直接返回。
* 面板记账：`note_pane_added(tool_id, pane_id)` / `note_pane_closed(pane_id)`；
  关闭**最后一个**面板时激活器执行反激活，并把该工具 id 返回给壳层。
* **零面板缺陷**：`activate` 结束后工具没有任何面板 → 立即反激活并经
  `on_error(tool_id, message)` 上报。
* 注入回调抛出的异常被捕获、上报，绝不外泄；工具反激活失败也照常移出激活集。

## 4. 激活生命周期时序

```mermaid
sequenceDiagram
    autonumber
    participant U as 用户
    participant MW as MainWindow（壳）
    participant A as ToolActivator
    participant H as ToolHostAdapter
    participant T as ToolModule

    U->>MW: 点击活动栏 / 工具菜单
    MW->>MW: registry 校验（未注册 → KeyError）
    MW->>A: activate(tool_id)
    A->>MW: on_activate(tool_id)
    MW->>H: 新建（每激活一次一个新的 host）
    MW->>T: module.activate(host)
    T->>H: add_pane(PaneSpec(widget, title, pane_id, area, closable, placement))
    H->>MW: install_pane(tool_id, spec)
    MW->>MW: install_pane：建侧栏/编辑器/底部页签（objectName 保留 pane_id 于 widget 属性）
    MW->>A: note_pane_added(tool_id, pane_id)
    T-->>A: activate 返回
    alt 没有任何面板（缺陷）
        A->>MW: on_error(tool_id, "activation produced no panes")
        A->>MW: on_deactivate(tool_id)
    else 正常
        A->>A: 记入激活集
    end
    MW->>MW: 刷新活动栏高亮

    Note over U,T: 用户点页签 ×（或 handle.close()）
    U->>MW: 页签关闭动作
    MW->>H: notify_pane_closed(pane_id)（工具的 on_pane_closed 回调）
    MW->>A: note_pane_closed(pane_id)
    alt 这是最后一个面板
        A->>MW: on_deactivate(tool_id)
        MW->>T: module.deactivate()
        MW->>MW: 清除活动栏高亮
    end
```

关闭窗口走同一条路：`closeEvent` → `save_layout()` → `shutdown_tools()`
（= `deactivate_all`，幂等，也可由组合根显式调用）→ 日志面板 detach。

## 5. 面板 / VS Code 式工作台模型

壳层是一个 VS Code 风格的固定工作台，不再使用 `QDockWidget`：

```
┌ 活动栏 ┬ 侧栏（可选）───┬ 编辑器 ───────────────────────────────────────┐
│ 工具   │ LEFT 面板      │ 主组 [PPK2] [绘图] │ 会话 A │ 会话 B │ 会话 C │
│ 图标   │ （无则隐藏）   │ （TAB）            │ （SPLIT：一列一个）     │
│        │                ├────────────────────┴─────────────────────────┤
│        │                │ 底部面板：[日志] [BOTTOM 面板…]               │
└────────┴────────────────┴──────────────────────────────────────────────┘
```

* **活动栏**：每个已注册工具一个彩色图标按钮（`shell.activity.<id>`），点击激活并
  聚焦该工具；再次点击聚焦它已有的页签。快捷键 Ctrl+0…9 与工具菜单等价。
  这是工作台里唯一的工具清单。
* **侧栏**（`shell.toolbox`，可折叠/调宽）：只放 `PaneArea.LEFT` 面板
  （串口工具的会话表就是这样）。没有任何 LEFT 面板时整个侧栏隐藏——不再有第二个
  「工具」列表。
* **编辑器**：一个主页签组 + 每个 `PanePlacement.SPLIT` 面板各占一列（横向
  `QSplitter`）。`TAB`（默认）进主组；`SPLIT` 新开一列并保持可见，所以多个串口会话
  和多个网络连接都能同时看，而不是藏在页签后面。主组没有页签时隐藏，把整幅宽度让给
  分栏列；列宽可拖动，关掉一列后它的空间分给其余列。没有编辑器页签时显示欢迎页
  （`shell.welcome`）。
* **底部面板**（可折叠/调高）：固定的「日志」tab + `PaneArea.BOTTOM` 的面板。
* **落位规则**：`LEFT → 侧栏`；`BOTTOM → 底部面板`；`TOP/RIGHT → 编辑器`；
  `SPLIT → 新开一个编辑器列`。工具的 `PaneSpec` 不需要改；`area/placement` 仍然表达
  工具的领域意图。
* **关闭语义**：每个页签有一个自绘的小 ×（或用工具的 `handle.close()`）→ 壳层移除
  页签并 `deleteLater()` 面板 → `on_pane_closed` 回调 → 激活器记账 → 最后一个面板
  则 `module.deactivate()`。不可关闭的 `PaneSpec` 不画 ×，但 `handle.close()` 仍有效。
* **布局持久化**：`shell.geometry` 存窗口几何；`shell.state` 存 JSON
  （侧栏/面板可见性与尺寸、主组与分栏列的 splitter 尺寸、当前页签、侧栏页签）。
  恢复时只有尺寸项与当前子控件数量一致才应用（列数变了就均分）。损坏的
  JSON 被忽略；重置布局恢复默认尺寸并显示侧栏/日志。
* **主题**：palette 设在 `QApplication`，样式表设在窗口本身（见 NOTES 的
  Qt 6.12 崩溃记录）；主题切换不重建任何面板。

## 6. 日志面板

底部面板的「日志」tab：`QPlainTextEdit` + 一个挂在 **root logger** 上的
`logging.Handler`。Handler 在记录线程完成格式化，经 Qt 信号把**纯文本**跨线程
送进 GUI 线程（自动排队连接），工作线程随便打日志。

* 「视图 → 调试日志」开关：`MainWindow.set_log_level(level)` 同时调
  handler 级别与 `egt` 命名空间 logger 级别——即使 root 仍是 WARNING，
  `egt.*` 的 DEBUG 记录也能流入面板。
* 环境变量 `EGT_LOG_LEVEL=DEBUG` 由组合根处理（`egt.shared.logging_setup`），
  决定 root 级别。
* 窗口关闭时 `LogPanel.detach()` 解除挂接，避免向已销毁的面板投递。
* 发现失败（`DiscoveryIssue`）记 WARNING，会出现在日志面板——这是插件
  装不上时的第一诊断入口。

## 7. 主题

「视图 → 主题」提供 **浅色 / 深色 / 跟随系统**，选择存在 `shell.theme`（`"light"` /
`"dark"` / `"system"`；未知值按 `system`）。主题由平台显示层的 `theme.py` 一组
`QPalette` + 一份 QSS 模板实现，应用在进程级 `QApplication` 上，已有面板不重建。
`SYSTEM` 在应用时解析 `QStyleHints.colorScheme()`，并监听 `colorSchemeChanged`
实时跟随；无平台主题（offscreen）回退浅色。

首次应用会切到 Fusion 样式（macOS 原生样式忽略大部分 palette 角色）。自绘画布
（绘图/PPK2 图表、串口接收区）保持白底文档式外观，深色只改外壳；这是刻意的，
避免了图表墨色与像素测试随主题漂移。写设置失败只上报，不阻止本次切换。

## 8. 布局持久化

`save_layout()` 把 `saveGeometry()` 存进 `shell.geometry`，把侧栏/日志可见性、
splitter 尺寸、当前编辑器页签、侧栏当前页签写成 JSON 存进 `shell.state`；
`restore_layout()` 恢复。损坏 / 缺失 / 字段类型不对一律容错跳过（最多报一次错），
绝不抛出；`SettingsError`（保存失败）→ `report_error`，不崩。组合根可在构造后
显式 `restore_layout()`；壳层关闭时自动 `save_layout()`。「视图 → 重置布局」清掉
两个 key，恢复默认尺寸并显示侧栏/日志。

## 9. 对工具的零信任策略

壳层假设工具代码随时会抛异常：

| 工具动作 | 壳层行为 |
| --- | --- |
| `module.activate` 抛异常 | 捕获 → `report_error`（状态栏 + 日志面板）→ 丢弃 host → 工具不进入激活集，壳层继续运行 |
| `module.deactivate` 抛异常 | 捕获 → 上报；工具照样移出激活集、面板照样拆除 |
| `add_pane` 传重复 `pane_id` | `ValueError`（由 host 抛，壳层不崩） |
| `on_pane_closed` 回调抛异常 | 记日志并隔离，不影响其余回调 |
| 工具传进来的 widget | 归壳层所有，随面板一起 `deleteLater()` |

错误统一走 `report_error(message, detail="")`：写 ERROR 日志（出现在日志面板）
+ 状态栏临时消息（5 秒），绝不弹模态框打断用户。

## 10. 设置 key 表

| key | 类型 | 写入者 | 含义 |
| --- | --- | --- | --- |
| `shell.geometry` | str（base64） | 壳层 | 主窗口几何（`saveGeometry()`） |
| `shell.state` | str（JSON） | 壳层 | 侧栏/日志可见性与尺寸、编辑器 splitter、当前页签 |
| `shell.theme` | str | 用户切换主题 | `"light"` / `"dark"` / `"system"` |

工具自己的 key 必须带 `<tool_id>.` 前缀（见[插件开发指南](plugins.md)）。

## 11. 已知边界

* offscreen / 无窗口管理器环境下 `restoreGeometry` 的尺寸会被屏幕裁剪，
  布局往返测试断言的是**可见性与 splitter 尺寸**而非像素几何。
* 编辑器 tab 组的最小尺寸被 `_EditorTabs.minimumSizeHint` 限制在 180×120：宽工具的
  页面在很窄的窗口里会被裁切，而不是把整个窗口撑出屏幕。
* 自绘的页签 × 是普通 `QToolButton`（`#tabCloseButton`），不依赖平台图标；不可关闭的
  面板没有这个按钮。
* 主题样式表设在窗口而不是 `QApplication` 上：应用级 stylesheet 在窗口销毁后仍持有
  style animation，随后再设 stylesheet 会崩溃（Qt 6.12，见 NOTES）。
* 「帮助 → 关于」使用 `QMessageBox.about`（模态），GUI 测试中不要触发它。
