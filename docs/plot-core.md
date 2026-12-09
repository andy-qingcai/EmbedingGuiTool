# 绘图工具核心：载入 → 处理（domain 与 application 层设计）

> 范围：`src/egt/tools/plot/domain/`（解析规格、行解析器、帧解码器、行存储）与
> `src/egt/tools/plot/application/`（流水线、工作线程、服务、门面）。
> 适配器见 [plot-infrastructure.md](plot-infrastructure.md)；界面与使用说明见 [plot-tool.md](plot-tool.md)；
> 取舍的来由见 [ADR-0011](adr/0011-plot-reads-the-serial-facade-qpainter-chart-top-strip.md)。

## 1. 数据流

数据严格单向流动，三个类型钉死三段：

```mermaid
flowchart LR
    A["串口会话 / 文件<br/>(载入, infrastructure)"] -->|"RawChunk<br/>source_id · timestamp_ns · bytes"| Q["入口队列<br/>≤ 256 块"]
    Q --> P["StreamPipeline<br/>(处理, plot-worker 线程)"]
    P -->|"切行 / 解帧"| L["行解析器 / 帧解码器<br/>(domain)"]
    L --> S["SeriesStore<br/>行环形 ≤ 20 万行"]
    S -->|"RowBatch / PlotSnapshot"| D["显示 (presentation)<br/>只认行与快照"]
```

| 阶段 | 产物 | 归属 | 它**绝不**做 |
|---|---|---|---|
| **载入** | `RawChunk`（来源 id、到达时间、原始字节） | `application/ports.py` 定义端口；`infrastructure/` 适配 | 解释字节、挑选记录 |
| **处理** | `RowBatch`（按行号的列）与 `PlotSnapshot` | `domain/` + `application/pipeline.py`，由 `runtime.py` 的一条线程独占 | 认识控件 |
| **显示** | 曲线 / 文本 | `presentation/`（见使用说明的"显示阶段设计"） | 碰串口、读文件、解析 |

* **载入**只搬字节：串口适配器只做"接收方向、非通知、非空"的筛选（`tests/unit/plot/test_serial_source.py::TestRecordSubscription`），
  文件适配器只按块读（`tests/unit/plot/test_file_source.py`）。两者都不认识任何格式。
* **处理**把字节变成"带名字的数"：切行或解帧、解析、入存储。
* **显示**只消费 `RowBatch` 与 `PlotSnapshot` 这类不可变读模型，自己保留一份行的副本。

分层的每一条都由 [`tests/architecture/test_layering.py`](../tests/architecture/test_layering.py) 强制：
绘图上下文除 PyQt6 外不 import 任何第三方库（`test_plot_needs_no_third_party_library_but_qt`），
领域层纯标准库（`test_domain_layers_are_pure_python`），应用层不向外依赖（`test_application_layers_do_not_depend_outward`），
显示层对应用层只 import `facade` / `dtos` / `ports`（`test_plot_display_depends_only_on_the_facade`），
领域层与应用层除绘图自身与共享内核外不 import 本仓库的任何其它东西——串口会话与文件都经适配器进来
（`test_plot_processing_knows_no_other_tool`）。

## 2. 解析规格 `ParserSpec`（`domain/spec.py`）

不可变值对象，用户对处理阶段唯一能配置的东西；可以与 JSON 安全的字典互转（`to_dict` / `from_dict`），
所以界面能把它存进设置。**只有当前方式的字段被检查**，其它方式的字段原样带着，来回切换不丢输入。
`from_dict` 对坏数据逐字段退回默认值——设置文件绝不能让工具起不来（`tests/unit/plot/test_spec.py::TestRoundTrip`）。

| 方式 | 用到的字段 | 规则 |
|---|---|---|
| `AUTO`（默认） | —— | 这一行有 `键=值` 就按键值读，否则按分隔数值读 |
| `DELIMITED` | `delimiter`、`header` | `delimiter=None`：行里有逗号就按逗号切，否则按连续空白切；`" "`（一个空格）同样按**连续空白**切，所以用 `%5.1f` 之类补过空格的数仍落在原来的列；其它是字面分隔符（`"\t"`、`";"`……，最长 8 个字符，不能只由空白组成）。`header=None`：首行没有任何一列以数字开头就是表头 |
| `KEY_VALUE` | —— | 每个 `键=值` / `键:值` 是一条曲线，键名即曲线名 |
| `REGEX` | `pattern` | 用户的正则，**必须至少有一个命名分组**；组名即曲线名 |
| `BINARY` | `frame_header_hex`、`frame_length`、`byte_order`、`field_format`、`field_names` | 见 §3 |

