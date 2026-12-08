# ADR-0007：pyserial 藏在 Transport 端口之后，并配齐虚拟后端与 mock 模式

- 状态：已采纳（2026-12-08）
- 相关：[串口基础设施](../serial-infrastructure.md)、[架构总览 §9](../architecture.md)

## 背景

开发与测试时手边未必有串口设备（本机开发时就没有 USB 转串口在位）。如果领域/应用代码直接依赖 pyserial，
测试就只能 mock 函数，无法验证真实的适配器行为；多串口的体验也无法在没有硬件时演示。

## 决策

1. 应用层定义 `Transport` / `TransportFactory` / `PortScanner` 端口；pyserial 只出现在
   `serial/infrastructure`，把领域枚举映射成 pyserial 常量的逻辑集中在一个纯函数里。
2. 所有适配器失败都转成带显式 `kind` 的 `TransportError`：**读超时不是错误**（返回 `b""`），
   设备断开才是（`DEVICE_LOST`）。分类表被逐类测试。
3. 内置虚拟后端，与真实串口走同一条端口：`pair://<名>#a|#b`（进程内串口对）、`sim://sensor|echo|binary`
   （模拟设备，惰性生成、时钟可注入）、以及 pyserial 自带的 `loop://`。POSIX 上另有 PTY 对用于和外部程序互通。
4. **`EGT_MOCK=1`**：组合根把端口枚举换成只列模拟设备，其余接线不变——无硬件时全功能可跑。
5. 测试用"假协议对端"（`FakeTransport`）而非函数桩，集成测试用真实的 `loop://` / `pair://` / PTY。

## 后果

- 没有硬件也能开发、测试、演示多串口；测试全部离线且确定。
- 增加新的字节来源（TCP、USB、蓝牙）只是新增一个 `TransportFactory`，内层不动。
- 代价：多一层端口间接；虚拟后端本身也是需要维护的代码。

## 被否决的方案

- **领域层直接使用 pyserial 常量与异常**：领域产生外向依赖，测试离不开 pyserial。
- **只用函数桩做 mock**：验证不了适配器在真实平台上的行为（超时、断连、raw 模式等）。
