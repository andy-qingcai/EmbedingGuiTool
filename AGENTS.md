# EGT — 项目指路（给在此仓库工作的 AI agent）

> 先读这一页，再按链接深入。公约来源：`~/mcp_gen/PLATFORM-CONVENTIONS.md`（开发公约）与 `~/study/AI嵌入式平台/多agent评审框架.md`（评审标准）。

## 这是什么

EGT（Embedded GUI Toolbench）：跨平台、可插拔的嵌入式 GUI 工具箱（PyQt6 + pyserial）。
一个工具无关的 VS Code 式工作台（左侧活动栏与侧栏、中间编辑器页签与分栏列、底部日志面板）+ N 个工具。当前工具：**串口调试**（多串口同时收发、并排显示）、**功耗分析 PPK2**、**CRC 计算**（示例插件）、**绘图**（串口会话 / 文件 → 多曲线）、**热图**（二进制定长帧 → 方格热图与回放）、**网络调试**（TCP client/server、UDP，可多开连接；服务端只绑回环）、**固件分析**（ELF / GNU ld map）、**RTT 终端**（经 GDB Server 接入 SEGGER RTT）、**HCI 日志**（Android btsnoop 解码）、**产测自动化**（JSON/可视化流程：收发、变量、范围断言、条件/循环、重试与报告）。外壳另有**浅色 / 深色 / 跟随系统**主题。
**PPK2、真实串口、绘图/热图的真实数据源、RTT 真实探针、网络真实设备都还没有上过真机**；固件/HCI 解析只用合成样本验证过。涉及它们的"应该能工作"都只是 mock / 合成数据上成立。

## C++/Qt6 性能工程（独立于 Python 规则）

`cpp/` 是性能敏感路径的 C++/Qt6 工程（独立版本 0.1.0），Python 版继续作为功能参照。
已移植十个内置工具：串口、PPK2、绘图、热图、CRC、网络、固件、RTT、HCI、产测；并新增 GDB 调试、BLE 桥、IMU、SVD、QuickLog、时间戳剖析、调试探针、总线分析、固件合并、Modbus 主站十个静态插件；另有 `egt_headless` 无头运行器（CLI + 只读 MCP）。
静态 `IToolModule`/`IToolHost`/`ServiceRegistry` + 每工具静态库，工具间只经 `IRawSource`
（实现见 `cpp/ARCHITECTURE.md`）。它**不受** Python 的四层 import 规则约束，但保持同样的
原则：IO/处理不在 GUI 线程、所有增长缓冲有上限、采样原始字节落盘。

```bash
./cpp/scripts/build.sh          # Qt6 + CMake + Ninja（含分层检查与 28 个测试）
./cpp/scripts/smoke.sh          # offscreen 演示 + 基准
./cpp/scripts/package_macos.sh  # macOS .app + dist/EGT-CPP-macOS-<arch>.zip
powershell -ExecutionPolicy Bypass -File cpp/scripts/package_windows.ps1  # Windows x64 zip（在 Windows 上）
```

**打包纪律**：每次打包必须分别产出 Windows x64 与 macOS 两个独立压缩包，文件名分开；
不能只打一个平台或把同一产物改名冒充另一个平台。macOS 用 `package_macos.sh`，Windows 用
`package_windows.ps1`（两者都支持跳过重复构建），CI 的 `.github/workflows/cpp.yml` 在
两个 runner 上分别上传 artifact。没有 Windows 机器/remote 时，如实说明 Windows 包未产出。