规格不可用时 `validated()` 抛 `ParserSpecError`（中文文案，指出是哪个字段）：
正则编译失败或没有命名分组、分隔符不合法、帧头不是成对的十六进制、帧长不是正整数或小于"帧头 + 字段"……
（`tests/unit/plot/test_spec.py::TestValidated`、`tests/unit/plot/test_frame_decoder.py::{TestHeaderHex,TestLayout}`）。

## 3. 文本行解析（`domain/parsing.py`）

**解析器对数据绝不抛错**：一行什么都没读出来就叫"未识别"，由流水线计数；只有规格不可用才抛，且只在构建解析器时
（`tests/unit/plot/test_parsing.py::TestNeverRaisesOnData`）。

| 方式 | 一行 `T=25.3,H=61.2,N=7` | 一行 `[DBG] 25.3 61.2` | 一行 `voltage,current` |
|---|---|---|---|
| `KEY_VALUE` | 三条曲线 `T` `H` `N` | 空（未识别） | 空 |
| `DELIMITED` | 行里有逗号，按逗号切成三列，`T=25.3` 这样的列读不出数 → 整行未识别 | 两列，名称为 `ch1` `ch2`；文本前缀所在的位置不算列 | 表头（没有一列以数字开头）→ 两条曲线 `voltage` `current` |
| `REGEX` | 取决于正则 | 取决于正则 | 取决于正则 |

共同规则：

* **一个样本永远是一个有限数**。超出 float 范围的 `1e999` 与文本一样被略过——那一点是缺口，绝不是 `inf`
  （`test_an_overflowing_number_leaves_a_gap_in_its_column`；帧里的 ±inf 同理，见 `test_an_infinite_float_field_is_a_gap`）。
* **一列取开头的那一个数**：`25.3C` → 25.3（单位丢掉），`v1` → 不是数（`TestLeadingNumber`）。
  所以"带文本前缀的数值"不需要单独的方式：前缀占掉的列自然为空，数值按位置落到后面的列。
* **列是按位置数的，不是按"第几个数"数的**：没有表头时，一个位置第一次出现数字就按先后得到名字 `ch1, ch2, …`，
  之后落在这个位置的数都归这条曲线。表头里的空单元格与多出来的列退回 `col2`、`col4` 这样的名字。
  **前缀时有时无时，同一个数会落到不同的列**：`[DBG] 25.3 61.2` 的两个数在位置 1、2，`25.3 61.2` 的在位置 0、1
  （`test_a_text_prefix_leaves_its_columns_empty`、`test_column_names_follow_positions_when_a_prefix_comes_and_goes`）。
  前缀不固定的输出请用 `key=value` 或正则来读。
* **解析一行的时间与行长成线性关系**：串口可能打印一行几千字符的十六进制或 base64。键值扫描是单遍的，
  不用带回溯 `*` 的单个正则（16 KiB 的一行从约 1.7 s 降到毫秒级；`TestLineCost`）。
  列名由解析器自己计数，不在存储里回头找没用过的名字：16 000 列的一行命名耗时与列数成线性
  （`TestLineCost::test_a_wide_line_is_numbered_in_time_proportional_to_its_columns`）。
* **串口工具落盘 `.log` 的行** `[YYYY-mm-dd HH:MM:SS.mmm] DIR text`：`TX`（工具发出去的）与 `SYS`（工具自己的通知）
  不是数据，跳过且不计数；`RX` 行的时间戳作为该行时间，`text` 部分才是数据
  （`tests/unit/plot/test_pipeline.py::TestLineSplitting::test_sent_and_tool_lines_of_a_capture_log_are_not_data`、
  `test_capture_prefix_sets_the_row_time`）。实时会话本来就只送来接收方向的记录。

## 4. 二进制定长帧（`domain/frame_decoder.py`）

一帧 = 可选的帧头（如 `AA 55`）+ `struct` 字段布局（如 `<BB8sB`），总长 `frame_length`。

