# EGT-CPP — C++/Qt6 性能工程（实验）

这是 EGT 的 **C++/Qt6 工程**，目标是长期性能优化；Python 版（仓库根目录）继续用于
快速实现功能和作为行为参照。当前版本已把 Python 版的十个内置工具移植到 C++，并新增 GDB 调试、BLE 桥、IMU、SVD、QuickLog、时间戳剖析、调试探针、总线分析、固件合并、Modbus 主站十个离线优先插件，
共用平台契约、静态模块与 `IRawSource`；另有 `egt_headless` 无头运行器（CLI + 只读 MCP）。
各工具的实现边界与验证范围见下表。新工具的开发规范见
[cpp/docs/plugin-development.md](docs/plugin-development.md)。

## 现在有什么

| 模块 | 状态 | 说明 |
|---|---|---|
| 工作台 shell | 可用 | `IToolModule` / `IToolHost` / `ServiceRegistry` 静态模块；活动栏 + **可拖动/拆分/浮动/上下左右嵌入的 QDockWidget 面板**，当前面板可最大化/还原，日志也是 dock；浅色/深色/跟随系统主题与布局持久化 |
| 串口调试 | 可用 | 多会话服务（每会话一条 worker）；**每个会话一个独立 dock**，可同时可见/拖动；完整串口参数、按块/按行分帧、文本/HEX、独立发送方式、快捷指令保存/发送、每会话落盘开关、**暂停显示（串口继续接收/落盘，绘图同步冻结，继续时补回两边数据）**；关闭会话后**保留已收文本**供分析，再点「关闭面板」才移除；`EGTS` binlog + 可读 `.log`；`sim://perf/echo/sensor/binary/matrix`；绘图可直接用 `tcp://`/`telnet://`/`udp://` 网络字节流 |
| 绘图 | 可用 | 合成 1M 点基准；**可同时接入多个串口/网络会话或文本日志**；解析方式按数据源分别配置：自动、key=value、分隔符、正则命名分组、**printf 多格式规则**（一条流里识别多种消息）；每条曲线有独立 slot（最多 32）、颜色、显示开关、乘性增益/加性偏移；原始环 + 多分辨率历史；可见窗口二分索引 + 每像素 min/max 包络 + 中心连线，数据缺口处断线；固定 60/30 Hz 重绘（与数据到达频率解耦）；鼠标悬停十字线与 x/y/各曲线读数，**把对应串口文本滚动到该记录并高亮**；串口暂停时绘图同步冻结，便于逐点比对；左滑缩小/右滑放大（也支持滚轮/捏合）、拖动平移、双击恢复跟随最新；x<0 不显示；**断开绘图自打开的串口/网络会话时会关闭它**，旁听的会话不动 |
| 热图 | 可用 | 接入串口二进制定长帧（帧头/行列/格式/字节序/偏移/帧长可配）；火焰/灰度/Viridis；回放/暂停/逐帧/进度条/跟随最新/帧率 |
| CRC 计算 | 可用 | 7 个 RevEng 目录模型，检查值 `123456789` 已钉住；HEX 输入与复制 |
| PPK2 功耗分析 | 可用 | 协议/转换/统计移植、单 probe 线程、上电/调压确认守卫、实时电流曲线、捕获落盘（NPZ 存储式 ZIP + npy v1，numpy 可读）；只在 fake/mock 端口验证 |
| HCI 日志 | 可用 | btsnoop 解析、H4 命令/事件/ACL/SCO/ISO；摘要/正则/HEX/蓝牙地址搜索；**文件夹多文件合并导入**（文件列）、CSV 导出；双击包打开关键段拆分与字段/hex 详情；worker + 有界桥 |
| 网络调试 | 可用 | TCP 客户端/服务端（多客户端）、UDP 绑定/回复；服务端与 UDP 只绑回环；每连接独立 worker/桥/面板；文本/HEX/时间戳 |
| 固件分析 | 可用 | ELF32/64 LE/BE、GNU ld map、符号/内存/段表、符号过滤与排序、基线对比；64 MiB 上限；worker + 有界桥 |
| RTT 终端 | 可用 | GDB Server 连接、SEGGER RTT 控制块扫描、up/down 通道、文本/HEX 终端、发送；fake GDB 服务器集成测试；不接管探针 |
| 产测自动化 | 可用 | JSON 计划（动作/变量/断言/if/repeat）、可视化流程编辑器、单 worker、逐动作 PASS/FAIL/重试/跳过、自动报告（csv/transcript/plan/summary/error）；经 `IRawSource` 收发，已用真实串口服务 + `sim://echo` 集成验证 |
| GDB 调试 | 实验 | 连接 GDB Server；halt/resume/step/reset、寄存器、内存读写、软/硬断点、monitor；可选加载 ELF 符号表，按符号下断点，当前 PC 显示函数/偏移，`addr2line` 给出文件:行；假 GDB Server 离线测试；不做 Flash/反汇编/调用栈，真机需 pyOCD/OpenOCD/J-Link |
| BLE 桥 | 实验 | nRF52840 UART 桥协议：帧编解码、扫描/连接、GATT 读写/订阅、事件；FakeTransport 离线测试；真机需桥固件 |
| IMU 调试 | 实验 | AMSP 帧、6 轴曲线、姿态、采样率/丢帧、校准；内置模拟器；真机需 460800 UART |
| SVD 寄存器 | 实验 | CMSIS-SVD 解析、外设/寄存器/位域、值解码、地址反查、diff；合成 SVD 测试 |
| QuickLog | 实验 | 压缩日志 + ELF 字典解码、CRC/重同步统计；合成帧 + ELF fixture |
| 时间戳剖析 | 实验 | TSTRP v2 时间轴、span p50/p95、丢包/异常；合成会话测试 |
| 调试探针 | 实验 | 管理 pyOCD/OpenOCD GDB Server、烧录/校验、日志落盘；假后端离线测试；真探针/烧录未验证 |
| 总线分析 | 实验 | 逻辑分析 CSV（含 Saleae 数字 CSV）或 VCD → UART/I2C/SPI 事件、错误与统计；格式自动识别；合成波形测试；无实时采集/CAN |
| 固件合并 | 实验 | Intel HEX/BIN 稀疏镜像、冲突检测、合并导出、字节差异；合成镜像测试 |
| Modbus 主站 | 实验 | TCP/RTU 主站：FC01/02/03/04/05/06/0F/10、异常码、事务 ID/CRC、超时与重连；写功能显示从站状态警告；回环假从站/FakeRawSource 测试；真实从站未验证。面板打开真实串口会翻转 DTR/RTS |

