# PPK2 基础设施层（infrastructure）技术说明

PPK2 工具的"搬字节与写文件"层：USB CDC 网关、字节级模拟设备、npz 采集落盘。
移植自已真机验证的 `ppk2_mcp` 项目（协议证据见其 `docs/NOTES.md`），本层**不解释采样字**——
解码与换算（ingest → process）属于应用层；pyserial 与 numpy 只在工具的 infrastructure 层出现
（`tests/architecture/test_layering.py` 对两者各有一条专属规则与一个具名守卫测试）。

## 1. 适配器清单

| 模块 | 公开名 | 实现的端口 | 职责 |
|---|---|---|---|
| `pyserial_ports.py` | `PySerialPortFactory`（可调用对象 `(port, timeout) -> SerialBytePort`） | `SerialPortFactory` | 打开 CDC 口（固定 9600，CDC 忽略波特率）；pyserial 异常 → `GatewayError` |
| `pyserial_ports.py` | `candidate_ports()` / `other_usb_serial_ports()` / `PySerialPortFactory` / `classify_serial_error()` | `SerialPortFactory` | 候选口枚举**按 USB 描述符识别**：产品名/描述含 `PPK2`、厂商字符串含 `Nordic`、或 `vid == 0x1915`（Nordic）；其余 USB 串口只由 `other_usb_serial_ports()` 列出供手动选择，**扫描绝不打开** |
| `gateway.py` | `Ppk2Gateway(factory, *, port_timeout=0.2, candidates=None, clock=None, metadata_timeout=3.0, probe_budget=0.6)` | `ProbeGateway` | 发现/连接/命令/采样流；同一份代码跑真机（`PySerialPortFactory`）或 mock（`MockPortFactory`） |
| `mock_device.py` | `MockSerialPort(name, *, silent=False, waveform=None, gap_every=0, dirty_prefix=b"", metadata=None, clock=None, timeout=0.2, max_pending_bytes=4MiB)` | `SerialBytePort` | 字节级模拟设备（无后台线程，见 §4） |
| `mock_device.py` | `MockPortFactory` / `MockPortFactory.default_pair()` / `mock_candidate_ports()` | `SerialPortFactory` | 按口名返回 mock；`MOCK-PPK2-A`（应答）+ `MOCK-PPK2-B`（静默） |
| `npz_capture.py` | `NpzCaptureRepository(base_dir, clock=None)` / `NpzCaptureWriter` / `read_capture(path)` | `CaptureRepository` / `CaptureWriter` | spool 中转 + npz 终稿（numpy 只在这里） |

组合根（无硬件 / `EGT_MOCK=1`）接线方式：

```python
Ppk2Gateway(factory=MockPortFactory.default_pair(), candidates=mock_candidate_ports)
```

### 候选口规则（为什么比参考实现更窄）

参考实现 `ppk2_mcp` 接受任何名字含 `usbmodem`/`usbserial` 的端口。工作台里不行：

* 发现流程会对**每个候选口** `open` 并写入 `0x19`；`open` 会翻转 DTR，
  而 Arduino/ESP32 这类板子的自动复位电路正好挂在 DTR/RTS 上——扫一次 PPK2，
  隔壁的目标板就重启了。
* 工作台天然接着别的设备（串口工具可能正开着它们）。

所以只有"自我声明为 Nordic 设备"的端口才会被探测，三条判据任一命中即可：

| 判据 | 来源 | 覆盖 |
| --- | --- | --- |
| 产品名/描述含 `PPK2` | `info.product` / `info.description` | Windows 友好名 |
| 厂商字符串含 `Nordic` | `info.manufacturer` | macOS/Linux 的 USB Vendor Name |
| `vid == 0x1915` | `info.vid`（IOKit `idVendor` / sysfs / Windows 硬件 ID） | 三平台的数值字段，与口名无关 |

