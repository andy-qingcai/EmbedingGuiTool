# DDD 战术设计：平台模型

> 相关：[上下文地图](01-context-map.md) · [平台设计](../platform.md) · [插件开发指南](../plugins.md) · [ADR-0005](../adr/0005-plugin-contract-dock-panes.md)

平台上下文是**技术性**的：它没有丰富的业务规则，领域很小。仍按四层组织，是为了让所有上下文形状一致、
受同一套架构测试约束。

## 1. 统一语言

| 中文 | 英文 / 代码 | 定义 |
|---|---|---|
| 工具 | **Tool** / `ToolModule` | 可被用户打开的一个功能单元；每个注册的工具一个实例 |
| 工具描述符 | **ToolDescriptor** | 工具的身份卡：`id`（机器身份，稳定、小写）、`name`（用户看到的名字）、`version`、`description` |
| 注册表 | **ToolRegistry** | 所有已知工具；id 唯一 |
| 发现 | **Discovery** | 从某处找出一批工具模块的机制（entry point、组合根显式注册…）；产出 `DiscoveryReport` |
| 激活 | **Activation** | 用户打开工具：壳层调用 `module.activate(host)` |
| 停用 | **Deactivation** | 工具的最后一个面板关闭，或应用退出：壳层调用 `module.deactivate()` |
| 主机 | **ToolHost** | 每次激活注入给工具的服务句柄；停用后失效 |
| 面板 | **Pane** / `PaneSpec` | 工具添加到工作台的一个页签/侧栏视图；`pane_id` 全局唯一；`area` 决定侧栏/编辑器/底部，`placement`（`TAB`/`SPLIT`）决定主页签组/独立编辑器列 |
| 工作台 | **Workbench** / `MainWindow` | 壳层主窗口：活动栏 + 侧栏 + 编辑器页签与分栏列 + 底部日志面板 + 状态栏 |
| 工具箱 | **Tool palette** | 左侧活动栏图标 + 「工具」菜单 |

## 2. 领域层

唯一的领域对象是值对象 `ToolDescriptor`，不变式：`id` 匹配 `^[a-z][a-z0-9._-]{0,63}$`、`name` 非空。
`id` 是布局持久化与面板归属的键，因此**永不做本地化**。

## 3. 聚合：工具生命周期（`ToolActivator`）

平台里唯一有状态的"聚合"是**激活状态机**。它被实现为纯 Python 对象，不依赖 Qt，因此可以无界面测试。

```mermaid
stateDiagram-v2
    [*] --> 未激活
    未激活 --> 激活中: activate(tool_id)
    激活中 --> 已激活: module.activate() 返回且拥有 ≥1 个面板
    激活中 --> 未激活: module.activate() 抛异常 或 返回时没有面板
    已激活 --> 未激活: 最后一个面板被关闭
    已激活 --> 未激活: deactivate_all()（应用退出）
    未激活 --> 未激活: activate 已激活的工具（幂等）
```

| 不变式 | 说明 |
|---|---|
| P1 | 一个工具同一时刻最多激活一次；重复 `activate` 是幂等的 |
| P2 | "已激活"当且仅当它拥有至少一个面板 |
| P3 | `activate()` 返回后没有任何面板 ⇒ 立即 `deactivate()` 并上报错误 |
| P4 | 工具代码抛出的任何异常都不外泄到壳层；被捕获、记录、上报 |
| P5 | 面板归属明确：每个面板恰好属于一个工具；关闭面板必然通知其属主 |

## 4. 用例

| 用例 | 层 | 说明 |
|---|---|---|
| 注册 / 注销工具 | application `ToolRegistry` | 重复 id → `DuplicateToolError`；不满足契约的对象 → `InvalidToolModuleError` |
| 发现工具 | application `EntryPointDiscovery` / `CompositeDiscovery` | 每个候选独立隔离；失败进入 `DiscoveryReport.issues` |
| 激活 / 停用工具 | application `ToolActivator`（状态）+ presentation（调用与面板） | 见上图 |
| 读写设置 | application `SettingsService` | 扁平点分键；默认值；变更通知；持久化失败抛出 |
| 添加 / 移除 / 聚焦面板 | presentation `ToolHostAdapter` | 面板即侧栏/编辑器/底部页签；widget 属性保存 `pane_id` |
| 持久化布局 | presentation `MainWindow.save_layout/restore_layout` | 窗口几何 + JSON 布局状态（侧栏/面板尺寸、当前页签） |

## 5. 设置键约定

键是扁平的点分字符串，以拥有它的上下文为前缀：

| 前缀 | 拥有者 | 示例 |
|---|---|---|
| `shell.` | 平台壳层 | `shell.geometry`、`shell.state` |
| `serial.` | 串口工具 | `serial.auto_capture`、上次使用的串口参数 |
| `crc.` | CRC 插件 | 上次选择的算法 |

新增键必须写进对应工具的文档；设置持久化失败必须如实上报（`SettingsError`），不得静默。