* **字段格式**里的数值码 `b B h H i I q Q e f d ?` 各成一条曲线；`x`（填充）、`s` / `p`（字符串）占字节但不成曲线。
  字节序单独选（`<` 小端 / `>` 大端），格式开头的字节序前缀会被忽略。帧长可以大于"帧头 + 字段"，多出的是尾部填充。
* **帧头写法**：`AA 55`、`aa55`、`0xAA, 0x55`、`aa_55` 都认；留空表示无帧头。帧头最多 16 字节，帧长最多 4096 字节。
* **跨块**：半帧在一块里、另外半帧在下一块，照样解出（`TestSync::test_frames_survive_any_chunking`）。
* **同步靠预读**：流还未确认对齐时，一个帧头只有在"`frame_length` 字节之后正好是下一帧的帧头"时才算一帧的开始
  ——载荷里出现的帧头图案因此只错一次，不会把整条流带偏。对齐之后，紧跟在上一帧末尾的帧不再预读，
  所以一帧之后的一串噪声不会害它被拒；噪声或缺口会打断对齐并重新进入预读
  （`TestSync`、`TestAlignedStream`）。
* **帧中间丢字节**：至多有一帧被照单全收（帧头 + 定长，没有校验和可查），随后重新对齐
  （`test_after_a_mid_frame_loss_one_frame_may_be_wrong_then_the_stream_resyncs`）。
  **无帧头的定长流**没有任何东西可用来重新找边界：丢弃的字节数不是帧长的整数倍时，后面的帧会一直错位。
* **最新一帧被扣住等后继帧的帧头**：流暂停时由流水线的空闲刷新（150 ms 无字节）或流结束时放出
  （`tests/unit/plot/test_pipeline.py::TestBinary`）。
* 浮点字段里的 NaN 是设备的"无读数"，照常成为缺口。

## 5. 行存储 `SeriesStore`（`domain/store.py`）

* **一行 = 一条解析出的文本行或一个二进制帧**，从数据源开始起单调编号；每条曲线每行一个 `float`，`NaN` 表示该行没有值。
* **环形**：超过 `max_rows`（默认 20 万）时从最前面整块淘汰（每块为容量的十六分之一，且对齐到桶），计入 `dropped_rows`，
  **从不悄悄丢**（`tests/unit/plot/test_store.py::TestEviction`）。被淘汰的行在轴上仍是原来的行号。
* **最多 32 条曲线**（`MAX_SERIES`）：一行里列再多（或键值对再多）也只收前 32 个。其余列的数值计入
  `undrawn_values`，`series_full` 为真——存储、快照与图表都不随列数无限增长，没画的数有账可查
  （`TestSeriesLimit`）。
* **洞与缺口**：入口队列丢弃块之后，工作线程在下一行之前插入**一行**全 NaN 的缺口（见 §6），曲线在这里断开；
  行号照常往下数——丢掉的字节本来就不产生行。存储本身也允许起点越过当前末尾：跳过的行号成为 NaN 行
  （显示侧的副本凑不到被淘汰的行时会走到这里），缺口本身超过容量时从新位置重来并把原有行计入
  `dropped_rows`（`TestGapsAndErrors`）。**往回追加是契约违反**，抛 `StoreError`。
* **桶摘要**：每条曲线每 8 行留一份 first / last / min / max / 有效个数，随行到达 O(1) 维护；
  `aggregate()` 把任意行区间折叠成至多 4000 个像素列，一行一列时逐值读、多行一列时读桶——两条路径答案逐列完全相同
  （`TestAggregate`，含与参考实现的对照）。多行一列时，整桶用 C 层 `min`/`max`/`sum` 一次折叠（空桶用 ±inf 中性哨兵），
  只有像素列两端的部分桶逐行读；随机范围、淘汰、迟到曲线与缺口都对拍过（`TestAggregateAgainstTheReference`）。
  整条曲线的最小 / 最大 / 末值也由桶重算（淘汰后 `recount`）。
* **运行中的工具有两份存储**：工作线程的权威副本与显示侧的副本，各自只属于一条线程，所以内部没有锁。

## 6. 流水线 `StreamPipeline`（`application/pipeline.py`）

只属于 `plot-worker` 一条线程，内部无锁。字节进 `feed()`，行落进存储。