## 性能设计

* **串口线程独占端口与落盘**：GUI 只从有界 ring 读，永不阻塞 `QSerialPort`；
  ring 满时丢最旧字节并计数（界面显示“丢弃”），而不是让内存无限增长。
* **显示按帧批量**：16 ms 定时器一次最多取 64 KiB；高吞吐时允许显示落后，
  采集线程不受影响。
* **绘图不在 paint 里遍历百万点**：`SeriesBuffer::minMaxBuckets` 先把原始环按 x
  二分定位到可见区间、历史块用 `lower_bound` 跳过窗口外数据，再折成“每像素一个
  min/max”；paint 画包络竖线加中心连线，滚轮/拖动只改 x 范围。窄视口查询从
  ~3.9 ms 降到 ~0.013 ms（8×1M 点，0.1% 窗口）。
* **worker → GUI 有界桥**：绘图批文先进入 512 批 / 16 MiB 的 `PlotBridge`，40 ms
  排空；溢出丢最旧并计账，下一批标 `gap`，中心线在缺口处断开。GUI 卡顿不会让 Qt
  事件队列无界增长。
* **旧数据不丢**：原始环淘汰的点按 256 点一块折成 min/max 历史，历史超过 8192 块
  再两两合并。缩放到任意旧区间仍有包络；状态行区分“共生成”与“已汇总”。内存上限
  是原始环 + 8192 个块的固定开销，不随运行时长增长。
* **热图一帧一个 `QImage`**：单元格写入 `scanLine`，绘制一次 `drawImage`，不做逐格控件。
* 所有随数据增长的缓冲都有上限（ring/series/显示块数、串口显示每批 8 KiB、
  绘图/热图入口 256 块 / 8 MiB、热图历史 5000 帧 / 64 MiB）。
