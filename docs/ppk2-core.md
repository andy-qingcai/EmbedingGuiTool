# PPK2 工具核心：载入 → 处理 → 显示（application 层设计）

> 范围：`src/egt/tools/ppk2/application/`（stats / pipeline / runtime / service / messages）。
> 领域层（协议、换算）见 `domain/`；USB 网关与 npz 落盘见 `infrastructure/`（pyserial 与 numpy
> 只允许出现在那里）。本文描述应用层如何把"字节"一路推到"曲线"，以及线程、状态机与安全守卫。

## 1. 处理阶段数据流

数据严格单向流动，任何一段都不回头引用上一段的对象：

```mermaid
flowchart LR
    A["USB 串口字节<br/>(载入, infrastructure)"] -->|"gateway.read_stream(bytes)"| B
    B["SamplePipeline<br/>(处理, application)"] -->|"解析 4 字节小端字"| C["模 64 计数器<br/>丢样检测"]
    C -->|"缺口 → NaN 占位 + 0 逻辑字节<br/>≤ MAX_GAP_INSERT"| D
    D["SampleConverter<br/>(官方尖峰滤波状态机)"] -->|"ADC → µA"| E
    E["SampleBatch<br/>array('f') 电流 + bytes 逻辑<br/>start_index 严格递增"] --> F
    F["RunningStats<br/>(电量/能量/均值/丢样)"] --> G["PowerStats"]
    E --> H["CaptureWriter.append<br/>(落盘, infrastructure)"]
    E -->|"on_samples"| I["显示 (presentation)<br/>只认 SampleBatch / PowerStats"]
    G -->|"on_stats (~4 Hz)"| I
```

- **载入**（`ProbeGateway.read_stream`）只搬字节，不懂采样语义；
- **处理**（`SamplePipeline`）把字节变成带单位的 `SampleBatch`：解析、丢样占位、µA 换算；
- **显示**只消费 `SampleBatch` 与 `PowerStats` 这类不可变读模型，永远不碰字节与线程。

每次测量新建 `SamplePipeline`（内含全新的 `SampleConverter`）——等价于官方
`AVERAGE_START` 的滤波器复位，**绝不跨测量复用换算器**。

## 2. 线程与属主模型（同串口工具）

```
调用线程(测试/GUI)                ppk2-probe 工作线程(daemon, 唯一属主)
──────────────────                ─────────────────────────────────────
Ppk2Service                       ProbeRunner
  ├ 状态机 + 守卫(同步校验,抛异常)    ├ 独占 ProbeGateway（open/命令/读流）
  ├ 命令入队 ───────────────────►   ├ 独占 CaptureWriter（append/finalize）
  │   queue.Queue                   ├ 独占 SamplePipeline / RunningStats
  ◄── 钩子回调(工作线程上执行) ──    └ 事件循环：非阻塞排空命令 → 读流 →
      on_samples / on_snapshot         处理 → 落盘 → 统计节流
      on_stats
  snapshot() 任意线程可调：小锁内组装，锁内不做 I/O
```

- 命令队列进、监听器回调出；runner 不认识 listener，service 不碰设备对象。
- 服务侧快照只读 runner 的"镜像"（`latest_stats` / `capture_active` /
  `capture_id`），均为单属性赋值（GIL 原子读）。
- 监听器回调一律在**工作线程**；单个监听器异常被隔离，不影响他人。
- `list_devices()` 把 `gateway.discover()` 作为命令派到工作线程并**阻塞调用方**
  （保持网关单属主；调用方应自行放后台线程），超时 10 s 如实报错。**STREAMING 中拒绝**
  （同步抛 `InvalidSessionState`）：发现与读流在同一条线程上串行执行，每探一个候选口读流就要停
  将近一秒，设备缓冲会溢出丢样——为了一份谁也用不上的列表。
- `shutdown()` 幂等，是应用的退出路径（`aboutToQuit`）：入队 close，工作线程执行**关闭流程**——
  有测量在跑就先停止并完结 npz，关网关，最后经 `on_closed` 钩子让服务忘掉会话（保留
  `capture_path` 与 `dut_power_may_persist`）。之后 `connect` 等操作抛 `RuntimeError`。
  等待分两档：没有进行中的采集时最多等 `timeout_s`（默认 3 s）；有采集时额外加
  `finalize_timeout_s`（默认 600 s），因为写 npz 约需**每采集 1 秒 10 ms**（10 分钟采集 ≈ 6 s），
  不能让"退出"把一场长采集拦腰截断。等不到就如实记日志（是哪一种没等到），快照保持真实。

## 3. 状态机

```mermaid
stateDiagram-v2
    [*] --> DISCONNECTED
    DISCONNECTED --> CONNECTING: connect(port)
    CONNECTING --> CONNECTED: open+元数据 OK
    CONNECTING --> ERROR: open 失败
    CONNECTED --> STREAMING: start_measurement()
    STREAMING --> CONNECTED: stop_measurement()
    CONNECTED --> ERROR: 任一设备错误(网关已关)
    STREAMING --> ERROR: 任一设备错误(网关已关)
    ERROR --> DISCONNECTED: disconnect()
    ERROR --> CONNECTING: connect(重试)
    CONNECTED --> DISCONNECTED: disconnect()
    STREAMING --> DISCONNECTED: disconnect() (先停测量并完结落盘)
    STREAMING --> DISCONNECTED: shutdown() (同上, 再关网关)
    CONNECTED --> DISCONNECTED: shutdown() (关网关)
    ERROR --> [*]
    DISCONNECTED --> [*]: shutdown()
```

