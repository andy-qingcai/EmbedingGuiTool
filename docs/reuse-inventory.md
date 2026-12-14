# 可复用资产与 EGT 插件路线（2026-12-14）

> 调研范围：本机 `/Users/andylos/project`、`/Users/andylos/Documents/project`、`/Users/andylos/mcp_gen`，
> 以及公开 GitHub `andy-qingcai` 仓库。目标不是把别的项目搬进 EGT，而是把**已经验证过的协议、
> 解析器、模拟器和测试向量**变成 EGT 的插件；硬件相关能力必须保持“用户动作才碰硬件”。

## 1. 结论

- 最值得先插件化的是**离线可验证的协议/分析能力**：SVD 寄存器、QuickLog、TSTRP 时间戳、
  BLE 桥协议、AMSP IMU、GDB 调试。
- **调试板可以自己做**：Pico debugprobe / DAPLink / CH32H417+arm-dap 都能作为 EGT 的调试前端；
  EGT 先通过标准 GDB Server 接入，避免自己实现 USB 探针栈。
- **不要直接复用**：`suta_test` 的 SUOTA Python（Renesas 专有代码的移植，许可证风险，且 CH592
  路线已废弃）；`jixiao_system`（业务系统，与嵌入式无关）；`uplink_parser` 的 numpy/scipy
  接收机（C++ 移植成本高，先作为 Python/外部工具）。
- 现有 EGT 已覆盖串口、绘图、热图、PPK2、网络、固件、RTT、HCI、产测、CRC。新插件不重复这些，
  而是补“协议知识、外部设备、离线分析”三类缺口。
- 第三波按差距报告继续补：GDB 增加 ELF 符号/`addr2line` 源码定位，总线分析增加 VCD/Saleae
  导入，新增 Modbus 主站，另加 `egt_headless`（CLI + 只读 MCP）把产测带进 CI/脚本。
- **许可证**：`blebridge`、`arm-dap`、`imu`、`uplink_parser` 等本地项目当前没有 LICENSE；
  本批插件按“用户自有代码、随 EGT 本地使用”处理，公开分发前必须由用户明确许可。
  `suta_test` 的 SUOTA Python 是 Renesas 专有 App 的移植，本次**不复制**其代码。

## 2. 本机与 Git 资产清单

| 资产 | 位置/仓库 | 语言 | 可复用部分 | 插件化判断 |
|---|---|---|---|---|
| EGT | 本仓库；GitHub `EmbedingGuiTool`（当前空） | Python/C++ | 插件契约、串口/绘图/固件/PPK2 基础设施 | 宿主 |
| blebridge | `~/project/blebridge`；GitHub `ble_bridge_nrf52840` | Python + Zephyr C | UART 帧编解码、CMD/EVT、SUOTA 状态机、BLE trace、pen_sim | **BLE 桥插件**（已合入） |
| BleBridgeMcp | GitHub `BleBridgeMcp` | Python | 完整 MCP 工具面 + sim 后端 | BLE 插件参考/测试向量 |
| arm-dap | `~/project/arm-dap` | C11 | SWD codec/engine、DP/AP/MEM-AP、CoreSight、mock/bit-level 模拟器 | **DAP 调试**路线（GDB 插件先落地；直连探针后续） |
| Dap_CH32H47 | `~/project/Dap_CH32H47` | C | CH32H417 PIOC SWD 主机固件、板级支持 | 自制调试板参考 |
| suta_test | `~/project/suta_test` | Python/C | SUOTA 协议事实与实验矩阵（代码冻结） | 只读参考；**不移植**（许可证/路线废弃） |
| uplink_parser | `~/Documents/project/uplink_parser` | Python numpy/scipy | DSSS/DBPSK 接收机、合成波形、MHO98 采集 I/O | 波形分析插件（Python/外部进程，后续） |
| imu / airmouse | `~/Documents/project/imu` | Python PySide6 | AMSP 协议、Mahony/EKF、光标引擎、7 种模拟轨迹 | **IMU 插件**（已合入） |
| IsMotion | `~/project/imu_project/IsMotion` | Python TF | 运动分类模型、合成数据 | 可选 AI 插件（重依赖，后续） |
| quick_log | `~/project/module/quick_log` | C99 + Python | 字典式压缩日志、ELF 字典、TypeScanner、117 测试 | **QuickLog 插件**（已合入） |
| timestamp | `~/project/module/timestamp` | C + Python | TSTRP v2、时间轴重建、span 统计、零依赖 tsprof | **时间戳剖析插件**（已合入） |
| svd | `~/mcp_gen/svd` | Python stdlib | CMSIS-SVD 解析/查询/解码/diff、168 测试 | **SVD 寄存器插件**（已合入） |
| DecodedHub | GitHub `DecodedHub` | Python MIT | 10 种采集适配器、10 种协议解码、DAG、插件 API | **Bus/Capture Analyzer** 插件（高价值，后续） |
| PPK2MCP | GitHub `PPK2MCP` | Python | 功耗统计、活动段、电池估算、npz 互通 | 扩展现有 PPK2，不新建插件 |
| MHO98Mcp | GitHub `MHO98Mcp` | Python | SCPI/波形落盘/142 工具 | 示波器插件（硬件相关，后续） |
| KintstvisMcp | GitHub `KintstvisMcp` | Python | kvdat/bin/csv 解析、边沿/脉宽测量 | 逻辑分析导入（与 DecodedHub 重叠） |
| fwloop | `~/mcp_gen/fwloop` | Python | 构建/烧录适配器、coredump、RTT、串口日志 | 构建/烧录插件（硬件/破坏性，后续） |
| svd-bus-crosscheck 等 skill 脚本 | `~/.agents/skills/` | Python | SVD/CFSR/总线交叉验证 | SVD 插件的测试/说明来源 |
| jixiao_system / xxx_system | `~/project/...` | Go | 与嵌入式无关 | 不复用 |