**这条规则认的是"Nordic 设备"，不是"PPK2"。** 后两条判据对 Nordic 自家的开发板同样成立
（nRF52 / nRF53 DK、Dongle 等同属 `vid == 0x1915`），它们的虚拟串口也在候选口之内：用户点
「刷新」时，这些端口同样会被打开一次——翻转 DTR、清输入缓冲、收到一个 `0x19` 字节（若该口是
直通目标板的 VCOM，这个字节会进入目标固件的串口接收）。没有收得更窄（例如再加 PID）是因为
本仓库没有真机，无法核实 PPK2 在各平台的产品字符串与 PID：判据写窄了设备会找不到，而"多探
一个 Nordic 口"是可见、有限、不改任何配置的副作用。**真机验证之后应收窄这条规则。**

跨平台靠的是**描述符字段**而不是口名：Linux 上 PPK2 是 `/dev/ttyACM*`，名字里
没有 `usbmodem`，按名字的规则本来就漏。无 USB 描述符的系统口
（`/dev/cu.debug-console`、蓝牙）`vid` 为空，两条列表都不进。

识别不出的 PPK2（**尚未在真机上验证三条判据是否全部命中**）：`other_usb_serial_ports()`
把它列出来，由用户手动指定端口连接——打开用户亲手选的端口即为同意。


## 2. 发现与连接流程

1. **发现 `discover()`**：逐候选口以 0.3 s 读超时打开 → 清输入缓冲 → 写 `0x19`（GET_METADATA）
   → 0.6 s 预算内读到含 `END` 的 ASCII 即命令口。打不开 / 静默的口跳过并记日志
   （真机两个 usbmodem 口只有一个应答，跳过静默口是正常路径）。候选口提供器本身抛错 →
   `GatewayError(IO)`。**当前会话已连接的端口不探测**，直接列入结果：探测 = 打开 + 清缓冲 +
   写命令，对一条开着的会话做这些，等于往采样流里塞命令；允许二次打开的平台会把流搞乱，
   不允许的平台（以及本仓库的 mock：两次"打开"拿到的是同一个端口对象）则直接把会话拆掉。
   应用层另有一道闸：测量进行中根本不执行发现（见 [ppk2-core.md](ppk2-core.md) §2）。
2. **连接 `open(port)`**：以 `port_timeout` 打开 → 清缓冲 → 写 `0x19` → 限时
   `metadata_timeout`（默认 3 s）累积读到 `END` → `parse_metadata` 产出
   `DeviceIdentity` + `CalibrationTable`。打开失败 → `OPEN_FAILED`；元数据等不到 `END`
   （截断/静默）→ `TIMEOUT`；半开的口保证被关闭，不泄漏。
3. **命令**：`set_mode / set_source_voltage / set_dut_power / set_resistor_range /
   set_spike_filtering`，帧编码全部来自 `domain/protocol.py` 的 `cmd_*`。
   `set_resistor_range(None)` 恢复自动量程：固件没有"恢复自动"命令，按官方做法**重切当前模式**
   （`0x11 + 当前模式`）；当前模式未知（未 set_mode）→ `InvalidSessionState`。
   采样进行中切换模式 → `InvalidSessionState`（先 stop_stream）。
4. **采样流**：`start_stream()` 清输入缓冲后发 `0x06`；`read_stream(max_bytes, timeout)` 在
   deadline 内累积至多 `max_bytes`，超时返回 `b""`（有界轮询，不是错误）；`stop_stream()` 发
   `0x07` 后排空 ≤0.2 s 的在途字节。
5. **关闭 `close()`**：如流式中先尽力 stop，再关口并清状态；**从不发 `0x20` RESET**（见 §6）。
   未连接调用任何命令 → `InvalidSessionState`（领域语言的"状态机误用"错误）。

## 3. 错误分类表

所有失败都是 `GatewayError(kind, 中文信息, cause)`；分类依据 errno（异常链与 `[Errno N]` 文本）加
pyserial 断连文案（"device disconnected" / "multiple access"）：

| kind | 触发 |
|---|---|
| `OPEN_FAILED` | 打开失败：EBUSY（被占用）、EACCES（权限）、ENOENT（不存在）、端口值非法；元数据读到了应答内容但连接阶段失败亦归此 |
| `TIMEOUT` | 有界等待放弃：元数据始终没有 `END`（截断/静默口） |
| `DEVICE_LOST` | ENODEV / ENXIO / EIO，或 pyserial "device disconnected / multiple access" 文案 |
| `IO` | 其余读写失败（无 errno 的 OSError 等） |

