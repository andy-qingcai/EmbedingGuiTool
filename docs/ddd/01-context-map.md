# DDD 战略设计：限界上下文地图

> 相关：[架构总览](../architecture.md) · [串口工具领域模型](02-serial-tool-model.md) · [平台模型](03-platform-model.md) · [ADR-0001](../adr/0001-ddd-four-layers-per-bounded-context.md)

## 1. 上下文是怎么划出来的

划分依据只有一条：**什么会独立演进、独立被替换、独立被测试**。

| 问题 | 答案 | 得到的上下文 |
|---|---|---|
| "一个工具如何被注册、打开、摆放"是否依赖"串口"这个业务？ | 不依赖 | **平台** |
| "串口会话、分帧、落盘"是否依赖 Qt 和 pyserial？ | 不依赖 | **串口工具**（domain + application 是核心） |
| 多个上下文都要用的"时间、事件、编解码"属于谁？ | 不属于任何一个 | **共享内核** |
| "CRC 算法"和"串口"有业务关系吗？ | 没有 | **独立的插件上下文** |
| "功耗采样流的解析、换算、落盘"依赖串口会话与分帧吗？ | 不依赖（只有“字节从哪来”相同） | **PPK2 工具**（与串口工具是兄弟上下文，互不 import） |
| "把一行行数值画成曲线"依赖串口吗？ | 不依赖：它要的只是"字节从哪来"，串口会话与文件是两种来源 | **绘图工具**（串口会话经串口工具的门面取用，自己不占有端口） |
| "把一帧帧矩阵画成方格热图并回放"依赖串口吗？ | 不依赖：同样只要"字节从哪来" | **热图工具**（与绘图并列；同样经串口门面取数，帧数据不过桥） |
| "按计划发指令、判回复、重试并留报告"依赖串口吗？ | 不依赖：它要的是"往哪发、从哪收" | **产测自动化工具**（经串口门面双向使用；计划是数据，不是代码） |

同一个词在不同上下文里含义不同，必须区分：**"会话（Session）"** 在串口上下文指一个打开的端点及其状态机，
在平台上下文里不存在这个概念；**"面板（Pane）"** 是平台概念，串口工具只是"用它来显示一个会话"。
**"数据源（Source）"** 只属于绘图上下文：一条串口会话或一个文件，在它看来都是"字节从哪来"；
**"行（Row）"** 在绘图里指一条解析出的文本行或一个二进制帧，与串口工具按行分帧得到的"记录"不是一回事
（一行记录可能只是半行数据）。

## 2. 上下文关系

```mermaid
flowchart TB
    SK["共享内核<br/>egt.shared"]
    PL["平台<br/>egt.platform"]
    SE["串口工具<br/>egt.tools.serial"]
    PK["PPK2 工具<br/>egt.tools.ppk2"]
    PLT["绘图工具<br/>egt.tools.plot"]
    HM["热图工具<br/>egt.tools.heatmap"]
    AT["产测自动化<br/>egt.tools.autotest"]
    CR["CRC 插件<br/>egt.plugins.crc"]
    APP["组合根<br/>egt.app"]
    SK -. "Shared Kernel" .- PL
    SK -. "Shared Kernel" .- SE
    SK -. "Shared Kernel" .- CR
    SK -. "Shared Kernel" .- PK
    SK -. "Shared Kernel" .- PLT
    SK -. "Shared Kernel" .- HM
    SK -. "Shared Kernel" .- AT
    PL -->|"Customer–Supplier"| PK
    PL -->|"Customer–Supplier<br/>平台定义契约，工具消费"| SE
    PL -->|"Customer–Supplier"| CR
    PL -->|"Customer–Supplier"| PLT
    PL -->|"Customer–Supplier"| HM
    CR -. "Open Host Service<br/>经 egt.serial.api 取用发布语言" .-> SE
    PLT -. "Open Host Service<br/>经 egt.serial.api 取用发布语言" .-> SE
    HM -. "Open Host Service<br/>经 egt.serial.api 取用发布语言" .-> SE
    AT -. "Open Host Service<br/>经 egt.serial.api 取用发布语言" .-> SE
    APP ==>|"装配：唯一知道所有具体类"| PL & SE & CR & PK & PLT & HM
```

