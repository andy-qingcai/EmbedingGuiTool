# EGT 架构总览

> 本文是架构的**唯一权威入口**。细节文档都从这里链出去；本文与代码不一致时以代码为准，并应立即修正本文。
> C++/Qt6 性能工程见 [cpp/README.md](../cpp/README.md)（独立 0.1.0；不适用本文的 Python 分层规则）。
>
> 相关：[限界上下文地图](ddd/01-context-map.md) · [串口工具领域模型](ddd/02-serial-tool-model.md) · [架构决策记录](adr/) · [串口工具核心](serial-core.md) · [串口基础设施](serial-infrastructure.md) · [串口工具使用说明](serial-tool.md) · [PPK2 核心](ppk2-core.md) · [PPK2 基础设施](ppk2-infrastructure.md) · [PPK2 使用说明](ppk2-tool.md) · [绘图核心](plot-core.md) · [绘图基础设施](plot-infrastructure.md) · [绘图使用说明](plot-tool.md) · [热图核心](heatmap-core.md) · [热图基础设施](heatmap-infrastructure.md) · [热图使用说明](heatmap-tool.md) · [产测自动化](autotest-tool.md) · [共享字节源内核](sources.md) · [平台](platform.md) · [插件开发指南](plugins.md)

## 1. 目标与铁律

EGT（Embedded GUI Toolbench）是一个**跨平台、可插拔**的嵌入式 GUI 工具箱：一个工作台外壳 + N 个工具。
内置工具：**多串口调试**、**功耗分析（PPK2）**、**绘图**、**热图**、**网络调试**、**固件分析**、**RTT 终端**、**HCI 日志**、**产测自动化**、**CRC 计算**（示例插件）。

全项目只有一条铁律，其它一切都为它让路：

> **数据的载入 / 处理 / 显示必须分离解耦。数据流严格单向，任何一层不得反向依赖或跨段调用。**

```
载入 Ingest ──▶ 处理 Process ──▶ 显示 Display
 DataChunk       StreamRecord        str
 (原始字节)      (与显示无关的记录)   (已格式化文本)
```

上面是串口工具的三个类型。PPK2 是 `bytes` → `SampleBatch` → 曲线，绘图是 `RawChunk` → `RowBatch` → 曲线，
热图是 `RawChunk` → `FrameNotice` / `FrameData` → 方格热图（§4）。

这条铁律不是口头约定：[`tests/architecture/test_layering.py`](../tests/architecture/test_layering.py)
把 `src/egt` 下每一条 `import` 都对照规则检查，走捷径会让测试变红（见 [ADR-0008](adr/0008-architecture-tests-enforce-layering.md)）。

## 2. 限界上下文地图

```mermaid
flowchart LR
    subgraph SK["共享内核 egt.shared"]
        Clock["Clock"]
        Bus["EventBus"]
        Codecs["codecs"]
        Paths["paths / errors"]
    end
    subgraph PL["平台上下文 egt.platform（工具无关）"]
        Shell["工作台外壳<br/>注册 · 发现 · 激活 · 活动栏/侧栏/页签 · 设置"]
    end
    subgraph T1["串口工具 egt.tools.serial"]
        S["多串口调试"]
    end
    subgraph T3["PPK2 工具 egt.tools.ppk2"]
        P["功耗分析<br/>采样流 → 电流 → 曲线 + npz"]
    end
    subgraph T4["绘图工具 egt.tools.plot"]
        G["绘图<br/>字节 → 行 → 曲线"]
    end
    subgraph T5["热图工具 egt.tools.heatmap"]
        H["热图<br/>字节 → 定长帧 → 方格 / 回放"]
    end
    subgraph T6["产测自动化 egt.tools.autotest"]
        AT["产测<br/>JSON 计划 → 收发 / 判定 / 报告"]
    end
    subgraph T2["插件 egt.plugins.*"]
        CRC["CRC 计算"]
        More["…未来工具"]
    end
    App["组合根<br/>egt.app"]
    SK --> PL
    SK --> T1
    SK --> T2
    SK --> T4
    SK --> T5
    Shell -. "插件契约 ToolModule / ToolHost<br/>（唯一的依赖方向）" .-> T1
    Shell -.-> T2
    Shell -.-> T3
    Shell -.-> T4
    Shell -.-> T5
    T2 -. "发布语言：domain / application" .-> T1
    T4 -. "发布语言：串口门面（只经绘图自己的适配器）" .-> T1
    T5 -. "发布语言：串口门面（只经热图自己的适配器）" .-> T1
    T6 -. "发布语言：串口门面（只经产测自己的适配器）" .-> T1
    App ==> PL
    App ==> T1
    App ==> T2
    App ==> T3
    App ==> T4
    App ==> T5
```

