# EGT-CPP 插件包（第一/二波）

> 这些工具是 EGT-CPP 的**静态插件**：编译进同一个可执行文件，但各自是独立静态库/模块，
> 不互相链接。它们全部可以离线启动；没有真机时使用假 GDB Server、FakeTransport 或
> 内置模拟器，界面会明确写出“未接真机”。

## 1. 新增工具

| 工具 | 打开后做什么 | 离线怎么试 |
|---|---|---|
| **GDB 调试** (`debug`) | 连接 GDB Server；halt/resume/step/reset；读寄存器/内存；读写内存；软/硬断点；monitor | 用假 GDB Server（测试）或 `pyocd gdbserver` + Pico debugprobe |
| **BLE 桥** (`blebridge`) | 接 nRF52840 UART 桥；ping/info；扫描/连接；GATT 读写/订阅；事件日志 | 测试里的 FakeTransport；真机需 nRF52840 桥固件 |
| **IMU 调试** (`imu`) | AMSP 帧；6 轴曲线；roll/pitch/yaw；采样率/丢帧；启动/停止/校准 | 内置模拟器（circle 等轨迹）；真机需 460800 UART |
| **SVD 寄存器** (`svd`) | 打开 CMSIS-SVD；外设/寄存器/位域；值解码；地址反查；新旧值 diff | 自带合成 SVD fixture；真实 SVD 文件 |
| **QuickLog** (`qlog`) | ELF 字典 + 压缩日志流 → 文本；CRC/丢帧统计 | 合成帧 + ELF fixture；真实固件 ELF + 串口日志 |
| **时间戳剖析** (`tsprof`) | TSTRP v2 时间轴；span 统计 p50/p95；丢包/异常 | 合成会话；真实 `.tstr` / RTT 日志 |
| **调试探针** (`probe`) | 起停 pyOCD/OpenOCD GDB Server；烧录/校验；日志落盘 | 假后端脚本；真机需探针+目标 |
| **总线分析** (`bus`) | CSV 逻辑采集 → UART/I2C/SPI 事件/错误/统计 | 合成波形；无实时采集 |
| **固件合并** (`fwmerge`) | Intel HEX/BIN 合并、冲突检测、字节差异、导出 | 合成 HEX/BIN |

## 2. 调试探针最短路径

```bash
# 1) Pico 刷官方 debugprobe，接 SWD
# 2) 可以用 EGT「调试探针」直接起 pyOCD/OpenOCD GDB Server
#    或手动：pyocd gdbserver --target nrf52840 --port 3333
# 3) EGT：GDB 调试 → 127.0.0.1:3333 → 连接
```

「调试探针」还提供烧录/校验（烧写前弹确认，日志落盘到 `sessions/probe_*`）；EGT 不自带 USB
探针栈，pyOCD/OpenOCD 作为外部进程运行。详见 [diy-debug-board.md](diy-debug-board.md)。
GDB 插件只发 GDB RSP 命令；IDE/OpenOCD 仍可共用同一个 GDB Server（但不要重复占用探针）。

## 3. BLE 桥最短路径

1. nRF52840 烧 `blebridge` 固件（UART 921600 8N1；DK 的 CDC 口）。
2. EGT 串口工具打开桥的串口（或 BLE 桥插件的“打开 921600”按钮，会提示 DTR/RTS）。
3. BLE 桥插件 → 接入会话 → ping → scan → 选设备 connect → GATT 读写/订阅。
4. 事件表会显示 SCAN/CONN/DISC/GATTX/MTU/DEBUG；协议细节见
   `blebridge/docs/protocol-contract.md`。

## 4. IMU 最短路径

- 无硬件：IMU 插件 →「启动模拟器」→ 看到 6 轴曲线和姿态。
- 真机：串口工具按 460800 打开设备 → IMU 插件接入 →「开始数据流」；校准按钮发
  CMD(GYRO_CAL/ACCEL_CAL)，结果在状态/日志显示。

## 5. 文件型分析

- SVD：打开厂商 `.svd`（如 nRF52840.svd）；输入值解码；按地址反查。
- QuickLog：先选固件 `.elf`（构建字典），再选 `.bin` 日志流；也可后续接串口。
- TSPROF：选 `.tstr` / RTT 日志文件；看每通道统计和异常。
- 总线分析：打开逻辑分析 CSV（`Time, CH0...`），选 UART/I2C/SPI 和通道，Decode；看事件/错误/统计。
- 固件合并：两个 HEX/BIN 槽 + 基地址，Merge/Compare；冲突表 + 导出 HEX/BIN。

## 6. 验证结果

- 全量 `./cpp/scripts/build.sh`：**26/26** 测试目标通过（含九个新 `tst_<id>`）。
- `cpp/scripts/check_layers.py` 与 Python 架构测试（168 条）通过。
- offscreen 启动截图确认 19 个工具都在活动栏/工具菜单中；`tst_app` 断言九个插件已注册。
- 所有新测试只用 loopback/假 transport/合成样本；没有打开真实串口、探针或 BLE 设备。

## 7. 边界

- GDB：本版不做 Flash 算法/擦写；写内存/reset 会影响目标，界面必须显示目标。
- BLE：本版不做 SUOTA/OTA；写 GATT 可能改变设备状态，按设备文档操作。
- IMU：姿态是显示用互补滤波，不等于 `airmouse` 的完整算法链。
- SVD：病态大数组有上限并按截断标记；不保证覆盖所有厂商扩展。
- QuickLog/TSPROF：先做文件输入；实时串口后续经 `IRawSource` 接入。
- 所有测试离线；真实硬件（探针、BLE 桥、IMU、示波器）尚未验证。