| 关系 | 上游（供应方） | 下游（消费方） | 契约 | 演进规则 |
|---|---|---|---|---|
| **Shared Kernel** | 共享内核 | 所有上下文 | `Clock`、`EventBus`、`codecs`、`paths`、`errors` | 只增不改；保持极小；绝不放业务概念 |
| **Customer–Supplier** | 平台 | 所有工具 | `egt.platform.presentation.api`（`ToolModule` / `ToolHost` / `PaneSpec`）与 `SettingsService` | 平台单方面定义，向后兼容；**平台永不依赖工具** |
| **Open Host Service + Published Language** | 串口工具（application 层） | 任何想消费串口数据的工具：CRC 插件、绘图工具、热图工具、产测自动化 | `SerialToolApi`、`SessionListener`、`dtos` | 以门面和 DTO 为界；不暴露 runtime / pipeline |
| **Conformist → 串口工具的发布语言** | 串口工具 | 绘图工具、热图工具、产测自动化 | 串口工具发布一个现成的适配器（`serial/application/serial_source.py`）把 `SerialToolApi` 翻译成共享的 `SerialSourcePort`；两个工具的应用层与领域层都不知道串口工具的存在 | 串口门面变了，只改这一个适配器与它的测试 |
| **组合根** | —— | —— | —— | 只有它能 import `egt.app`，也只有它把具体类装配在一起 |

## 3. 依赖方向的硬约束

这些不是建议，全部由 [`tests/architecture`](../../tests/architecture/test_layering.py) 强制执行：

1. 共享内核不依赖任何上下文，自身只依赖标准库。
2. 平台不 import `egt.tools.*`、`egt.plugins.*`、`egt.app.*`。
3. 工具/插件要访问另一个上下文，只能到达对方的 `domain` 或 `application`（发布语言），永不到达 `infrastructure` / `presentation`。
4. 内置工具（`egt.tools.*`）不依赖插件（`egt.plugins.*`）；插件可以依赖内置工具的发布语言。
5. Qt 只出现在各上下文的 `presentation` 与组合根；pyserial 只出现在工具（串口、PPK2）的
   `infrastructure`；numpy 只出现在 PPK2 的 `infrastructure`。
6. 绘图、热图、产测上下文除 PyQt6 外不 import 任何第三方库：解析、存储、画图/判定都是标准库的事
   （`test_*_needs_no_third_party_library_but_qt`）。它读串口会话靠的是串口工具的发布语言，
   自己不碰 pyserial。

## 4. 发布语言清单

### 串口工具对外发布（`egt.tools.serial.application`）

| 类型 | 角色 |
|---|---|
| `SerialToolApi`（协议） | 用例门面：列端口、开关会话、发送、改处理选项、订阅事件 |
| `SessionListener`（协议） | 观察者：记录到达、会话变化、统计刷新 |
| `PortInfo` | 一个可打开的端点 |
| `SessionSnapshot` | 会话在某一时刻的不可变视图 |
| `SessionErrorInfo` / `SessionErrorKind` | 失败原因的分类与文案 |
| `CaptureInfo` | 落盘文件位置与字节数 |
| `StreamRecord` / `DataChunk`（domain） | 处理产物与载入产物 |

取用方式：`host.get_service("egt.serial.api")`（常量 `SERVICE_KEY`）。返回对象满足 `SerialToolApi`，
类型标注可从 `egt.tools.serial.application.facade` 导入——这是跨上下文 import 被允许的少数位置之一。
绘图工具与热图工具读串口会话用的也是这个门面：串口工具发布一个现成的适配器（`serial/application/serial_source.py`），组合根注入它，两个工具各包一层工具名（见 [ADR-0011](../adr/0011-plot-reads-the-serial-facade-qpainter-chart-top-strip.md)、[ADR-0012](../adr/0012-heatmap-fixed-frames-worker-thread-tabbed-strip.md)、[ADR-0013](../adr/0013-shared-source-kernel.md)）。

### 绘图工具对外发布（`egt.tools.plot.application`）

