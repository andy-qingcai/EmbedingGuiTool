# 串口工具基础设施层（`egt.tools.serial.infrastructure`）

本层是串口工具所有"向外"的适配器：pyserial 传输、端口枚举、进程内虚拟端点、
落盘捕获。**全仓库只有这一层允许 import pyserial 或写文件**。向上只依赖契约
（`application/ports.py`、`application/dtos.py`）、领域（`domain/`）与共享内核
（`egt.shared`）；不 import `session_service` / `runtime` / `pipeline` / 表示层。

数据单向流：`DataChunk`（载入产物）→ `StreamRecord`（处理产物）→ `str`（显示产物）。
本层只产出 `bytes`（transport.read）与消费 `DataChunk`/`StreamRecord`（capture）。

## 适配器清单

| 模块 | 公开名 | 实现端口 | 说明 |
| --- | --- | --- | --- |
| `pyserial_transport.py` | `PySerialTransport(opener, endpoint, *, write_timeout=5.0)` | `Transport` | `opener` 是零参构造函数（可注入假 serial），`open()` 才真正调用 |
| | `PySerialTransportFactory()` | `TransportFactory` | 设备名 + pyserial URL（运行时探测 scheme 集合） |
| | `to_pyserial_kwargs(config) -> dict` | — | 纯函数：域配置 → pyserial 关键字参数 |
| `port_scanner.py` | `PySerialPortScanner(enumerate_fn=None)` | `PortScanner` | 包装 `serial.tools.list_ports.comports()`；`enumerate_fn` 可注入便于单测 |
| | `to_port_info(info) -> PortInfo` | — | 纯映射函数 |
| `virtual.py` | `PairTransportFactory(registry=None)` | `TransportFactory` | `pair://` 进程内串口对（见下表） |
| | `SimTransportFactory(clock=None)` | `TransportFactory` | `sim://` 模拟设备；注入 `ManualClock` 即确定性 |
| | `SimPortScanner()` / `SIM_PORTS` | `PortScanner` / tuple | 三个 `kind=VIRTUAL` 的 PortInfo（`EGT_MOCK=1` 时由组合根并入端口列表） |
| | `CompositeTransportFactory(factories)` | `TransportFactory` | 按顺序取第一个 `supports()`；全不匹配 → `TransportError(UNSUPPORTED)` |
| `binlog.py` | `read_binlog(path, *, strict=False) -> BinlogReader` | — | 无损日志读取器；`reader.truncated` 查询截断 |
| | `append_entry / write_header / BinlogEntry / DIR_RX / DIR_TX` | — | 格式原语 |
| `capture_store.py` | `FileCaptureStore(base_dir, clock=None)` | `CaptureStore` | 每次运行一个 run 目录，首次 `create` 惰性创建 |
| | `FileCaptureSink`（`create()` 返回） | `CaptureSink` | `.bin` 无损 + `.log` 可读，双文件 |
| `pty_pair.py`（POSIX） | `open_pty_pair(pair_id=None) -> PtyPair` | — | 建一对 PTY；从端是普通设备名 |
| | `PtyMasterTransportFactory()` | `TransportFactory` | `pty-master://<id>` 一端；非 POSIX `supports()` 恒 False |

组合根的典型接线（供参考，不在本层）：
`CompositeTransportFactory([PairTransportFactory(), SimTransportFactory(), PySerialTransportFactory()])`。
注意 `PairTransportFactory` 的注册表在工厂实例内——整个应用应共用一个实例，
否则串口对的两半必须经同一个工厂创建。

## 错误分类表（显式 kind，"读超时 ≠ 断连"）

所有 `serial.SerialException` / `OSError` 都被包装为
`TransportError(kind, 中文可读信息, cause)`，分类规则如下：

| 阶段 | 异常特征 | kind |
| --- | --- | --- |
| open | 任何失败（EBUSY / EACCES / ENOENT / 端口已打开 / ValueError 等） | `OPEN_FAILED` |
| read | 消息含 `device disconnected` 或 `multiple access`（异常链上任意一层） | `DEVICE_LOST` |
| read | errno（链上 OSError 或消息里 `[Errno N]`）∈ {ENODEV, ENXIO, EIO} | `DEVICE_LOST` |
| read | 其余 | `READ_FAILED` |
| 任意 | `SerialTimeoutException`（写阻塞超时） | `TIMEOUT` |
| write | 其余 | `WRITE_FAILED` |
| — | 工厂不支持的端点/配置 | `UNSUPPORTED` |

补充约定：