* **串口显示不追逐原始吞吐**：worker 每 16 ms 合并一批记录，表示层每批最多渲染
  8 KiB 并分块成 ≤200 字符的文本行；完整字节仍在 binlog 里。单块超长文本会让
  `QPlainTextEdit` 反复布局整个字符串（实测可吃掉数 GB 内存），这是必须守住的上限。

## 构建（macOS arm64，已验证）

依赖：CMake ≥ 3.21、Ninja、C++20 编译器、Qt 6.5+（Widgets + SerialPort + Test）。
本机：

```bash
brew install qtbase qtserialport ninja cmake
./cpp/scripts/build.sh
```

或手动：

```bash
cmake -S cpp -B cpp/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="/opt/homebrew/opt/qtbase;/opt/homebrew/opt/qtserialport" \
  -DQt6SerialPort_DIR=/opt/homebrew/opt/qtserialport/lib/cmake/Qt6SerialPort
cmake --build cpp/build --parallel
ctest --test-dir cpp/build --output-on-failure
```

Windows x64（需在 Windows 上）：

```bat
cmake -S cpp -B cpp\build -A x64 -DCMAKE_PREFIX_PATH=C:\Qt\6.8.0\msvc2022_64
cmake --build cpp\build --config Release --parallel
ctest --test-dir cpp\build -C Release --output-on-failure
```

## 打包（Windows 与 macOS 分别产出）

两个平台的包必须在各自的系统上构建，产物分开命名，不能用同一个压缩包冒充两个平台：

```powershell
# Windows 一键构建 + 测试 + 演示（需 MSVC + Qt MSVC kit）
powershell -ExecutionPolicy Bypass -File cpp/scripts/build_windows.ps1 -RunDemo
```

```bash
# macOS：dist/EGT-CPP.app + dist/EGT-CPP-macOS-<arch>.zip
./cpp/scripts/package_macos.sh

# Windows x64（PowerShell，需 Qt MSVC kit + windeployqt）：
#   dist/EGT-CPP-windows-x64.zip
powershell -ExecutionPolicy Bypass -File cpp/scripts/package_windows.ps1
```

`package_macos.sh` 支持 `SKIP_BUILD=1`，`package_windows.ps1` 支持 `-SkipBuild`，
供 CI 在已经构建/测试后只做部署与压缩。`.github/workflows/cpp.yml` 在 macOS 与
Windows runner 上分别上传 `EGT-CPP-macOS` / `EGT-CPP-windows-x64` 两个 artifact；
仓库没有 remote，Actions 尚未实际执行。**每次打包都要核对两个平台的产物都存在**。

`egt_cpp` 在 Windows 上是 GUI 子系统程序，双击 `egt_cpp.exe` 不会弹出控制台
窗口；日志在工作台底部的日志面板里。`egt_bench` 仍是控制台程序（基准输出要可见）。

## 运行 / 基准

```bash
./cpp/scripts/package_macos.sh              # 构建 .app + zip（macOS）
open cpp/dist/EGT-CPP.app                   # 双击 .app：不经过 Terminal
./cpp/build/egt_cpp                         # 终端里启动（stdout 留在当前终端）
./cpp/build/egt_cpp --demo                  # 串口模拟源 + 绘图 + 热图
./cpp/build/egt_cpp --demo --tab 1          # 直接看绘图
QT_QPA_PLATFORM=offscreen ./cpp/build/egt_bench
```

本机实测（macOS arm64，Release，Qt 6.12.1）：

| 操作 | 结果 |
|---|---|
| 追加 1,000,000 点 | 0.26 ms |
| 1,000,000 点折成 1200 个像素桶 | 中位 1.98 ms，p95 2.13 ms |
| 绘制 8 条 × 200,000 点 @1400×700（全范围） | 中位 4.19 ms，p95 4.29 ms |
| 1,200,000 点 → 100 万原始 + 20 万汇总，全范围 1200 桶 | 中位 1.93 ms，p95 1.98 ms |
| 8×1,000,000 点，视口占 x 范围 0.1%，1200 桶 | 中位 0.013 ms，p95 0.013 ms |

这些是 C++ 路径的基准，不等于所有工具都已优化；串口真实高波特率、Windows 原生构建、
真实矩阵/绘图数据仍需实测。

## 目录

