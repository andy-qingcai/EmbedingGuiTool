# 热图核心（领域与应用层）

本文描述热图工具的**处理阶段**：帧规格如何切分字节、数值如何解码、历史如何有界、工作线程
如何独占流水线、门面给出什么承诺。用户界面见 [heatmap-tool.md](heatmap-tool.md)，适配器与
`sim://matrix` 见 [heatmap-infrastructure.md](heatmap-infrastructure.md)。

数据流遵守全局铁律，严格单向：

```
bytes（载入） → FrameNotice / FrameData（处理） → 方格热图 / 播放（显示）
```

处理阶段的输出只有两类：**序号通知**（`FrameNotice`）与**按序号取一帧**（`FrameData`）。
帧的数值从不过桥；显示侧要画哪一帧就按序号来取——桥丢了通知，最多是晚一步看到，数据本身
不受影响（[ADR-0012](adr/0012-heatmap-fixed-frames-worker-thread-tabbed-strip.md)）。

---

## 1. 帧规格 `FrameSpec`（`domain/spec.py`）

一帧是一段**二进制定长字节**。规格七个字段，全部可经「帧格式」页修改：

| 字段 | 含义 | 边界 |
|---|---|---|
| `header_hex` | 同步帧头，十六进制写法（如 `AA 55`），可留空 | ≤ 16 字节 |
| `rows` / `cols` | 矩阵的行、列 | 行 × 列 ≤ 16 384（128 × 128） |
| `cell_format` | 数值类型：`B` uint8 / `b` int8 / `H` uint16 / `h` int16 / `I` uint32 / `i` int32 / `f` float32 | —— |
| `byte_order` | `<` 小端 / `>` 大端（`B`、`b` 的单字节数值不受影响） | —— |
| `cell_offset` | 帧头之后、第一个数值之前的字节数（序号、长度等） | ≤ 256 |
| `frame_length` | 整帧字节数，可以大于所需以跳过帧尾的校验和；`0` 表示「正好装下」 | ≤ 65 536 |

`validated()` 逐条检查并抛中文 `FrameSpecError`（`domain/errors.py`，同时是 `ValueError` 的子类）；
`to_dict()` / `from_dict()` 供设置持久化——`from_dict` 对缺失或形状不对的字段回落到默认值，
真正的可用性检查留给 `validated()`（用户手改设置文件不能让面板构造失败）。
钉住边界的是 `tests/unit/heatmap/test_spec.py`。

## 2. 帧布局与切帧（`domain/frame_decoder.py`）

`frame_layout(spec)` 从规格推导 `FrameLayout`：帧头长度、`cell_start`（第一个数值在帧内的偏移）、
`cell_bytes`、`frame_length`、`trailing_bytes`（数值之后的字节，通常是校验和）。一切以
「整帧」计：`frame_length >= header + cell_offset + cell_bytes`，否则 `FrameSpecError`
（消息里逐个列出三段字节数）。

`MatrixFrameDecoder` 的切分规则：

* **有帧头**：先把输入对齐到帧头（帧头之前的杂字节计 `skipped_bytes`）。对齐后，如果缓冲里
  已有「下一帧的起始位置」（本帧之后 `frame_length` 处）就能确认这一帧是真的——没有下一帧
  的证据时先持住这一帧不输出（**预读**），等后面字节到来再确认；错位（下一处不是帧头）就
  重新同步。这样帧中间丢字节至多错一帧，随后能重新找到边界。
* **无帧头**：按固定 `frame_length` 切。丢掉的字节数不是帧长的整数倍时没有任何信息可用来
  重新对齐——这个已知边界写在 §11 与 ADR-0012 的「代价」里。
* **跨块半帧**先缓存；`flush()` 释放持住的整帧（供空闲时显示追上），`finish()` 在流结束时
  释放最后一帧并把不足一帧的残余计入 `skipped_bytes`。
* 切出来的 `Frame` 带**首字节到达时间**（来自收到该块时的 `timestamp_ns`），数值部分保持
  线上字节序原样，解码留给显示或 `decode_cells`。

钉住它的是 `tests/unit/heatmap/test_frame_decoder.py`（杂字节、假帧头、错位后重同步、跨块半帧、
无帧头定长、预读与 `finish` 的残余计数）。

## 3. 数值解码（`domain/cells.py`）