状态：所有工具均有 QtTest（28 个测试目标，含真实 `sim://`/loopback 集成）；绘图有
每源解析配置、≤32 个 `SeriesCatalog` slot、有界 `PlotBridge`、可见窗口二分索引与
gap 断线、悬停曲线联动串口文本高亮；串口视图可暂停显示（端口仍接收/落盘），暂停经
`IStreamPauseController` 冻结绘图跟随，继续时补回曲线与文本；关闭会话后保留文本面板
供分析；绘图断开自开串口会关闭它；新增 `debug`（GDB + ELF 符号/`addr2line`）、`blebridge`、`imu`、`svd`、
`qlog`、`tsprof`、`probe`、`bus`（CSV/VCD）、`fwmerge`、`modbus` 十个离线优先插件（GDB 不做 Flash、BLE 不做
SUOTA、IMU 姿态仅显示用、probe 只调外部 pyOCD/OpenOCD、bus 无实时采集、fwmerge 只做
HEX/BIN、modbus 只验证过回环假从站）；`egt_sources` 源目录库已测试但工具界面尚未接线；只在
macOS arm64 构建过，Windows/Linux 由 `.github/workflows/cpp.yml` 准备但未执行；
真实硬件（串口/PPK2/J-Link）未验证。`cpp/scripts/package_macos.sh` 产出 macOS `.app` + zip。
改 C++ 侧先读 [cpp/README.md](cpp/README.md) 与 [cpp/ARCHITECTURE.md](cpp/ARCHITECTURE.md)；
不要让 Python 的架构测试去扫描 `cpp/`。

## 铁律（高于一切）

**数据的载入 / 处理 / 显示必须分离解耦。** 数据流单向：串口 `DataChunk → StreamRecord → str`；PPK2 `bytes → SampleBatch → 曲线 / 文本`；绘图 `RawChunk → RowBatch → 曲线`；热图 `RawChunk → FrameNotice / FrameData → 方格热图`；网络 `socket bytes → NetMessage → 文本`；固件 `文件 → ElfReport/MapReport → 表格`；RTT `GDB 内存 → RttDataEvent → 终端`；HCI `btsnoop bytes → HciRecord → 表格`。

- 领域层纯 Python，零第三方依赖；Qt 只准出现在 `presentation` 与组合根。
- pyserial 只准出现在工具的 `infrastructure`（串口：`egt/tools/serial/infrastructure`；PPK2：`egt/tools/ppk2/infrastructure`）；numpy **只准**出现在 `egt/tools/ppk2/infrastructure`。
绘图、热图、网络调试、固件分析、RTT、HCI 六个上下文**只准** import PyQt6 这一个第三方库（各有 `test_*_needs_no_third_party_library_but_qt`）。
- 显示层对应用层只准 import `facade` / `dtos` / `ports`（九个上下文都是，各有具名守卫测试）。
- 平台永不 import 工具；工具之间只准到达对方的 `domain` / `application`。绘图与热图的 `domain` / `application`
  连这个也不准：串口门面只在串口工具发布的适配器（`serial/application/serial_source.py`）里被认识，
  绘图/热图的 `infrastructure/serial_source.py` 只是给它加工具名的薄包装（`test_plot_processing_knows_no_other_tool`、
  `test_heatmap_processing_knows_no_other_tool`）。
- 字节源的共享词汇在 `egt.shared.sources`（只依赖标准库）：两个消费者指向同一 DTO / 端口 / 文件适配器，
  由 `tests/unit/shared/test_sources.py` 的身份断言钉住；共享的是类型与实现位置，不共享线程或队列。
- **这些不是口头约定**：`tests/architecture/test_layering.py` 检查每一条 import。改完代码先跑它。

## 硬件安全（硬性）