| 上下文 | 职责 | 它**不知道**的事 |
|---|---|---|
| **共享内核** `egt.shared` | 时钟、事件总线、通用编解码、路径、错误基类 | 任何业务概念；只依赖标准库 |
| **平台** `egt.platform` | 工具是什么、如何注册/发现/激活、活动栏/侧栏/编辑器页签、设置 | 存在哪些工具、工具做什么 |
| **工具** `egt.tools.<name>` / `egt.plugins.<name>` | 一个工具的完整业务 | 其它工具的界面与实现（只能经由对方的 domain/application；绘图、热图与产测的 domain/application 连这个也不用到——字节经各自的适配器进来） |
| **组合根** `egt.app` | 唯一知道所有具体类的地方；装配对象图 | ——（唯一允许被所有人"不知道"的模块） |

0.6.0 新增的 `autotest`（JSON 计划产测），0.4.0 新增的 `socket`（网络调试）、`firmware`（ELF/map）、`rtt`（GDB Server 上的 SEGGER RTT）、
`hci`（btsnoop 日志）四个工具都按同样的四层组织，且只依赖标准库 + PyQt6；线程见 §7 的表。

平台与工具之间只有一个接触面：[`egt/platform/presentation/api.py`](../src/egt/platform/presentation/api.py)。
平台永不 import 工具；工具通过它拿到 `ToolHost` 来添加面板。

## 3. 分层与依赖规则

每个上下文内部严格四层，**依赖只能向内、向下**：

| 层 | 放什么 | 可以依赖 | 禁止 |
|---|---|---|---|
| `domain` | 值对象、聚合根、领域服务、领域事件 | 标准库、共享内核、本上下文 domain | 任何第三方库、I/O、Qt |
| `application` | 用例（门面）、处理流水线、出站端口（`ports.py`）、线程运行时 | 标准库、共享内核、本上下文 domain/application | Qt、pyserial、infrastructure、presentation |
| `infrastructure` | 适配器：pyserial、虚拟传输、文件落盘 | 第三方库、共享内核、本上下文 domain/application/infrastructure | presentation、Qt |
| `presentation` | 界面：纯格式化器、桥接、Qt 控件 | Qt、共享内核、插件契约、本上下文 domain/application/presentation | **infrastructure** |

表里每一行都由 `tests/architecture/test_layering.py` 的用例强制：`test_domain_layers_are_pure_python`、
`test_application_layers_do_not_depend_outward`、`test_infrastructure_layers_do_not_depend_on_presentation`、
`test_presentation_layers_never_import_infrastructure`，以及 Qt / pyserial / numpy 各自只出现在允许的层
（`test_qt_lives_only_in_presentation_layers` 等三条）。

三条更细的规则，专门保护"显示"与"处理"这两段：

- **显示层只能 import 本上下文应用层的 `facade` / `dtos` / `ports` 三个模块**——它认识门面接口，不认识其背后的运行时。串口（`SerialToolApi`）、PPK2（`Ppk2Api`，[ADR-0010](adr/0010-ppk2-ported-protocol-stack-numpy-only-in-infrastructure.md)）、绘图（`PlotApi`）、热图（`HeatmapApi`）与产测（`AutotestApi`）是同一条规则，各有一个具名守卫测试（`test_*_display_depends_only_on_the_facade`）。
- 表示层通过**注入**拿到门面的实现（生产是 `SerialSessionService` 等，GUI 测试是 Fake），自己从不构造它。
- **绘图、热图与产测的处理阶段（domain / application）只 import 自身与共享内核**：它们收字节、产行 / 帧 / 判定，不认识任何别的工具；串口门面只在串口工具发布的适配器（`serial/application/serial_source.py`，[ADR-0013](adr/0013-shared-source-kernel.md)）里被认识；绘图 / 热图的 `infrastructure/serial_source.py` 只是给它加上工具名的薄包装（`test_plot_processing_knows_no_other_tool`、`test_heatmap_processing_knows_no_other_tool`、`test_autotest_processing_knows_no_other_tool`）。

## 4. 载入 → 处理 → 显示：三段契约

| 阶段 | 产物类型 | 归属模块 | 运行线程 | 它**绝不**做 |
|---|---|---|---|---|
| **载入** | `DataChunk`（方向、时间戳、原始字节） | `application/ports.py` 定义端口 `Transport`；`infrastructure/` 实现 | 会话工作线程 | 解释字节的含义 |
| **处理** | `StreamRecord`（序号、种类、字节、解码文本） | `domain/framing.py`、`application/pipeline.py` | 会话工作线程 | 认识控件、决定怎么画 |
| **显示** | `str`（一行行文本） | `presentation/formatters.py`（纯 Python）→ `record_buffer.py` → `bridge.py` → Qt 控件 | GUI 线程 | 碰 transport、解析协议 |