`decode_cells(data, layout)` 把一帧的数值字节解成 `array('d')`（双精度，显示侧不必再关心
`uint8` / `float32` 的差别），按行优先排列：

* 整型逐字节查表或 `struct` 按字节序解；
* `float32` 的 NaN 与 ±inf 一律变成 NaN——NaN 是「这颗像素没有读数」，显示为醒目的缺失色，
  不参与量程；
* `cell_range(values)` 只对有限值求最小 / 最大，全缺失时返回 `None`。

## 4. 帧历史 `FrameStore`（`domain/frame_store.py`）

环形历史，两条上限同时生效：**10 000 帧**且 **64 MiB**。超限从最前面逐出，逐出的帧数计入
`dropped_frames`——界面状态行的「保留 r，淘汰 d」就来自这里。每帧带「前面有空洞」标记
（`after_gap`），显示时提示这一帧之前的帧丢了。

存储只放原始数值字节（`StoredFrame.data`），不存解码后的 `array('d')`：10 000 帧 × 16 384 个数
如果都按双精度存就是 1.3 GB；按线上字节存，上限才是名副其实的 64 MiB，解码在读取时做，
不在存储里做。

## 5. 流水线 `FramePipeline`（`application/pipeline.py`）

字节 → 帧 → 存储，**单属主、无锁**（只由 `heatmap-worker` 线程调用）：

* `feed(data, *, timestamp_ns)`、`flush()`、`finish()`：切帧并追加存储；
* `note_drop()`：入口队列丢了一块字节——下一个追加的帧打上 `after_gap`，`gaps` 加一。
  紧挨着送来的多次丢弃合并成一个空洞（`tests/unit/heatmap/test_pipeline.py::test_several_drops_set_the_flag_only_once`）；
* `rebuild(spec)`：换一个帧规格，**用保留的原始字节重切**，帧从 0 重新编号（`start_over(spec)` 是
  它的换源版本）；
* `clear()`：忘掉帧与全部计数，数据源不动；
* 保留最近 **4 MiB** 原始字节（`RETAINED_BYTES`），重建用；保留按块记录到达时间，空洞标记也
  随字节保留，所以重建后 `after_gap` 仍在原处；
* `PipelineStats`：本流累计的 `frames` / `skipped_bytes` / `gaps` / `retained_dropped_bytes`。
  `dropped_chunks` 不在这里——它是入口队列在流水线看见之前丢的，由运行时记账。
  `retained_dropped_bytes` 是保留窗口丢弃的原始字节数：超过它就说明「改帧格式只能重切最近
  这一段」，快照把它带给界面（状态页写明多少字节已不在窗口内）。

## 6. 工作线程与属主（`application/runtime.py`）

全应用一条 `heatmap-worker` 线程，**独占**流水线、帧存储、解码与文件读取。一把**不可重入**的
条件锁守着入口队列、工作线程的状态与已发布的快照：

* **入口**：运行时就是 `RawSourceListener`。`on_chunks` 跑在**串口工具的会话线程**上，只把块
  放进有界队列（256 块）就返回；放不下的块被丢弃并计数，丢弃标记留在流里的原位置（连续丢弃
  合并成一个空洞）。`session_service` 同步地、逐个地调用监听器，回调里做任何重活都会拖慢那条
  串口会话的接收与落盘；
* **锁规则**：锁内绝不调用监听器、绝不进入串口源（`sessions()` / `close()` 可能阻塞）。
  监听器回调里允许调 `snapshot()` / `read_frame()`——锁要是可重入的，工作线程会在第一次派发时
  当场死锁；`tests/unit/heatmap/test_runtime.py::test_no_lock_is_held_while_a_listener_runs`
  与 `test_the_serial_source_is_never_asked_anything_under_the_runtimes_lock` 钉住这两条；
* **空闲即阻塞**：没有命令、没有字节、没有到期的事，工作线程就等在条件变量上，不做轮询循环；
* **文件**：`load_file` 在工作线程上分块读（64 KiB），读之前先看大小（上限 64 MiB），读完
  `finish()` 让最后一帧落地。读文件期间照常响应 `detach` / `clear` / 换源：读到一半被替换时
  旧读取作废（下一块之前停下）；已经在同一批里排在载入之后的换源/清空会让这次载入根本
  不开始读文件；
