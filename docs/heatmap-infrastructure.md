# 热图基础设施：串口门面适配、文件适配、`sim://matrix`

热图工具的**载入阶段**只有两个适配器，都在 `src/egt/tools/heatmap/infrastructure/`：它们只搬字节，
不认识帧、不解释数值——那是处理阶段的事（[heatmap-core.md](heatmap-core.md)）。

```
串口会话（串口工具的会话线程） ──SerialFacadeSource──▶ RawChunk ──▶ 处理
文件（磁盘，64 KiB 一块）        ──FileSource──────────▶ RawChunk ──▶ 处理
```

---

## 1. `SerialFacadeSource`（`serial_source.py`）

热图工具**从不自己打开端口**。适配器由串口工具发布
（`egt.tools.serial.application.serial_source.SerialFacadeSource`），把 `SerialToolApi` 的已发布语言
翻译成共享的 `SerialSourcePort`；热图的 `infrastructure/serial_source.py` 只加上"热图"这个工具名：

| 热图端口方法 | 串口门面 | 说明 |
|---|---|---|
| `sessions()` | `sessions()` | 只取 `OPENING` / `OPEN`；失败 / 正在关 / 已关的会话不列出 |
| `list_ports()` | `list_ports()` | 收窄成 `SourcePort(device, description)`；`PortScanError` → `SourceError` |
| `is_endpoint_busy(ep)` | 同名 | 不打开端口 |
| `open(ep, baudrate, label)` | `open_session(config, capture=True)` | 会话归串口工具所有、**默认落盘**；端口被占 → `serial_port_busy`，落盘建不出来 → `serial_capture_unavailable`（此时没有会话可关） |
| `close(source_id)` | `close_session(id)` | 只关本工具开的会话；会话已不在 → 静默（再关一次什么也不改变） |
| `subscribe(listener)` | `subscribe(_FacadeListener)` | 返回的退订函数先退串口侧，再让适配器丢弃「已在路上的回调」 |

**只搬接收方向。** `_FacadeListener.on_records` 只转发 `Direction.RX`、非 `NOTICE`、非空的记录；
发送（TX）与工具提示不会进入热图。串口会话已经按用户在串口工具里选的分帧切好了 `StreamRecord`，
适配器原样转成 `RawChunk`（`timestamp_ns` 用记录自己的到达时间），**不再分帧**。

**回调在串口工具的会话线程上。** 串口服务同步地、逐个地调用监听器；`_FacadeListener` 在回调里只构造
块列表并交给热图运行时的 `on_chunks`（它只入有界队列就返回），不做 I/O、不解析、不取热图的锁。
退订与「回调已过 active 检查」之间有一次性竞态：那一次交付允许完成，之后不会再有。

**打开串口会翻转 DTR / RTS。** 这是串口工具打开任何真实端口的既有行为，热图的「打开串口…」同样
要经过它：对带自动复位电路的板子（Arduino、ESP32 等）等于按一下复位。对话框里写着这句；热图没有
别的硬件动作。自开的会话在 `detach`、换源与 `shutdown` 时关闭——由工作线程在锁外交回串口服务，
一次只关一次。

## 2. `FileSource`（共享的 `egt.shared.sources.file`，`file_source.py` 重新导出）

* `size(path)`：先 `stat`（不打开文件）。不存在 / 不是目录 / 是目录 / 读不了分别翻成
  `file_not_found` / `not_a_file` / `file_unreadable`；
* `chunks(path, *, max_bytes)`：以 **64 KiB** 一块读取（`BLOCK_BYTES`）。**读之前**先看大小；读取
  过程中一旦累计超过 `max_bytes`（热图服务传 64 MiB）就抛 `file_too_large` 并停止，超限的字节
  一个也不交付；文件句柄在正常读完、超限退出、调用方中途放弃三条路径上都关闭。

文件适配器是纯载入：它不知道文件里是帧还是任意二进制。帧的切分与数值解码在 `heatmap-worker` 上
（[heatmap-core.md](heatmap-core.md) §5）。

## 3. `sim://matrix`（串口工具的 `serial/infrastructure/virtual.py`）

无硬件演示与集成测试用的模拟矩阵设备。它属于**串口工具**的虚拟端点（和 `sim://sensor` / `echo` /
`binary` 并列），热图通过串口服务打开它——和打开任何别的端点走同一条路径，所以它会出现在串口工具的
会话表里并落盘。

**帧**：每 **100 ms** 一帧，772 字节：

```
AA 55 | 序号 u8 | 24 行 × 32 列 uint8（行优先） | XOR u8
 2 B     1 B            768 B                      1 B
```

`XOR` 是 `AA 55` 之后所有字节（序号 + 768 个格）的异或。用热图的「帧格式」页读它：

| 字段 | 值 |
|---|---|
| 帧头 | `AA 55` |
| 行 × 列 | 24 × 32 |
| 数值类型 | uint8，小端（单字节，字节序无关） |
| 帧头后跳过 | 1（序号） |
| 整帧长度 | 772（尾部 1 字节校验和被跳过） |

**画面**：冷背景（18）上一个沿利萨茹轨迹移动的热点（`x = sin 3t`、`y = sin 2t + 90°`，256 帧一个
循环），左下与右下各有一块固定的暖斑。**确定性**——没有随机数，每次运行的第 n 帧都一样，测试可以
按格子号核对数值。第 n 帧第 i 个格子的值是一个固定公式的结果，范围在 18…255。

它同时演示了三件事：帧头同步、帧头之后的序号（`cell_offset`）、帧尾的校验和（`frame_length`
大于必需长度）。钉住它的是 `tests/unit/serial/test_virtual.py`（帧结构、时序、校验和、画面逐帧
变化与逐次运行一致）。

## 4. 用无硬件跑一遍

```bash
EGT_MOCK=1 .venv/bin/python -m egt        # 端口列表里出现 sim://matrix
.venv/bin/python -m egt --demo            # 演示：热图工具自己打开 sim://matrix 并回放
```

`--demo` 里热图这一步是「激活工具 → 应用 24 × 32 的帧格式（只对本次运行有效，不写设置）→ 经串口
服务打开 `sim://matrix`」。工具激活失败时不打开端口——否则会留下一个没人看得见、也关不掉的会话。

## 5. 验证边界

* 适配器与模拟设备全部离线验证；**真实串口设备上的矩阵流没有上过真机**。
* `sim://matrix` 的时序由注入的 `Clock` 驱动（测试用 `ManualClock` 完全确定），真实时间下每
  100 ms 一帧。
* 端口被另一个会话占用的路径只在单元测试里用假门面验证（不能离线占住一个真实端口）。