* **切行**：`\n` 与 `\r` 都是行结束（`\r\n` 算一个）；空行忽略且不计数；不足一行的字节等下一个结束符。
  一行超过 64 KiB 时在这里截断，之后到下一个结束符的字节丢弃并计入 `skipped_bytes`（`TestLineSplitting`）。
* **保留原始字节**（至多 2 MiB，最旧的先走），供改规格后重建。入口队列丢弃过块的地方留一个"丢弃标记"，
  它随字节一起保留（`TestHolesSurviveARebuild::test_retention_evicts_markers_together_with_their_chunks`）。
* **丢字节**（`note_drop`）：文本流丢弃半行、跳到下一个结束符再继续——洞后面的第一行可能是撕断的，绝不把它当成数值；
  二进制流忘掉解码器缓冲与同步。无论哪种，下一行之前插入一行全 NaN 的缺口，曲线在这里断开
  （`TestNoteDrop`）。重建时标记在原位再次生效，曲线仍在原处断开（`TestHolesSurviveARebuild`）。
* **从半行开始读**（`mark_stream_incomplete`）：订阅一条已经在收发的会话时，头几个字节可能是上一行的后半截。
  首个结束符之前的内容跳过——实时读时如此，之后每次按文本重建时也如此（`TestMidStreamStart`、
  `TestRetentionAndRebuild::test_rebuild_drops_the_torn_head_of_an_incomplete_stream`）。
  按行分帧的会话（串口工具的默认分帧）送来的本来就是整行，不丢；绘图工具自己刚打开的会话从流的开头读起，也不丢。
* **流结束**（`finish`，文件读到末尾时）：把最后一行没有结束符的残余解析出来，把解码器扣着的最后一帧放出来
  （`TestFinish`）。串口会话从流水线的角度看永不结束。
* **重建**（`rebuild`）：先校验新规格——不可用就抛 `ParserSpecError`，一切原样不动；否则清存储、清计数、清半行状态，
  把保留的字节连同原来的时间戳再喂一遍，行从 0 重新编号（`TestRetentionAndRebuild`）。
  **重建只覆盖还保留着的字节**：流已经流过 2 MiB 之后，更早的行不会按新方式重画。
* **换数据源**（`start_over`）：清掉 `clear()` 清的一切，**并且重建解析器**。行解析器记着它认下的表头与发出去的列名，
  带到下一个数据源去，下一份数据的表头就会被当成数据行、列会顶着旧名字
  （`test_a_new_source_is_read_with_a_parser_that_has_seen_nothing`，集成测试 `tests/integration/plot/` 里真碰到过）。
* **清空**（`clear`）：行、计数、半行状态与保留字节全部忘掉，规格与编码不变；已认下的表头名留着，后面的行继续有名字。

## 7. 线程与属主模型（`application/runtime.py`）

```
GUI 线程 / 调用线程                串口工具的会话工作线程            plot-worker 线程（daemon，唯一属主）
──────────────────────             ──────────────────────           ─────────────────────────────────────
PlotService                        SerialFacadeSource → PlotRuntime   独占 StreamPipeline 与其中的 SeriesStore
  ├ 同步校验参数（抛异常）            └ on_chunks / on_source_changed     ├ 命令与字节出队、解析、重建、读文件
  ├ 命令入队 ─────────────────►        只入有界队列（≤ 256 块）        ├ 发布快照、行批、统计
  ├ open_serial：在调用线程上          按当前数据源过滤，放不下即丢       └ 关掉不再读取的自开会话
  │   经串口服务开会话，立即领 id                                        （串口源调用在锁外）
  ◄── 监听器回调（在 plot-worker 上执行）◄──────────────────────────────┘
      on_rows / on_snapshot / on_stats
  snapshot() / read_rows()：任意线程，锁内只做内存拷贝（每次 ≤ 2 万行）
```

* **一把锁**（一个 `threading.Condition`）守着入口队列、工作线程的状态与已发布的快照。其它线程只在入队、拷贝行、
  读状态时持有它。拷贝行一次至多 2 万行（`READ_CHUNK_ROWS`），所以持锁的时间有界
  （`test_service.py::TestDelegation::test_read_rows_clips_and_chunks`、
  `TestListenersAndStop::test_read_rows_caps_the_chunk_size`）。