```mermaid
sequenceDiagram
    participant T as Transport<br/>(infrastructure)
    participant W as 会话工作线程<br/>runtime + pipeline
    participant B as SessionBridge<br/>(presentation)
    participant V as ReceiveView<br/>(Qt 控件)
    loop 每 ≤ read_timeout
        W->>T: read(timeout)
        T-->>W: bytes
    end
    Note over W: DataChunk → 分帧 → 解码 → StreamRecord<br/>统计、落盘在此完成
    W->>B: listener.on_records(records)
    Note over B: 仅入有界队列，立即返回
    loop 每 40 ms（GUI 线程）
        B->>B: 取空队列、攒成一批
        B-->>V: records_ready(sid, records)
        V->>V: 追加进 ReceiveBuffer（有界）
        V->>V: formatter 批量格式化 → appendPlainText
    end
```

**这段设计要点的"为什么"**，都记录在 ADR 里：

- [ADR-0002](adr/0002-ingest-process-display-one-way-pipeline.md)：三段为什么是三个类型、三条模块边界。
- [ADR-0003](adr/0003-single-owner-worker-thread-per-session.md)：为什么每个会话一个独占的工作线程。
- [ADR-0004](adr/0004-bridge-between-worker-and-gui.md)：为什么是"有界队列 + 定时器攒批"而不是直接发信号
  （2026-12-09 修订：逐出次序与溢出后的重同步）。
- [ADR-0006](adr/0006-sampling-data-always-lands-on-disk.md)：为什么落盘挂在处理段而不是显示段。

**解耦的可观察后果**（都有测试）：

- 点"暂停显示"：控件不再渲染，但载入、处理、落盘照常进行；恢复后全量重渲染，内容齐全。
- 显示跟不上时：桥接队列先丢最旧的记录批并显式补一条"已丢弃 N 条"提示（状态变更最后才丢，
  且丢弃过的那一轮排空后会重读门面的会话表）；**载入与落盘不受影响**。
- 换显示模式 / 编码 / 分帧：只改处理参数或格式化器，transport 完全无感。
- 同一个 `SerialSessionService` 可以在没有 Qt 的情况下被脚本 `scripts/probe_device.py` 直接驱动。

PPK2 工具服从同一条铁律，只是三个类型不同（详见 [PPK2 核心](ppk2-core.md) §1）：

| 阶段 | 产物类型 | 归属模块 | 它**绝不**做 |
|---|---|---|---|
| **载入** | `bytes` | `infrastructure/gateway.py`（`ProbeGateway.read_stream`） | 懂采样语义 |
| **处理** | `SampleBatch`（`array('f')` 电流 µA + 逻辑字节 + 严格递增的 `start_index`） | `domain/protocol.py` + `domain/converter.py`，由 `application/pipeline.py` 串起 | 认识控件 |
| **显示** | 曲线 / 文本 | `presentation/envelope.py`（无 Qt 的包络抽取）→ `bridge.py` → `chart.py` | 碰串口、解析协议 |

* **处理阶段不碰 numpy**：`SampleBatch` 用标准库 `array`，numpy 只出现在落盘适配器
`infrastructure/npz_capture.py`（[ADR-0010](adr/0010-ppk2-ported-protocol-stack-numpy-only-in-infrastructure.md)；
`tests/architecture/test_layering.py` 对 numpy 有一条专属规则与一个具名守卫测试）。

绘图工具又是同一句话的第三种写法（详见 [绘图核心](plot-core.md) §1 与 [ADR-0011](adr/0011-plot-reads-the-serial-facade-qpainter-chart-top-strip.md)）：

| 阶段 | 产物类型 | 归属模块 | 运行线程 | 它**绝不**做 |
|---|---|---|---|---|
| **载入** | `RawChunk`（来源 id、到达时间、原始字节；[共享字节源内核](sources.md)） | `serial/application/serial_source.py`（包住串口工具的门面，经绘图的薄包装取用）、`shared/sources/file.py`（文件块读取） | 串口工具的会话工作线程 / `plot-worker` | 解释字节、挑选格式 |
| **处理** | `RowBatch`（按行号索引的列）与 `PlotSnapshot` | `domain/`（解析规格、行解析器、帧解码器、行存储）+ `application/pipeline.py` | `plot-worker` | 认识控件 |
| **显示** | 曲线 / 文本 | `presentation/bridge.py` → `view.py` → `chart.py`（QPainter 自绘） | GUI 线程 | 碰串口、读文件、解析 |

* 绘图、热图、产测上下文**除 PyQt6 外不 import 任何第三方库**（`test_*_needs_no_third_party_library_but_qt`）：解析、存储、画图 / 判定都是标准库的事。
* 字节是**别人的线程**送来的：串口服务在它自己的会话工作线程上同步调用监听器，所以绘图的适配器只把块放进有界队列，解析在自己的线程上做。

## 5. 线程与属主模型