- **打开串口就会翻转 DTR / RTS**（会复位 Arduino / ESP32 这类板子）。任何会打开真实端口的路径都必须出自用户的显式动作；新增这样的路径前先问用户。
- PPK2 会**给被测设备供电**：上电、带电调压必须先确认（服务层抛 `ConfirmationRequired` + 界面确认框，两层都已实现，新入口不得绕过）。设备 RESET（0x20）不提供，也不要加。
- **关串口不等于断电**：拿不到"探针收下了电源命令"的证据，就写 `dut_power_may_persist=True`，不许断言"没在供电"。凡是用户请求的影响硬件的动作，失败必须有到达界面的路径。
- PPK2 的候选口规则（`ppk2/infrastructure/pyserial_ports.py::is_ppk2_candidate`）认的是"Nordic 设备"而不是"PPK2"，没有在真机上核实过。改它之前先读 [docs/ppk2-infrastructure.md](docs/ppk2-infrastructure.md) 的「候选口规则」：收窄会让设备找不到，放宽会碰到隔壁的板子，两者都需要真机验证。
- **自检脚本默认不打开任何真实端口**（串口要 `--port`，PPK2 探测候选口要 `--discover`）；这条承诺由 `tests/integration/test_probe_scripts.py` 钉住。
- **采样数据一律落盘**到 `<workspace>/sessions/<工具>_<时间戳>/`；界面与日志只引用路径 + 摘要。网络服务只绑 127.0.0.1。绘图与热图工具自己不落盘，但经串口服务打开的会话默认落盘（适配器用 `capture=True`）。产测自动化每次运行自动写 `sessions/autotest_<时间戳>/`（report.csv / transcript.log / plan.json / summary.txt）。
- **绘图、热图与产测自动化工具的「打开串口…」同样会翻转 DTR / RTS**：端口是请串口服务打开的（对话框里写着这句），这是这些工具唯一的硬件动作；关掉的是它自己打开的会话，旁听的会话不动。热图激活失败时演示不打开任何端口（`tests/gui/test_app_smoke.py::test_heatmap_demo_opens_no_port_when_the_tool_fails_to_show`）。产测的运行只由「开始」触发，计划本身不会在工具激活时自动执行。
- **网络调试会打开 socket**：TCP client 连接、TCP server 监听、UDP 绑定都只由用户点击触发；**服务端与 UDP 绑定只允许回环地址**（127.0.0.1 / localhost / ::1），客户端可以连用户输入的任意地址。测试只用 loopback 与假 transport，绝不访问外网。
- **RTT 终端经 GDB Server 访问目标，不直接占用探针**：连接、扫描、开始接收、发送都只由用户点击触发；扫描会经 GDB 更新 up 缓冲 `RdOff`，发送会写目标 down 缓冲。未在真实 J-Link / pyOCD / OpenOCD 上验证；不要把"连接到 GDB Server"写成"已接管探针"。
- **固件分析与 HCI 日志只读文件**：64 MiB 上限，不写目标、不碰探针。
- **Qt 槽里不得让异常逃出**：全仓库没有 `sys.excepthook`，槽里未处理的异常 = SIGABRT。会失败的调用（写设置、调别的服务）在槽里要自己兜住，并报告到界面或日志（`tests/gui/plot/test_view.py::TestSettings`、`tests/gui/heatmap/test_view.py::TestSettings`、`tests/gui/{serial,plot,heatmap}/test_open_dialog.py`、`tests/integration/test_app_wiring.py` 的关机次序测试）。面板构造时**不得**写设置；进程内测试只能证明异常没逃出槽，"程序没结束"由独立进程的真实入口测试证明。

## 常用命令

```bash
cd /Users/andylos/project/embeding_gui_tool
.venv/bin/python -m pytest -q                          # 全量测试（全离线，Qt 用 offscreen）
.venv/bin/python -m pytest tests/architecture -q       # 只跑分层规则
.venv/bin/ruff check src tests scripts packaging        # 必须 0 error
.venv/bin/python -m egt                                # 启动工作台（真实串口 + 真实 PPK2）
.venv/bin/python -m egt --demo                         # 无硬件演示：自动打开四个模拟串口会话 + 模拟功耗测量 + 传感器会话三条曲线 + 热图矩阵回放（隐含 mock）
EGT_MOCK=1 .venv/bin/python -m egt                     # 无硬件，只使用模拟后端（不自动打开会话）
.venv/bin/python scripts/build_binary.py               # 冻结打包（PyInstaller，可选 extra：[packaging]）
.venv/bin/python scripts/build_binary_nuitka.py         # A/B：Nuitka 真编译（可选 extra：[packaging-nuitka]）
.venv/bin/python scripts/smoke_binary.py                # 冻结产物冒烟：offscreen + mock，不碰真实端口
.venv/bin/python scripts/probe_device.py               # 串口环境自检（PASS/SKIP/FAIL/WARN），默认不打开任何真实端口
.venv/bin/python scripts/probe_ppk2.py                 # PPK2 自检，同上
```