* `read()` 返回 `b""` = 有界轮询内没等到数据，**不是错误也不是流结束**。
* 对未打开的 transport 调 read/write → `READ_FAILED` / `WRITE_FAILED`。
* `close()` 幂等；关闭已失效设备失败只记 warning 日志（如实记录），不抛出。
* 写路径每次写之前重新断言 `write_timeout`（来自 config，默认 5 s），绝不无限阻塞。
* PTY master 特有：读到 EOF（对端全部关闭）→ `DEVICE_LOST`；写超时 → `TIMEOUT`。
* 端口枚举任何失败 → `PortScanError`（空结果不是错误）；捕获任何 I/O 失败 → `CaptureError`（不吞）。

## 虚拟端点一览

| 端点 | 行为 | 缓冲上限 |
| --- | --- | --- |
| `loop://` | pyserial 自带回环：写什么读什么（`PySerialTransportFactory` 透传） | — |
| `pair://<名字>#a` / `#b` | 进程内串口对：A 写 B 读、B 写 A 读，**不回显**。同一端点同一侧重复打开 → `OPEN_FAILED`；两侧都关闭后注册表清理，同名可重新打开。`read()` 用 `Condition` 等待，超时返回 `b""`；对端关闭后先排空缓冲再报 `READ_FAILED`。名字与侧大小写不敏感 | 每方向 1 MiB |
| `sim://sensor` | 每 200 ms 一行 `T=25.3,H=61.2,N=<序号>\n`（序号从 1 递增）；收到以 `\n` 结尾的整行回 `ACK <原行>\n`（半行先攒着） | 1 MiB |
| `sim://echo` | 打开即发 `EGT simulated echo device ready\r\n`，之后写入原样回显（二进制安全） | 1 MiB |
| `sim://binary` | 每 300 ms 一帧（见下） | 1 MiB |
| `sim://matrix` | 每 100 ms 一帧 24 行 × 32 列的矩阵（见下；热图演示与集成测试用） | 1 MiB |
| `pty-master://<id>` | PTY 主端；从端设备名可被任何串口工具（含外部程序）打开 | 内核缓冲 |

溢出语义（pair 与 sim 一致）：超限**丢最旧字节**，`transport.overflow_bytes` 累计
丢弃数，且每端只发**一次** warning 日志（后续溢出静默计数）。单次写入超过上限时
保留最新 1 MiB。

模拟设备**没有后台线程**：数据在 `read()` 内按注入 Clock（默认 `SystemClock`）
惰性生成"到期"的输出；测试注入 `ManualClock`（`advance()` 推时钟）即可确定性
驱动，真实阻塞只发生在有界 read 超时本身（几十毫秒以内）。

`sim://binary` 帧格式：`AA 55 | len u8 (=8) | seq u8 | 8 字节递增 payload | XOR u8`。
第 i 字节 payload = `(seq + i) & 0xFF`；XOR 是 `AA 55` 之后所有字节的异或
（len、seq、payload 一起算）。seq 从 0 开始每帧 +1（模 256）。

`sim://matrix` 帧格式：`AA 55 | seq u8 | 24 × 32 字节（行优先的 uint8）| XOR u8`，共
772 字节。画面是冷背景（18）上一个沿利萨茹轨迹移动的热点，左下与右下各有一块固定暖斑；
**确定性**（无随机数），第 n 帧的画面对每次运行都一样，用于热图演示与集成测试。XOR 的
算法与 `sim://binary` 相同（`AA 55` 之后所有字节的异或）。

## binlog 落盘格式（`.bin`，无损）

所有整数大端。

| 偏移 | 大小 | 字段 | 说明 |
| --- | --- | --- | --- |
| 0 | 4 | 魔数 `b"EGTS"` | |
| 4 | 1 | version（当前 1） | 读端校验，不符 → `CaptureError` |
| 5 | 1 | flags（0，保留） | 读端忽略 |
| 6 | 2 | 保留（0） | 读端忽略 |
| — | — | **以下每条记录重复** | |
| +0 | 1 | 方向 | `0=RX`，`1=TX`；其他值 = 损坏 → `CaptureError` |
| +1 | 8 | timestamp_ns（u64） | 首字节到达的墙上时钟 |
| +9 | 4 | length（u32） | 后随载荷字节数 |
| +13 | length | payload | 原始字节 |

截断语义（写进程崩溃）：`read_binlog` 先**产出所有完整记录**，遇到残缺尾部时
停止并把 `reader.truncated` 置 `True`（`strict=True` 则在截断点抛
`CaptureError`）。文件头残缺/魔数/版本错误属于损坏而非截断，**一律**在构造
`BinlogReader` 时抛 `CaptureError`。

## 文本日志（`.log`）与目录约定

一行一条记录，格式 `[YYYY-mm-dd HH:MM:SS.mmm] RX <文本>`；NOTICE 记录用方向
`SYS`。记录文本中的 CR/LF 转义为字面 `\r` / `\n`，保证一条记录恰好一行。
编码 UTF-8。

