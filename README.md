# EGT — Embedded GUI Toolbench

> 跨平台、可插拔的嵌入式 GUI 工具箱（PyQt6 + pyserial）：一个**工具无关**的工作台外壳 + N 个工具。
> 当前版本 **0.1.0（MVP）**。
>
> **先读这一行**：原型只在 macOS arm64 上验证过；**PPK2 与真实串口都没有上过真机**
> （详见 [已验证 / 未验证](#已验证--未验证)）。

**铁律（高于一切）**：数据的载入 / 处理 / 显示必须分离解耦，数据流严格单向。
它不是口头约定——[`tests/architecture/test_layering.py`](tests/architecture/test_layering.py)
把 `src/egt` 下的每一条 import 都对照规则检查。

```
载入 Ingest ──▶ 处理 Process ──▶ 显示 Display
 串口：DataChunk ──▶ StreamRecord ──▶ 文本
 PPK2：bytes     ──▶ SampleBatch   ──▶ 曲线 / 文本
```

## 工具清单

| 工具 | 工具 id | 用途 | 破坏性 |
|---|---|---|---|
| **串口调试** | `serial` | 多个串口**同时**收发；文本 / HEX / 混合显示；行 / 块分帧；自动落盘；发送历史与定时重发；虚拟端点 `pair://`、`sim://`、`pty-master://` | 否。不提供 DTR / RTS 手动控制。**注意**：打开串口会翻转 DTR，对带自动复位电路的板子（Arduino、ESP32 等）相当于按一下复位 |
| **功耗分析 (PPK2)** | `ppk2` | Nordic Power Profiler Kit II：100 kSa/s 电流采样、实时曲线（min–max 包络）、运行统计、每次测量落盘 npz | **是**，两种方式。① 它会**给被测设备供电 / 调压**：「DUT 上电」与带电调压必须先确认（服务层 + 界面双层）；设备 RESET（0x20）不提供。② 点「刷新」会**打开所有"看起来是 Nordic 设备"的串口**（产品名含 `PPK2` / 厂商含 `Nordic` / `vid == 0x1915`）——Nordic 自家开发板（nRF52 DK、Dongle 等）也在其内，打开即翻转 DTR 并写入一个 `0x19` 字节；其它厂商的串口一律不碰 |
| **CRC 计算** | `crc` | CRC-8 / 16 / 32 等常用算法 | 否。同时是"最小可用插件"的参考实现 |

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

### 经冒烟验证的启动命令

2026-12-09 在 macOS arm64 上逐条实测（自动退出用测试钩子 `EGT_EXIT_AFTER_MS`，走的是正常的
"关闭窗口"路径）：

| 命令 | 用途 | 实测结果 |
|---|---|---|
| `/Users/andylos/project/embeding_gui_tool/.venv/bin/python -m egt --demo` | **无硬件演示**：真实窗口，自动打开 3 个模拟串口会话并开始一段模拟功耗测量 | 窗口启动、自动退出钩子（4 秒）到点后关闭、**退出码 0**；落盘 1 个 `ppk2_*/…npz`（回读正常：约 28 万样本、0 丢样）与 1 个 `serial_*/`（3 组 `.bin` + `.log`） |
| `/Users/andylos/project/embeding_gui_tool/.venv/bin/python -m egt` | **日常使用**：真实串口 + 真实 PPK2 | 只在无窗口（`QT_QPA_PLATFORM=offscreen`）下验证过：带 `--open serial,crc,ppk2` 启动 → 退出码 0，未打开任何会话、未落盘。本机没有 USB 串口设备，未做真机收发 |
| `EGT_MOCK=1 /Users/andylos/project/embeding_gui_tool/.venv/bin/python -m egt` | 无硬件，只使用模拟后端（不自动打开会话） | 退出码 0 |
| `/Users/andylos/project/embeding_gui_tool/.venv/bin/egt --demo` | 同第一条，走控制台脚本 | 退出码 0，落盘同上 |
| `/Users/andylos/project/embeding_gui_tool/.venv/bin/python -m egt --help` | 看全部参数 | 退出码 0 |

"演示"隐含 mock，`--demo` 与 `EGT_DEMO=1` 同义，绝不会去碰真实设备。

## 命令行与环境变量

参数与环境变量是同一个开关的两种拼写：给了参数就用参数，没给才看环境变量
（`--mock` / `--demo` 例外——参数与环境变量任一生效）。

| 参数 | 环境变量 | 作用 |
|---|---|---|
| `--mock` | `EGT_MOCK=1` | 只使用模拟后端 |
| `--demo` | `EGT_DEMO=1` | 启动后自动演示（隐含 `--mock`） |
| `--open serial,crc,ppk2` | `EGT_OPEN=serial,crc,ppk2` | 启动时激活的工具 id；未知 id 只记一条错误，不影响其它工具 |
| `--workspace DIR` | `EGT_WORKSPACE=DIR` | 数据落盘目录。默认：可写的当前目录，否则 `~/egt_workspace` |
| `--log-level debug\|info\|warning\|error` | `EGT_LOG_LEVEL=…` | 日志级别（默认 info），写 stderr。正常运行不产生应用日志 |
| —— | `EGT_CONFIG_DIR=DIR` | 设置文件所在目录。默认是各平台标准的用户配置目录下的 `EGT`；做演示或跑测试时设成临时目录，免得动到真实设置 |
| —— | `EGT_EXIT_AFTER_MS=N` | 测试钩子：N 毫秒后自动退出 |
| —— | `QT_QPA_PLATFORM=offscreen` | Qt 自带：不开窗口运行，用于自动化与截图 |

`EGT_MOCK` / `EGT_DEMO` 只认字面量 `1`（`true`、`yes` 都不算）。

## 数据落在哪

| 内容 | 位置 |
|---|---|
| 串口每次运行 | `<workspace>/sessions/serial_<YYYYmmdd_HHMMSS>/`，每个会话一对文件：`.bin`（无损）+ `.log`（可读） |
| PPK2 每次测量 | `<workspace>/sessions/ppk2_<YYYYmmdd_HHMMSS>/cap_<时间戳>_<6位hex>.npz`，键为 `meta` / `current_ua`(float32) / `logic`(uint8)，**与 `ppk2_mcp` 的 npz 互通** |
| PPK2 未完结的采集 | 同目录下的 `cap_….ppk2spool` 中转文件（测量进行中一直写入；npz 没能写出时保留）。样本还在——定长记录，格式见 [docs/ppk2-infrastructure.md](docs/ppk2-infrastructure.md)——但原型没有提供恢复命令 |
| 设置 | `<配置目录>/settings.json` |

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
* PPK2 的「DUT 上电」、带电「设置电压」都必须先确认；**断电不需要确认**；设备 RESET 没有入口。
* 测试与自检脚本**默认不打开任何真实端口**（这条承诺有测试）。真机自检只走 `scripts/probe_*.py`，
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
├── shared/        共享内核（时钟 · 事件总线 · 编解码 · 路径）
├── platform/      工作台外壳：注册 / 发现 / 激活 / 停靠面板 / 设置 / 日志面板
├── tools/serial/  串口调试（四层）
├── tools/ppk2/    功耗分析 PPK2（四层；numpy 只出现在 infrastructure/npz_capture.py）
├── plugins/crc/   内置示例插件
└── app/           组合根：装配对象图 · 命令行 · 无硬件演示
```

* 平台**永不** import 工具；工具之间只能到达对方的 `domain` / `application`。
* 每个会话 / 探针一条**独占**的工作线程（唯一属主，领域对象无锁）；GUI 线程只经门面发请求；
  回调在工作线程上，经**有界**桥接回到 GUI 线程（显示可有损但一定说出来，载入与落盘无损）。
* 一切随数据增长的缓冲都有上限，超限时显式标记。

完整设计见 [docs/architecture.md](docs/architecture.md)（权威入口）。

## 文档索引

| 文档 | 内容 |
|---|---|
| [docs/architecture.md](docs/architecture.md) | 架构总览（**先读这篇**） |
| [docs/ddd/](docs/ddd/) | 限界上下文地图、串口工具领域模型、平台模型 |
| [docs/adr/](docs/adr/README.md) | 10 篇架构决策记录 |
| [docs/platform.md](docs/platform.md) · [docs/plugins.md](docs/plugins.md) | 平台设计 · 插件开发指南 |
| [docs/serial-tool.md](docs/serial-tool.md) · [serial-core](docs/serial-core.md) · [serial-infrastructure](docs/serial-infrastructure.md) | 串口工具：使用说明 / 领域与应用层 / 适配器与落盘格式 |
| [docs/ppk2-tool.md](docs/ppk2-tool.md) · [ppk2-core](docs/ppk2-core.md) · [ppk2-infrastructure](docs/ppk2-infrastructure.md) | PPK2 工具：使用说明 / 应用层 / 网关与 npz |
| [docs/crc-tool.md](docs/crc-tool.md) | CRC 插件（最小可用插件参考实现） |
| [docs/NOTES.md](docs/NOTES.md) · [docs/LEARNINGS.md](docs/LEARNINGS.md) | 怪癖与坑 · 反思日志 |
| [CHANGELOG.md](CHANGELOG.md) | 变更日志 |
| [AGENTS.md](AGENTS.md) | 给在此仓库工作的 AI agent 的指路（改代码前先读） |

## 测试与自检

```bash
cd /Users/andylos/project/embeding_gui_tool
.venv/bin/python -m pytest -q                     # 全量：1267 条，全部离线
.venv/bin/python -m pytest tests/architecture -q  # 只跑可执行的分层规则（76 条）
.venv/bin/ruff check src tests scripts            # 必须 0 error
.venv/bin/python scripts/probe_device.py          # 串口自检：本机 5 PASS / 1 SKIP，退出码 0
.venv/bin/python scripts/probe_ppk2.py            # PPK2 自检：本机 2 PASS / 1 SKIP，退出码 0
```

测试全部离线可跑，Qt 走 `offscreen`，**绝不打开真实串口**。按层级：架构 76 / 单元 778 /
集成 53 / 界面 360。两个自检脚本输出四态报告（PASS / SKIP / FAIL / WARN），没有硬件时 SKIP 且
退出码为 0；它们**默认不打开任何真实端口**——真机检查要你自己点名：`--port 端口`，或
（仅 PPK2 脚本）`--discover` 探测全部候选口。

## 已验证 / 未验证

**已验证（2026-12-09，macOS arm64，Python 3.14.7）**

* 全量 1267 条测试通过（pytest 退出码 0）；ruff 0 error；两个自检脚本如上。
* `--demo` 在**真实窗口**下启动、运行、退出（退出码 0），数据完整落盘；npz 用 `read_capture`
  与 `np.load` 两种方式回读一致。
* 上面"经冒烟验证的启动命令"的每一条都真的跑过并检查了退出码；另外实测过
  `--workspace` 覆盖 `EGT_WORKSPACE`、未知工具 id 只记一条错误、非法日志级别退出码 2。
* "兼容 Python 3.10"：按 3.10 语法解析全部 98 个模块无问题；在 Python 3.12 解释器下全部模块可编译、
  46 个无 Qt 模块可导入。

**未验证（如实列出）**

* **PPK2 没有上过真机**：协议、换算、npz 布局是连同真机验证过的测试一起从 `ppk2_mcp` 移植的，
  但本仓库的 pyserial 网关、候选口识别规则、DUT 供电状态模型只在字节级 mock 上验证过。
  候选口判据还有已知的副作用面——Nordic 自家开发板的串口也会被「刷新」打开（见「硬件安全」）；
  没有真机就无法把它收窄。
* **串口工具没有接过真实 USB 转串口设备**（`loop://`、`pair://`、PTY 已验证）。
* Windows / Linux 没有实测；没有在 Python 3.10 解释器上跑过测试；安装命令未在全新环境重测。
* 写 npz 的耗时是用不重复的仿真数据实测的（约每采集 1 秒 10 ms）；真实数据、慢盘、网络盘未测。
* 测量中直接关闭窗口是安全的，但窗口消失后进程可能还会停留几秒写 npz，界面没有"正在保存"提示。

更完整的边界见 [docs/architecture.md §11](docs/architecture.md) 与 [CHANGELOG.md](CHANGELOG.md)。