依赖只装进本仓库 `.venv`（`python3 -m venv .venv && .venv/bin/pip install -e ".[dev]"`）。**不要新增第三方依赖**，除非用户明确要求；标准库能解决的不加依赖。

## 改代码前必读（契约）

| 要改什么 | 先读 |
|---|---|
| 插件/工具如何接入 | `src/egt/platform/presentation/api.py` → [docs/plugins.md](docs/plugins.md) |
| 串口的用例门面（显示层唯一允许对话的接口） | `src/egt/tools/serial/application/facade.py`（docstring 即规格） |
| 串口的字节来源 / 落盘 / 枚举的端口 | `src/egt/tools/serial/application/ports.py` |
| 串口的值对象与数据模型 | `src/egt/tools/serial/domain/{config,stream,session}.py` |
| PPK2 的用例门面 | `src/egt/tools/ppk2/application/facade.py`（docstring 即规格） |
| PPK2 的网关 / 采集仓储端口 | `src/egt/tools/ppk2/application/ports.py` |
| 绘图的用例门面（显示层唯一允许对话的接口） | `src/egt/tools/plot/application/facade.py`（docstring 即规格）→ [docs/plot-core.md](docs/plot-core.md) |
| 绘图的出站端口与适配器 | `src/egt/tools/plot/application/ports.py` → [docs/plot-infrastructure.md](docs/plot-infrastructure.md) |
| 绘图的解析规格、行解析器、帧解码器、行存储 | `src/egt/tools/plot/domain/{spec,parsing,frame_decoder,store}.py` → [docs/plot-core.md](docs/plot-core.md) |
| 字节来源的共享词汇 / 文件适配器 | `src/egt/shared/sources/` → [docs/sources.md](docs/sources.md) |
| 热图的用例门面（显示层唯一允许对话的接口） | `src/egt/tools/heatmap/application/facade.py`（docstring 即规格）→ [docs/heatmap-core.md](docs/heatmap-core.md) |
| 热图的出站端口与适配器 | `src/egt/tools/heatmap/application/ports.py` → [docs/heatmap-infrastructure.md](docs/heatmap-infrastructure.md) |
| 热图的帧规格、切帧器、数值解码、帧历史 | `src/egt/tools/heatmap/domain/{spec,frame_decoder,cells,frame_store}.py` → [docs/heatmap-core.md](docs/heatmap-core.md) |
| 产测计划格式、判定/重试语义、报告字段 | `src/egt/tools/autotest/domain/{plan,report,matching}.py` → [docs/autotest-tool.md](docs/autotest-tool.md) |
| 产测的用例门面 / 线程与报告写入 | `src/egt/tools/autotest/application/{facade,runtime,service}.py`、`infrastructure/report_store.py` |
| PPK2 的数据模型与协议事实（从 `ppk2_mcp` 移植） | `src/egt/tools/ppk2/domain/{model,protocol,converter}.py` |
| 整体设计与"为什么这样" | [docs/architecture.md](docs/architecture.md) → [docs/adr/](docs/adr/README.md) |
| 统一语言（术语表） | [docs/ddd/02-serial-tool-model.md](docs/ddd/02-serial-tool-model.md) |

**契约只增不改**：上述文件的公开名字与签名已被多层依赖；要改就做增量扩展并同步所有使用方与文档。