目录约定（共享内核 `egt.shared.paths.run_sessions_dir`）：
`<base_dir>/serial_<YYYYmmdd_HHMMSS>/`，其中 `base_dir` 即
`<workspace>/sessions`。run 目录在首次 `create()` 时惰性创建，同一 Store 之后的
所有捕获复用同一 run 目录。文件名 `{标签安全化}_{session_id 前 8 字}.bin|.log`，
标签保留 `\w`（含中文）、`.`、`-`，其余替换为 `_`，截断到 40 字符，空则用
`capture`；重名自动加 `_1`、`_2` 后缀，**绝不覆盖已有文件**。

落盘时机：每条 `write_chunk` / `write_record` 写完立即 `flush()`——崩溃最多丢
正在写的那一条，之前的全部在磁盘上。所有 I/O 失败 → `CaptureError`；`close()`
幂等；关闭后再写/刷新 → `CaptureError`（绝不假成功）。`CaptureInfo.bytes_written`
实时统计已写入 `.bin` 的**原始数据净荷字节数**（不含 8 字节文件头与每条 13 字节
帧头，因此与会话统计的收发字节数一致；文件实际大小 = 净荷 + 头部开销）。

## mock 模式（EGT_MOCK=1）

`EGT_MOCK=1` 时组合根应把 `SimPortScanner` 并入端口枚举、把
`SimTransportFactory` 并入传输工厂（本层只提供零件）。三个 `sim://` 端点的
`PortInfo` 即 `SIM_PORTS`（`kind=VIRTUAL`），无需硬件即可完整演示 RX/TX、文本 /
HEX / 混合显示与落盘捕获。

## 已知怪癖（NOTES）

* **macOS 端口名**：`comports()` 常返回 `/dev/cu.debug-console`、
  `/dev/cu.Bluetooth-Incoming-Port` 等系统端口，`description`/`hwid` 是字符串
  `"n/a"`、vid/pid 为 None；`ListPortInfo` 默认 description/hwid 就是 `"n/a"`。
  打开 `cu.`（callout）设备；`tty.` 同一设备但打开语义不同，优先用 `cu.`。
* **DTR/RTS 复位**：pyserial 打开端口时默认拉高 DTR/RTS，会复位部分开发板
  （如某些 Arduino 的 auto-reset）。MVP 不提供手动 DTR/RTS 控制（属需用户显式
  确认的操作）；`probe_device.py --port` 只做打开/可选发送/短读，不额外碰它们。
* **pyserial 断连表现**：设备拔出时 `read()` 抛
  `SerialException("device reports readiness to read but returned no data
  (device disconnected or multiple access on port?)")`——靠消息分类，不靠 errno。
  打开失败时原始 `OSError`（含 errno）挂在 `__cause__` 上，消息里也带 `[Errno N]`。
* **不要用 `cancel_read()`**：端口契约是短超时轮询，pyserial 3.5 的
  `cancel_read()` 跨线程访问 transport，POSIX/Win32 行为不一致，一律不用。
* **pyserial 3.5 没有 `PortAlreadyOpenError`**（任务书提到过，实测不存在）；
  相关的只有 `PortNotOpenError`（`__init__` 不收参数）。
* **pyserial URL scheme**：内置 handler 在 `serial.urlhandler`，实测可解析的
  scheme 有 `loop`、`socket`、`rfc2217`、`spy`、`alt`、`hwgrep`、`cp2110`。
  工厂在运行时用 `serial_for_url(<scheme>://probe, do_not_open=True)` 探测并缓存，
  不写死名单（`hwgrep` 解析 handler 成功但拒绝探测端点，按"支持"处理）。
* **Windows/Linux 差异点**：设备名 `COM3` 无 scheme 与 `/dev/ttyUSB0` 同走
  设备名路径；Windows 上 `endpoint_key` 经 `os.path.normcase`（`SerialConfig`
  负责），`pair://`/`sim://` 名字跨平台一致；PTY 仅 POSIX（`PTY_AVAILABLE`），
  非 POSIX `supports()` 返回 False、`create()` 抛 `UNSUPPORTED`；Linux 上 master
  在无对端打开时 `os.read` 抛 `OSError(EIO)`，macOS 上则可读到 EOF（`b""`），
  两者都归类 `DEVICE_LOST`。
* **PTY 设计**：`open_pty_pair` 故意保留一个从端 fd，避免主端在外部程序打开
  从端节点之前就看到 hangup；关闭 master transport（或 `close_pty_pair`）会拆掉
  整对（从端随后按"设备丢失"失败，语义诚实）。