| 类型 | 角色 |
|---|---|
| `PlotApi`（协议） | 用例门面：接入 / 打开串口会话、载入文件、断开、改解析规格、清空、读快照与行、订阅事件 |
| `PlotListener`（协议） | 观察者：行批、快照、统计（都在绘图工作线程上调用） |
| `SourceInfo` / `SourcePort` / `SourceKind` | 一个数据源（串口会话或文件）与一个可打开的串口 |
| `RawChunk` / `RowBatch` / `PlotSnapshot` | 载入产物、处理产物与不可变快照 |
| `SerialSourcePort` / `FileSourcePort` / `RawSourceListener` / `SourceError` | 共享字节源端口（`egt.shared.sources`）；绘图只是重新导出 |

取用方式：组合根把 `PlotService` 注入 `PlotToolModule`，并以 `"egt.plot.api"`（常量 `SERVICE_KEY`）发布到
`ToolHost.get_service`。目前没有别的内置工具消费它；将来要读"已经解析好的行"的工具应以此为界，
不要去碰 `runtime` / `pipeline`。

### 热图工具对外发布（`egt.tools.heatmap.application`）

| 类型 | 角色 |
|---|---|
| `HeatmapApi`（协议） | 用例门面：接入 / 打开串口会话、载入文件、断开、改帧规格、清空、读快照与一帧、订阅事件 |
| `HeatmapListener`（协议） | 观察者：帧通知（只带序号）、快照、统计（都在热图工作线程上调用） |
| `SourceInfo` / `SourcePort` / `SourceKind` | 一个数据源（串口会话或文件）与一个可打开的串口 |
| `RawChunk` / `FrameNotice` / `FrameData` / `HeatmapSnapshot` | 载入产物、序号通知、按序号取到的一帧、不可变快照 |
| `SerialSourcePort` / `FileSourcePort` / `RawSourceListener` / `SourceError` | 共享字节源端口（`egt.shared.sources`）；热图只是重新导出 |

取用方式：组合根把 `HeatmapService` 注入 `HeatmapToolModule`，并以 `"egt.heatmap.api"`（常量 `SERVICE_KEY`）
发布到 `ToolHost.get_service`。目前没有别的内置工具消费它。

### 平台对外发布（`egt.platform`）

| 类型 | 角色 |
|---|---|
| `ToolModule`（抽象基类） | 一个工具：`descriptor` + `activate(host)` + `deactivate()` |
| `ToolHost`（协议） | 每次激活注入：添加/移除/聚焦面板、状态栏、错误上报、设置、事件总线、服务取用 |
| `PaneSpec` / `PaneArea` / `PaneHandle` | 面板描述与句柄 |
| `ToolDescriptor` | 工具身份卡（id、名称、版本、描述） |
| `SettingsService` | 带默认值与变更通知的设置服务 |
| `ToolRegistry` / `ToolDiscovery` / `DiscoveryReport` | 注册表与发现机制 |

## 5. 什么**不**进共享内核

共享内核是最容易被污染的地方。判断标准：**离开任何具体工具它仍然有意义吗？**

- ✅ `parse_hex`（任何工具都要解析十六进制）、`Clock`（任何有时间的行为）、`EventBus`
- ❌ `LineEnding`（串口的发送语义）→ 放在串口 domain
- ❌ `DataChunk`（载入/处理契约的一部分）→ 放在串口 domain
- ❌ 任何带"串口""面板"字样的类型

### 产测自动化对外发布（`egt.tools.autotest.application`）

| 类型 | 角色 |
|---|---|
| `AutotestApi`（协议） | 用例门面：列会话 / 端口、打开或接入串口、加载/校验计划、开始/停止、读快照与结果、订阅事件 |
| `AutotestListener`（协议） | 观察者：快照、步骤结果、TX/RX/提示流水（都在产测工作线程上调用） |
| `TestPlan` / `StepSpec` | 校验后的计划与步骤（JSON 是外部格式，这两个是内部值对象） |
| `RunSnapshot` / `StepResult` / `TranscriptEntry` / `RunSummary` | 运行状态、单步结论、流水与汇总 |

取用方式：组合根把 `AutotestService` 注入 `AutotestToolModule`，并以 `"egt.autotest.api"` 发布到
`ToolHost.get_service`。产测自己**不发布**可复用的数据源；它只消费串口门面。
