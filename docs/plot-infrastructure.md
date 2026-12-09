# 绘图基础设施层（infrastructure）技术说明

绘图工具的"搬字节"层：取用串口工具发布的现成适配器，以及共享的文件块读取器。两者都在共享源内核
（[sources.md](sources.md)）里实现一次，本层只保留绘图侧的名字与测试。
本层**不解释字节**——切行、解析、解帧都是处理阶段（domain + application）的事；
这里没有 pyserial、没有 numpy、没有 Qt（`tests/architecture/test_layering.py`：
`test_plot_needs_no_third_party_library_but_qt`、`test_pyserial_lives_only_in_tool_infrastructure_layers`）。

## 1. 适配器清单

| 模块 | 公开名 | 实现的端口 | 职责 |
|---|---|---|---|
| `serial_source.py` | `SerialFacadeSource(serial_api)` | `SerialSourcePort` | 薄包装：实现是串口工具发布的 `egt.tools.serial.application.serial_source.SerialFacadeSource`，这里只补上"绘图"这个工具名 |
| `serial_source.py` | `SerialFacadeSource.subscribe(listener)` 返回的退订函数 | —— | 同时向串口门面退订并关掉适配器的投递开关 |
| `file_source.py` | `FileSource()` | `FileSourcePort` | 薄包装：实现是共享的 `egt.shared.sources.file.FileSource`（文件大小；按 64 KiB 的块产出字节） |

组合根的接线（`src/egt/app/bootstrap.py`）：

```python
plot_api = PlotService(
    serial_source=SerialFacadeSource(serial_api),   # 与串口工具同一个门面对象
    file_source=FileSource(),
    clock=clock,
)
```

## 2. 为什么经串口门面取数

绘图工具不拥有任何串口。三条理由都落在仓库的硬规则上：

* **一个端口只有一个属主。** 打开串口会翻转 DTR / RTS，带自动复位电路的板子（Arduino、ESP32）会被复位；
  两个工具各开一次同一个端口，轻则失败、重则把流拆散。所以"在绘图工具里打开串口"只是调用
  `SerialToolApi.open_session`，由串口服务打开、独占，并在串口工具的会话表里照常出现。
* **只 import 发布语言。** 适配器只 import `egt.tools.serial.application`（`facade` / `dtos` / `ports`）
  与 `egt.tools.serial.domain`（`config` / `errors` / `session` / `stream`），从不进串口工具的
  `infrastructure` / `presentation`（`tests/architecture/test_layering.py::test_context_boundaries` 与
  `test_rule_examples` 里对它的正反例）。
* **行为与串口工具一致。** 绘图工具打开的会话与串口工具自己打开的一样**默认落盘**（`.bin` + `.log`，
  写在 `<workspace>/sessions/serial_<时间戳>/`）——"采样数据一律落盘"是平台公约，不因为是谁发起的打开而例外。
  不想落盘时，可以在串口工具的会话面板里对这个会话取消「落盘」。落盘文件建不出来时串口服务根本不建会话
  （`CaptureError`），这里把它翻译成 `SourceError` 当场抛出，句子说明"会话没有打开"和两条出路
  （`TestOpen::test_the_session_records_to_disk_like_every_serial_session`、
  `TestOpen::test_a_capture_that_cannot_start_means_no_session_and_a_source_error`；真实对象图上的验证在
  `tests/integration/plot/test_plot_wiring.py::TestSerialSource::test_the_session_the_plot_opens_records_to_disk` 与
  `TestSerialSource::test_a_session_that_cannot_record_is_not_opened_at_all`）。

## 3. 映射：串口工具的发布语言 → 绘图的端口