`CaptureError`（无 kind）覆盖采集全过程：非法 id、重名拒绝、spool 损坏、npz 写出失败、
已完结/已放弃后再 append/finalize。

## 4. mock 设备（无硬件后端）

行为对齐 `ppk2_mcp` 真机验证过的字节协议：

* `0x19` → 元数据 ASCII（默认真机样本风格、`Calibrated: 0`、`HW: 45299`、`VDD: 5000`、`mode: 1`，
  可注入）；`0x06/0x07` → 启停合成样本流；`0x11/0x0D/0x0C/0x12/0x15/0x16` 修改
  `MockDeviceState`（mode / vdd_mv / dut_power / resistor_range / spike_filtering / streaming）。
  所有写入帧原样记录在 `mock.written`（测试据此断言"从未发 RESET"）。
* **样本流无后台线程**：`read()`/`in_waiting` 内按"自 `0x06` 起经过时间 × 100 kSa/s"惰性生成到
  应到的位置。注入 `ManualClock` 时测试可确定性推进（advance 0.1 s → 恰好 10000 样本）；
  真实时钟下按 100 kSa/s 实时流动（400 kB/s）。样本字 = 4 字节小端
  （ADC14 / 量程 / 模 64 计数器 / 8 路逻辑）。
* 默认波形 `default_waveform`：9 µA 基线（量程 0），每 1000 样本第 250–349 个为 500 µA ×100 脉冲
  （量程 1）；逻辑口 0 方波（周期 32 样本）。ADC 值经默认校准反推
  （`adc_field_for` ≈ `I·R[range]/(4·ADC_MULTIPLIER)`），用 `SampleConverter` 换算可还原
  ≈9 µA / ≈500 µA。锁定量程（`0x12`）后波形按锁定档合成。
* 故障注入：`gap_every=N`（每 N 样本计数器多跳 1 → 消费端按 mod-64 检出丢样）、
  `dirty_prefix`（脏字节前缀）、`silent=True`（对一切命令无应答，模拟第二个 usbmodem 口）。
* 有界缓冲显式标记：`max_pending_bytes`（默认 4 MiB ≈ 4 s 流）——缓冲满时生成暂停、读走后
  追平，不静默丢数据；`reset_input_buffer` 期间设备侧快进到当前时刻（旧样本不会"重发"）。
* 工厂 `MockPortFactory`：未知口名抛 `FileNotFoundError(ENOENT)` → 网关归类 `OPEN_FAILED`；
  每次调用先 `reopen()`（模拟 pyserial"构造即打开"，支持关后重连）。

## 5. 落盘格式与 ppk2_mcp 互通

运行目录：`<workspace>/sessions/ppk2_<YYYYmmdd_HHMMSS>/`
（`run_sessions_dir(base_dir.parent, "ppk2")`，`base_dir` = `<workspace>/sessions`，与串口工具同约定）。

**spool 中转** `<capture_id>.ppk2spool`（每批写完即 flush，崩溃最多丢最后一批）：

| 偏移 | 大小 | 字段 | dtype |
|---|---|---|---|
| 0 | 4 | current_ua | little-endian float32（NaN = 丢样） |
| 4 | 1 | logic | uint8（bit0 = 逻辑口 0） |

记录定长 5 字节、逐样本连续拼接；文件大小非 5 的倍数即损坏（`finalize` 报
`CaptureError` 并**保留 spool**）。

**npz 终稿** `<capture_id>.npz` —— 与 `ppk2_mcp` **键与 dtype 完全一致**（其离线分析工具
可直接读本工具的采集，反之亦然）：

| 键 | 内容 | dtype |
|---|---|---|
| `meta` | `CaptureMeta.to_dict()` 的 JSON 字符串（`path` 填 npz 绝对路径） | str |
| `current_ua` | 电流数组，NaN = 丢样 | float32 |
| `logic` | 8 路逻辑口 | uint8 |

* 元数据传递方式：`NpzCaptureWriter.update_meta(**fields)`（未知字段 → `ValueError`）；
  `finalize()` 用刷新后的字典 `CaptureMeta(**d)` 写出。`n_samples` / `duration_s` 每次访问
  `meta` 时从 spool 实际记录数重算（磁盘字节数是唯一事实源）；`duration_s = n / 100000.0`
  是**标称**样本轴时长（丢样在轴上是 NaN 占位），与 ppk2_mcp 同义，**实测**采样率单独放在
  `sample_rate`。`missed_samples`、`mode`、`vdd_mv` 等由应用层在 finalize 前传入。