## 3. 已合入插件（第一/二波，离线测试）

| 插件 | id | 类型 | 离线验证 | 硬件依赖 |
|---|---|---|---|---|
| GDB 调试 | `debug` | 连接 GDB Server，寄存器/内存/断点/单步/复位 | 假 GDB Server | 任何提供 gdbserver 的探针（J-Link/pyOCD/OpenOCD/自制 DAPLink） |
| BLE 桥 | `blebridge` | nRF52840 UART 桥：扫描/连接/GATT/事件 | 帧编解码 + FakeTransport | nRF52840 桥板 |
| IMU 调试 | `imu` | AMSP 帧、实时曲线、姿态、校准 | 协议 + 模拟器 | 460800 UART IMU |
| SVD 寄存器 | `svd` | SVD 解析、寄存器/位域、值解码、地址反查 | 合成 SVD + 真实摘录 | 无 |
| QuickLog | `qlog` | 压缩日志 + ELF 字典解码 | 合成帧 + ELF fixture | 无（串口/文件输入） |
| 时间戳剖析 | `tsprof` | TSTRP v2 时间轴、span 统计、异常 | 合成会话 | 无（文件/串口输入） |
| 调试探针 | `probe` | 起停 pyOCD/OpenOCD GDB Server、烧录/校验、日志 | 假后端脚本 | 探针 + 目标 |
| 总线分析 | `bus` | CSV 逻辑采集 → UART/I2C/SPI 事件 | 合成波形 | 无（文件） |
| 固件合并 | `fwmerge` | HEX/BIN 合并、冲突、差异、导出 | 合成镜像 | 无 |
| Modbus 主站 | `modbus` | TCP/RTU 主站、PDU/CRC/MBAP、写操作警告 | 回环假从站 + FakeRawSource | 真实从站/RTU 串口 |

十个插件均已合入，各自 `tst_<id>` 离线通过（C++ 测试目标总数 28，含 `tst_headless`）；真实探针/BLE 桥/IMU
未验证，SVD/QuickLog/TSPROF/bus/fwmerge 只用合成样本。GDB 不做 Flash，BLE 不做 SUOTA，
IMU 姿态是显示用互补滤波，probe 只调外部 pyOCD/OpenOCD。

统一约束：

- 新工具各自静态库 `egt_tool_<id>`，只依赖 `egt_platform`/`egt_core`，不链接别的工具。
- 组合根通过 `__has_include` 自动登记；新增目录不会破坏没有该目录的构建。
- UI 全部中文；标识符/注释英文；所有增长缓冲有上限；测试离线、不打开真实端口。
- 真实硬件动作只由用户点击触发；GDB/BLE/IMU 打开串口或连接目标前必须在界面写明。

## 4. 自制调试板建议

| 方案 | 能力 | 成本/难度 | EGT 接入 |
|---|---|---|---|
| **Raspberry Pi Pico + debugprobe** | CMSIS-DAP v1/v2、SWD only、CDC UART | 最低（Pico + 排针/保护） | `pyocd gdbserver` → `debug` 插件 |
| **STM32F103 Blue Pill + DAPLink** | CMSIS-DAP、SWD、UART | 低（需 ST-Link 首次烧录） | `pyocd gdbserver` → `debug` 插件 |
| **Black Magic Probe** | 直接 GDB over USB CDC、SWD/JTAG、UART | 中（GPL-3.0 固件） | 串口 RSP transport（phase 2） |
| **ESP32-S3 内置 USB-JTAG** | 仅调试 ESP32-S3 自身，不能当外部探针 | 最低（一块 ESP32-S3） | OpenOCD gdbserver → `debug` 插件 |
| **CH32H417 + arm-dap PIOC** | 独立 SWD 主机、SPI/PIOC 时序、LA 回归 | 高（自制板 + 固件） | 需定义 USB/UART 主机协议；当前先作为 arm-dap 实验板 |
| **nRF52840 DK** | BLE 桥 + J-Link OB | 中（DK） | `blebridge` 插件 + J-Link gdbserver |

推荐最小组合：**Pico debugprobe（调试）+ nRF52840 DK（BLE 桥）**。两者都不需要 EGT 自己实现
USB 探针栈；EGT 只负责 GDB/串口协议与可视化。

## 5. 后续路线

1. **DAP/SWD 工作台**：把 arm-dap 的 `swd_codec`/`swd_engine`/mock 模拟器接成 C++ 工具；先离线
   demo，再定义自制 CH32H417 板的 USB-CDC 命令协议。注意 arm-dap 核心无 LICENSE，分发前确认。
2. **BLE trace / SUOTA**：`blebridge/trace_parse.py` 先做离线 trace viewer；SUOTA 用
   `blebridge/image.py` 做镜像检查，OTA 必须显式确认（破坏性）。
3. **Bus/Capture Analyzer**：优先移植 DecodedHub 的适配器/协议注册表；它能把逻辑分析、示波器、
   MCU ADC 采集统一成事件表，是 EGT 分析能力最大缺口。
4. **QuickLog/TSPROF 串口实时输入**：当前先文件；后续经 `IRawSource` 接入串口会话。
5. **Uplink 波形**：保留 Python 接收机为外部进程/可选插件，避免把 scipy 带进 C++ 包。
6. **PPK2 离线分析扩展**：直接扩展现有 PPK2 工具，不新建插件。