```
cpp/
├── CMakeLists.txt
├── ARCHITECTURE.md      目标形态、依赖方向、线程与 worktree 计划
├── platform/            ToolModule / ToolHost / ServiceRegistry / ToolRegistry
├── core/                RingBuffer、SeriesBuffer、RawSource DTO、SourceHub 源目录、LogBus、Settings
├── shell/               MainWindow（主题/布局/模块注册）
├── app/                 main + BuiltinTools + benchmark
├── tools/serial/        domain（配置/分帧）/ application（门面/服务）/ infrastructure（worker）/ presentation
├── tools/plot/          domain（数值行/SeriesCatalog）/ application（源 worker/Bridge/ParserRegistry）/ presentation（chart/pane）
├── tools/heatmap/       domain（FrameSpec/解码）/ application（源 worker）/ presentation（网格/回放）
├── tools/crc/           domain / presentation / module
├── tools/ppk2/          domain（协议/转换/统计）/ application（probe 线程）/ infrastructure（QSerialPort/mock/NPZ）/ presentation
├── tools/socket/        domain / application（每连接 worker）/ infrastructure（Qt Network）/ presentation
├── tools/firmware/      domain（ELF/map/diff）/ application（worker）/ infrastructure（文件）/ presentation
├── tools/hci/           domain（btsnoop/H4）/ application（worker）/ infrastructure（文件）/ presentation
├── tools/rtt/           domain（RSP/控制块/环）/ application（rtt-worker）/ infrastructure（GDB socket）/ presentation
├── tools/autotest/      domain（计划/变量/匹配/报告）/ application（worker）/ infrastructure（报告/串口适配）/ presentation（编辑器）
├── tools/debug/         domain（GDB RSP 编解码）/ application（service）/ infrastructure（QTcpSocket）/ presentation（寄存器/内存/断点）
├── tools/blebridge/     domain（UART 帧/CMD/EVT）/ application（worker/runtime）/ infrastructure（IRawSource）/ presentation（扫描/GATT）
├── tools/imu/           domain（AMSP/姿态/历史）/ application（worker/service）/ infrastructure（串口/模拟器）/ presentation（曲线/校准）
├── tools/svd/           domain（SVD 解析/查询）/ application（加载 worker）/ infrastructure（文件）/ presentation（外设/寄存器/位域）
├── tools/qlog/          domain（帧/TypeScanner/格式化）/ application（worker）/ infrastructure（ELF 字典/文件）/ presentation（日志表）
├── tools/tsprof/        domain（TSTRP/span 统计）/ application（worker/报告）/ infrastructure（文件）/ presentation（概览/区间/异常）
├── tools/probe/         domain（pyOCD/OpenOCD 命令）/ application（service）/ infrastructure（QProcess/日志）/ presentation
├── tools/bus/           domain（CSV/VCD/UART/I2C/SPI）/ application（worker）/ infrastructure（文件）/ presentation（事件表）
├── tools/fwmerge/       domain（HEX/BIN/稀疏镜像/合并/diff）/ application（facade）/ infrastructure（文件）/ presentation
├── tools/modbus/        domain（PDU/CRC/RTU/MBAP）/ application（worker/service）/ infrastructure（TCP/RTU）/ presentation（主站控制台）
├── headless/            CLI 运行器 + 只读 MCP stdio（复用 autotest 与 serial）
├── tests/               28 个测试目标：core / serial / plot / plot_bridge / plot_parser_registry / series_catalog / sources / heatmap / crc / shell / app / ppk2 / socket / firmware / hci / rtt / autotest / debug / blebridge / imu / svd / qlog / tsprof / probe / bus / fwmerge / modbus / headless
└── scripts/build.sh
```

## 从 Python 版迁移的路线

Python 版的行为、领域问题和测试是规格来源；不要照搬它的线程/对象布局。

1. **平台壳 + 契约**：已完成（静态注册、构造注入、每工具一个静态库）。
2. **串口核心**：已完成多会话、分帧、binlog、模拟端点；真实高波特率与 Windows 原生
   串口仍待实测。
3. **绘图 / 热图**：已接真实串口源与文件源；绘图有自动/key=value/分隔符/正则解析规格，
   仍缺 Python 的二进制 struct 规格；热图帧历史在 GUI 侧有界保存。