* **锁内绝不调监听器、绝不进串口源**：监听器可能回头调 `snapshot()` / `read_rows()`；串口工作线程若卡在本运行时的
  回调里，两边互相等就死锁了。串口服务同步地逐个调用监听器，所以 `on_chunks` 只入队就返回。
  违反时另一个线程拿不到本运行时的锁：
  `TestListenersAndStop::test_no_lock_is_held_while_a_listener_runs`、
  `test_the_serial_source_is_never_asked_anything_under_the_runtimes_lock`。
  本运行时的锁故意不可重入，所以把监听器调用包进锁里会让工作线程当场死锁。
* **入口溢出**：队列（256 块）放不下的块被丢弃并计入 `dropped_chunks`，同时排一个"丢弃标记"——它保持自己在队列里的位置，
  所以曲线断在正确的位置。别的会话的记录直接忽略、不计数；数据源切走之后残留的旧字节不再解析
  （`tests/unit/plot/test_runtime.py::TestIngest`、`TestFileLoad`）。
* **`dropped_chunks` 属于当前这条流**：换数据源、载入文件、清空时归零
  （`TestIngest::test_the_dropped_chunk_count_starts_over_with_*`）；`detach` 与 `set_parser` 不动它，字节还是
  同一条流（`TestIngest::test_the_dropped_chunk_count_belongs_to_the_stream_not_to_the_source`）。
* **曲线到顶说一次**：存储第一次拒绝新曲线时，快照的 `error` 带一句"曲线数量超过上限 32：…"，
  已有别的错误在显示时让位；`undrawn_values` 出现在之后的每一份快照里
  （`TestIngest::test_a_series_past_the_stores_limit_is_not_kept_and_it_is_said`）。
* **空闲即阻塞**：没有命令、没有字节、没有到期的事（行批、统计、二进制空闲刷新）时，工作线程wait在条件变量上，
  一次循环都不空转（`TestIdleWorker::test_idle_worker_does_not_spin`、`TestIdleAfterFlush`）。
* **监听器异常被隔离**：一个监听器抛错只记日志，不影响别的监听器，也不停线程；工作线程主循环里的意外异常被兜住，
  写进快照的 `error` 后线程继续服务命令（`TestListenersAndStop`）。
* **关机**（`shutdown`，幂等）：停线程 → 向串口源退订 → 关掉工作线程没来得及关的自开会话 → 丢掉所有监听器。
  之后请求抛 `RuntimeError`（"绘图服务已关闭"），`snapshot` / `read_rows` / 端口查询照常回答（`tests/unit/plot/test_service.py::TestShutdown`）。
  线程超过 `timeout_s`（默认 3 s）还没退出就如实记日志，它作为 daemon 线程留着。
  工作线程没来得及关的自开会话由调用线程关；这一步失败时句子进 `snapshot().error`，并写一条中文的
  ERROR 日志（`TestShutdown::test_a_close_that_fails_at_shutdown_is_logged_and_kept_in_the_snapshot`）。

## 8. 数据源与自开的会话

| 入口 | 归属 | 之后 |
|---|---|---|
| `attach_serial(session_id)` | 不是自己的 | 只读已有的会话；`detach` 不关它 |
| `open_serial(endpoint)` | **自己的** | 立即返回数据源 id；端口由串口服务**异步**打开，失败经快照的 `error` 报告。会话像串口工具的每个会话一样**默认落盘**；落盘文件建不出来时串口服务不建会话，这里同步抛 `SourceError` |
| `load_file(path)` | —— | 在工作线程上读；`loading` 说明是否读完；不存在的 / 空的 / 超过 32 MiB 的文件经 `error` 报告 |

* **一次只有一个数据源**：三种入口都会替换当前数据源，行从 0 重新编号
  （`TestSourceSwitch::test_switch_resets_rows_and_the_snapshot_precedes_the_batches`、
  `test_service.py::TestSources::test_a_session_the_tool_opened_is_closed_when_another_source_replaces_it`）。
* **旁听的会话不开也不关**：`attach_serial` 只是登记一个已经打开的会话；`detach`、停用面板、关机都不关它
  （`test_service.py::TestSources::test_attach_is_not_owned`、`TestSources::test_detach_on_an_attached_session_closes_nothing`、
  `tests/gui/plot/test_module.py::test_deactivate_leaves_a_session_it_only_read`）。