* `finalize()`：spool → npz 经临时文件 + `os.link` 无覆盖晋升（目标已存在 → `CaptureError`，
  spool 保留）；成功后删除 spool。`abort()` 关闭句柄但保留 spool（样本仍在里面，按上面的
  定长记录可读出；原型没有提供恢复命令）。
  **耗时与采集时长成正比**（本机实测，不重复的仿真电流数据）：压缩写出约 **每采集 1 秒 10 ms**
  ——1 分钟 0.6 s、5 分钟 3.0 s、10 分钟 6.0 s、30 分钟 18 s。应用的退出路径因此为"写 npz"
  单独留了等待预算（见 [ppk2-core.md](ppk2-core.md) §2 的 `shutdown`）。
* `capture_id` 校验与 MCP 相同：`^[A-Za-z0-9_][A-Za-z0-9._-]*$` 且不含 `..`；任何情况下
  **绝不覆盖已有文件**（spool 用 `xb` 独占创建）。
* `read_capture(path)`：校验键集合恰为三键、dtype 正确、meta JSON 完整，供往返测试与回放。

## 6. 已知怪癖（真机笔记，来自 ppk2_mcp docs/NOTES.md）

* **两个 usbmodem 口**：PPK2 暴露两个 CDC 口，只有一个应答命令。发现以 0x19 应答为准，
  不依赖端口号规则；静默口在 mock 里对应 `MOCK-PPK2-B`。
* **RESET 风险**：`0x20` 触发 USB 重枚举，发送后立刻重开会报 "Device not configured"。
  本层**不提供也不发送** RESET；会话结束用 `0x07` 停采样。mock 收到 `0x20` 也直接忽略。
* **CDC 无波特率**：USB CDC 忽略波特率，惯例 9600；改波特率不改变行为。
* **未校准设备**：真机 `Calibrated: 0` 也完全可用（官方 app 只警告、用默认修饰值）；
  元数据解析对缺键/坏值回退官方默认值，`calibrated` 标志原样上报，不做任何"修复"。
* **首采启动延迟**（真机已观察、机制未深究）：SOURCE 首采 0.3 s 窗口可能只有几百样本、
  AMP 偶发启动 burst。应用层应从首字节起算采样率并对样本数不足告警——基础设施层只如实搬运字节。

## 7. 自检脚本 `scripts/probe_ppk2.py`

四态（PASS / SKIP / FAIL / WARN），只有 FAIL 才非零退出：

* `mock 全链路`：`MockPortFactory` × 真实 `Ppk2Gateway`（发现 → 连接 → 元数据 → 命令 →
  启停流 → 读到 ≥40 kB）。
* `npz 往返`：写入 `sessions/ppk2_<ts>/` → `read_capture` 逐元素比对（NaN 感知）→
  以 ppk2_mcp 读法（`np.load` + JSON）复核键集合。
* `真实设备发现`：**只在带 `--discover` 时执行**——逐个打开候选口（见上文「候选口规则」）、
  只发 0x19 探测；无硬件 → SKIP（不报错、退出码 0）。既不带 `--discover` 也不带 `--port` 时，
  脚本**不打开任何真实端口**：`open` 会翻转 DTR，打开哪个端口必须是用户点名要的。系统口
  （Bluetooth / debug-console 等）与其它 USB 串口任何时候都不会被脚本自己打开；后者打印成
  "其它 USB 串口"，供确认后用 `--port` 手动指定。
* 可选 `--port`（显式指定命令口，不必先发现）、`--connect`（连接并打印元数据）、`--measure N`
  （仅 AMPERE 模式读 N 秒、统计字节数/速率；**不上电 DUT、不设输出电压、不发 RESET**）。
* "默认不打开任何真实端口"不是自述而是测试：`tests/integration/test_probe_scripts.py` 把两个
  自检脚本的这条承诺各自钉住（经变异验证——拆掉守卫即变红）。
