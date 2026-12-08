# DDD 战术设计：串口工具领域模型

> 相关：[架构总览](../architecture.md) · [上下文地图](01-context-map.md) · [串口工具核心实现](../serial-core.md) · [ADR-0002](../adr/0002-ingest-process-display-one-way-pipeline.md) · [ADR-0003](../adr/0003-single-owner-worker-thread-per-session.md)

## 1. 统一语言（Ubiquitous Language）

代码、文档、测试、界面文案统一使用下表的词。中英对照，避免"串口/端口/会话/连接"混用。

| 中文 | 英文 / 代码 | 定义 | 不是什么 |
|---|---|---|---|
| 端点 | **Endpoint** / `SerialConfig.endpoint` | 一个可打开的字节来源：设备名（`COM3`、`/dev/cu.usbserial-1`）或 URL（`loop://`、`pair://lab#a`、`sim://sensor`） | 不等于物理串口：虚拟端点也是端点 |
| 串口配置 | **SerialConfig** | 怎么打开一个端点 + 用什么编码解读它；**恒为有效**的值对象 | —— |
| 虚拟端点 | **Virtual endpoint** / `SerialConfig.is_virtual` | URL 形式的端点；可被多个会话同时打开 | 不是"假数据"：它的传输行为是真实的进程内字节流 |
| 会话 | **Session** / `SerialSession`（聚合根） | 一个端点被本工具打开后的完整生命周期与统计 | 不是连接本身（连接是 transport） |
| 会话状态 | **SessionState** | `CLOSED → OPENING → OPEN → CLOSING → CLOSED`，以及 `ERROR` | `ERROR` 不是终态：会话仍被列出，直到被关闭 |
| 传输 | **Transport** | 把字节搬进搬出端点的端口（载入阶段） | 不解释字节 |
| 载入块 | **DataChunk** | 一次读到的原始字节 + 方向 + 首字节到达时间 | 还不是"一行"或"一帧" |
| 分帧 | **Framing** / `Framer` | 把字节流切成记录的规则：`CHUNK`（按块）/ `LINE`（按行） | 不是显示格式 |
| 记录 | **StreamRecord** | 处理阶段的产物：与显示无关的一个数据单元（字节 + 解码文本 + 序号 + 时间） | 不是字符串：显示格式化是显示段的事 |
| 通知 | **NOTICE** / `RecordKind.NOTICE` | 工具自己产生的记录（已打开、失败、落盘开始…），`data` 为空 | 不是设备发来的数据 |
| 解码 | **Decode** / `safe_decode` | 字节 → 文本；不可解码的字节变成 U+FFFD，永不抛错 | —— |
| 落盘 | **Capture** | 把原始字节（无损 `.bin`）与记录（可读 `.log`）写到磁盘 | 不是显示缓冲的导出 |
| 快照 | **Snapshot** / `SessionSnapshot` | 会话在某一时刻的不可变视图，可从任意线程读取 | 不是会话对象本身 |
| 门面 | **Facade** / `SerialToolApi` | 显示层唯一允许对话的应用服务接口 | 不是具体实现类 |
| 监听器 | **Listener** / `SessionListener` | 在工作线程上接收会话事件的观察者 | 不允许碰控件 |
| 桥接 | **Bridge** / `SessionBridge` | 把工作线程的事件搬到 GUI 线程的表示层组件 | 不是业务逻辑 |
| 显示模式 | **DisplayMode** | `TEXT` / `HEX` / `MIXED`，只影响格式化器 | 不影响处理与落盘 |
| 工作区 | **Workspace** | 本次运行的数据落盘根目录（`<workspace>/sessions/`） | 不是用户配置目录 |

## 2. 值对象