- 设备配置命令（set_mode / set_source_voltage / set_resistor_range / set_spike_filtering）
  **仅 CONNECTED 允许**：切模式会重启采样流（网关本身就拒绝），锁量程靠重发模式命令，
  改尖峰滤波要重建换算器。参数同步校验后入队串行执行，成功后发快照。
- **`list_devices` 仅非 STREAMING 允许**（原因见 §2）。
- **`set_dut_power` 在 CONNECTED / STREAMING 均可**：抓启动电流的标准做法就是"先开始
  测量，再给 DUT 上电"。（参考实现同样不检查流状态；官方库的 `set_DUT_power` 也没有。）
- **供电状态只陈述已知的事实**。关串口不会切断 PPK2 的输出，设备除"写没出错"之外也不给
  任何应答，所以：
  - 连接在 DUT 带电时结束（断开、设备错误），或一次断电命令未能送达 → 快照带
    `dut_power_may_persist=True`，界面常驻"无法确认被测设备已断电"；
  - 只有一条电源命令**被探针收下**（runner 的 `on_power_command_sent`）才清除它；
  - 排在 disconnect 之前的断电若失败，不会被"已断开"吞掉：以软错误上报
    （"断电命令未能送达…被测设备可能仍带电"），状态仍是用户要的 DISCONNECTED。
- `set_vdd(mv)` 是软件状态（参与换算），CONNECTED / STREAMING 均可，不产生设备命令；
  STREAMING 中修改会即时作用到换算器（S/I 修正项，滤波状态保留）。
- 设备错误（`GatewayError`，任意阶段）→ **ERROR**（runner 关闭网关、中止落盘、线程存活）。
  首个失败生效；`disconnect()` 或重新 `connect()` 可离开 ERROR。

## 4. 硬件安全守卫（必须确认的供电操作）

| 操作 | 守卫 |
| --- | --- |
| `set_dut_power(True)` | 未 `confirmed=True` → 抛 `ConfirmationRequired`（断电 False 无需确认） |
| `set_source_voltage(mv)` 且 DUT 已上电 | 未 `confirmed=True` → 抛 `ConfirmationRequired` |

守卫在**调用线程同步**执行（异常即抛，命令不发往设备）。表示层负责先向用户确认
（对话框应写明端口与目标电压）。设备 RESET（0x20，触发 USB 重枚举）不提供任何入口。

## 5. 错误分类

| 类别 | 来源 | 后果 | 快照体现 |
| --- | --- | --- | --- |
| open 失败 | `gateway.open`（`OPEN_FAILED`） | CONNECTING → ERROR | `error.kind="open_failed"` |
| 读流失败 | `read_stream`（`IO/TIMEOUT`） | STREAMING → ERROR，网关已关 | `error.kind="io"/"timeout"` |
| 设备丢失 | `read_stream`（`DEVICE_LOST`） | 同上 | `error.kind="device_lost"` |
| 命令失败 | set_* / start / stop（各 kind） | → ERROR，网关已关 | 对应 kind |
| 落盘追加失败 | `writer.append`（`CaptureError` 等） | **软错误**：停落盘、abort 中转，测量继续 | `error.kind="capture_failed"`，`capture_active=False` |
| 落盘创建失败 | `repository.start` | 测量**不开始**，保持 CONNECTED | `error.kind="capture_failed"` |
| 落盘完结失败 | `writer.finalize` | 测量照常结束，无 capture_path | `error.kind="capture_failed"` |
| 采集元数据交付失败 | `writer.update_meta`（完结前） | **不完结**：abort 写入器（中转文件保留，样本仍在；原型没有恢复命令），无 capture_path；绝不写出元数据仍是占位值（采样率 0、丢样 0）的 npz | `error.kind="capture_failed"` |
| 状态不符 | service 同步校验 | 抛 `InvalidSessionState` | 无状态变化 |
| 供电守卫 | service 同步校验 | 抛 `ConfirmationRequired` | 无状态变化 |
| 内部异常 | 命令处理兜底 | 线程"泊车"，继续服务命令 | `error.kind="internal"` |

落盘失败**永远不算设备错误**（仿串口工具的 CAPTURE_FAILED 语义）：设备与测量不受影响。

## 6. 有界处理清单（一切随数据增长的缓冲都有上限）