## "我想做 X，应该动哪里"

| X | 动哪里 | 不许动 |
|---|---|---|
| 新增一个工具 | 新建 `egt/tools/<x>/` 或 `egt/plugins/<x>/`，四层照抄；自足工具走 entry point `egt.tools`，需要注入服务的在 `egt/app/bootstrap.py` 显式注册 | 平台代码 |
| 新的字节来源（TCP、USB…） | `serial/infrastructure` 新增 `TransportFactory`，在组合根的 `CompositeTransportFactory` 里登记 | domain / application / presentation |
| 新的切包规则（协议帧） | `serial/domain/framing.py` 新增 `Framer` + `create_framer` 分支 | 其它一切 |
| 新的显示格式 | `serial/presentation/formatters.py` 新增 `RecordFormatter` | 处理与载入 |
| 改界面文案 | 各 presentation 模块里的中文字符串；会话生命周期文案集中在 `serial/application/messages.py` 与 `ppk2/application/messages.py` | —— |
| 改串口落盘格式 | `serial/infrastructure/binlog.py`（同步改文档与往返测试） | —— |
| 改 PPK2 的 npz 内容 | `ppk2/infrastructure/npz_capture.py`（npz 与 `ppk2_mcp` 互通：键名与每个字段的语义不得擅改，同步文档与往返测试） | 其它层（处理阶段不碰 numpy） |
| 给 PPK2 加统计量 | `ppk2/application/stats.py` + `domain/model.py::PowerStats`（口径与 `ppk2_mcp` 对齐：`missed_ratio = missed / n`，无有效样本时均值 `NaN`） | 显示层自己算 |
| 给 PPK2 加一条会影响硬件的命令 | 先停下向用户复述；再读 [ADR-0010](docs/adr/0010-ppk2-ported-protocol-stack-numpy-only-in-infrastructure.md) | 绕过 `ConfirmationRequired` |
| 改 PPK2 的候选口识别规则 | 见上文「硬件安全」 | 不经用户同意改判据 |
| 产测计划的新字段 / 新判定方式 | `autotest/domain/plan.py` + `matching.py` / `variables.py`；同步 `docs/autotest-tool.md` 与计划校验测试 | 显示层自己解释计划；绕过 `PlanError` |
| 产测可视化编辑器的树/表单 | `autotest/presentation/flow_editor.py` + `view.py`；保存前必须走 `parse_plan` | 另造执行模型；跳过校验写回 JSON |
| 新的行 / 帧格式（绘图） | `plot/domain/` 加解析器或解码器 + `ParserSpec` 的字段；`plot/presentation/view.py` 的解析栏跟上 | 载入层（它只搬字节） |
| 改绘图的显示（颜色、缩放、窗口、表格） | `plot/presentation/{view,chart}.py` | domain / application（它们不认识控件） |
| 新的帧格式 / 改热图的显示（配色、方格、回放） | `heatmap/domain/{spec,frame_decoder}.py` + `heatmap/presentation/{view,grid,colormap,playback,player}.py` | 载入层（它只搬字节）；跨层共享处理（帧数据不过桥） |
| 读另一个工具的数据 | 优先用对方发布的现成适配器（范本：串口的 `serial/application/serial_source.py`，两个工具各包一层工具名）；没有时己方 `infrastructure/` 写适配器包住对方发布的门面 | 对方的 `infrastructure` / `presentation`；己方的 domain / application 直接 import 对方 |

## 线程模型（改工作线程代码前必须理解）

**串口**：每个会话一个工作线程，**独占** transport、聚合根、分帧器、落盘 sink（所以它们无锁）。
GUI 线程只经门面发请求（命令队列进）；工作线程经 `SessionListener` 回调出——**回调在工作线程上**，表示层必须经 `SessionBridge` 搬到 GUI 线程。桥接队列有界，溢出时按"记录 → 过期统计 → 状态变更"的次序逐出，并向界面报告。详见 [ADR-0003](docs/adr/0003-single-owner-worker-thread-per-session.md)、[ADR-0004](docs/adr/0004-bridge-between-worker-and-gui.md)。