| 线程 | 数量 | 拥有什么 | 允许碰什么 |
|---|---|---|---|
| **GUI 线程** | 1 | 所有 Qt 对象、`ToolHost`、设置 | 经门面发**请求**（`open_session` / `send` / `set_*` / `close_session`），读快照 |
| **会话工作线程** | 每会话 1 | transport、聚合根、分帧器、落盘 sink | 独占访问以上对象；调用 listener |
| **PPK2 探针线程** `ppk2-probe` | 全应用 1（`Ppk2Service` 构造即启动） | 网关、流水线、换算器、统计、npz sink | 独占访问以上对象；调用 `ProbeListener` |
| **绘图工作线程** `plot-worker` | 全应用 1（`PlotService` 构造即启动） | 行流水线（解析器、解码器）、入口队列、权威行存储 | 独占访问以上对象；调用 `PlotListener` |
| **热图工作线程** `heatmap-worker` | 全应用 1（`HeatmapService` 构造即启动） | 帧流水线（解码器）、帧历史、入口队列、文件读取 | 独占访问以上对象；调用 `HeatmapListener` |
| **网络工作线程** `socket-worker` | 每连接 1（激活时建第一个，新建连接再建） | transport、状态机、有界命令队列、计数器 | 独占访问；监听器在锁外调用；每个连接一个 `SocketBridge` 回 GUI |
| **产测工作线程** `autotest-worker` | 全应用 1（`AutotestService` 构造即启动） | 计划执行状态、当前步骤回复缓冲、报告写入器 | 独占访问；串口事件只入有界队列；`AutotestBridge` 回 GUI |
| **固件分析线程** `firmware-worker` | 全应用 1 | ELF/map 解析、文件读取、对比 | 解析不在 GUI 线程；`FirmwareBridge` 回 GUI |
| **HCI 分析线程** `hci-worker` | 全应用 1 | btsnoop 解析、过滤、文件读取 | 解析/过滤不在 GUI 线程；`HciBridge` 回 GUI |
| **RTT 工作线程** `rtt-worker` | 全应用 1 | GDB socket、RTT 控制块/环形缓冲、轮询 | 独占访问；`RttBridge` 回 GUI；连接/扫描只由用户动作启动 |
| 端口枚举线程 | 临时 | —— | 只做 `list_ports()`，结果经 Qt 信号回 GUI 线程 |

**唯一属主原则**：一个会话的 transport、聚合根、分帧器、落盘 sink 自始至终只被它自己的工作线程访问，
所以这些对象**不需要锁**。跨线程只通过两样东西：

1. **命令队列**（进）：GUI 线程把"发送 / 改分帧 / 关闭"放进 `queue.Queue`，工作线程串行处理。
2. **回调 + 快照**（出）：工作线程调用 `SessionListener`；会话表与快照字典由一把小锁保护。
   锁内唯一的 I/O 是 `open_session` 为新会话创建落盘文件（有界，且留在锁内才能让打开失败时
   不留半登记的会话）；给已有会话开落盘在锁外建文件。

门面 `SerialToolApi` 的方法因此分两类：**异步请求**（立即返回，结果经 listener 到达）和**短阻塞查询**
（`sessions()` / `session()` / `list_ports()` / `set_capture(True)` / `shutdown()`）。详见
[`facade.py`](../src/egt/tools/serial/application/facade.py) 的 docstring——它是显示层的完整规格。

PPK2 是同一个模型少一个"每会话"：一台电脑通常只接一个探针，所以全应用只有一条 `ppk2-probe`
线程；设备发现也要经过网关，而网关必须单属主，所以 `list_devices()` 同样是投给这条线程的命令。
它的门面 `Ppk2Api` 同样只暴露异步请求 + 短阻塞查询，规格见
[`ppk2/application/facade.py`](../src/egt/tools/ppk2/application/facade.py)。

绘图反过来多一个"每会话"：字节在**串口工具的**会话工作线程上到达。它的适配器回调只做筛选与入队，
一把条件变量守着入口队列、工作线程状态与已发布的快照；**锁内绝不调监听器、绝不进串口源**
（串口工作线程若卡在本运行时的回调里，两边互相等就死锁了）。规格见
[`plot/application/facade.py`](../src/egt/tools/plot/application/facade.py)，模型见 [绘图核心](plot-core.md) §7。

热图是同一模型的第三种写法，只是处理结果不同：一次只显示一帧，所以监听器只收到**序号**，显示侧按序号
`read_frame` 取帧（帧数据不过桥）；其余（有界入口队列、不可重入的锁、锁内不调监听器、不进串口源）
与绘图逐条相同。规格见 [`heatmap/application/facade.py`](../src/egt/tools/heatmap/application/facade.py)，
模型见 [热图核心](heatmap-core.md) §6。

关机次序跟着依赖走：绘图与热图都要经串口服务关掉自己打开的会话，所以 `AppServices.shutdown()` 按
绘图 → 热图 → 产测自动化 → 串口 → PPK2 逐个停，每一个都单独兜住（一个停不下来不该让后面的留着不停）；`aboutToQuit` 只接这一处。

## 6. 扩展点