| 串口工具（`egt.tools.serial.application` / `domain`） | 绘图（`egt.tools.plot.application`） | 规则 |
|---|---|---|
| `SerialToolApi.sessions()` → `SessionSnapshot` | `SerialSourcePort.sessions()` → `SourceInfo` | 只列**活着**的会话（`OPENING` / `OPEN`）；`ERROR` / `CLOSING` / `CLOSED` 不提供 |
| `SessionSnapshot.state` | `SourceInfo.is_open` | `OPENING` 与 `OPEN` 为真：正在打开的会话从请求那一刻起就是活的 |
| `SessionSnapshot.error` | `SourceInfo.error` | `OPEN_FAILED` → "串口 X 打开失败：…"；其它 → "数据源不可用：…"。文案由 `application/messages.py` 出 |
| `SessionSnapshot.encoding` / `framing` | `SourceInfo.encoding` / `line_framed` | 编码交给处理阶段的解码器；按行分帧的会话送来整行，`line_framed=True` |
| `SerialToolApi.list_ports()` → `PortInfo` | `SourcePort(device, description)` | 只枚举、不打开任何端口；`PortScanError` → `SourceError` |
| `SerialToolApi.is_endpoint_busy()` | 同名 | 原样转调 |
| `SerialToolApi.open_session(config, capture=True)` | `SerialSourcePort.open(endpoint, baudrate, label)` → 会话 id | 先用 `SerialConfig` 校验（非法波特率、空地址在问串口服务之前就拒绝）；`ConfigError` → `SourceError`"串口地址无效"，`PortInUseError` → `SourceError`"已被另一个会话占用"，`CaptureError` → `SourceError` |
| `SerialToolApi.close_session(id)` | `SerialSourcePort.close(id)` | `SessionNotFoundError` 视为已关：再关一次不改变任何东西 |
| `SessionListener.on_records(session_id, records)` | `RawSourceListener.on_chunks([RawChunk, ...])` | **只转接收方向的数据记录**：`Direction.RX`、`RecordKind` 不是 `NOTICE`、字节非空；每条记录一块 `RawChunk(source_id, timestamp_ns, data)`，字节原样不动 |
| `SessionListener.on_session_changed(snapshot)` | `RawSourceListener.on_source_changed(info)` | 任何状态都转发，由应用层决定怎么处理 |
| `SessionListener.on_stats` | —— | 速率计数对绘图没用，丢弃 |

以上每一条都有测试：`tests/unit/plot/test_serial_source.py`。

## 4. 订阅与线程

`_FacadeListener` 的每个回调都跑在**串口工具某条会话的工作线程**上，就处在那条会话的处理流水线里。
它只做两件事：筛出接收方向的记录并拼成块列表，然后交给绘图的监听器——没有 I/O、没有解析、
**调用监听器时不持有任何锁**（监听器从任何线程回头调适配器都不会死锁，`test_a_listener_may_call_back_into_the_adapter_from_another_thread`）。

绘图的监听器是 `PlotRuntime` 自己，它的 `on_chunks` 只把块放进有界队列（见 [plot-core.md](plot-core.md) §7）。
适配器本身由串口上下文发布（[sources.md](sources.md)），绘图只提供一个带自己工具名的子类。
所以一条会话发给绘图的时间只多了一次筛选加一次入队，会话自己的接收与落盘不被拖慢。

退订关掉"回调已经过了活性检查"的竞争：那一次投递可能照样完成，之后不再有任何投递
（`TestUnsubscribe::test_a_delivery_that_passed_the_check_completes_and_then_nothing_arrives`）。
退订不等正在进行的投递结束：它不持有任何锁，所以从任何线程调它都不会卡住。

## 5. 文件适配器 `FileSource`

* `size(path)`：路径不存在 → "文件不存在：…"；是个目录 → "不是一个文件：…"；其它读不了 → "无法读取文件 …"。
  三种都是 `SourceError`。
* `chunks(path, max_bytes=...)`：按至多 64 KiB 的块产出字节。**首块产出之前**就报出打不开的错误
  （生成器体到开始迭代才运行）；读到的总量一旦会超过上限就抛 `SourceError`，错误里写明文件与上限，
  **超出上限的字节一块也不会产出**；句柄在正常读完、超限退出、调用方中途放弃三种情况下都会关闭
  （`tests/unit/plot/test_file_source.py`）。
* 文件的上限是 32 MiB，由应用层的运行时在打开之前按 `size` 先判一次
  （[plot-core.md](plot-core.md) §11），所以超限的文件根本不会被读。
* 适配器不认识编码：`load_file(path, encoding=…)` 的编码交给处理阶段的解码器（`errors="replace"`，
  解不出的字节变成替换字符而不是抛错）。

## 6. 已知边界

* 绘图工具打开的会话走串口工具的落盘，但**绘图工具自己不落盘**：它保留的行只是显示用的副本（至多 20 万行）
  与用于重建的最近 2 MiB 原始字节。要留档就留着那个会话的 `.log` / `.bin`——之后可以直接把它当文件打开再画一次。
* 适配器对会话 id 不做任何核对：`on_records` 送来的 id 原样转交，由应用层按当前数据源过滤
  （`test_an_unknown_session_id_is_still_forwarded`）。
* 以上只在模拟端点（`sim://sensor`、`sim://binary`、`pair://`）与真实文件上验证过，没有接过真实 USB 转串口设备。
