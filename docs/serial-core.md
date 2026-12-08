# 串口工具核心：领域模型与运行时（serial-core）

本文描述 `egt.tools.serial` 领域层与应用层的核心设计：数据如何从字节流变成显示记录、
会话聚合的生命周期、工作线程的属主模型、错误分类，以及如何扩展新的分帧器。
约定：数据流严格单向 **载入（DataChunk）→ 处理（StreamRecord）→ 显示（str）**，
领域层纯 Python 零第三方依赖，Qt 只出现在表示层，pyserial 只出现在基础设施层。

## 1. 处理阶段数据流

```mermaid
flowchart LR
    subgraph 载入阶段（其他模块）
        T[Transport 端口<br/>transport.read] --> C["DataChunk<br/>(direction, timestamp_ns, bytes)"]
    end
    C -->|"feed(chunk)"| P[StreamPipeline]
    subgraph 处理阶段（本文）
        P -->|"RX"| F["Framer 分帧器<br/>LineFramer / ChunkFramer"]
        F -->|FramedRecord<br/>kind+data+首字节时间| P
        P -->|"TX：原样一条 DATA"| R[StreamRecord]
        P -->|"safe_decode 按会话编码"| R
        P -->|"seq 严格递增（每会话从 1）"| R
        P -->|"make_notice"| R
    end
    R -->|"on_records（监听器回调）"| D["显示阶段（表示层）<br/>RecordFormatter → str → Qt"]
    R -.->|write_record| K[CaptureSink 落盘]
    C -.->|write_chunk| K
```

要点：

* `StreamPipeline` 是处理阶段唯一入口：`feed(DataChunk) -> list[StreamRecord]`。
  RX 走分帧器；TX 不分帧，每个块原样产出一条 `DATA` 记录；NOTICE 由
  `make_notice` 产生（`SYS` 方向、空 data）。
* `seq` 每会话严格递增、从 1 开始、无空洞；NOTICE 也占号。
* 时间戳：记录取其**首字节**到达时间（跨多个块拼成的行也不例外，分帧器内部
  用 `(时间戳, 长度)` 队列记账）。
* `text` 用 `egt.shared.codecs.safe_decode` 按会话编码解码，不可解码字节变
  U+FFFD，永不抛错。编码可运行时切换（`set_encoding`，未知编码同步抛
  `ConfigError`）。

## 2. 领域模型

### 2.1 聚合根 `SerialSession`（domain/session.py）

* 标识：`session_id`（8 位 hex，由服务生成）。
* 值对象：`SerialConfig`（构造期校验，永远有效；虚拟端点 `scheme://` 可多会话共享，
  物理端点按 `endpoint_key` 判重）。
* 可变计数器：`SessionStats`（rx/tx 的 bytes、chunks、records、errors、
  opened_at/last_rx/last_tx 时间戳）。`snapshot(rx_rate, tx_rate)` 产出不可变的
  `SessionStatsSnapshot`（读模型，跨线程安全）。
* 失败记录：`SessionFailure(kind, message, at_ns)`（frozen）。`kind` 是字符串，
  取值与 `application.dtos.SessionErrorKind` 一一对应（领域层不反向依赖应用层）。

### 2.2 状态迁移表（非法迁移抛 `InvalidTransitionError`）

| 迁移 | 方法 | 合法来源状态 | 副作用 |
| --- | --- | --- | --- |
| → OPENING | `mark_opening()` | CLOSED | — |
| → OPEN | `mark_opened(now)` | OPENING | 记录 `opened_at_ns` |
| → ERROR | `mark_failure(kind, msg, now)` | OPENING, OPEN | 写 `failure`，`errors += 1` |
| → CLOSING | `mark_closing()` | OPENING, OPEN, ERROR | — |
| → CLOSED | `mark_closed()` | CLOSING | — |