| 想扩展什么 | 实现哪个接口 | 放在哪 | 内置实现 |
|---|---|---|---|
| 一个新工具 | `ToolModule`（`activate(host)` 里 `host.add_pane(...)`） | `egt.tools.<x>` 或 `egt.plugins.<x>` | 串口调试、PPK2、绘图、CRC 计算 |
| 读取另一个工具的数据 | 对方发布的 application 门面 + 己方的出站端口 + 一只 infrastructure 适配器 | 己方的 `infrastructure/` | 绘图读串口会话（[plugins.md](plugins.md) §10） |
| 新的行 / 帧格式（绘图） | `ParserSpec` + `build_line_parser` / `build_frame_decoder` | `plot/domain/` | 自动、分隔数值、`key=value`、正则、二进制定长帧 |
| 产测计划的新字段 / 判定方式 | `autotest/domain/plan.py` + `matching.py`，同步 `docs/autotest-tool.md` | 显示层解释计划；绕过校验 |
| 新的矩阵帧格式（热图） | `FrameSpec` + `frame_layout` / `MatrixFrameDecoder` | `heatmap/domain/` | 帧头同步、跳过帧内字节、可变整帧长度 |
| 一种新的字节来源 | `egt.shared.sources` 的 DTO / 端口 + 一个适配器；在组合根注入 | 各消费者（它们只认共享端口） | 串口会话、文件；回放 / TCP 等按同一形状扩展 |
| 新的注册方式 | entry point 组 `egt.tools`（类或无参工厂） | 第三方包的 `pyproject.toml` | `crc` |
| 新的字节来源 | `Transport` / `TransportFactory` | `serial/infrastructure` | pyserial 设备与 URL、`pair://`、`sim://` |
| 新的切包规则 | `Framer`（`create_framer` 工厂） | `serial/domain/framing.py` | `ChunkFramer`、`LineFramer` |
| 新的显示格式 | `RecordFormatter` | `serial/presentation/formatters.py` | 文本、HEX、混合 |
| 工具间互通 | `ToolHost.get_service(key)` + 对方的 application 门面 | —— | `egt.serial.api`、`egt.ppk2.api`、`egt.plot.api`、`egt.heatmap.api`、`egt.autotest.api` |

## 7. 目录结构

```
src/egt/
├── shared/            共享内核（clock · events · codecs · paths · errors · logging_setup · sources/）
├── platform/          平台上下文
│   ├── domain/          ToolDescriptor
│   ├── application/     ToolRegistry · 发现 · ToolActivator · SettingsService · ports
│   ├── infrastructure/  JsonFileStore · entry point / 目录发现
│   └── presentation/    api.py（插件契约）· 主窗口 · ToolHost 适配器 · 日志面板 · serial_endpoint_dialog（共享端点 UI）
├── tools/serial/      串口工具上下文
│   ├── domain/          config · stream · session · framing · codecs · rates · errors
│   ├── application/     ports · dtos · facade · pipeline · runtime · session_service · messages
│   ├── infrastructure/  pyserial_transport · port_scanner · virtual · binlog · capture_store
│   └── presentation/    formatters · record_buffer · bridge · receive_view · send_panel · …
├── tools/ppk2/        PPK2 功耗分析上下文（与串口工具互不 import）
│   ├── domain/          model（值对象 · CaptureMeta · PowerStats）· protocol（命令帧 · 流解析）· converter
│   ├── application/     ports · dtos · facade · pipeline · runtime · service · stats · messages
│   ├── infrastructure/  pyserial_ports · gateway · mock_device · npz_capture（唯一出现 numpy 的地方）
│   └── presentation/    envelope · chart · bridge · view · module
├── tools/plot/        绘图上下文（读串口会话要经过串口工具的门面，自己不占有端口）
│   ├── domain/          spec（ParserSpec）· parsing（行解析器）· frame_decoder（帧解码器）· store（行存储）· errors
│   ├── application/     ports · dtos · facade · pipeline · runtime · service · messages
│   ├── infrastructure/  serial_source（串口门面的适配器，全上下文唯一认识串口工具的地方）· file_source
│   └── presentation/    bridge · chart（QPainter 自绘）· view · module · open_dialog
├── tools/heatmap/     热图上下文（同样经串口门面取数；帧数据不过桥，按序号取帧）
│   ├── domain/          spec（FrameSpec）· frame_decoder（切帧器）· cells（数值解码）· frame_store（帧历史）· errors
│   ├── application/     ports · dtos · facade · pipeline · runtime · service · messages
│   ├── infrastructure/  serial_source（串口门面的适配器）· file_source
│   └── presentation/    bridge · grid（QPainter 方格）· colormap · playback · player · view · module · open_dialog
├── plugins/crc/       内置示例插件（同样的四层）
└── app/               组合根：bootstrap（装配）· cli（入口）· demo（无硬件演示）
tests/
├── architecture/      分层规则（可执行）
├── unit/              领域 / 应用 / 适配器单测（无 Qt、无硬件）
├── integration/       真实 loop:// / pair:// / PTY / 文件往返；组合根装出的真实对象图（串口、PPK2、绘图、热图）
└── gui/               pytest-qt 控件测试（offscreen，用 Fake 门面）
docs/                  本目录
scripts/probe_device.py 真机自检（PASS / SKIP / FAIL / WARN）
```