* **自开的会话在每一条退出路径上被关闭**：`detach`、被另一个数据源替换（包括载入文件）、`shutdown`。
  关闭失败**进快照的 `error`**（"关闭绘图打开的串口会话失败：…（可在串口工具里手动关闭）"），不只记日志——
  用户要的动作作用在硬件上，失败了必须到达界面（`TestOwnedSessions`、`tests/unit/plot/test_service.py::TestShutdown`）。
  关机时也一样：工作线程没来得及关的由调用线程关，失败进 `snapshot().error` 与日志——那时界面正在消失，
  日志面板（或 stderr）是这句话能到达的地方，但快照里同样留着它。
* **数据源 id 立即生效**：`open_serial` / `attach_serial` 返回时 id 已是当前数据源，工作线程处理切换之前到达的字节
  也被接受（`test_records_accepted_right_after_open_survive_the_switch`）。
* **会话在别处关掉**：已产生的行保留且仍可读，快照带一句"数据源已断开：…（已收到的数据保留，可继续查看）"
  （`TestSourceSwitch::test_source_closed_reports_the_sentence_and_keeps_the_rows`）。
* **读文件时换数据源**：读文件一发现队列里有切换 / 载入 / 断开命令就停下，由新数据源发布自己的状态
  （`TestFileLoad::test_a_load_is_cancelled_when_the_source_switches`）。

## 9. 事件的次序与节流

监听器 `PlotListener` 的三个回调都在 **plot-worker 线程**上：

* `on_snapshot`：数据源、规格、错误、可连接的会话列表变了，或者行被重新编号。一次刷新里**快照先于它宣告的行**
  （`TestSourceSwitch::test_switch_resets_rows_and_the_snapshot_precedes_the_batches`、
  `TestProcessingCommands::test_after_a_rebuild_the_snapshot_precedes_the_rebuilt_rows_in_one_flush`）。
* `on_rows`：新行的批，至多每 40 ms 一批，或攒到 5000 行就发。`start_index` 可能跳过监听器见过的行号——跳过的是缺口，不是数值。
* `on_stats`：有行到达期间约 4 Hz 一次。

## 10. 错误分类

**绝不假成功**：能当场看出来的问题同步抛出；之后才发生的问题经快照的 `error` 如实到达界面。
`error` 保留到下一次成功的动作为止（接入、打开、载入、断开、清空都会清掉它）。
（同步抛出：`test_service.py::TestValidation`；异步如实到达：
`test_runtime.py::TestOwnedSessions::test_a_failed_close_is_published_not_only_logged`；
清除：`TestSourceSwitch::test_reopened_source_clears_the_stale_error`，界面上是
`tests/gui/plot/test_view.py::TestErrors::test_a_request_error_is_cleared_by_the_next_successful_request`。）

下表每一行的用例都在 `tests/unit/plot/` 下（文件名省略了这个前缀）；集成层面的那几条在 `tests/integration/plot/test_plot_wiring.py`。