* **自开的会话**：`claim_source(..., owned=True)` 记下归属；`detach`、换源与 `shutdown` 都把
  「要关的会话」交回串口服务（`take_releases()` 在锁外关），一次只关一次。关不掉的失败写进
  快照的 `error`（文件替换这个会话时也一样：加载不会把上一个源关闭失败的句子清掉）。
* **会话报告不丢**：每个会话的最新 `SourceInfo` 被记住（有界 FIFO，256 条）。串口服务可能在
  `open_serial` 的调用方 claim 之前就报「打开失败 / 已关闭」；claim 与随后处理的 `_Switch`
  都取最新报告，不会用乐观的「打开中」把它盖掉。
* **流的结束释放持帧**：`detach` 会让流水线 `finish()`——为预读而持住的最后一帧仍然属于
  「已收到的帧」，不会因为之后没有字节而被永久藏住；改帧格式（`set_spec`）重建后同样重新
  武装空闲补帧，持住的帧会在 150 ms 后出现。

## 7. 数据源与自开的会话（`application/ports.py` + `infrastructure/`）

* `SerialSourcePort`：列出生效的串口会话、枚举端口、订阅一个会话的接收字节、经串口服务开 /
  关会话。适配器由串口工具发布（`egt.tools.serial.application.serial_source`），热图的
  `infrastructure/serial_source.py` 只是加上工具名的薄包装（[sources.md](sources.md)）；
* `FileSourcePort`：`size(path)` 与 `read_chunks(path)`。实现是共享的
  `egt.shared.sources.file.FileSource`（把「不存在 / 不是文件 / 读不了」翻成 `SourceError`），
  热图的 `infrastructure/file_source.py` 只是重新导出；
* **「打开串口…」** 经串口服务打开，会话归热图工具所有（`owned=True`）：它出现在串口工具的会话表里、
  默认落盘，`detach` / 换源 / `shutdown` 时关闭；**只读**（订阅）别人的会话则从不关闭它。
  这条由 `tests/unit/heatmap/test_serial_source.py`、`tests/unit/heatmap/test_service.py` 与
  `tests/integration/heatmap/test_heatmap_wiring.py` 从三个层面钉住。

## 8. 事件的次序与节流

工作线程在**锁外**派发，次序固定：

1. `on_snapshot`：结构变化（换源、开/关、换规格、清空、错误）立即发布全量快照；
2. `on_frames`：帧增长本身不是结构变化，最多每 **40 ms** 一次，只带序号（`FrameNotice`）；
3. `on_stats`：计数最多每 **250 ms** 一次（`on_stats` 收到的是完整快照，只是更晚）。

另有**空闲补帧**：一帧被预读持住、而流暂时没有新字节时，150 ms 后自动 `flush()`，让它上网——
否则最后一帧要等下一帧到来才出现。`snapshot()` 不读缓存：锁内现算、不发布，保证「拉一次」
就是此刻的状态，不会落后于已经发出的通知（`2ad8d90` 修的正是这一点）。

## 9. 错误分类

| 情况 | 同步还是异步 | 到达哪里 |
|---|---|---|
| 端点 / 路径 / 规格不合法 | 同步抛 `SourceError` / `FrameSpecError` | 面板红色错误行 |
| 未知会话 | 同步抛 `SourceNotFoundError` | 同上 |
| 串口打开失败、会话在别处关闭、文件缺失 / 过大 / 读失败 | 异步：进 `HeatmapSnapshot.error` | 快照 → 面板错误行；下一次成功的动作清除 |
| 关闭自开会话失败 | 异步：重试后记入快照 `error`，并写日志 | 同上 |
| 入口队列装不下 | 计数 `dropped_chunks` + 一个空洞 | 状态行 / 状态页；下一帧提示「有数据空洞」 |

失败绝不假成功：同步请求的真实失败一定抛，异步结果一定经快照到达界面。

## 10. 有界处理清单（一切随数据增长的缓冲都有上限）