## 8. 错误处理与有界处理

**绝不假成功**：失败要么抛出（同步请求），要么经快照/NOTICE 如实到达界面（异步事件）。读超时不是错误
（`read()` 返回 `b""`），设备断开才是。错误分类表见 [serial-core.md](serial-core.md)、
[serial-infrastructure.md](serial-infrastructure.md) 与 [plot-core.md](plot-core.md) §10（绘图那张表每一行都带用例）。

落盘写失败**不算会话错误**：停止落盘、会话继续收发、快照里带 `CAPTURE_FAILED`、界面出现提示。

**一切随数据增长的东西都有界**，超限时显式标记而不是悄悄丢：

| 资源 | 上限 | 超限行为 |
|---|---|---|
| 行分帧的半行缓冲 | 4096 字节 | 强制切出一条记录，不丢字节 |
| 单次发送载荷 | 1 MiB | 拒绝（`ConfigError`） |
| `pair://` 每方向缓冲 | 1 MiB | 丢最旧字节并计数 |
| 桥接队列（工作线程 → GUI） | ≈20000 条记录 | 先丢最旧的记录批、再丢过期统计，状态变更最后才丢；补发"已丢弃 N 条"NOTICE，丢弃过的那一轮排空后重读会话表 |
| 显示缓冲 `ReceiveBuffer` | 20000 条 / 4 MiB | 裁剪最旧并计数 |
| 接收控件文档块 | `setMaximumBlockCount` | Qt 自动丢弃最旧块 |
| 发送历史 / 定时重发 | 50 条 / 间隔 ≥ 20 ms | 拒绝或截断 |
| PPK2 流解析器残量 | ≤ 3 字节 | 不足一个采样字的跨批残留，不增长 |
| PPK2 丢样占位 | 单缺口 65536 个 NaN | 防病态状态（真实单缺口 ≤ 63，封顶不触发） |
| PPK2 桥接队列（探针线程 → GUI） | 20000 个事件 | 优先丢最旧的采样批并补发 `overflow_notice`；**测量与落盘不受影响** |
| PPK2 显示包络 `EnvelopeBuffer` | 200000 桶（约 100 s） | 丢最旧桶并计数；npz 落盘仍是全量 |
| PPK2 曲线绘制 | ≤ 2000 像素列 | 聚合而非丢弃 |
| 绘图入口队列（串口会话线程 → plot-worker） | 256 块 | 丢块 + 丢弃标记，计 `dropped_chunks`，曲线在丢弃处断开；**串口接收与落盘不受影响** |
| 绘图半行缓冲 | 64 KiB | 截断成一行，其余到下一个行结束符丢弃并计 `skipped_bytes` |
| 绘图行存储 | 200000 行、32 条曲线 | 行从最前面整块淘汰并计 `dropped_rows`；第 33 条曲线起不入存储，其数值计 `undrawn_values` |
| 绘图保留的原始字节 | 2 MiB | 最旧的块先走；改解析方式只重画还留着的 |
| 绘图单次读文件 | 32 MiB | 读之前就拒绝，经快照的 `error` 报告 |
| 绘图桥接队列（plot-worker → GUI） | 512 个事件 | 先丢最旧的行批，补发 `overflow_notice`，面板用 `read_rows` 重建副本；**处理与串口不受影响** |
| 热图入口队列（串口会话线程 → heatmap-worker） | 256 块 | 丢块 + 一个空洞（连续丢弃合并），计 `dropped_chunks` / `gaps`，下一帧 `after_gap`；**串口接收与落盘不受影响** |
| 热图帧历史 | 10 000 帧且 64 MiB | 从最前逐出并计 `dropped_frames`；显示被淘汰的帧时夹到最早保留帧 |
| 热图保留的原始字节 | 4 MiB | 最旧的块先走；改帧格式只重切还留着的 |
| 热图单次读文件 | 64 MiB | 读之前就拒绝，经快照的 `error` 报告 |
| 热图桥接队列（heatmap-worker → GUI） | 256 个事件 | 先丢最旧的帧通知，补发 `overflow_notice`，面板重读快照对齐序号；**处理与串口不受影响** |
| 热图待应用的会话报告（串口线程 → heatmap-worker） | 每个会话一条（最新覆盖旧值）；记住的最新报告表 256 个会话 | 不随事件数增长；超出时最旧的会话被忘掉（它再报告时会重新记起） |
| 绘图曲线绘制 | ≤ 2000 像素列 | 聚合而非丢弃 |
| 设置里记住的绘图曲线名 | 200 个 | 最旧的先忘（只影响下次的颜色 / 显隐） |
| 平台日志面板 | 2000 块 | Qt 自动丢弃最旧块 |

