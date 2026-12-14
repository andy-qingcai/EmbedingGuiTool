# 嵌入式工具格局与 EGT 差距（2026-12-14）

> 目的：看清“最好用的嵌入式工具”各自强在哪，EGT-CPP 现在有什么、缺什么，以及哪些差距
> 值得先补。对比不追求参数表取胜，而是回答：**一个跨平台、可审计、离线优先的工作台，
> 应该先长成什么样。**

## 1. 一句话结论

EGT 的差异化不是“再造一个 Ozone/TRACE32”，而是：

- **串口/功耗/日志/分析**这些日常高频、跨厂商的工作做得比 IDE 更顺；
- **离线可测、可脚本化、可审计**，不依赖 Windows 专用组件；
- **探针/仪器不独占**：通过 GDB Server、文件、标准协议接入，用户已有的 J-Link/DAPLink/
  逻辑分析仪/PPK2 都能用。

最该补的短板依次是：**ELF/DWARF 源码级调试、探针生命周期与烧录、总线/逻辑分析、
无头/MCP 自动化、RTOS/ITM trace、实时协议客户端（Modbus/MQTT/CAN）、原生 BLE/SUOTA**。

## 2. 最好用的工具，各自强在哪

| 类别 | 代表工具 | 强项 | EGT 现状 |
|---|---|---|---|
| 调试/烧录（商业） | SEGGER Ozone + J-Link | 极稳的 flash/attach、RTT、SystemView、trace、器件支持广 | GDB 客户端 + pyOCD/OpenOCD 外挂；无直接 CMSIS-DAP、无 flash 算法 |
| 调试/烧录（高端） | Lauterbach TRACE32 | 全芯片 trace、RTOS 感知、复杂断点、脚本 | 无 trace/RTOS 感知 |
| 一体化 IDE | STM32CubeIDE / CubeProgrammer | 芯片配置、生成代码、烧录/选项字节、CubeMonitor | 无芯片配置/选项字节；烧录未集成 |
| 跨平台 IDE | PlatformIO + VS Code Cortex-Debug | 构建/烧录/调试一键、板级生态 | 只有 GDB 客户端；无构建系统集成 |
| 开源探针栈 | pyOCD / OpenOCD / DAPLink | CMSIS-DAP、flash 算法、GDB server | 通过外部 GDB server 间接使用 |
| 调试工作台 | DapStudio | CMSIS-DAP v1/v2、烧录、RTT/SWO、串口、逻辑/协议、MCP | 串口/RTT/分析更强；探针/烧录/逻辑分析弱 |
| 逻辑分析 | Saleae Logic 2 | 采集/解码/测量/协议搜索体验极好、插件生态 | 无原生采集；只有文件型分析（本波新增总线分析） |
| 开源逻辑分析 | sigrok / PulseView | 廉价硬件、协议解码器多、跨平台 | 可借其解码器思想；未接硬件 |
| BLE/无线 | nRF Connect、Ellisys、Wireshark | 扫描/GATT/OTA/空口分析 | BLE 桥（nRF52840 UART）已有；无原生 BLE 中央/空口 |
| 功耗 | Nordic PPK2 / Power Profiler | 实时电流、电池估算、逻辑通道 | PPK2 已有；缺活动段/电池寿命等离线统计 |
| 跟踪/RTOS | SEGGER SystemView、Percepio Tracealyzer | RTOS 事件、CPU 负载、时间轴 | RTT 终端 + TSTRP 时间戳；无 RTOS 事件 |
| 仿真/CI | Renode、QEMU、HIL/MCP | 无硬件回归、脚本化 | 串口 sim、FakeTransport、离线测试强；未接 Renode |
| 网络/现场总线 | Wireshark、MQTT Explorer、Modbus Poll、CANoe | 协议深度、报文级分析 | TCP/UDP 有；MQTT/Modbus/CAN 无 |

## 3. EGT 已经做得好的地方

- **串口**：多会话并排、分帧、文本/HEX、落盘 binlog、暂停/补显示、关闭后保留文本；
  这些细节很多商业 IDE 反而没有。
- **绘图/热图**：多源、每源解析、32 曲线、gap、缩放/跟随、悬停联动串口文本；性能路径
  有索引/缓存/有界桥。
- **PPK2**：协议、统计、实时曲线、NPZ 与 `ppk2_mcp` 互通。
- **离线可测**：28 个 C++ 测试目标、FakeTransport/假 GDB Server/合成样本；Python 侧也有
  完整分层门禁。大多数商业工具无法这样审计。
- **可扩展**：静态 `IToolModule` 插件，新增工具不改 shell；本波又加了 GDB/BLE/IMU/SVD/
  QuickLog/TSPROF，以及探针/总线/固件合并。

## 4. 关键差距（按优先级）

### P0：探针生命周期与烧录（本波实现）