| 缓冲 | 上限 | 说明 |
| --- | --- | --- |
| 解析器残量 | ≤ 3 字节 | 不足 4 字节的跨批残留；停止时一次有限读冲刷，撕碎尾字按设计丢弃 |
| 单缺口 NaN 插入 | `MAX_GAP_INSERT = 1<<16` | 防病态状态（真实单缺口 ≤ 63，封顶永不触发，同 ppk2_mcp） |
| 落盘 | 流式逐批 append+flush | 应用层不缓存整场数据；崩溃至多丢最后一批（由 infrastructure 保证） |
| 统计 | 常量个标量累加器 | O(1) 内存 |
| 事件通道 | 无队列 | 监听器在工作线程上同步回调，不积压 |
| list_devices 交换 | 单槽 + 10 s 超时 | 超时如实抛 `GatewayError(TIMEOUT)`；STREAMING 中根本不执行 |
| shutdown 等待 | `timeout_s` + （有采集时）`finalize_timeout_s` | 见 §2：等不到就记日志，绝不假报成功 |

### 统计口径（与 ppk2_mcp 一致）

* `n_samples` 是**整条样本轴**的长度，**含**代表丢样的 NaN 占位；`duration_s = n_samples / 100000`。
* `missed_ratio = missed_samples / n_samples`。（曾写成 `missed / (n + missed)`，把丢失的样本
  算了两遍：全部丢失只显示 50%。）
* 均值 / 最小 / 最大跳过 NaN 与 Inf。**一个有效样本都没有**时最小 / 最大为 `None`、均值为
  `NaN`（什么都没求和，就没有均值；`0.0` 会被读成"测到了零电流"）；一个样本都还没到时
  各项为 0（"未开始"的初值）。界面在没有有效样本时对这些项一律显示"–"。

## 7. 与 ppk2_mcp 的语义对照

| 语义 | ppk2_mcp | EGT PPK2 | 一致性 |
| --- | --- | --- | --- |
| 采样流 | 4 字节小端连续字，100 kSa/s，无帧结构 | 相同（`SampleStreamParser`） | ✅ |
| 丢样检测 | 模 64 计数器 `counter_gap`，缺口补 NaN、missed 累加 | 相同；额外上限 `MAX_GAP_INSERT`（同值） | ✅ |
| 换算 | 官方尖峰滤波（α=0.18/0.06，窗口 3，range4 前 2 样本继承滚动值），每场新建 | 相同（`SampleConverter`，每测量新实例） | ✅ |
| `duration_s` | `n / 100000.0`（n 含 NaN 占位） | `RunningStats` 同式；npz 元数据由落盘层刷新 | ✅ |
| `sample_rate` | 自首字节起 `n / 单调耗时`，保留 1 位小数 | `RunningStats.measured_rate_hz`，stop 时交付落盘层 | ✅ |
| 丢样占比 | `missed / n`（n 含 NaN 占位） | `PowerStats.missed_ratio` 同式 | ✅（曾不一致，已修正） |
| 无有效样本 | 均值 `NaN`、丢样占比 1.0 | 均值 `NaN`、占比 1.0 | ✅（均值曾为 0.0，已修正） |
| capture_id | `cap_%Y%m%d_%H%M%S_%6hex`（ASCII） | 相同格式 | ✅ |
| npz 格式 | `meta`(JSON) + `current_ua`(f32) + `logic`(u8) | 相同键集，互通互读（见 infrastructure 文档） | ✅ |
| SOURCE 约束 | 未设电压不可开始采集 | 同（`InvalidSessionState`） | ✅ |
| 供电安全 | MCP 用 confirm 参数 | 同思路：`confirmed=True`，界面先向用户确认 | ✅（语义对应） |
| RESET 0x20 | 仅显式工具，默认不用 | 不提供入口 | ✅ |

## 8. 测试地图

| 文件 | 覆盖 |
| --- | --- |
| `tests/unit/ppk2/test_stats.py` | NaN 忽略、电量/能量公式、丢样比例、实测速率、reset |
| `tests/unit/ppk2/test_pipeline.py` | 正常批、跨批残量、缺口补 NaN（gap=63 边界/回绕）、量程切换经滤波、start_index 递增、set_vdd、reset |
| `tests/unit/ppk2/test_service.py` | 连接成败与重试、状态守卫、两条供电守卫、SOURCE 电压约束、开始/停止 meta 逐项断言、落盘失败不影响测量、读失败→ERROR、监听器隔离、disconnect、list_devices 阻塞且在工作线程执行、STREAMING 中拒绝发现、shutdown 从各活动状态收尾（停测量、完结 npz、关网关、忘掉会话、等待长采集写完、等不到时如实记录）、元数据交付失败不完结 |
| `tests/integration/ppk2/test_runtime_pipeline.py` | 已知字节流端到端：监听器电流值 ≡ 直接驱动 `SampleConverter`；批次连续性；落盘与显示所见一致；STREAMING 中 set_vdd 生效 |
| `tests/integration/ppk2/test_gateway_on_mock.py` | 真网关跑在字节级 mock 上：发现、打开、流式、停止、命令驱动设备状态；已连接的端口不被重新探测；测量中 shutdown 仍落出完整 npz |
| `tests/gui/ppk2/test_fake_parity.py` | GUI 替身与真实服务逐格对拍：5 个状态 × 14 种请求，抛同类异常或都不抛 |
| `tests/support/fake_probe.py` | 可脚本化假网关（命令记录、时钟推进、读失败注入）、假落盘（字段校验、失败注入）、录制/故障监听器 |
