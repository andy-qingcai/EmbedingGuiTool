# EGT — Embedded GUI Toolbench

> 跨平台、可插拔的嵌入式 GUI 工具箱（PyQt6 + pyserial）：一个**工具无关**的工作台外壳 + N 个工具。
> 当前版本 **0.7.0**（在 0.3.x 的串口/PPK2/绘图/热图基础上，新增**主题**、**网络调试**、**固件分析（ELF/map）**、**RTT 终端**、**HCI 日志**、**产测自动化**；绘图支持触控板手势与保存图片；工具快捷键 Ctrl+0…9；0.4.1 按 VS Code 重做工作台布局；0.5.0 串口会话/网络连接每个一列、同时可见，网络调试支持多开；0.6.0 新增 JSON 计划产测；0.7.0 产测支持读值变量/范围断言/条件分支/循环与可视化流程编辑）。
>
> **先读这一行**：原型只在 macOS arm64 上验证过；**PPK2、真实串口、绘图与热图的真实数据源都没有上过真机**
> （详见 [已验证 / 未验证](#已验证--未验证)）。

**铁律（高于一切）**：数据的载入 / 处理 / 显示必须分离解耦，数据流严格单向。
它不是口头约定——[`tests/architecture/test_layering.py`](tests/architecture/test_layering.py)
把 `src/egt` 下的每一条 import 都对照规则检查。

```
载入 Ingest ──▶ 处理 Process ──▶ 显示 Display
 串口：DataChunk ──▶ StreamRecord ──▶ 文本
 PPK2：bytes     ──▶ SampleBatch   ──▶ 曲线 / 文本
 绘图：RawChunk  ──▶ RowBatch      ──▶ 曲线
 热图：RawChunk  ──▶ FrameNotice   ──▶ 方格热图 / 逐帧回放（帧数据按序号取）
```

## 工具清单

| 工具 | 工具 id | 用途 | 破坏性 |
|---|---|---|---|
| **串口调试** | `serial` | 多个串口**同时**收发；文本 / HEX / 混合显示；行 / 块分帧；自动落盘；发送历史与定时重发；虚拟端点 `pair://`、`sim://`、`pty-master://` | 否。不提供 DTR / RTS 手动控制。**注意**：打开串口会翻转 DTR，对带自动复位电路的板子（Arduino、ESP32 等）相当于按一下复位 |
| **功耗分析 (PPK2)** | `ppk2` | Nordic Power Profiler Kit II：100 kSa/s 电流采样、实时曲线（min–max 包络）、运行统计、每次测量落盘 npz | **是**，两种方式。① 它会**给被测设备供电 / 调压**：「DUT 上电」与带电调压必须先确认（服务层 + 界面双层）；设备 RESET（0x20）不提供。② 点「刷新」会**打开所有"看起来是 Nordic 设备"的串口**（产品名含 `PPK2` / 厂商含 `Nordic` / `vid == 0x1915`）——Nordic 自家开发板（nRF52 DK、Dongle 等）也在其内，打开即翻转 DTR 并写入一个 `0x19` 字节；其它厂商的串口一律不碰。每次运行第一次点「刷新」会先确认，取消则不扫描 |
| **绘图** | `plot` | 从一条串口会话或一个文件取数，画多条曲线：改颜色、选显示哪些、滚轮 / 触控板捏合缩放、双指滑动 / 拖动平移、双击复位、滚动窗口（最近 N 点）/ 全部；行格式支持逗号分隔数值（可带表头、可带文本前缀）、`key=value`、自定义正则、二进制定长帧；改格式立即按最近 2 MiB 原始数据重画 | 否，但有一条要注意：面板上的「打开串口…」是请**串口服务**打开端口，**同样翻转 DTR / RTS**（对话框里写着）；这是绘图工具唯一的硬件动作 |
| **热图** | `heatmap` | 从一条串口会话或文件读**二进制定长帧**，画成方格热图（火焰 / 灰度 / 彩虹 / Viridis），逐帧回放：暂停 / 继续、单步、拖动、帧率可调；帧数据不过桥，按序号取帧 | 否，但有一条要注意：面板上的「打开串口…」经**串口服务**打开端口，**同样翻转 DTR / RTS**；自开的会话默认落盘、由热图工具在断开 / 换源 / 退出时关闭 |
| **网络调试** | `socket` | 快速 TCP 客户端 / TCP 服务端 / UDP 收发：文本 / HEX、时间戳、自动滚动、清屏；**一个连接一个面板**，点「新建连接」可同时开多个并排收发；服务端与 UDP 绑定只允许回环地址 | 否，但会建立网络连接：客户端连接、服务端监听、UDP 绑定都只由用户点击触发；**绝不自动连接** |
| **产测自动化** | `autotest` | 用 JSON 计划或**树形可视化编辑器**驱动串口产测：发文本/HEX、按正则/HEX 匹配回复、超时重试、失败即停或继续、整套重复 N 次；可把回复切片/正则捕获存成**变量**、做 `min/max/equals` 范围断言、用 `{{变量}}` 回写，并按变量做**如果/否则**与**固定/条件循环**；每一步的发送/回复/耗时/PASS-FAIL + 路径与实时流水自动写到 `sessions/autotest_<时间戳>/` | 否，但会经**串口服务**打开/使用端口：打开串口会翻转 DTR / RTS；自开的会话默认落盘并由本工具关闭 |
| **固件分析** | `firmware` | 解析 ELF32/ELF64（段、节、符号、build-id）与 GNU ld map（内存区、输出段、符号），看内存布局、段大小与符号占用 | 否，只读文件 |
| **RTT 终端** | `rtt` | 通过 GDB Server（J-Link / pyOCD / OpenOCD）的 GDB RSP 接入 SEGGER RTT：扫描控制块、上/下行通道、按 up 通道过滤、终端收发、设置记忆 | 否，但会连接 GDB Server 并读写目标内存（扫描更新 RdOff、发送写入下行缓冲）；不直接占用探针，需用户先启动 GDB Server |
| **HCI 日志** | `hci` | 解析 Android btsnoop：HCI 命令 / 事件 / ACL / SCO / ISO，常用 opcode/事件/LE Meta 名称、地址、过滤与详情 | 否，只读日志文件 |
| **CRC 计算** | `crc` | CRC-8 / 16 / 32 等常用算法 | 否。同时是"最小可用插件"的参考实现 |

工作台采用 VS Code 式布局：左侧活动栏选工具、旁边是可折叠的会话侧栏（只在有左侧面板时出现），中间是编辑器：普通工具页签在一组里，**每个串口会话 / 网络连接各占一列并同时可见**，底部是日志面板。点击活动栏图标或从「工具」菜单即可打开；内置工具的固定快捷键是 **Ctrl+0 产测自动化 / Ctrl+1 串口 / Ctrl+2 PPK2 / Ctrl+3 绘图 / Ctrl+4 热图 / Ctrl+5 CRC / Ctrl+6 网络调试 / Ctrl+7 固件分析 / Ctrl+8 RTT / Ctrl+9 HCI**（第三方工具不占固定键位）。「视图 → 主题」可选浅色 / 深色 / 跟随系统。

## C++/Qt6 性能工程（实验，独立 0.1.0）

Python 版继续作为功能参照与快速迭代；性能敏感路径另建了 **`cpp/` C++/Qt6 工程**：
静态模块契约 + 构造注入服务；可拖动/拆分/浮动/四向嵌入并可最大化的 dock 工作台；串口
多会话（每个会话独立 dock、快捷指令、HEX/字符发送、会话级落盘、`EGTS` binlog）；
绘图可同时接入多个串口/网络会话或文件，解析方式按源配置（自动/key=value/分隔符/正则/
printf 多格式），每条曲线有独立 slot/颜色/显示开关/增益/偏移（≤32 条；100 万点/曲线 +
多分辨率历史、可见窗口二分索引 + 每像素 min/max 包络、缺口断线、有界桥、60/30 Hz 固定
重绘、悬停十字线/读数、左滑缩小/右滑放大、双击跟随最新、x<0 不显示）；
热图接入二进制定长帧（帧头/格式/回放/配色）；CRC；PPK2 功耗分析（NPZ 兼容）；网络
调试（TCP/UDP、多连接）；PPK2 曲线支持悬停/缩放/Shift 选区统计；固件 ELF/map 分析；HCI btsnoop 解码（多模式搜索、
文件夹合并、CSV、双击分段详情）；RTT 终端；产测自动化（变量/条件/循环/可视化
流程/报告）；浅色/深色主题与设置持久化；macOS `.app` 打包脚本。
本机基准：1M 点追加 0.26 ms、折 1200 桶中位 1.92 ms、8×200k 点全范围绘制中位 4.14 ms，
1.2M 点（100 万原始 + 20 万汇总）全范围折叠中位 1.95 ms；8×1M 点窄视口（0.1%）
中位 0.013 ms。

```bash
./cpp/scripts/build.sh          # 构建 + 分层检查 + 28 个测试
./cpp/scripts/smoke.sh          # offscreen：演示源 + 基准
./cpp/scripts/package_macos.sh  # macOS .app + zip（macdeployqt）
powershell -ExecutionPolicy Bypass -File cpp/scripts/package_windows.ps1  # Windows x64 zip（在 Windows 上）
./cpp/build/egt_cpp --demo      # 打开工作台
```

**打包纪律**：Windows 与 macOS 分别产出独立压缩包（`EGT-CPP-windows-x64.zip` /
`EGT-CPP-macOS-<arch>.zip`），不能只打一个平台；两个脚本都支持跳过重复构建，CI 的
`cpp.yml` 在两个 runner 上分别上传 artifact。

C++ 版已完成十个内置工具的首轮移植，并新增 GDB 调试（含 ELF 符号/源码定位）、BLE 桥、IMU、SVD、QuickLog、时间戳剖析、调试探针、总线分析（CSV/VCD）、固件合并、Modbus 主站十个插件，以及 `egt_headless` 无头运行器（CLI + 只读 MCP）；真实硬件（串口/PPK2/J-Link/探针/BLE 桥/Modbus 从站）尚未验证；
详见 [cpp/README.md](cpp/README.md) 与 [cpp/ARCHITECTURE.md](cpp/ARCHITECTURE.md)。
Windows/Linux 的 C++ 构建由 `.github/workflows/cpp.yml` 准备（仓库无 remote，尚未在
Actions 执行）。

## 快速开始

### 环境

* Python ≥ 3.10（开发机为 3.14.7）；依赖：PyQt6 ≥ 6.6、pyserial ≥ 3.5、numpy ≥ 1.26
* 开发与验证环境：macOS arm64、PyQt6 6.12.1、pyserial 3.5、numpy 2.5.5

### 安装

```bash
cd /Users/andylos/project/embeding_gui_tool
python3 -m venv .venv
.venv/bin/pip install -e ".[dev]"        # 运行依赖 + pytest / pytest-qt / ruff
```

依赖只装进本仓库的 `.venv`。上面两条是开发时建立 `.venv` 所用的命令，**没有在全新环境里重测过**；
下面"经冒烟验证的启动命令"用的就是这个 `.venv`。

### 打包成可分发的应用

```bash
.venv/bin/pip install -e ".[packaging]"      # PyInstaller，只用于构建，不是运行时依赖
.venv/bin/python scripts/build_binary.py     # macOS: dist/EGT.app + dist/EGT/
.venv/bin/python scripts/smoke_binary.py     # 版本 / crc 插件 / --demo，offscreen + mock

# A/B 备选：Nuitka 真编译（慢，需 C 编译器）
.venv/bin/pip install -e ".[packaging-nuitka]"
.venv/bin/python scripts/build_binary_nuitka.py
.venv/bin/python scripts/smoke_binary.py --backend nuitka
```

macOS arm64 实测：PyInstaller `EGT.app` 约 83 MB、`--version` 冷启动约 0.26–0.35 s；Nuitka A/B
（真编译）约 92 MB、`--version` 冷启动约 0.16–0.18 s，但构建约 5–6 分钟、最低 macOS 被钉在构建机 SDK，
因此**默认仍是 PyInstaller**。两者的 `--demo` 都落盘
4 个串口会话 + 1 个 npz，并写出非空日志文件。产物是 **ad-hoc 签名、未公证的 arm64 应用**；
签名/公证、Windows/Linux 构建、外部插件收集（构建时已安装的 `egt.tools` entry point 自动进包）
与 CI 矩阵（已准备、未在 GitHub 上执行）见 [docs/packaging.md](docs/packaging.md)。

### 经冒烟验证的启动命令

2026-12-09 在 macOS arm64 上逐条实测（自动退出用测试钩子 `EGT_EXIT_AFTER_MS`，走的是正常的
"关闭窗口"路径）：

| 命令 | 用途 | 实测结果 |
|---|---|---|
| `/Users/andylos/project/embeding_gui_tool/.venv/bin/python -m egt --demo` | **无硬件演示**：真实窗口，自动打开 4 个模拟串口会话、开始一段模拟功耗测量、把传感器会话画成三条曲线，并在热图工具里回放模拟矩阵设备 | 窗口启动、自动退出钩子（4.5 秒）到点后关闭、**退出码 0**；落盘 1 个 `ppk2_*/…npz`（`np.load` 回读正常：约 36 万样本、0 个 NaN、0 丢样）与 1 个 `serial_*/`（4 组 `.bin` + `.log`，第 4 组是热图的 `sim://matrix`）。热图与绘图同在主编辑器组的两页签；截图只留在本机的 `sessions/…`，不入库 |
| `/Users/andylos/project/embeding_gui_tool/.venv/bin/python -m egt` | **日常使用**：真实串口 + 真实 PPK2 | 只在无窗口（`QT_QPA_PLATFORM=offscreen`）下验证过：带 `--open serial,crc,ppk2,plot` 启动 → 退出码 0，未打开任何会话、未落盘。本机没有 USB 串口设备，未做真机收发 |
| `EGT_MOCK=1 /Users/andylos/project/embeding_gui_tool/.venv/bin/python -m egt` | 无硬件，只使用模拟后端（不自动打开会话） | 退出码 0 |
| `/Users/andylos/project/embeding_gui_tool/.venv/bin/egt --demo` | 同第一条，走控制台脚本 | 退出码 0，落盘同上 |
| `/Users/andylos/project/embeding_gui_tool/.venv/bin/python -m egt --help` | 看全部参数 | 退出码 0 |

"演示"隐含 mock，`--demo` 与 `EGT_DEMO=1` 同义，绝不会去碰真实设备
（`tests/unit/app/test_cli.py::test_a_demo_always_runs_on_the_mock_backends`）。

## 命令行与环境变量

参数与环境变量是同一个开关的两种拼写：给了参数就用参数，没给才看环境变量
（`--mock` / `--demo` 例外——参数与环境变量任一生效）。

| 参数 | 环境变量 | 作用 |
|---|---|---|
| `--mock` | `EGT_MOCK=1` | 只使用模拟后端 |
| `--demo` | `EGT_DEMO=1` | 启动后自动演示（隐含 `--mock`） |
| `--open serial,crc,ppk2,plot` | `EGT_OPEN=serial,crc,ppk2,plot` | 启动时激活的工具 id；未知 id 只记一条错误，不影响其它工具 |
| `--workspace DIR` | `EGT_WORKSPACE=DIR` | 数据落盘目录。默认：可写的当前目录，否则 `~/egt_workspace` |
| `--log-level debug\|info\|warning\|error` | `EGT_LOG_LEVEL=…` | 日志级别（默认 info），同时写 stderr 与 `<用户数据目录>/logs/egt.log`（`EGT_LOG_DIR` 可覆盖）；启动时记录一行。窗口打开后 `egt` 命名空间固定为 info，应用内调试用「视图 → 调试日志」 |
| —— | `EGT_CONFIG_DIR=DIR` | 设置文件所在目录。默认是各平台标准的用户配置目录下的 `EGT`；做演示或跑测试时设成临时目录，免得动到真实设置 |
| —— | `EGT_EXIT_AFTER_MS=N` | 测试钩子：N 毫秒后自动退出 |
| —— | `QT_QPA_PLATFORM=offscreen` | Qt 自带：不开窗口运行，用于自动化与截图 |

`EGT_MOCK` / `EGT_DEMO` 只认字面量 `1`（`true`、`yes` 都不算；
`tests/unit/app/test_cli.py::test_only_a_literary_one_turns_a_mode_on`）。

## 数据落在哪

| 内容 | 位置 |
|---|---|
| 串口每次运行 | `<workspace>/sessions/serial_<YYYYmmdd_HHMMSS>/`，每个会话一对文件：`.bin`（无损）+ `.log`（可读） |
| PPK2 每次测量 | `<workspace>/sessions/ppk2_<YYYYmmdd_HHMMSS>/cap_<时间戳>_<6位hex>.npz`，键为 `meta` / `current_ua`(float32) / `logic`(uint8)，**与 `ppk2_mcp` 的 npz 互通** |
| PPK2 未完结的采集 | 同目录下的 `cap_….ppk2spool` 中转文件（测量进行中一直写入；npz 没能写出时保留）。样本还在——定长记录，格式见 [docs/ppk2-infrastructure.md](docs/ppk2-infrastructure.md)——但原型没有提供恢复命令 |
| 设置 | `<配置目录>/settings.json` |
| 日志 | `<用户数据目录>/logs/egt.log`（5 MB × 3 滚动；`EGT_LOG_DIR` 可覆盖；终端同时输出）。macOS 为 `~/Library/Application Support/EGT/logs/egt.log`，Windows 为 `%LOCALAPPDATA%\EGT\logs\egt.log`，Linux 为 `~/.local/share/egt/logs/egt.log` |
| 绘图 | 自己不落盘。它经串口服务打开的会话落在上面的 `serial_*` 里（默认落盘）；之后可以把那个 `.log` 当文件打开再画一次 |
| 热图 | 自己不落盘。它经串口服务打开的会话（包括演示里的 `sim://matrix`）落在上面的 `serial_*` 里（默认落盘）；「选已有会话」只是旁听，不开也不关端口 |

## 硬件安全

**这个工作台会对硬件做什么、不会做什么**——照着这一节决定敢不敢在工作台上运行它。

* **打开任何串口都会翻转 DTR / RTS**（pyserial 的默认行为）。自动复位电路挂在 DTR / RTS 上的
  板子（Arduino、ESP32 等）等于被按了一下复位。这适用于串口工具里你亲手打开的每个端口。
* **PPK2 的「刷新」不是只读的**。它对每个"看起来是 Nordic 设备"的串口做一次打开 + 清输入
  缓冲 + 写入 `0x19`。判据是 USB 描述符：产品名 / 描述含 `PPK2`、厂商字符串含 `Nordic`，或
  `vid == 0x1915`。**Nordic 自家开发板（nRF52 DK、Dongle 等）同属 `vid == 0x1915`，也在其内**；
  其它厂商的 USB 串口一律不碰。判据没有收得更窄，是因为没有真机可核实 PPK2 的产品字符串与
  PID。这些开发板正被别的程序使用、或不想让目标板收到多余字节时，**不要点「刷新」**：直接在
  端口下拉框**手动输入** PPK2 的端口再点「连接」。发现只在点「刷新」时执行，不会在打开工具时
  自动发生；测量进行中不可用。
* **关掉 PPK2 的串口不等于停止给被测设备供电**。只要无法确认已断电，面板就常驻红色提示；
  带着它关闭工具或退出时会再提示一次。供电确知已断则不出提示。
* **绘图工具的「打开串口…」同样会翻转 DTR / RTS**。端口是请串口服务打开的——一个端口只有一个属主——并在串口工具的会话表里出现、默认落盘；断开、换成别的数据源、关闭绘图面板或退出时，绘图工具把它关掉。「选已有会话」只是旁听，不开也不关任何端口。绘图工具只在打开那个对话框（或点其中的「刷新」）时枚举串口，枚举不打开任何端口。
  这一段每一句都有测试：端口被占就拒绝（`tests/unit/plot/test_serial_source.py::test_a_busy_port_becomes_a_source_error`、
  `tests/gui/plot/test_view.py::test_a_device_port_another_session_holds_is_refused_and_nothing_is_opened`）；
  默认落盘、落盘不了就不开会话（`tests/integration/plot/test_plot_wiring.py::test_the_session_the_plot_opens_records_to_disk`、
  `test_a_session_that_cannot_record_is_not_opened_at_all`）；每一条退出路径都关掉自己开的会话
  （`tests/unit/plot/test_runtime.py::TestOwnedSessions`、`test_plot_wiring.py::test_shutdown_closes_the_session_the_plot_opened`、
  `tests/gui/plot/test_module.py::test_deactivate_closes_the_session_the_tool_opened`）；旁听的会话不开也不关
  （`tests/unit/plot/test_service.py::test_detach_on_an_attached_session_closes_nothing`、
  `test_module.py::test_deactivate_leaves_a_session_it_only_read`）；对话框自己不开任何端口
  （`tests/gui/plot/test_open_dialog.py::test_the_dialog_opens_nothing_itself`、`test_view.py::test_cancelling_the_port_dialog_opens_nothing`）。
* **热图工具的「打开串口…」同样会翻转 DTR / RTS**，与绘图工具同一条路径：请串口服务打开、在串口工具的会话表里出现、默认落盘；断开 / 换源 / 关闭面板 / 退出时关闭自开的会话，「选已有会话」只旁听。
  这一段的测试：端口被占就拒绝（`tests/unit/heatmap/test_serial_source.py::test_a_busy_port_becomes_a_source_error`、
  `tests/gui/heatmap/test_view.py::test_a_device_port_another_session_holds_is_refused_and_nothing_is_opened`）；
  默认落盘、落盘不了就不开会话（`tests/integration/heatmap/test_heatmap_wiring.py::test_the_session_the_heatmap_opens_records_to_disk`、
  `tests/unit/heatmap/test_serial_source.py::test_a_capture_that_cannot_start_means_no_session_and_a_source_error`）；
  每条退出路径都关掉自开的会话（`tests/unit/heatmap/test_runtime.py::TestOwnedSessions`、
  `test_heatmap_wiring.py::test_shutdown_closes_the_session_the_heatmap_opened`、
  `tests/gui/heatmap/test_module.py::test_deactivate_closes_the_session_the_tool_opened`）；旁听的会话不开也不关
  （`tests/unit/heatmap/test_service.py::test_detach_on_an_attached_session_closes_nothing`、
  `test_module.py::test_deactivate_leaves_a_session_it_only_read`）；对话框自己不开任何端口
  （`tests/gui/heatmap/test_open_dialog.py::test_the_dialog_opens_nothing_itself`、
  `tests/gui/heatmap/test_view.py::test_cancelling_the_port_dialog_opens_nothing`）。
* PPK2 的「DUT 上电」、带电「设置电压」都必须先确认；**断电不需要确认**；设备 RESET 没有入口。
* 测试与自检脚本**默认不打开任何真实端口**（这条承诺由 `tests/integration/test_probe_scripts.py` 钉住）。真机自检只走 `scripts/probe_*.py`，
  且每个要打开的端口都必须由你点名：`--port 端口`（两个脚本），或 `--discover`（仅 PPK2 脚本，
  探测全部候选口）。

## 架构导览

限界上下文内 DDD 四层，依赖只能向内、向下：

| 层 | 放什么 | 禁止 |
|---|---|---|
| `domain` | 值对象、聚合根、领域服务 | 任何第三方库、I/O、Qt |
| `application` | 用例门面、处理流水线、出站端口、线程运行时 | Qt、pyserial、infrastructure、presentation |
| `infrastructure` | pyserial 适配器、虚拟传输、文件落盘 | presentation、Qt |
| `presentation` | 纯格式化器、线程桥接、Qt 控件 | **infrastructure** |

```
src/egt/
├── shared/        共享内核（时钟 · 事件总线 · 编解码 · 路径 · **sources/** 字节源词汇与文件适配器）
├── platform/      工作台外壳：注册 / 发现 / 激活 / 活动栏 / 侧栏 / 编辑器页签 / 日志面板 / 设置
├── tools/serial/  串口调试（四层）
├── tools/ppk2/    功耗分析 PPK2（四层；numpy 只出现在 infrastructure/npz_capture.py）
├── tools/plot/    绘图（四层；除 PyQt6 外不 import 任何第三方库，读串口会话要经过串口工具的门面）
├── tools/heatmap/ 热图（四层；同样除 PyQt6 外零第三方库，帧数据不过桥）
├── plugins/crc/   内置示例插件
└── app/           组合根：装配对象图 · 命令行 · 无硬件演示
```

* 平台**永不** import 工具；工具之间只能到达对方的 `domain` / `application`。显示层只认识本工具的门面
  （`facade` / `dtos` / `ports`）；绘图与热图的 `domain` / `application` 连别的工具也不认识，串口门面只在串口工具发布的适配器（`serial/application/serial_source.py`）里被认识，两个工具各包一层工具名。
* 每个会话 / 探针 / 绘图服务 / 热图服务一条**独占**的工作线程（唯一属主，领域对象无锁）；GUI 线程只经门面发请求；
  回调在工作线程上，经**有界**桥接回到 GUI 线程（显示可有损但一定说出来，载入与落盘无损）。
* 一切随数据增长的缓冲都有上限，超限时显式标记。

上表与这三条都不是口头约定：[`tests/architecture/test_layering.py`](tests/architecture/test_layering.py) 把 `src/egt`
下每一条 `import` 对照规则检查（改完代码先跑它）；缓冲上限逐项列在 [docs/architecture.md](docs/architecture.md) §8。

完整设计见 [docs/architecture.md](docs/architecture.md)（权威入口）。

## 文档索引

| 文档 | 内容 |
|---|---|
| [docs/architecture.md](docs/architecture.md) | 架构总览（**先读这篇**） |
| [docs/ddd/](docs/ddd/) | 限界上下文地图、串口工具领域模型、平台模型 |
| [docs/adr/](docs/adr/README.md) | 18 篇架构决策记录 |
| [docs/packaging.md](docs/packaging.md) | 打包：PyInstaller / Nuitka 等方案对比、构建与冒烟、分发限制 |
| [cpp/README.md](cpp/README.md) | C++/Qt6 性能工程（0.1.0）：内置工具、构建与基准、验证边界 |
| [cpp/ARCHITECTURE.md](cpp/ARCHITECTURE.md) | C++ 平台契约、依赖方向、线程模型与迁移状态 |
| [cpp/docs/plugin-development.md](cpp/docs/plugin-development.md) | C++ 工具插件（静态模块）开发规范 |
| [docs/embedded-tool-landscape.md](docs/embedded-tool-landscape.md) | 主流嵌入式工具格局、EGT 差距与优化优先级 |
| [docs/reuse-inventory.md](docs/reuse-inventory.md) | 本机/Git 可复用资产、插件路线与许可证边界 |
| [docs/plugin-pack.md](docs/plugin-pack.md) | 第一波 C++ 插件：用途、离线验证与最短上手路径 |
| [docs/headless.md](docs/headless.md) | 无头运行器：CLI、JSON/JUnit、只读 MCP 与 `sim://` 安全边界 |
| [docs/windows-build.md](docs/windows-build.md) | 在 Windows x64 上构建/测试/打包 EGT-CPP（待真机验证） |
| [docs/diy-debug-board.md](docs/diy-debug-board.md) | 自制调试探针/调试板选项与 EGT 接入 |
| [docs/platform.md](docs/platform.md) · [docs/plugins.md](docs/plugins.md) | 平台设计 · 插件开发指南 |
| [docs/serial-tool.md](docs/serial-tool.md) · [serial-core](docs/serial-core.md) · [serial-infrastructure](docs/serial-infrastructure.md) | 串口工具：使用说明 / 领域与应用层 / 适配器与落盘格式 |
| [docs/ppk2-tool.md](docs/ppk2-tool.md) · [ppk2-core](docs/ppk2-core.md) · [ppk2-infrastructure](docs/ppk2-infrastructure.md) | PPK2 工具：使用说明 / 应用层 / 网关与 npz |
| [docs/crc-tool.md](docs/crc-tool.md) | CRC 插件（最小可用插件参考实现） |
| [docs/sources.md](docs/sources.md) | 共享字节源内核：DTO / 端口 / 文件适配器 / 串口消费套件 / 端点对话框 |
| [docs/plot-tool.md](docs/plot-tool.md) · [plot-core](docs/plot-core.md) · [plot-infrastructure](docs/plot-infrastructure.md) | 绘图工具：使用说明与显示阶段设计 / 领域与应用层 / 适配器 |
| [docs/heatmap-tool.md](docs/heatmap-tool.md) · [heatmap-core](docs/heatmap-core.md) · [heatmap-infrastructure](docs/heatmap-infrastructure.md) | 热图工具：使用说明与显示阶段设计 / 领域与应用层 / 适配器与 `sim://matrix` |
| [docs/socket-tool.md](docs/socket-tool.md) | 网络调试：TCP client/server、UDP、回环绑定与线程模型 |
| [docs/autotest-tool.md](docs/autotest-tool.md) | 产测自动化：JSON 计划、判定/重试/重复、报告格式与线程模型 |
| [docs/firmware-tool.md](docs/firmware-tool.md) | 固件分析：ELF32/64、GNU ld map、符号/内存表 |
| [docs/rtt-tool.md](docs/rtt-tool.md) | RTT 终端：GDB Server、RTT 控制块/环形缓冲、真机未验证边界 |
| [docs/hci-tool.md](docs/hci-tool.md) | HCI 日志：btsnoop、H4 解码、过滤与详情 |
| [docs/dapstudio-comparison.md](docs/dapstudio-comparison.md) | 与 DapStudio 的能力对比、取舍与后续缺口 |
| [docs/NOTES.md](docs/NOTES.md) · [docs/LEARNINGS.md](docs/LEARNINGS.md) | 怪癖与坑 · 反思日志 |
| [CHANGELOG.md](CHANGELOG.md) | 变更日志 |
| [AGENTS.md](AGENTS.md) | 给在此仓库工作的 AI agent 的指路（改代码前先读） |

## 测试与自检

```bash
cd /Users/andylos/project/embeding_gui_tool
.venv/bin/python -m pytest -q                     # 全量：4087 条，全部离线
.venv/bin/python -m pytest tests/architecture -q  # 可执行的分层规则、Python 3.10 语法、文档里的测试引用（148 条）
.venv/bin/ruff check src tests scripts packaging   # 必须 0 error
.venv/bin/python scripts/probe_device.py          # 串口自检：本机 5 PASS / 1 SKIP，退出码 0
.venv/bin/python scripts/probe_ppk2.py            # PPK2 自检：本机 2 PASS / 1 SKIP，退出码 0
```

测试全部离线可跑，Qt 走 `offscreen`，**绝不打开真实串口**。按层级：架构 156 / 单元 2437 /
集成 120 / 界面 1229。两个自检脚本输出四态报告（PASS / SKIP / FAIL / WARN），没有硬件时 SKIP 且
退出码为 0；它们**默认不打开任何真实端口**（`tests/integration/test_probe_scripts.py`）——真机检查要你自己点名：
`--port 端口`，或（仅 PPK2 脚本）`--discover` 探测全部候选口。

## 已验证 / 未验证

**已验证（2026-12-10，macOS arm64，Python 3.14.7）**

* 全量 4087 条测试通过（pytest 退出码 0）；ruff 0 error；两个自检脚本如上。
* `--demo` 在**真实窗口**下启动、运行、退出（退出码 0），数据完整落盘，传感器会话的三条曲线画在编辑器区的「绘图」页签，24 × 32 的矩阵在「热图」页签里按 10 Hz 刷新并可逐帧回放；npz 用 `np.load` 回读正常。
* **产测自动化**：真实窗口里经 `sim://echo` 打开会话，运行带变量/如果/循环的流程（读值保存、
  条件分支、循环回写）全部 PASS；`sessions/autotest_<时间戳>/` 写出 `report.csv` /
  `transcript.log` / `plan.json` / `summary.txt`；截图核对计划、结果路径、报告路径与收发记录同屏，
  以及树形可视化编辑器（动作/如果/循环嵌套 + 字段表单）。
* **冻结应用**（Python 3.14.7 / macOS arm64，0.7.0）：PyInstaller 6.22.3 的 `EGT.app` 约 83.3 MB，
  `--version`、`--open crc`（入口点插件）、`--demo`（四个工具 + 落盘 + 日志文件）三条冒烟全部通过；
  Nuitka 4.4.2 真编译（`egt_entry.app`，约 97.4 MB）同样三条通过，`--version` 冷启动约 0.21–0.23 s，
  但构建慢、最低 macOS 26.0、bundle 名与图标未打磨，仍保留 A/B、未切换。
* **Windows x64**（PyInstaller 6.22.3 / Python 3.12.10，Wine 11.23 下构建）：`dist/EGT/EGT.exe`
  （PE32+ x86-64）三条冒烟全部 PASS；分发 zip 约 46 MB。**32 位 Windows 不支持**（PyQt6
  无 win32 轮子）；尚未在真实 Windows 机器上验证。
  未签名/未公证、仅 arm64（见 [docs/packaging.md](docs/packaging.md)）。
* **文件日志**：真实入口子进程与冻结 `--demo` 都写出非空 `egt.log`；轮转 5 MB × 3，不可写目录
  不阻止启动（`tests/unit/shared/test_logging_setup.py`、`tests/gui/test_app_smoke.py`）。
* 绘图工具经三个只读的独立评审，评审清单逐条复核并修复；每个修复都有让撤回它就变红的测试，
并用变异验证（见 [CHANGELOG](CHANGELOG.md) 0.2.0）。
* 文档里的每一条测试引用都对着测试树解析过，没有指向不存在的用例或类
  （`tests/architecture/test_doc_references.py` 每次跑测试都会再查一遍）。
* 上面"经冒烟验证的启动命令"的每一条都真的跑过并检查了退出码；另外实测过
  `--workspace` 覆盖 `EGT_WORKSPACE`、未知工具 id 只记一条错误、非法日志级别退出码 2。
* "兼容 Python 3.10"：全部 122 个模块都能按 3.10 语法解析，`StrEnum` / `tomllib` / `Self` 没有出现在代码里——
  这一条现在每次跑测试都会检查（`tests/architecture/test_python_310_syntax.py`），不再是一次性的手工检查。
  在 Python 3.12 解释器下全部模块可编译、46 个无 Qt 模块可导入（后者是 0.1.0 时的检查，之后新增的绘图模块只做了前一项）。

**未验证（如实列出）**

* **PPK2 没有上过真机**：协议、换算、npz 布局是连同真机验证过的测试一起从 `ppk2_mcp` 移植的，
  但本仓库的 pyserial 网关、候选口识别规则、DUT 供电状态模型只在字节级 mock 上验证过。
  候选口判据还有已知的副作用面——Nordic 自家开发板的串口也会被「刷新」打开（见「硬件安全」）；
  没有真机就无法把它收窄。
* **串口工具没有接过真实 USB 转串口设备**（`loop://`、`pair://`、PTY 已验证）。
* **绘图也没有上过真机**：真实串口设备上的大流量、真实二进制协议都只在模拟端点（`sim://sensor`、`sim://binary`）
  与真实文件上验证过。它的 X 轴是行号不是时间；无帧头的定长流在丢字节后可能一直错位；
  你自己写的正则若回溯严重会让绘图停住（串口接收与落盘不受影响）；保留的原始数据满 2 MiB 时改一次格式约 0.2 秒。
* **Qt 槽里未处理的异常会让整个程序结束**：没有全局兜底。已知的会失败的槽（两个工具的打开对话框与绘图面板写设置、
  关机、演示步骤）各自兜住并有测试；别的槽没有兜底网。
* Windows / Linux 没有实测；没有在 Python 3.10 解释器上跑过测试；安装命令未在全新环境重测。
* 写 npz 的耗时是用不重复的仿真数据实测的（约每采集 1 秒 10 ms）；真实数据、慢盘、网络盘未测。
* 测量中直接关闭窗口是安全的，但窗口消失后进程可能还会停留几秒写 npz，界面没有"正在保存"提示。

更完整的边界见 [docs/architecture.md §11](docs/architecture.md) 与 [CHANGELOG.md](CHANGELOG.md)。