| 类别 | 来源 | 体现 | 用例 |
|---|---|---|---|
| 数据源不存在 | `attach_serial` | 同步抛 `SourceNotFoundError` | `test_service.py::TestValidation::test_attach_rejects_non_strings_and_unknown_ids` |
| 串口地址空白 / 不是文本 / 波特率非法 / 端口被占 | `open_serial` | 同步抛 `SourceError`（端口被占来自串口服务的 `PortInUseError`） | `test_service.py::TestValidation::test_open_serial_rejects_malformed_endpoints_and_a_missing_backend`；`test_serial_source.py::TestOpen::test_a_bad_baudrate_is_rejected_before_the_service_is_asked`、`TestOpen::test_a_busy_port_becomes_a_source_error` |
| 落盘文件建不出来（绘图打开的会话默认落盘） | `open_serial` → 串口服务 | 同步抛 `SourceError`（"串口 X 没有打开：它的落盘文件建不出来（…）"），不产生会话 | `test_serial_source.py::TestOpen::test_a_capture_that_cannot_start_means_no_session_and_a_source_error`；`test_plot_wiring.py::test_a_session_that_cannot_record_is_not_opened_at_all` |
| 端口异步打开失败、会话出错、会话在别处关闭 | 串口源的 `on_source_changed` | 快照 `error`，行保留 | `test_serial_source.py::TestSessionChanged::test_an_open_failure_names_the_endpoint`；`test_runtime.py::TestSourceSwitch::test_source_error_keeps_the_rows`、`TestSourceSwitch::test_source_closed_reports_the_sentence_and_keeps_the_rows`；界面上 `tests/gui/plot/test_view.py::test_a_port_that_fails_to_open_is_explained_and_keeps_the_rows` |
| 文件不存在 / 是目录 / 读不了 / 是空的 / 超过 32 MiB | 文件源 | 快照 `error` | `test_file_source.py`（`TestSize`、`TestErrorsBeforeTheFirstBlock`、`TestMaxBytes`）；`test_runtime.py::TestFileLoad::test_file_not_found_is_reported`、`test_empty_file_is_reported`、`test_oversized_file_is_reported`、`test_os_error_becomes_the_snapshot_error` |
| 未知编码 | `load_file` | 同步抛 `SourceError` | `test_service.py::TestValidation::test_load_file_rejects_bad_paths_and_unknown_encodings` |
| 规格不可用 | `set_parser` | 同步抛 `ParserSpecError`，现有行不动 | `test_service.py::TestValidation::test_set_parser_rejects_an_unusable_spec_and_keeps_the_rows`；`test_spec.py::TestValidated` |
| 入口队列溢出 | 运行时 | 快照 `error`（"数据到达过快，已丢弃 N 块原始数据：曲线在丢弃处断开"）+ `dropped_chunks` | `test_runtime.py::TestIngest::test_ingest_overflow_drops_chunks_breaks_the_curve_keeps_indices` |
| 自开会话关闭失败 | 工作线程；关机时是调用线程 | 快照 `error`（见 §8），关机时另有一条中文 ERROR 日志 | `test_runtime.py::TestOwnedSessions::test_a_failed_close_is_published_not_only_logged`；`test_service.py::TestShutdown::test_a_close_that_fails_at_shutdown_is_logged_and_kept_in_the_snapshot` |
| 曲线超过 32 条 | 工作线程 | 快照 `error`（"曲线数量超过上限 32：…"）+ `undrawn_values`；每个数据源、每种解析方式报一次 | `test_runtime.py::TestIngest::test_a_series_past_the_stores_limit_is_not_kept_and_it_is_said`；`test_store.py::TestSeriesLimit` |
| 工作线程里的意外异常 | 主循环兜底 | 快照 `error`（"数据源不可用：…：…"），半行状态复位，线程继续 | `test_runtime.py::TestListenersAndStop::test_bug_in_the_worker_is_contained` |
| 服务已关闭 | 任何请求 | 同步抛 `RuntimeError` | `test_service.py::TestShutdown::test_after_shutdown_requests_refuse_in_chinese_and_reads_go_on` |
| 枚举串口失败 | `list_serial_ports` | 抛 `SourceError`，对话框原地显示 | `test_serial_source.py::TestListPorts::test_a_scan_failure_becomes_a_source_error`；`tests/gui/plot/test_open_dialog.py::test_a_failed_scan_is_reported_and_typing_still_works` |

## 11. 有界处理清单（一切随数据增长的缓冲都有上限）

| 缓冲 | 上限 | 超限行为 | 测试 |
|---|---|---|---|
| 入口队列 | 256 块 | 丢块 + 丢弃标记 + `dropped_chunks`；曲线在丢弃处断开 | `test_runtime.py::TestIngest` |
| 半行缓冲 | 64 KiB（`MAX_LINE_BYTES`） | 截断成一行，其余到下一个结束符丢弃并计 `skipped_bytes` | `test_pipeline.py::TestLineSplitting` |
| 帧行缓冲 | 小于一帧，或预读用的一帧 | 不足一帧时等待；对齐后完整帧立即取走 | `test_frame_decoder.py` |
| 行存储 | 20 万行（每曲线每行 8 字节） | 从最前面整块淘汰，计 `dropped_rows` | `test_store.py::TestEviction` |
| 曲线数 | 32 条（`MAX_SERIES`） | 第 33 列起不入存储，其数值计 `undrawn_values`，快照 `error` 报一次 | `test_store.py::TestSeriesLimit`、`test_runtime.py::TestIngest` |
| 保留的原始字节 | 2 MiB（`RETAINED_BYTES`） | 最旧的块先走；重建只覆盖还留着的 | `test_pipeline.py::TestRetentionAndRebuild` |
| 单次读文件 | 32 MiB | 读之前就拒绝，经 `error` 报告 | `test_runtime.py::TestFileLoad` |
| `read_rows` 一次拷贝 | 2 万行（`READ_CHUNK_ROWS`） | 调用方循环再读 | `test_runtime.py::TestListenersAndStop::test_read_rows_caps_the_chunk_size` |
| 聚合的像素列 | 4000（`MAX_COLUMNS`） | 再多就并到这 4000 列里 | `test_store.py::TestAggregate::test_the_slot_count_is_capped` |
| 每条曲线的桶 | 每 8 行一个，随行淘汰 | 与行一起整块删除 | `test_store.py::TestEviction` |

