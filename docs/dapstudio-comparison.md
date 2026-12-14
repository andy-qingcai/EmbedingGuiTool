# 与 DapStudio 的对比和取舍

调研对象：**DapStudio**（`eOsprey/dap-studio-release`，Qt 6.8 / C++20，Windows 10/11 x64）。
它是一个面向嵌入式的**调试、烧录与协议分析工作台**：各工具按页签打开，覆盖 CMSIS-DAP
烧录/调试、RTT/GDB/SWO、串口、TCP/UDP/MQTT、Modbus、CAN、EtherCAT、示波器、逻辑分析、
SystemView、摄像头、固件合并/比较和 MCP 自动化。发布仓库提供安装包与中英文图文手册，
源码是私有的。

## 1. 能力对比

| 能力 | DapStudio | EGT（本仓库） | 结论 |
|---|---|---|---|
| CMSIS-DAP v1 HID / v2 Bulk | 原生 | **无**（不直接占用探针；调试/烧录经 GDB Server 与 pyOCD/OpenOCD） | DapStudio 明显更强 |
| SWD/JTAG 烧录、BIN/HEX/ELF、擦除/回读校验 | 有 | `probe` 调外部 pyOCD/OpenOCD 烧录/校验；无擦除/选项字节 | 后续需直接探针栈 + 真机 |
| CMSIS-Pack / FLM / 选项字节 | 有 | 无 | 后续 |
| RTT 多通道终端 | 有（直连探针） | **有**（经 GDB Server；J-Link / pyOCD / OpenOCD） | EGT 不抢探针，跨平台 |
| GDB Server / 寄存器 / 内存 / 硬断点 / SWO | 有 | GDB 客户端：寄存器/内存/软硬断点/单步/ELF 符号与 `addr2line`；无 SWO | 接近，缺 SWO/trace |
| 串口 | 文本/HEX、时间戳、YMODEM、虚拟串口代理 | 多串口、落盘 binlog、行/块分帧、发送历史/定时重发、虚拟端点 | EGT 串口调试更完整，缺 YMODEM/代理 |
| TCP/UDP | 有 | **有**（client/server/UDP，服务端只绑回环） | 接近；EGT 不做 MQTT |
| MQTT / Modbus / CAN / EtherCAT | 有 | Modbus TCP/RTU 主站（`modbus`）；MQTT/CAN/EtherCAT 无 | 领域工具，按需继续 |
| 示波器 / 逻辑分析 / SystemView / 摄像头 | 有 | 绘图/热图/PPK2/总线分析（CSV/VCD），不做示波器采集与 SystemView | 互补 |
| 固件比较 | 按绝对地址的 HEX/BIN 字节差异 | **ELF/map 的段与符号大小差异**、HEX/BIN 字节差异（`fwmerge`） | 关注点不同：字节差异 vs 版本增长 |
| 固件合并 | 有 | `fwmerge`：HEX/BIN 合并、冲突、导出 | 接近，无可执行文件/选项字节 |
| MCP / 自动化 | 内置 Streamable HTTP MCP | `egt_headless` CLI（JSON/JUnit）+ 只读 stdio MCP；外部有 `fwloop` 等 MCP | DapStudio 的写操作更完整；EGT 只读更安全 |
| 平台 | Windows x64 | macOS arm64（已验证）、Windows/Linux 待真机 | EGT 跨平台 |
| 架构与测试 | 未公开源码 | 四层架构、3800+ 条离线测试、导出目录全量验证 | EGT 可审计性更强 |
| 运行时依赖 | Qt / Windows 专用组件 | PyQt6 + pyserial + numpy（仅 PPK2 基础设施） | EGT 更轻 |

## 2. EGT 的优势

* **跨平台与可复现**：macOS 上已验证，CI 矩阵覆盖三平台构建；测试全离线、无真实端口。
* **串口与功耗**：多串口会话、binlog、虚拟端点、PPK2 电流采集与 npz 互通，是 DapStudio 没有的。
* **分析工具互补**：GNU ld map/ELF 符号、btsnoop HCI、热图矩阵回放，适合发布前分析。
* **架构纪律**：载入/处理/显示分离，每条 import 有规则测试；工具可插拔。
* **RTT 不抢探针**：经 GDB Server 访问，IDE/J-Link 可以继续持有探针；DAPLink 用
  `pyocd gdbserver` 暴露即可接入。

## 3. DapStudio 的优势 / EGT 的缺口

1. **直接 CMSIS-DAP 烧录与调试**：v1 HID/v2 Bulk、SWD/JTAG、Flash 算法、选项字节、回读校验。
   这是 EGT 最大的空白；需要可选 USB/HID 依赖与真机验证，不能在无硬件时假装完成。
2. **GDB Server / SWO / 寄存器 / 断点**：EGT 已有 GDB 客户端（寄存器/内存/断点/单步/
   ELF 符号/`addr2line`），但没有 SWO/ITM 与 RTOS 感知。
3. **协议广度**：MQTT、CAN/CANopen、EtherCAT、YMODEM、虚拟串口代理；Modbus TCP/RTU 已有。
4. **SystemView / 逻辑分析采集 / 摄像头**：EGT 有文件型总线分析，但没有实时采集与 SystemView。
5. **内置 MCP 自动化**：DapStudio 有标准 Streamable HTTP MCP；EGT 只有只读 stdio MCP
   （`egt_headless`），没有应用内写操作 MCP。

## 4. 0.4.0 的对比驱动改进

* **主题**：浅色/深色/跟随系统，改善长期使用的视觉体验（DapStudio 有成熟 UI，EGT 补基础主题能力）。
* **网络调试**：TCP client/server + UDP，回环限制，和 DapStudio 的网络页对齐到"快速联调"。
* **固件分析 + 对比**：ELF/map 解析，并增加与基线的段/符号大小差异（DapStudio 比较字节，
  EGT 比较链接期占用，互补）。
* **RTT**：泛化为任意 GDB Server，支持 J-Link/pyOCD/OpenOCD；增加设置持久化、显示通道过滤、
  扫描范围预设与 DAPLink 接入说明（对标 DapStudio 的多通道 RTT）。
* **HCI 日志**：btsnoop/H4 解码，DapStudio 没有对应能力。
* **快捷键/串口布局/危险操作确认**：见 0.3.4。

## 5. 暂不做 / 需要真机与依赖

* 直接 CMSIS-DAP 烧录/调试：需要 USB HID/Bulk 访问与 Flash 算法，且必须在真实探针/目标上验证；
  不应在无硬件时用 mock 宣称可用。
* SWO/ITM、RTOS 感知、全芯片 trace：可在现有 GDB RSP/SVD 层上扩展，但需要支持 SWV 的探针与真机。
* MQTT/CAN/EtherCAT/SystemView：领域专用，按实际需求再做。
* 内置写操作 MCP：需要认证、工具白名单与破坏性确认；当前先保持只读 stdio MCP + CLI。

## 6. 结论

DapStudio 是"Windows 上一站式调试/烧录/协议分析"的成熟产品；EGT 的定位是**跨平台、
可审计、可插拔的嵌入式调试与数据分析工作台**。短期不追求在 CMSIS-DAP 烧录上正面竞争，
先把跨平台串口/功耗/分析/RTT 做扎实，并用 GDB Server 这条无独占路径覆盖 DAPLink。
需要直接烧录/调试时，DapStudio 仍是更合适的选择；需要 macOS/Linux、可测试、可扩展时用 EGT。