**PPK2**：全应用一个探针、一条 `ppk2-probe` 线程，独占网关与采集写入器。设备发现也在这条线程上跑，所以测量中不执行发现。退出路径固定为"先停测量 → 写完 npz → 关网关"，`shutdown(timeout_s, *, finalize_timeout_s)` 为写 npz 单独留等待预算（约每采集 1 秒 10 ms）。详见 [ADR-0010](docs/adr/0010-ppk2-ported-protocol-stack-numpy-only-in-infrastructure.md)。

**绘图**：全应用一个绘图服务、一条 `plot-worker` 线程，独占行流水线、入口队列与权威行存储。字节在**串口工具的**会话工作线程上到达：适配器回调只入有界队列（256 块）就返回。一把**不可重入**的锁守着队列、状态与快照，锁内绝不调监听器、绝不进串口源。GUI 线程经 `PlotBridge`（512 事件 + 40 ms 定时器）收事件。详见 [plot-core.md](docs/plot-core.md) §7。

**网络调试**：**每个连接**一条 `socket-worker` 线程、一个服务、一个 `SocketBridge`（256 事件 + 40 ms）与一个 `SocketPane`；监听器在锁外调用。面板用 `SPLIT` 各占一个编辑器列，所以多个连接同时可见；关一个面板只断该连接，全部关闭才停用工具。详见 [docs/socket-tool.md](docs/socket-tool.md)。

**固件分析 / HCI 日志**：各一条 `firmware-worker` / `hci-worker` 线程负责文件读取与解析，GUI 经各自的有界桥接收快照；文件上限 64 MiB，解析不在 GUI 线程。

**RTT**：一条 `rtt-worker` 线程独占 GDB socket 与轮询循环；连接/扫描/流式读取只在用户动作后开始，GUI 经 `RttBridge` 收通道数据与状态。详见 [docs/rtt-tool.md](docs/rtt-tool.md)。

**产测自动化**：全应用一个产测服务、一条 `autotest-worker` 线程，独占计划执行状态、当前步骤回复缓冲与报告写入器。串口记录在**串口工具的**会话工作线程上到达：适配器只入有界队列（4096 条），匹配与判定在 worker 上做；GUI 经 `AutotestBridge`（512 事件 + 40 ms）收快照/结果/流水。面板关闭时强制停止（最多等 3 s）再断开，自开的会话被关闭。详见 [docs/autotest-tool.md](docs/autotest-tool.md)。

**热图**：全应用一个热图服务、一条 `heatmap-worker` 线程，独占帧流水线、帧历史与文件读取。字节同样在**串口工具的**会话工作线程上到达：适配器回调只入有界队列（256 块）就返回。同一把**不可重入**的锁守队列、状态与快照，锁内绝不调监听器、绝不进串口源；监听器只收到序号，显示侧按序号 `read_frame` 取帧。GUI 线程经 `HeatmapBridge`（256 事件 + 40 ms 定时器）收事件。关机次序固定为 绘图 → 热图 → 产测自动化 → 串口 → PPK2（`AppServices.shutdown()`，`aboutToQuit` 只接这一处）。详见 [heatmap-core.md](docs/heatmap-core.md) §6 与 [ADR-0012](docs/adr/0012-heatmap-fixed-frames-worker-thread-tabbed-strip.md)。

锁规则与关机次序都有测试钉住：`tests/unit/plot/test_runtime.py::test_no_lock_is_held_while_a_listener_runs`、
`test_the_serial_source_is_never_asked_anything_under_the_runtimes_lock`、
`tests/unit/heatmap/test_runtime.py::test_no_lock_is_held_while_a_listener_runs`、
`test_the_serial_source_is_never_asked_anything_under_the_runtimes_lock`、
`tests/integration/test_app_wiring.py::test_shutdown_stops_every_service_in_order_whatever_one_of_them_does`。

