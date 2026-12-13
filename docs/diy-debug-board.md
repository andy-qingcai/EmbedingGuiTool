# 自制调试板 / 调试探针选项

> 目标：给 EGT 一个**可自制、可验证、不过度依赖专用工具**的调试前端。EGT 自身不实现 USB
> 探针固件；它通过标准 GDB Server 或串口协议接入探针/桥板。

## 1. 推荐组合

| 用途 | 推荐硬件 | 固件 | EGT 接入 |
|---|---|---|---|
| SWD 调试/烧录（Arm Cortex-M） | Raspberry Pi Pico / Pico 2 | 官方 `debugprobe`（CMSIS-DAP v1/v2，**SWD only**） | `pyocd gdbserver --target <芯片>` → `debug` 插件 |
| SWD 调试/烧录（Arm，低成本备选） | STM32F103C8T6 蓝板 | DAPLink / CMSIS-DAP | `pyocd gdbserver` → `debug` 插件 |
| 直接 GDB（Arm/RISC-V） | STM32F103 蓝板或 BMP 硬件 | Black Magic Probe（GPL-3.0） | GDB over USB CDC；EGT 需串口 RSP transport（phase 2） |
| ESP32 系列自身调试 | ESP32-S3 开发板 | 内置 USB-JTAG | `openocd` → `debug` 插件；**不能当外部探针** |
| BLE 桥 | nRF52840 DK / 自制 nRF52840 板 | `blebridge` 固件 | `blebridge` 插件（UART 921600） |
| 独立 SWD 主机研究 | CH32H417 + `arm-dap` PIOC | `arm-dap` 固件（UART 控制台） | 先做离线模拟；USB/UART 主机协议待定义 |

**目标架构很重要**：CMSIS-DAP/Pico/DAPLink 是 Arm SWD/JTAG 工具，不能替代 WCH 的
WCH-Link/SDI 或 ESP32 的 JTAG；一个自制板不能覆盖所有本地目标系列。WCH/ESP32 继续用
厂商原生工具。最小采购：**Pico + 杜邦线**（SWD：SWCLK/SWDIO/GND/3V3，必要时 NRST）和一块
**nRF52840 DK**（BLE 桥 + 自带 J-Link OB）。

## 2. Pico debugprobe

1. 下载 `debugprobe.uf2`（Raspberry Pi 官方 debugprobe 固件），按住 BOOTSEL 插入 Pico，
   拖到 `RPI-RP2` 盘。
2. 接线（目标板 3.3 V）：

   | Pico | 目标 |
   |---|---|
   | GP2 | SWCLK |
   | GP3 | SWDIO |
   | GND | GND |
   | GP4（可选） | UART TX |
   | GP5（可选） | UART RX |
   | 3V3 | 3V3（仅在目标不自供电时） |

3. 主机安装 `pyocd`：`python3 -m pip install pyocd`（独立 venv 更好）。
4. 启动 GDB Server：

   ```bash
   pyocd gdbserver --target nrf52840 --port 3333
   # 或 --target stm32f407vg / --target <pack>/<device>
   ```

5. EGT：打开「GDB 调试」→ host `127.0.0.1`、port `3333` → 连接 → halt/读寄存器/内存/
   断点/单步/reset。

> Pico 的 debugprobe 固件提供 CMSIS-DAP v1/v2，但**只支持 SWD，不支持 JTAG**；它带
> CDC UART、没有 MSC 拖拽烧录；pyOCD 会枚举为 `CMSIS-DAP`。不要同时让 IDE/OpenOCD
> 占用同一个探针。

### 2.1 自制载板 BOM（最小版）

| 器件 | 规格 | 作用 |
|---|---|---|
| Pico / Pico 2 | RP2040/RP2350 | 跑官方 debugprobe |
| USB 座/线 | 对应 Pico 的 USB | 供电 + CMSIS-DAP |
| SWD 排针 | SWCLK/SWDIO/GND，可选 NRST | 目标调试 |
| UART 排针 | TX/RX/GND | 目标控制台 |
| 串阻 | 22–33 Ω（SWCLK/SWDIO） | 边沿/保护 |
| ESD | USBLC6-2SC6 一类 | USB/目标线保护 |
| 电平转换 | 74LVC1T45/2T45 | 1.8 V/5 V 目标 |
| 目标电源 | 独立供电或带保险丝负载开关 | 避免反灌 |
| 可选 INA219/INA226 | I2C 电流监测 | 粗测功耗，不替代 PPK2 |

约 $10–20（不含电源/PPK2）。第一版不做逻辑采集和精密电流测量。

## 3. DAPLink / STM32F103

- 用 ST-Link 首次烧录 DAPLink 固件（或买现成 DAPLink 模块）。
- 接线同上；CMSIS-DAP v1 是 HID，无需额外驱动。
- `pyocd gdbserver --target <芯片> --port 3333`。
- 注意蓝板 5 V 容忍/3.3 V 电平，目标 IO 电平必须匹配。

## 3.1 Black Magic Probe（直接 GDB，可选）

- 蓝板 STM32F103C8T6 刷 Black Magic Probe 固件（GPL-3.0），通过 USB CDC 直接暴露 GDB
  Server，并带第二路 CDC UART；支持 SWD/JTAG、部分硬件 SWO、`monitor tpwr` 目标供电。
- EGT 未来加一个串口 RSP transport 即可复用现有 GDB 客户端；无需 pyOCD/OpenOCD。
- 代价：GPL-3.0 固件、首次需 ST-Link 烧录、目标支持范围不如 CMSIS-DAP 广。

## 4. ESP32-S3 内置 USB-JTAG

- ESP32-S3 的 GPIO19/20 是 USB D-/D+；`idf.py openocd` 可启动 OpenOCD。
- 对 **ESP32 目标本身**最方便；不能当通用 CMSIS-DAP 给别的 MCU 用。
- EGT 连接 OpenOCD 暴露的 GDB Server（通常 3333）。

## 5. CH32H417 + arm-dap（进阶）

`arm-dap` 是 C11 的 SWD/CoreSight 主机库，已在 CH32H417 ↔ STM32F407 上做真机回归；
它提供 `swd_bitbang` / `swd_spi` / `swd_pio` 传输和位级 SWD 从机模拟器。

- 现状：**没有桌面 USB 探针适配器**，主机侧只能跑 mock/bitbang；板子要通过 USB-CDC 或
  UART 暴露一个命令协议，EGT 才能把它当探针。
- 建议下一步定义简单的 `[LEN][CMD][PAYLOAD][CRC]` 主机协议（连接/读/写/复位/寄存器），
  在 CH32H417 上实现；EGT 新增 `dap` 工具直接说这个协议，而不是依赖 OpenOCD。
- 许可证：arm-dap 核心无 LICENSE，`tools/openocd-wch` 是 GPL-2.0-or-later；分发前确认。

## 6. EGT 侧边界

- 打开探针/串口只由用户点击触发；不要在工具激活时自动连接。
- GDB 写内存、reset、烧录属于会影响目标的操作：界面必须显示目标/操作，破坏性动作
  （擦除/烧录）未来要二次确认。
- 未接真机的路径必须在文档和界面写明“未验证”，测试只用假 GDB Server / 模拟器。