| 缓冲 | 上限 | 超限时的行为与可见标记 |
|---|---|---|
| 入口队列（`ingest_capacity`） | 256 块 | 丢最旧的块，`dropped_chunks` 计数、`gaps` 加一，下帧 `after_gap` |
| 帧历史（`FrameStore`） | 10 000 帧且 64 MiB | 从最前逐出，`dropped_frames` 计数，状态行「淘汰 d」 |
| 保留原始字节（重建用） | 4 MiB | 丢最旧的块，`retained_dropped_bytes` 计数；重建只覆盖还留着的字节，状态页写明多少字节已不在窗口内。上限按块生效：一块总是整块保留（单块 ≤ 64 KiB < 4 MiB） |
| 单个文件 | 64 MiB | 读之前就拒绝，`error` 说明上限 |
| 一帧 | 65 536 字节 | 规格即拒绝（`FrameSpecError`） |
| 一格 / 一帧数值数 | 16 384 | 规格即拒绝 |
| 桥接队列（显示层） | 256 条事件 | 先丢最旧的帧通知，排空后报告丢弃数（见 heatmap-tool.md） |

## 11. 门面契约（`application/facade.py`，docstring 即规格）

`HeatmapApi`，服务键 `egt.heatmap.api`：

| 方法 | 承诺 |
|---|---|
| `attach_serial(session_id)` | 读一个已有会话；未知会话同步抛 `SourceNotFoundError`。只看见**从这以后**到达的字节 |
| `open_serial(endpoint, *, baudrate, label)` | 经串口服务打开并读它；会话归本工具，`detach` / 换源 / `shutdown` 关闭；默认落盘。非文本 `label` 在碰端口**之前**就拒绝（同步 `SourceError`） |
| `load_file(path)` | 整个文件读入历史（异步），`loading` 表示读完；超限 / 缺失经 `error` 报告；帧多于历史时保留**结尾** |
| `detach()` | 停止读取；自开的会话随之关闭；已收到的帧仍可读。幂等 |
| `set_spec(spec)` | 不可用的规格同步抛 `FrameSpecError`，当前帧不动；否则用保留字节重切，序号从 0 |
| `clear()` | 忘掉帧，数据源不动 |
| `snapshot()` | 此刻的全量状态；关机之后也可读 |
| `read_frame(index)` | 按序号取一帧（解码在锁外）；不存在返回 `None`；负数 / 非 int 抛 `ValueError` |
| `list_serial_ports()` / `is_endpoint_busy()` | 枚举端口 / 问端口是否被占（都不打开端口） |
| `subscribe(listener)` | 返回退订函数；关机后订阅是空操作 |
| `shutdown(timeout_s)` | 停工作线程、关自开会话、清监听器；幂等，可重复调用 |

## 12. 测试地图

| 层 | 文件 | 钉住什么 |
|---|---|---|
| 规格 | `tests/unit/heatmap/test_spec.py` | 字段边界、`to_dict`/`from_dict` 往返、非法组合 |
| 切帧 | `tests/unit/heatmap/test_frame_decoder.py` | 帧头同步 / 重同步、跨块半帧、无帧头定长、预读与 `finish` |
| 数值 | `tests/unit/heatmap/test_cells.py` | 七种数值类型、两种字节序、NaN / inf、量程 |
| 历史 | `tests/unit/heatmap/test_frame_store.py` | 淘汰与字节上限、`after_gap`、按序号取帧 |
| 流水线 | `tests/unit/heatmap/test_pipeline.py` | 计数、空洞合并、重建、保留上限 |
| 运行时 | `tests/unit/heatmap/test_runtime.py` | 两条锁规则、节流、空闲补帧、归属与关会话、停止 |
| 服务 | `tests/unit/heatmap/test_service.py` | 同步校验、关机语义、文件与串口请求的接线 |
| 适配器 | `tests/unit/heatmap/test_{serial_source,file_source}.py` | 经串口门面 / 文件系统；错误翻译 |
| 真实对象图 | `tests/integration/heatmap/test_heatmap_wiring.py` | `sim://matrix` → 帧、落盘与关闭、文件重切、超限拒绝 |

## 13. 已知边界

* **无帧头的流在丢字节之后可能一直错位**：丢掉的字节数不是帧长的整数倍时无法重新找边界；
  有帧头的流至多错一帧（同 ADR-0012）。
* **重建只覆盖最近 4 MiB 原始字节**：更早的帧无法用新规格再看一遍。
* **只做二进制定长帧**：文本矩阵、变长帧、帧内位域不在范围内。
* **自动量程只按当前帧**：全部帧的统计需要逐帧解码，留作扩展。
* **回放不按时间戳**：按帧率逐帧前进，见 heatmap-tool.md §回放。