重建的代价是**一次性**的：保留字节满 2 MiB 时一次 `set_parser` 重解析约 0.2 s（本机实测），这段时间持有服务锁，
`snapshot()` / `read_rows()` 会等它。

## 12. 门面契约（`application/facade.py`）

`PlotApi` 是显示层唯一允许对话的接口，docstring 即规格。摘要：

| 方法 | 性质 | 失败时 |
|---|---|---|
| `attach_serial` / `open_serial` / `load_file` / `detach` / `set_parser` / `clear` | 异步请求：同步查参数与前置条件，工作在工作线程上做，结果经监听器与快照到达 | 同步抛出（见 §10） |
| `snapshot` / `read_rows` | 短阻塞查询，任意线程可调 | 不抛；`read_rows` 范围内没有保留的行时返回 `None` |
| `list_serial_ports` / `is_endpoint_busy` | 短阻塞查询，**只枚举、不打开任何端口** | `SourceError` |
| `subscribe` | 登记监听器；关机后登记不上，返回空操作 | —— |
| `shutdown` | 幂等 | 超时与关闭自开会话失败如实进日志，后者也进 `snapshot().error` |

显示层的测试替身 `tests/gui/plot/fake_api.py` 与这里的真实服务**逐格对拍**：
同样的 6 个状态 × 同样的请求，比较同步结果的形状、请求后的数据源级状态与关闭会话的次数
（`tests/gui/plot/test_fake_parity.py`）。改门面方法时必须同步改替身与那张表。

## 13. 测试地图

| 文件 | 覆盖 |
|---|---|
| `tests/unit/plot/test_spec.py` | 规格校验（只看当前方式的字段）、字典往返、坏设置逐字段退回默认值 |
| `tests/unit/plot/test_dtos.py` | `RowBatch` 的构造校验（每条曲线一个等长的值数组） |
| `tests/unit/plot/test_parsing.py` | 四种行解析、带前缀的数值、落盘日志行、解析耗时与行长成线性、对数据绝不抛错 |
| `tests/unit/plot/test_frame_decoder.py` | 帧头写法、布局校验、预读同步、任意分块、对齐后的流、帧中间丢字节、字节序、NaN / inf |
| `tests/unit/plot/test_store.py` | 追加、缺口、往回追加、环形淘汰、桶摘要、两条聚合路径逐列一致 |
| `tests/unit/plot/test_pipeline.py` | 切行、超长行、编码、丢字节与缺口、从半行开始读、保留与重建、流结束 |
| `tests/unit/plot/test_runtime.py` | 空闲不空转、入口溢出与计数归零、曲线到顶的上报、数据源切换、读文件、自开会话的关闭与关闭失败、事件次序与节流、监听器隔离 |
| `tests/unit/plot/test_service.py` | 同步校验、自开会话的归属、`shutdown` 幂等与关机后的行为 |
| `tests/unit/plot/test_serial_source.py` | 适配器：会话映射、开 / 关（默认落盘、落盘被拒）、记录筛选、退订（含"已过活性检查的那次投递"）、监听器回调时可重入 |
| `tests/unit/plot/test_file_source.py` | 适配器：精确字节、上限、首块之前的错误、句柄关闭 |
| `tests/integration/plot/test_plot_wiring.py` | 组合根装出的真实对象图（无 Qt、无设备端口）：模拟传感器 → 三条曲线、二进制帧 → 曲线、落盘 `.log` 与 CSV 文件、自开会话的关闭与落盘、重建、清空、`read_rows` 裁剪 |
| `tests/unit/plot/fakes.py`、`tests/support/fake_serial_api.py` | 可脚本化的假串口源 / 假文件源 / 假串口门面（与串口工具的界面测试共用） |