## 测试纪律

- 全部离线可跑；**绝不打开真实串口**，尤其不要碰 `/dev/cu.debug-console` 与 `/dev/cu.Bluetooth-Incoming-Port` 这类系统端口。真机验证只走 `scripts/probe_device.py` / `scripts/probe_ppk2.py`，且要打开的端口必须由用户点名（`--port`；PPK2 探测候选口另需用户同意 `--discover`）。**不要自行加参数去碰真实端口。**
- **测试里不要枚举宿主机的真实端口**：`comports()` 一律打桩。注意 `Ppk2Gateway` 默认的候选口提供器是它自己模块里 import 的 `candidate_ports`——替换调用方脚本里的同名函数对它无效，要把 `candidates=` 显式传进去。
- GUI 测试用 pytest-qt（`qtbot`）+ offscreen；表示层测试用 Fake 门面（`tests/gui/serial/fake_api.py`、`tests/gui/ppk2/fake_api.py`），不接真服务。无界面的端到端测试用 `tests/support/fake_transport.py`、`tests/support/fake_probe.py` 或 `sim://`。
- **替身必须与真身逐格对拍**：新增或修改门面方法时，在对应 `test_fake_parity.py` 的表里加一行，并同步 Fake 的守卫（替身比真身宽松**或**更严都会让界面代码沿错误的路径通过测试）。对拍文件：`tests/gui/{serial,ppk2,plot,heatmap,socket,firmware,rtt,hci}/test_fake_parity.py`。
- 真实入口（`cli.main()`，内含 `app.exec()`）用**子进程**跑；确需进程内跑事件循环的测试打 `app_exec` 标记，由 `tests/gui/conftest.py` 强制排到最后——`exec()` 返回之后 `qtbot` 不再派发事件。
- 每个模块覆盖 正常 / 边界 / 失败；等待用轮询 helper（≤3 s），不用固定 sleep。pytest 的 `request` 是保留夹具名，`parametrize` 的参数不要叫它。
- 任何随数据增长的缓冲都要有上限并在超限时显式标记。
- GUI 测试里的 `SettingsService()` 没有磁盘，写设置永远成功；**写设置的路径**要另用 `tests/support/settings_store.py::CountingStore(refuse=True)` 让它失败一次（槽里的异常会结束程序，见「硬件安全」）。
- 改了组合根（`src/egt/app/`）先跑真实入口：`tests/gui/test_app_smoke.py` 里的子进程测试与 `app_exec` 测试（单元测试接不住"启动即失败"）。给 Qt 信号接槽时不要用 slots 数据类的绑定方法，用普通函数（见 [docs/NOTES.md](docs/NOTES.md) §3）。
- 提交门禁以 pytest **自己的**退出码为准（`pytest … | tail && git commit` 看的是 `tail` 的退出码）。在别的 git 工作树里验证提交时显式 `PYTHONPATH=<工作树>/src`，并先打印 `egt.__file__` 确认导入来源。
- 文档里每一条"只 / 永不 / 必须"都要能指到让违反它的测试变红的那条测试或代码路径；找不到就当场补。写下的测试名由 `tests/architecture/test_doc_references.py` 对着测试树解析：用例或类改了名、名字写错，测试变红。

## 约定

- 代码标识符/注释/docstring 用英文；**用户可见文案与文档用简体中文**。
- 开发机可能是 3.12/3.14，但代码必须兼容 **Python 3.10**（不用 `StrEnum`、`tomllib`、`typing.Self`、PEP 695 语法等）。
  `tests/architecture/test_python_310_syntax.py` 每次都查：全部模块按 3.10 语法解析、这几个名字不出现在代码里。
  它看不到的仍然没验证：标准库的其余接口、3.10 解释器本身。
