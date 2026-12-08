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

同一个词在不同上下文里含义不同，必须区分：**"会话（Session）"** 在串口上下文指一个打开的端点及其状态机，
在平台上下文里不存在这个概念；**"面板（Pane）"** 是平台概念，串口工具只是"用它来显示一个会话"。

## 2. 上下文关系

```mermaid
flowchart TB
    SK["共享内核<br/>egt.shared"]
    PL["平台<br/>egt.platform"]
    SE["串口工具<br/>egt.tools.serial"]
    PK["PPK2 工具<br/>egt.tools.ppk2"]
    CR["CRC 插件<br/>egt.plugins.crc"]
    APP["组合根<br/>egt.app"]
    SK -. "Shared Kernel" .- PL
    SK -. "Shared Kernel" .- SE
    SK -. "Shared Kernel" .- CR
    SK -. "Shared Kernel" .- PK
    PL -->|"Customer–Supplier"| PK
    PL -->|"Customer–Supplier<br/>平台定义契约，工具消费"| SE
    PL -->|"Customer–Supplier"| CR
    CR -. "Open Host Service<br/>经 egt.serial.api 取用发布语言" .-> SE
    APP ==>|"装配：唯一知道所有具体类"| PL & SE & CR & PK
```

| 关系 | 上游（供应方） | 下游（消费方） | 契约 | 演进规则 |
|---|---|---|---|---|
| **Shared Kernel** | 共享内核 | 所有上下文 | `Clock`、`EventBus`、`codecs`、`paths`、`errors` | 只增不改；保持极小；绝不放业务概念 |
| **Customer–Supplier** | 平台 | 所有工具 | `egt.platform.presentation.api`（`ToolModule` / `ToolHost` / `PaneSpec`）与 `SettingsService` | 平台单方面定义，向后兼容；**平台永不依赖工具** |
| **Open Host Service + Published Language** | 串口工具（application 层） | 任何想消费串口数据的工具 | `SerialToolApi`、`SessionListener`、`dtos` | 以门面和 DTO 为界；不暴露 runtime / pipeline |
| **组合根** | —— | —— | —— | 只有它能 import `egt.app`，也只有它把具体类装配在一起 |

## 3. 依赖方向的硬约束

这些不是建议，全部由 [`tests/architecture`](../../tests/architecture/test_layering.py) 强制执行：

1. 共享内核不依赖任何上下文，自身只依赖标准库。
2. 平台不 import `egt.tools.*`、`egt.plugins.*`、`egt.app.*`。
3. 工具/插件要访问另一个上下文，只能到达对方的 `domain` 或 `application`（发布语言），永不到达 `infrastructure` / `presentation`。
4. 内置工具（`egt.tools.*`）不依赖插件（`egt.plugins.*`）；插件可以依赖内置工具的发布语言。
5. Qt 只出现在各上下文的 `presentation` 与组合根；pyserial 只出现在工具（串口、PPK2）的
   `infrastructure`；numpy 只出现在 PPK2 的 `infrastructure`。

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