| 值对象 | 不变量 | 关键行为 |
|---|---|---|
| `SerialConfig` | 端点非空；波特率 1..20M；数据位 5–8；校验/流控为合法枚举；停止位 1/1.5/2；编码是已知 codec；超时为正 | 构造即校验与归一化；`describe()` → `115200 8N1`；`endpoint_key` 用于"一个端点一个会话"判重 |
| `DataChunk` | `data` 是不可变 `bytes` | `length` |
| `StreamRecord` | `seq` 会话内严格递增；`kind=NOTICE` 时 `data` 为空 | `length` |
| `SessionStatsSnapshot` | 全部计数非负 | `with_rates()` 派生新快照 |

## 3. 聚合根：`SerialSession`

**一致性边界**：一个会话的状态与统计必须一起变化，且只能被它的**工作线程**修改（唯一属主，见 ADR-0003）。

```mermaid
stateDiagram-v2
    [*] --> OPENING: open_session()
    OPENING --> OPEN: transport.open() 成功
    OPENING --> ERROR: 打开失败 (OPEN_FAILED)
    OPEN --> ERROR: 读失败 / 写失败 / 设备丢失
    OPENING --> CLOSING: close_session()
    OPEN --> CLOSING: close_session()
    ERROR --> CLOSING: close_session()
    CLOSING --> CLOSED: transport 已关闭
    CLOSED --> [*]: 发出终态快照后从会话表移除
```

### 不变式

| 编号 | 不变式 | 由谁保证 | 在哪验证 |
|---|---|---|---|
| I1 | 非虚拟端点同一时刻最多被一个会话占用 | `SerialSessionService.open_session` | `test_session_service.py`（`PortInUseError`） |
| I2 | 只有 `OPEN` 状态可以发送 | `send()` 前置条件 → `SessionNotOpenError` | 同上 |
| I3 | 状态迁移只允许图中画出的边 | `SerialSession.mark_*` → `InvalidTransitionError` | `test_session.py` |
| I4 | `ERROR` 状态下 transport 一定是关闭的 | 运行时在标记错误前先关闭 | `test_session_service.py` |
| I5 | 同一会话的 `seq` 严格递增且无重复 | `StreamPipeline` 单线程分配 | `test_pipeline.py` |
| I6 | 一个会话的记录按流顺序到达监听器 | 单工作线程串行发出 | `test_runtime_pipeline.py` |
| I7 | 落盘失败不改变会话状态 | 运行时单独处理 `CaptureError` | `test_session_service.py` |
| I8 | 每个监听器异常不影响会话与其它监听器 | 服务的分发逻辑 | 同上 |
| I9 | 关闭后的终态快照（`CLOSED`）一定会被发布 | 运行时 `finally` 路径 | 同上 |
| I10 | 同一会话 RX 记录的 `data` 按序拼接 == 收到的字节流（HEX 视图能显示的字节数 == `stats.rx_bytes`） | 分帧器只切不丢；关闭/空闲时排空残余 | `test_framing.py`（守恒）、`test_runtime_pipeline.py` |

## 4. 领域服务（纯函数式对象）

| 服务 | 职责 | 时间从哪来 |
|---|---|---|
| `ChunkFramer` / `LineFramer` | 把 `DataChunk` 切成记录；`LineFramer` 缓存跨块的半行，记录即线上字节（含行结束符），超长行强制切出（有界，`truncated=True`） | 时间戳来自块 |
| `RateMeter` | 滑动窗口字节速率；空闲超过窗口后归零 | 注入的单调时间 |
| `encode_text` / `LineEnding` | 发送文本 → 字节（追加行结束符）；不可编码字符替换为 `?` | —— |
| `parse_hex` / `format_hex` / `safe_decode`（共享内核） | 十六进制文本 ↔ 字节；永不失败的解码 | —— |

## 5. 用例（应用层）

门面 `SerialToolApi` 的每个方法都是一条用例。"同步/异步"指结果如何到达调用方。