4. **网络 / 固件 / HCI / RTT / PPK2 / 产测**：独立 worktree 并行移植，合并后在此登记。
5. **打包**：macOS `macdeployqt`、Windows `windeployqt`；签名/公证仍待处理。

## 架构选择（2026-12-10 调研结论）

* **渲染**：Qt Widgets 自绘（`QPainter` + 每像素列聚合）。百万点下 QtCharts 不可用；
  QCustomPlot/Qwt 引入额外依赖；OpenGL/QRhi 复杂度和兼容成本高。渲染藏在
  `ISeriesRenderer` 之后，未来可替换而不动处理层。
* **插件**：静态接口注册（`IToolModule`）+ 构造注入的 `ServiceRegistry`，不用
  `QPluginLoader`。需要动态插件时再加适配器。
* **分层**：`platform`（壳/契约）/ `core`（无 Widgets 的内核）/ 每个工具一个静态库。
  domain/application 不链接 Qt Widgets；显示层只认本工具的 facade 与 DTO。
* **线程**：每个会话/服务一个属主线程；入口是有界队列，回调只入队；快照用
  `shared_ptr<const Snapshot>` 原子交换；GUI 经 40 ms 桥批量取。

## 已知边界

* 未在真实串口/PPK2 上验证；串口路径只跑过 `sim://` 模拟端点。
* 没有动态插件加载（静态注册）、i18n；设置与布局只覆盖主题与窗口几何。
* 绘图支持文本行（自动/key=value/分隔符/正则），仍没有 Python 的二进制 struct 规格、
  光标与导出。空闲重绘已按 revision 复用桶缓存，但视口一变仍需重新折叠可见窗口。
* `SourceHub` / `FileSourceProvider` / `SerialSourceProvider` 已编译并有契约测试，
  但绘图、热图、产测仍直接使用 `IRawSource` / 各自的文件 worker，跨工具源目录尚未接线。
* 热图帧历史在 GUI 侧（上限 5000 帧 / 64 MiB），尚未像 Python 版那样由 worker 独占。
* 新插件均为**离线优先**：GDB 未接真实探针、BLE 桥未接 nRF52840、IMU 未接真机、
  SVD 只跑合成 fixture、QuickLog/时间戳只跑合成流；GDB 本版不做 Flash 算法，
  BLE 本版不做 SUOTA，IMU 姿态是显示用互补滤波。
* 调试探针只管理外部 pyOCD/OpenOCD 并调用其烧录命令，未在真探针上验证；不自带 USB
  CMSIS-DAP 栈。总线分析 v1 只吃 CSV/VCD、只解 UART/I2C/SPI，没有实时采集/CAN。固件合并
  只支持 Intel HEX/BIN，应用层同步处理大文件时可能短暂阻塞 GUI。
* GDB 的 ELF 层只读 `.symtab`/`.dynsym`，不解析 DWARF 行表；`file:line` 依赖外部
  `addr2line`（本机默认 PATH 没有，缺失会如实报告），不做反汇编/调用栈/变量/PIE 重定位。
* Windows 上探针（pyOCD/OpenOCD）与 `addr2line` 以 `CREATE_NO_WINDOW` 启动，不弹命令行
  窗口；输出仍进面板与 `sessions/` 日志。若仍看到窗口，是旧构建。
* Modbus 只在回环假从站与 FakeRawSource 上验证；真实 TCP 从站、真实 RTU 串口与现场时序
  未验证。写线圈/寄存器会改变从站状态，面板用琥珀色警告提示核对单元 ID/地址/值。
* `egt_headless` 的 MCP 只接受 `sim://`，CLI 真实端口必须由用户 `--port` 点名；未在
  Windows/Linux 执行。详见 [docs/headless.md](../docs/headless.md)。
* 只在 macOS arm64 构建过；Windows/Linux 需要对应 Qt 工具链与 CI 验证。
* Qt 6 使用 LGPLv3/GPL/商业授权；闭源分发需按 LGPL 动态链接或购买商业授权。
* 复用本地项目（blebridge/arm-dap/imu/quick_log/timestamp）前先确认许可证；详见
  [docs/reuse-inventory.md](../docs/reuse-inventory.md)。