ERROR 状态下 transport 已关闭；会话保留在会话表中供用户查看失败原因，
直到像普通会话一样被关闭移除。ERROR 不允许二次 `mark_failure`（第一个失败为准）。

### 2.3 领域事件

领域层不定义事件对象；会话的外部可见变化由应用层以两种通知发布给监听器：

* `on_records(session_id, records)`：处理产物（含 NOTICE），顺序即流序；
* `on_session_changed(snapshot)`：状态 / 错误 / 分帧 / 编码 / 落盘任一变化；
  CLOSED 快照即"已移除"；
* `on_stats(snapshot)`：有数据流动时按 `stats_interval_s` 节流的速率刷新
  （状态变化本身随 `on_session_changed` 携带统计；关闭时 CLOSED 快照携带最终值）。

生命周期 NOTICE 与状态事件**同序发布**：先 `on_records`（NOTICE），后对应的
`on_session_changed`。

## 3. 线程与属主模型

* 每会话一个工作线程 `serial-<session_id>`（daemon），即 `SessionRunner`。
* **唯一属主**：runner 独占 transport、聚合根、pipeline（分帧器+编码器）、
  capture sink。单线程访问 ⇒ 这些对象都不需要锁。
* **打开必须在工作线程**：`transport.open()` 可能阻塞数秒，绝不能卡 GUI 线程；
  `open_session` 同步部分只做校验、端点判重、capture 建档（失败抛 `CaptureError`
  且不建会话），然后发布 OPENING 快照并启动线程，立即返回 `session_id`。
* 命令经 `queue.Queue` 进入：send / set_framing / set_encoding / set_capture /
  close。结果经服务注入的回调（`RunnerHooks`）流出；runner 不认识监听器。
* **send 校验两次**：服务在锁内看一眼状态并返回"已接受 N 字节"，worker 轮到它时再看一次。
  两次之间会话离开 OPEN（设备出错、被关闭）→ 这批字节不写出，并以 NOTICE
  「发送已取消：N 字节未写出」进入记录流与落盘——调用方已被告知"已接受"，丢弃就必须说出来。
* OPEN 状态：短超时轮询读（`transport.read(timeout, max_bytes)`，`b""` = 无数据）；
  行分帧下距上次 RX 超过 `idle_flush_s` 且有残余 → `pipeline.flush()`；
  有数据流动时按 `stats_interval_s` 节流发布 `on_stats`。
* ERROR / 内部故障（parked）状态：阻塞等命令（0.2 s 轮询），直到 close。
* 收到 close：flush 残余 → NOTICE 已关闭 → 关 transport → 关 sink →
  CLOSED 快照（服务收到后从会话表移除）→ 线程退出。
* 所有异常在 runner 内捕获并转成会话事件；线程绝不静默死亡。
  transport 异常 → ERROR；读循环之外的意外 bug → 标记 INTERNAL 并"停机等待命令"
  （`_parked`），命令处理异常 → NOTICE，不改变会话状态。
* 服务锁只保护"会话表 + 快照缓存 + 监听器表"。锁内唯一的 I/O 是 `open_session` 为**新会话**
  创建落盘文件（有界：两个文件加文件头）——它留在锁内是为了让打开失败时不留下半登记的会话；
  给已有会话开落盘（`set_capture`）在锁外建文件，建完再锁内确认会话还在。监听器回调一律在
  锁外、在工作线程上调用，单个监听器抛异常只记日志。

构造函数（统筹者按此接线）：

```python
SerialSessionService(
    transport_factory: TransportFactory,
    capture_store: CaptureStore | None,   # None = 不支持落盘，开启落盘抛 CaptureError
    clock: Clock | None = None,           # 默认 SystemClock
    *,
    port_scanner: PortScanner | None = None,  # list_ports() 委托给它；None 返回 []，
                                              # 扫描异常原样或包装成 PortScanError
    stats_interval_s: float = 0.5,
    idle_flush_s: float = 0.1,
)
```