绘图与热图各行的用例列在 [plot-core.md](plot-core.md) §11 与 [heatmap-core.md](heatmap-core.md) §10（带「测试」列）。

## 9. 测试策略

| 层级 | 测什么 | 用什么替身 | 证明了什么 |
|---|---|---|---|
| `architecture` | 每一条 import | —— | 铁律没被破坏 |
| `architecture`（语法） | 每个模块按 Python 3.10 的语法解析；`StrEnum` / `tomllib` / `Self` 不出现在代码里（`test_python_310_syntax.py`） | —— | 在 3.12 / 3.14 的开发机上混进更新的语法或名字会让测试变红。它证明不了其余的标准库接口：3.10 解释器本身没有跑过 |
| `architecture`（文档） | 文档里的测试引用（`文件::类::用例`、`类::用例`、单独写在文中的测试类名）逐个对着测试树解析（`test_doc_references.py`） | —— | "每条规则指到让违反它的测试变红的用例"这件事本身有人把关：用例或类改了名、名字写错，测试变红 |
| `unit` | 领域算法、聚合不变量、流水线、服务 | `FakeTransport`、`ManualClock` | 处理与载入逻辑正确，且不依赖 Qt |
| `unit`（表示层的纯部分） | 格式化器、记录缓冲 | —— | 显示段的文本逻辑正确，且不依赖 Qt |
| `integration` | 真实 pyserial `loop://`、`pair://`、PTY、落盘文件往返 | 无（真实适配器） | 适配器在真平台上成立 |
| `integration`（PPK2） | 网关跑在**字节级 mock 设备**上；npz 落盘往返 | `MockPortFactory` | 载入 → 处理 → 落盘整条链成立；npz 键与 dtype 与 `ppk2_mcp` 一致 |
| `integration`（自检脚本） | 两个真机自检脚本"默认不打开任何真实端口" | 记录每个被请求端口的工厂替身，物理端口一律给假传输 | 只有 `--port` / `--discover` 点名的端口会被打开 |
| `integration`（组合根） | `build_services` 装配出的真实对象图 | mock 后端 | 各工具真的被注册、真的能被界面驱动（替身与真身的对照点） |
| `integration`（绘图） | 组合根装出的绘图对象图：模拟端点 → 曲线、文件 → 曲线、自开会话的落盘与关闭、关机次序 | 无（真实服务与适配器，模拟端点） | 载入 → 处理 → 读回整条链成立 |
| `integration`（热图） | 组合根装出的热图对象图：`sim://matrix` → 帧、文件 → 帧与换格式重切、自开会话的落盘与关闭、超限拒绝、关机次序 | 无（真实服务与适配器，模拟端点） | 载入 → 处理 → 按序号读帧整条链成立 |
| `gui` | 控件行为、桥接线程切换、面板生命周期 | `FakeSerialApi`、`FakePpk2Api`、`FakeToolHost`、`FakePlotApi`、`FakeHeatmapApi` | 显示段只依赖门面；工作线程数据安全到达 GUI 线程 |
| `gui`（替身对拍） | 同样的请求发给门面的替身与真服务，比较回答 | 真服务跑在假串口门面与临时文件上 | 替身不比真身宽松，也不更严（`tests/gui/*/test_fake_parity.py`） |
| `scripts/probe_device.py`、`scripts/probe_ppk2.py` | 真机环境 | 真实端口，但**默认都不打开**：串口要显式 `--port`，PPK2 的候选口探测要显式 `--discover`（承诺由 `tests/integration/test_probe_scripts.py` 钉住） | 部署环境可用 |

约定：全部离线可跑（`.venv/bin/python -m pytest -q`），Qt 测试用 `offscreen`，GUI 测试**从不**打开真实串口
（测试里的 `comports()` 一律打桩；两个自检脚本"默认不打开任何真实端口"由 `tests/integration/test_probe_scripts.py` 钉住）。
无硬件也能全功能演示：`EGT_MOCK=1`（见 [ADR-0007](adr/0007-pyserial-behind-transport-port.md)）。

## 10. 与平台开发公约的对应