- 失败绝不假成功：同步请求抛错，异步事件如实到达界面。
- 提交：原子提交，信息写清"做了什么 + 为什么"；无 remote 不 push。
- **不要把本仓库自行注册进 ZCode 配置**（`~/.zcode/`），由用户评审后决定。

## 文档索引

| 文档 | 内容 |
|---|---|
| [README.md](README.md) | 项目入口：工具表（含破坏性标记）、经冒烟验证的启动命令、硬件安全、已验证 / 未验证 |
| [docs/architecture.md](docs/architecture.md) | 架构总览（权威入口） |
| [docs/ddd/](docs/ddd/) | 上下文地图、串口工具领域模型、平台模型 |
| [docs/adr/](docs/adr/README.md) | 18 篇架构决策记录 |
| [docs/serial-tool.md](docs/serial-tool.md) · [serial-core](docs/serial-core.md) · [serial-infrastructure](docs/serial-infrastructure.md) | 串口工具：用户指南 / 领域与应用层 / 适配器、binlog 格式、虚拟端点 |
| [docs/ppk2-tool.md](docs/ppk2-tool.md) · [ppk2-core](docs/ppk2-core.md) · [ppk2-infrastructure](docs/ppk2-infrastructure.md) | PPK2 工具：用户指南 / 应用层 / 网关、候选口规则、npz |
| [docs/platform.md](docs/platform.md) · [docs/plugins.md](docs/plugins.md) | 平台设计 · 插件开发指南 |
| [docs/crc-tool.md](docs/crc-tool.md) | CRC 插件（最小可用插件参考实现） |
| [docs/plot-tool.md](docs/plot-tool.md) · [plot-core](docs/plot-core.md) · [plot-infrastructure](docs/plot-infrastructure.md) | 绘图工具：使用说明与显示阶段设计 / 领域与应用层 / 适配器 |
| [docs/heatmap-tool.md](docs/heatmap-tool.md) · [heatmap-core](docs/heatmap-core.md) · [heatmap-infrastructure](docs/heatmap-infrastructure.md) | 热图工具：使用说明与显示阶段设计 / 领域与应用层 / 适配器与 `sim://matrix` |
| [docs/socket-tool.md](docs/socket-tool.md) | 网络调试：TCP client/server、UDP、回环绑定策略、线程模型 |
| [docs/autotest-tool.md](docs/autotest-tool.md) | 产测自动化：JSON 计划、判定/重试/重复、报告格式、线程模型 |
| [docs/firmware-tool.md](docs/firmware-tool.md) | 固件分析：ELF32/64、GNU ld map、符号/内存表 |
| [docs/rtt-tool.md](docs/rtt-tool.md) | RTT 终端：GDB Server、控制块布局、通道读写、真机未验证边界 |
| [docs/headless.md](docs/headless.md) | 无头运行器：CLI、JSON/JUnit、只读 MCP、`sim://` 安全边界 |
| [docs/windows-build.md](docs/windows-build.md) | Windows x64 构建/测试/打包步骤与已知边界 |
| [docs/hci-tool.md](docs/hci-tool.md) | HCI 日志：btsnoop、H4 解码、过滤与详情 |
| [docs/dapstudio-comparison.md](docs/dapstudio-comparison.md) | 与 DapStudio 的能力对比、EGT 的取舍与后续缺口 |
| [docs/sources.md](docs/sources.md) | 共享字节源内核：DTO / 端口 / 文件适配器 / 串口消费套件 / 端点对话框 |
| [docs/packaging.md](docs/packaging.md) | 打包：方案对比（PyInstaller / Nuitka / …）、构建、冒烟、签名与分发限制 |
| [docs/NOTES.md](docs/NOTES.md) · [docs/LEARNINGS.md](docs/LEARNINGS.md) | 怪癖与坑 · 反思日志 |
| [CHANGELOG.md](CHANGELOG.md) | 变更日志（含已知边界） |