`shutdown(timeout_s)`：关闭全部会话并 join 工作线程（带总超时、幂等）；之后
`open_session` 抛 `RuntimeError`。join 超时未退出的会话如实保留在列表中（不假成功）。

## 4. 错误分类

会话级错误进 ERROR 状态（transport 已关）；落盘失败**不算会话错误**。

| TransportErrorKind（端口层） | 触发位置 | SessionErrorKind（快照） | 用户 NOTICE |
| --- | --- | --- | --- |
| OPEN_FAILED / UNSUPPORTED | open | OPEN_FAILED | 打开失败：… |
| READ_FAILED | read | READ_FAILED | 读取失败：… |
| WRITE_FAILED | write | WRITE_FAILED | 写入失败：… |
| DEVICE_LOST | read/write | DEVICE_LOST | 设备已断开：… |
| TIMEOUT | write（读以 `b""` 返回，不抛） | WRITE_FAILED | 写入失败：… |
| （适配器抛了别的异常） | 任意 | INTERNAL | 内部错误：… |
| CaptureError（sink 写/关失败） | 落盘 | CAPTURE_FAILED（仅快照 error 字段，状态保持 OPEN） | 落盘失败，已自动停止（会话继续）：… |

同步错误（调用即抛，不经监听器）：`ConfigError`（非法编码 / 载荷 > 1 MiB）、
`PortInUseError`（物理端点被占）、`SessionNotFoundError`（未知或已移除）、
`SessionNotOpenError`（非 OPEN 发送）、`CaptureError`（建档失败，且不建会话）、
`RuntimeError`（shutdown 之后 open）、`InvalidTransitionError`（聚合迁移被违反，
属编程错误）。

## 5. 有界处理清单

| 缓冲 / 队列 | 上限 | 超限行为 |
| --- | --- | --- |
| LineFramer 行缓冲 | `max_line_bytes`（默认 4096） | 无行结束符的超长残余强制切成 `DATA`（`truncated=True`），字节不丢、不死循环；带结束符的完整行按行交付，记录含行结束符即线上字节（上限只约束无结束符的尾部） |
| 发送载荷 | 1 MiB / 次 | `send()` 同步抛 `ConfigError` |
| 命令队列 | 无界 | 命令是人机操作速率的小对象，不设界；`shutdown` 带超时 join，线程为 daemon |
| 统计 / 速率 | `RateMeter` 滑窗（默认 1 s） | 窗口外样本懒丢弃，空闲读数归 0 |
| 会话表 / 快照缓存 | 活跃会话数 | CLOSED 快照发布后立即从两个字典移除，不留尸体 |
| 读缓冲 | `transport.read(max_bytes)`（runner 用 64 KiB） | 分块进入 pipeline，不积压 |

## 6. 扩展点：新增一个 Framer

1. 在 `domain/framing.py`（或新领域模块）实现 `Framer` 协议：
   `pending_bytes` 属性、`feed(chunk, timestamp_ns) -> list[FramedRecord]`、
   `flush() -> list[FramedRecord]`、`reset()`。纯对象、无 I/O、无时钟；
   每条 `FramedRecord` 必须带首字节到达时间；`FramedRecord.truncated=True` 标记
   任何主动截断。
2. 在 `domain/stream.py` 的 `FramingMode` 增加一个成员（契约文件，只增不改）。
3. 在 `create_framer(mode)` 工厂注册该模式 → pipeline / runner / 快照自动生效，
   应用层与表示层零改动。
4. 测试要求与 `test_framing.py` 一致：跨块拼接、flush、超长有界、二进制保真。

现有的 `LineFramer`（`\n` / `\r\n` / `\r`，`\r\n` 跨块保持，flush 时孤立 `\r`
视为行结束；**记录的 `data` 含行结束符**，拼接所有记录即还原原始字节流，去掉行尾由 TEXT 显示决定）与 `ChunkFramer`（一块 = 一条 DATA）即按此模型实现，可直接作为模板。