最好用的工具都能“选探针 → 起 GDB server → 烧录 → attach → 复位”一条链完成。
EGT 之前只有 GDB 客户端，用户得自己开终端跑 pyOCD/OpenOCD，烧录完全在外部做。

本波新增 **调试探针** 插件：管理 pyOCD/OpenOCD GDB Server、烧录/校验、日志落盘；
不自带 USB 栈，直接用用户已有的 Pico debugprobe/DAPLink/J-Link。烧录必须二次确认。

### P0：总线和逻辑分析（本波实现）

Saleae/sigrok 的核心不是“画波形”，而是**协议事件表 + 测量 + 搜索**。EGT 之前只有绘图/
热图，没有数字总线解码。

本波新增 **总线分析** 插件：导入逻辑分析 CSV，解码 UART/I2C/SPI，输出事件/错误/统计。
文件型、离线；后续再接 KingstVIS/MHO98 采集。

### P1：固件镜像合并/对比（本波实现）

CubeProgrammer/DapStudio 有 HEX/BIN 合并、地址冲突检查、字节级差异。EGT 的固件工具只做
ELF/map 的符号和段大小，缺“把 bootloader/app/配置合并成一个烧录镜像”的能力。

本波新增 **固件合并** 插件：Intel HEX/BIN、稀疏地址、冲突检测、合并导出、差异统计。

### P0：ELF/DWARF-lite 与实时 SVD

Ozone/TRACE32/STM32CubeIDE/Cortex-Debug 的调试是**源码级**的：函数/文件:行断点、调用栈、
反汇编、外设寄存器视图。EGT 的 GDB 插件只有地址级断点和十六进制内存；SVD 插件也只看
文件，不连目标。

最小可行增量：ELF 符号表 + 行表（可用 `addr2line`/`llvm-symbolizer` 兜底）、
`file:line` 断点、调用栈/反汇编、用 GDB 读内存后按 SVD 解码外设寄存器。先假 GDB Server +
ELF fixture，后真机。工作量 6–10 周，中等风险；不要一上来做完整 DWARF 表达式。
**第三波已完成最小片**：ELF `.symtab`/`.dynsym`、按符号下断点、当前 PC 函数/偏移、
`addr2line` 文件:行；仍无行表解析、调用栈、反汇编、PIE 重定位（见 §6）。

### P0：无头模式与 MCP

Saleae/DapStudio/Renode/pytest-embedded 都是自动化优先；EGT 目前只有 GUI。最小增量：
`--headless --run-plan plan.json` 输出 JSON/JUnit；MCP 走 stdio 或回环 HTTP，默认只读，
写/烧录要显式开关与确认。工作量 4–8 周，中等风险（安全/进程生命周期），完全可离线测。
**第三波已完成**：`egt_headless` CLI（JSON/JUnit/退出码）与只读 MCP stdio；MCP/`--source`
只接受 `sim://`，真实端口必须显式 `--port`（见 §6）。

### P1：总线导入器与解码注册表

本波 bus 插件先做通用 CSV + UART/I2C/SPI。Saleae/sigrok/DecodedHub 还支持 Saleae CSV、
sigrok `.sr`、VCD、I3C/AVSBus/DAG。下一步补**文件导入器 + 解码器注册表**，仍然离线可测，
不需要先接采集硬件。`sigrok-cli` 如需实时采集应作为外部进程（GPLv3），不要链接进 EGT。
**第三波已补**：Saleae 数字 CSV 与 VCD 导入、自动格式识别；`.sr`、I3C、DAG 仍未做。

### P1：RTOS / ITM / SWO

SystemView/Tracealyzer/Ozone 的 trace 是另一个护城河。先做 **GDB `qXfer:threads` 任务视图**
和 **ITM/SWO 文件解码**（console/binary stimulus ports），再做 live SWV；不追求 ETM/全芯片
trace。工作量 4–8 周，中高风险；需要支持 SWV 的探针才能做真机验证。

### P1：PPK2 离线分析扩展

PPK2 已有实时曲线和 NPZ；缺 NPZ 导入/回放、活动段、电池寿命估算、数字输入解码。
这是**低风险、完全离线**的扩展，优先做现有 `ppk2` 工具的新面板，而不是新插件。

### P1：实时协议客户端

DapStudio/Wireshark/MQTT Explorer/Modbus Poll 覆盖 MQTT、Modbus、CAN 等。EGT 只有原始
TCP/UDP。建议下一步做 **协议客户端插件**（Modbus TCP/RTU、MQTT 3.1.1），用本地假 broker/
假从站测试；CAN 需要 USB-CAN 硬件，单列。
**第三波已完成 Modbus TCP/RTU 主站**（FC01/02/03/04/05/06/0F/10、异常码、超时、写警告）；
MQTT 与 CAN 仍未做。

### P1：SWO/ITM 与 RTOS trace