| 用例 | 前置条件 | 后置条件 | 同步失败（抛出） | 异步失败（事件） |
|---|---|---|---|---|
| `list_ports()` | —— | 返回端点列表 | `PortScanError` | —— |
| `open_session(config, capture=)` | 配置合法；端点未被占用 | 会话 `OPENING`，返回 id；之后经事件到达 `OPEN` 或 `ERROR` | `ConfigError`、`PortInUseError`、`CaptureError`（此时**不创建会话**） | 打开失败 → `ERROR` + NOTICE |
| `send(session_id, payload)` | 会话存在且 `OPEN`；载荷 ≤ 1 MiB | 字节入命令队列；稍后写出并产生 TX 记录 | `SessionNotFoundError`、`SessionNotOpenError`、`ConfigError` | 写失败 → `ERROR` + NOTICE；轮到它时会话已离开 `OPEN` → 不写出 + NOTICE「发送已取消：N 字节未写出」 |
| `close_session(id)` / `close_all()` | 会话存在 | `CLOSING` → `CLOSED` → 从会话表移除 | `SessionNotFoundError` | —— |
| `set_framing(id, mode)` | 会话存在 | 切换前先冲刷旧分帧器的残余；发布新快照 + NOTICE | `SessionNotFoundError` | —— |
| `set_encoding(id, encoding)` | 会话存在；编码已知 | 后续记录按新编码解码；发布新快照 | `SessionNotFoundError`、`ConfigError` | —— |
| `set_capture(id, enabled)` | 会话存在 | 开启：文件已创建，返回 `CaptureInfo`；关闭：文件被关闭 | `CaptureError`、`SessionNotFoundError` | 写失败 → 停止落盘 + `CAPTURE_FAILED` + NOTICE |
| `sessions()` / `session(id)` | —— | 返回不可变快照 | —— | —— |
| `subscribe(listener)` | —— | 之后的事件送达该监听器；返回退订函数 | —— | —— |
| `shutdown(timeout_s)` | —— | 所有会话 `CLOSED`，工作线程已 join；幂等 | —— | —— |

## 6. 处理流水线

```
DataChunk(RX) ──► Framer ──► [data, timestamp] ──┐
                                                ├─► 分配 seq ─► safe_decode ─► StreamRecord ─┬─► sink.write_record（若落盘开启）
DataChunk(TX) ──► 原样一条 DATA 记录 ───────────┘                                           ├─► 监听器.on_records
DataChunk(任意) ──────────────────────────────────────────────────────────────────────────┴─► sink.write_chunk（若落盘开启）
                                                                                                    └─► 统计更新
```

- **首字节时间戳**：由多个块拼成的一行，时间取第一个字节的到达时间。
- **记录即线上字节**：`LINE` 记录的 `data` 含行结束符（`\n` / `\r\n` / `\r`）。分帧器只切不丢——
  丢掉行尾会让 HEX 视图与字节统计对不上，也看不出对端发的是 `0A`、`0D 0A` 还是 `0D`。
  去掉行尾是 TEXT 视图（一行一条）的渲染决定，不是处理阶段的事。
- **强制切分必须可见**：超长行被切出的 `DATA` 记录带 `truncated=True`，三种显示模式都会标注
  “（超长行，已强制切分）”。
- **空闲刷新**：行分帧下，距上次到达超过 `idle_flush_s` 且有残余时，把残余作为一条 `DATA` 记录吐出
  （让没有换行的提示符也能及时显示）。

## 7. 错误分类

| 领域/应用层 `SessionErrorKind` | 来源 `TransportErrorKind` | 会话结果 |
|---|---|---|
| `OPEN_FAILED` | `OPEN_FAILED` / `UNSUPPORTED` | `OPENING → ERROR` |
| `READ_FAILED` | `READ_FAILED` | `OPEN → ERROR` |
| `DEVICE_LOST` | `DEVICE_LOST` | `OPEN → ERROR` |
| `WRITE_FAILED` | `WRITE_FAILED` / `TIMEOUT` | `OPEN → ERROR` |
| `CAPTURE_FAILED` | 落盘 `CaptureError` | **状态不变**，仅停止落盘 |
| `INTERNAL` | 未预期异常 | 当前状态 → `ERROR` |

读超时（`read()` 返回 `b""`）**不属于任何错误**。