| 公约条目 | 本仓库的落点 |
|---|---|
| 采样数据一律落盘到 `./sessions/<工具>_<时间戳>/` | 串口：`FileCaptureStore` → `<workspace>/sessions/serial_<时间戳>/*.bin\|.log`，默认开启；PPK2：`NpzCaptureRepository` → `<workspace>/sessions/ppk2_<时间戳>/*.npz`，每次测量必落盘（与 `ppk2_mcp` 的 npz 互通）；绘图自己不落盘，但它经串口服务打开的会话是串口工具的会话，同样默认落盘 |
| mock 后端全功能可跑 | `EGT_MOCK=1`：串口只列模拟设备（`sim://` 传输）；PPK2 的同一个网关跑在字节级 mock 设备上；绘图把 `sim://sensor` 画成三条曲线；热图回放 `sim://matrix` 的 24 × 32 帧 |
| 真机自检四态协议、无硬件 SKIP 不报错 | `scripts/probe_device.py`、`scripts/probe_ppk2.py` |
| 绝不假成功、超时显式 | 写超时 `write_timeout`；错误显式分类；失败不吞；Qt 槽里的失败（设置写不进去、某个服务停不下来）报告出来，而不是让整个程序结束 |
| 病态输入有界处理 | §8 的表 |
| 网络只绑 127.0.0.1 | 本原型不含任何监听服务（`socket://` 仅作为客户端连接） |
| 破坏性操作守卫 | 串口工具不提供 DTR/RTS 手动控制；PPK2：DUT 上电与带电调压必须先确认（服务层 + 界面双层），不提供设备 RESET，自动发现只在用户点「刷新」时执行、只打开 USB 描述符表明是 Nordic 设备的端口（[ADR-0010](adr/0010-ppk2-ported-protocol-stack-numpy-only-in-infrastructure.md)）；两个真机自检脚本默认不打开任何真实端口。绘图与热图工具自己没有别的硬件动作：它们开串口是请串口服务开的（同一条显式动作，对话框里写着会翻转 DTR / RTS），关掉的只是自己开的会话，旁听的会话不开也不关（每一句的用例见 README「硬件安全」） |

## 11. 原型阶段的已知边界

诚实地列出这个原型**没有**做的事：

- 只在 macOS（arm64）上跑过全量测试与界面截图；Windows / Linux 的代码路径按跨平台写但未实测。
- **PPK2 没有上过真机**：协议、换算、npz 布局是连同真机验证过的测试一起从 `ppk2_mcp` 移植的，
  但本仓库里的 pyserial 网关、候选口识别规则（产品名 / 厂商 / `vid == 0x1915`）、DUT 供电状态模型
  都只在字节级 mock 上验证过。识别不出设备时的退路：在端口下拉框手动输入端口再连接。
- **候选口判据认的是"Nordic 设备"，不是"PPK2"**：Nordic 自家的开发板（nRF52 DK、Dongle 等，
  同属 `vid == 0x1915`）也在扫描范围内——点「刷新」会打开它们的串口一次（翻转 DTR、清输入
  缓冲、一个 `0x19` 字节）。没有真机可核实 PPK2 的产品字符串与 PID，所以没有收得更窄；
  真机验证之后应收窄。
- 串口工具也没有在真实 USB 转串口设备上做过本仓库内的实机验证（`loop://`、`pair://`、PTY 已验证）。
- **绘图也没有上过真机**：真实串口设备上的大流量、真实二进制协议都只在模拟端点（`sim://sensor`、`sim://binary`）与真实文件上
  验证过。它的 X 轴是行号不是时间；无帧头的定长流在丢字节后可能一直错位；用户自写正则的回溯不受控；
  保留的原始字节满 2 MiB 时改一次解析方式约 0.2 s，期间持有服务锁（[ADR-0011](adr/0011-plot-reads-the-serial-facade-qpainter-chart-top-strip.md)）。
- **热图也没有上过真机**：真实串口设备上的矩阵流、真实大文件都只在 `sim://matrix` 与构造文件上验证过。
  无帧头的定长流在丢字节后可能一直错位；重建只覆盖最近 4 MiB；自动量程只按当前帧；回放按帧率不按
  时间戳；与绘图共用顶部横带（一次显示一个）（[ADR-0012](adr/0012-heatmap-fixed-frames-worker-thread-tabbed-strip.md)）。
- **Qt 槽里未处理的异常会让整个程序 SIGABRT**：本仓库没有全局 `sys.excepthook`。已知会失败的槽各自兜住了
  （各工具的打开对话框与绘图 / 热图面板写设置、关机、演示步骤），但没有兜底网：新写的槽若不自己兜住，
  异常就会结束程序。
- **写 npz 的耗时是在本机用不重复的仿真电流数据实测的**（约每采集 1 秒 10 ms），退出时为它
  留的等待预算（`finalize_timeout_s`，默认 600 s）只在这个量级下有意义；真实数据的压缩比、
  慢盘或网络盘上的写出时间未测。
- 测量进行中直接关闭窗口是安全的（先停测量、写完 npz），但窗口一消失进程可能还会停留几秒
  ——界面在这几秒里没有任何"正在保存"的提示。
- 布局持久化覆盖窗口几何、侧栏/日志面板可见性与尺寸、编辑器/分栏 splitter 和当前页签；
  串口会话面板本身是动态创建的，不记忆（列数变化时列宽按均分恢复）。
- 没有 DTR/RTS 手动控制、没有文件回放（`FileReplayTransport`）、没有协议解码器。
- 用户可见文案是硬编码简体中文，尚未做 i18n（文案已集中在 `messages.py`）。