Ozone/TRACE32/SystemView 的 trace 是商业工具护城河。EGT 的 RTT 只做终端；TSTRP 只做
代码打点。可先做 **SWO/ITM 解码**（需要探针支持）与 **SystemView 事件导入**，不追求
全芯片 ETM。

### P2：原生 BLE / SUOTA

nRF Connect/Ellisys 的 BLE 体验远强于 UART 桥。EGT 当前通过 nRF52840 桥做 GATT；下一步
可接 Qt Bluetooth（macOS 可用）或 bleak/外挂，SUOTA 必须显式确认且仅用 `blebridge` 的
镜像解析，避免 `suta_test` 的许可证风险。

### P2：原生 CMSIS-DAP

DapStudio 的直接 HID/Bulk 访问需要 USB 依赖与 flash 算法，跨平台成本高。短期继续走
pyOCD/OpenOCD/GDB Server；等自制板/探针稳定后再评估 `hidapi`/`libusb`。

## 5. 考量（为什么不能“全都做”）

1. **硬件验证是硬门槛**：J-Link/DAPLink/PPK2/逻辑分析仪都不在本机；没有真机就不能声称
   “已验证”。插件必须把离线测试和真机边界分开写。
2. **USB/HID 依赖**：Qt 没有内置 HID；引入 hidapi/libusb 会破坏“无新增依赖”和打包体积。
3. **许可证**：仓库没有顶层 LICENSE；Black Magic Probe 固件 GPL-3.0；Saleae 软件闭源；
   pyOCD Apache-2.0、OpenOCD GPL-2.0（应作为外部进程运行）；arm-dap/本地项目多数没有
   LICENSE；`suta_test` 含 Renesas 专有代码移植。复用/分发前必须确认 Qt LGPL 义务与
   各资产许可。
4. **Windows 专用组件**：DapStudio/TRACE32 的大量能力依赖 Windows；EGT 的差异化是
   macOS/Linux/Windows 一致。
5. **性能与包体**：numpy/scipy/TensorFlow 类分析（uplink/IsMotion）不适合直接进 C++ 包；
   应做可选插件/外部进程。
6. **安全与破坏性**：烧录、擦除、选项字节、OTA、PPK2 上电都必须用户确认；插件不能用
   “自动识别”绕过。
7. **协议广度 vs 深度**：MQTT/Modbus/CAN 每个都值得独立工具；先做离线可测的核心，
   不要做半成品“支持所有协议”。

## 6. 本波落地

| 优化 | 状态 | 说明 |
|---|---|---|
| 调试探针（pyOCD/OpenOCD + 烧录） | 已落地 | `probe` 插件；假后端离线测试 |
| 总线分析（CSV → UART/I2C/SPI） | 已落地 | `bus` 插件；合成波形测试 |
| 固件合并/对比（HEX/BIN） | 已落地 | `fwmerge` 插件；合成镜像测试 |
| 工具菜单/活动栏溢出 | 已完成 | 插件变多后仍能打开所有工具 |
| GDB/BLE/IMU/SVD/QuickLog/TSPROF | 已完成 | 第一波插件 |
| ELF 符号 / 源码定位 | 第三波 | `debug` 加载 `.symtab`/`.dynsym`、按符号下断点、PC → 函数/偏移、`addr2line` 文件:行 |
| 总线导入器 | 第三波 | `bus` 增加 VCD 与 Saleae 数字 CSV、自动识别；仍无 `.sr`/实时采集 |
| Modbus 主站 | 第三波 | `modbus` TCP/RTU、八个功能码、异常码/CRC/超时、写操作警告 |
| 无头/MCP | 第三波 | `egt_headless` CLI（JSON/JUnit）+ 只读 MCP stdio；只允许 `sim://` |
| 工具数/测试数 | 20 / 28 | 十个插件（六个第一波 + probe/bus/fwmerge/modbus）+ headless |

## 7. 参考资料

- SEGGER Ozone/J-Link：<https://www.segger.com/products/debug-probes/j-link/tools/ozone/>
- Lauterbach TRACE32：<https://www.lauterbach.com/>
- STM32CubeProgrammer：<https://www.st.com/en/development-tools/stm32cubeprog.html>
- PlatformIO + Cortex-Debug：<https://platformio.org/>、<https://github.com/Marus/cortex-debug>
- pyOCD：<https://pyocd.io/>；OpenOCD：<https://openocd.org/>
- DAPLink：<https://github.com/ARMmbed/DAPLink>
- Saleae Logic 2：<https://www.saleae.com/downloads/>
- sigrok/PulseView：<https://sigrok.org/wiki/PulseView>
- nRF Connect：<https://www.nordicsemi.com/Products/Development-tools/nRF-Connect-for-mobile>
- PPK2：<https://www.nordicsemi.com/Products/Development-hardware/Power-Profiler-Kit-2>
- Renode：<https://renode.io/>；Tracealyzer：<https://percepio.com/tracealyzer/>
- 本仓库详细对比：[dapstudio-comparison.md](dapstudio-comparison.md)
