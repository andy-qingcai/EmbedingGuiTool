# PPK2 功耗分析工具

Nordic Power Profiler Kit II 的 EGT 集成：100 kSa/s 电流采样、8 路逻辑口、
给被测设备（DUT）供电。本文分两部分：**用户指南** 与 **显示阶段设计**。

数据流遵守全局铁律，严格单向：

```
bytes（载入） → SampleBatch（处理） → 曲线 / 文本（显示）
```

显示阶段只消费 `SampleBatch` 与 `ProbeSnapshot`，只依赖应用层的 `Ppk2Api`
协议门面（`application/facade.py`），绝不 import `infrastructure` 或具体的
`Ppk2Service`——真实服务由组合根注入，GUI 测试全部用
`tests/gui/ppk2/fake_api.py` 的内存实现。

---

## 用户指南

### 连接设备

1. 打开「功耗分析 (PPK2)」工具，右侧出现主面板。
2. 点「刷新」：**每次运行第一次点会先弹一次确认**（说明它会打开 Nordic 候选口、翻转 DTR、写一个
   `0x19` 字节），取消则完全不扫描；确认后工具在**后台线程**枚举串口（枚举期间按钮禁用、下拉框显示
   "枚举中…"），结果回到 GUI 线程后填充设备下拉框。找不到设备时显示
   "未找到 PPK2 设备"。
   **扫描只会打开 USB 描述符表明它是 Nordic 设备的端口**（USB 产品名含 PPK2 / 厂商为
   Nordic / 厂商 ID 0x1915）。打开串口会翻转 DTR，会让 Arduino、ESP32 这类板子自动复位，
   所以其它厂商的 USB 串口一律不碰——哪怕它们的名字也叫 usbmodem。
   **注意**：Nordic 自家的开发板（nRF52 DK、Dongle 等）同属厂商 ID 0x1915，也在扫描范围内，
   点「刷新」会打开它们的串口一次（翻转 DTR、清输入缓冲、一个 `0x19` 字节）。这些板子正被
   别的程序使用、或不想让目标板收到多余字节时，**不要点「刷新」**：直接在下拉框输入 PPK2
   的端口再点「连接」。
3. 选中设备，点「连接」。状态徽标依次变为 连接中… → 已连接。连接失败
   （端口被占用、无应答等）时错误以**红色内联文字**显示在面板底部，
   不弹模态框。
   设备没被列出来时（识别规则尚未在真机上验证），**下拉框可以直接输入端口**
   （如 `/dev/cu.usbmodemF4B3E4998B0F2`、`/dev/ttyACM0`、`COM7`）再点「连接」：
   打开你亲手指定的端口即是你的决定。刷新不会冲掉手动输入的端口。
4. **测量进行中「刷新」不可用**（连接中也不可用）：设备发现与采样读在同一条线程上串行
   执行，测量中去探测会让读流停顿、设备缓冲溢出丢样。已连接的端口在刷新时不会被重新
   探测（探测会往开着的会话里写命令），它直接留在列表里。

### 测量模式

- **电流表 (AMPERE)**：PPK2 只测电流，不给 DUT 供电（外部供电）。
  此时可在面板上设置「VDD 估计值」（800–5000 mV），参与功率换算。
- **源表 (SOURCE)**：PPK2 通过稳压器给 DUT 供电。需先「设置电压」

### 给 DUT 供电（安全确认）

两个操作作用于 DUT 的电源，**必须先确认**：

| 操作 | 确认文案内容 |
| --- | --- |
| 「断开」时 DUT 正带电 | PPK2 正在向被测设备输出 N mV，断开连接不会切断这路供电。选 Yes = 先断电再断开；选 No = 保持供电，只断开连接 |
| 「DUT 上电」 | 即将通过 PPK2（端口 X）向被测设备输出 N mV 供电 |
| DUT 已上电时点「设置电压」 | 正在供电，即将把输出电压改为 N mV |

确认框选「No」则什么都不发生；选「Yes」才以 `confirmed=True` 调用门面。
**断电不需要确认**。设备 RESET（0x20）没有提供任何入口。
若服务端仍抛 `ConfirmationRequired`（例如竞态），错误原样显示在错误标签。

### 开始 / 停止测量

- 「开始测量」仅在 CONNECTED 状态可用；每次测量**自动落盘** npz 到
  工作区 `sessions/ppk2_<时间戳>/`，底部显示落盘路径。
- 测量中徽标为「测量中」，此时「停止测量」可用，其余配置控件保持可用
  （电流表模式下允许调整 VDD 估计等）。
- **测量中可以给 DUT 上电 / 断电**（仍需确认）：抓启动电流就这样做——先开始测量，
  再点「DUT 上电」，上电瞬间的波形就落在曲线里。
- 若连接在 DUT 带电时结束，面板会常驻一行红色提示"无法确认被测设备已断电"：断开串口
  并不会让 PPK2 停止供电。重新连接并断电后提示才会消失。
  **带着这行提示关闭工具（或退出工作台）时，会再提示一次**（模态通知 + 工作台日志留一行）：
  没有连接就发不出断电命令，只能告诉你"可能仍带电，以及该怎么做"（重新连接后点
  「DUT 断电」）。供电确知已断时关闭工具不出任何提示。
- **测量中直接关闭窗口是安全的**：退出前会先停止测量并把 npz 写完（这是 `shutdown` 的职责）。
  写 npz 的耗时与采集时长成正比（约每采集 1 秒 10 ms），所以关掉窗口之后进程可能还会
  停留几秒再退出——那是在落盘，不是卡死。
- 时间轴相对测量起点（`start_index / 100 kSa/s`），重新开始测量会自动
  清空曲线缓冲。

### 时间窗与对数轴

- 时间窗：1 s / 5 s / 30 s / 全部，默认 5 s，自动跟随最新数据。
- 「对数轴」：Y 轴切对数，便于同时观察 nA 级静态电流与 A 级尖峰；
  ≤0 的值被裁剪到坐标底部。
- 鼠标悬停显示读数：相对时间 + 该桶的最小–最大电流。

### 统计面板

样本数、时长、均值 / 最小 / 最大电流（nA–A 自适应单位）、电量 µC、
能量 µJ、丢样数与比例、实测采样率。

- **一个有效样本都没有时**（刚开始，或样本全部丢失），均值 / 最小 / 最大 / 电量 / 能量
  一律显示"–"：累加器是 0 是因为什么都没加，"0 nA"会被读成测到了零电流。丢样数与比例
  照常显示（全部丢失即 `100.0%`）。
- 丢样比例 = 丢样数 / 样本总数（样本总数含代表丢样的 NaN 占位），与 `ppk2_mcp` 同一口径。

### 未校准提示

设备元数据的 `Calibrated` 标志为 false 时，面板显示醒目提示：
**"⚠ 设备未校准，读数按出厂缺省系数换算"**，设备标签也会带「未校准」
后缀。读数仍然可用，但绝对精度按官方缺省系数对待。

---

## 显示阶段设计

四段结构，单向依赖，Qt 只出现在后三段：

```
envelope.py (无 Qt) → bridge.py (Qt 桥接) → chart.py (纯 Qt 控件)
                                                  ↑
                                    view.py (面板) ← module.py (模块入口)
```

### 1. `envelope.py` —— 包络抽取（无 Qt）

`EnvelopeBuffer(bucket_samples=50, max_buckets=200_000)` 把 `SampleBatch`
按桶压成 `(start_index, min, max)` 环形队列（100 kSa/s 下每桶 0.5 ms，
默认上限约 100 s，超出丢最旧并计入 `dropped`）。

**为什么 min/max 包络能保留尖峰**：缩小时每桶只剩两个数，但取的是
min 与 max——一个持续 10 µs 的 8 A 尖峰必然是所在桶的 max，无论同桶
其余 49999 个样本多平静。时间窗放大后桶变小，尖峰的时间分辨率随之恢复。

NaN（设备计数器报告的丢样）忽略不计；整桶皆 NaN 标记为缺口桶
（`min_ua is None`），图表画灰色标记。桥接溢出导致整批事件被丢时，
`append` 检测到前向跳变，会为完全跳过的桶合成缺口桶，保证环形连续、
窗口查询 O(1)。样本索引回退（新测量复用缓冲）由面板先 `clear()`；
非法回退 `append` 直接抛 `ValueError`，绝不静默错位。

### 2. `bridge.py` —— 线程桥接

`ProbeBridge(QObject)` 实现 `ProbeListener`。三个回调只把事件放进
**有界**（默认 20 000 条）加锁双端队列立即返回——它们在探针工作线程被
调用，绝不碰控件；40 ms 的 `QTimer` 在 GUI 线程取空队列并按序发信号。
溢出时**优先丢最旧的采样批**（显示允许有损，但必须说出来），只剩状态类事件时才丢最旧
的一个并计数；排空后发 `overflow_notice(int)`，面板先重读一次门面快照
（`api.snapshot()`，丢弃过状态的那些轮次以服务端为准），再显示"显示跟不上，已丢弃 N 条
显示事件；测量与落盘不受影响"。

```mermaid
sequenceDiagram
    participant W as 探针工作线程
    participant B as ProbeBridge
    participant Q as 有界队列 (20000)
    participant T as QTimer 40 ms
    participant P as Ppk2ToolPane (GUI 线程)
    W->>B: on_samples(batch) / on_snapshot / on_stats
    B->>Q: enqueue（满则优先逐出最旧的采样批，dropped +1）
    Note over W: 立即返回，绝不碰控件
    T->>Q: 每 40 ms 取空（GUI 线程）
    Q-->>B: 按序事件
    B->>P: samples_ready / snapshot_changed / stats_updated
    B->>P: overflow_notice(dropped)（仅当本轮丢弃过）
    P->>P: 重读 api.snapshot() → envelope.append + chart.refresh / 控件与统计刷新
```

### 3. `chart.py` —— 纯 Qt 曲线控件

`PowerChart(QWidget)`，`QPainter` 自绘，不引入 pyqtgraph/matplotlib。
每桶画 1 px 半透明 min–max 竖带 + (min+max)/2 中线；桶宽不足 1 px 时
先聚合成像素列（聚合仍取并集 min/max，尖峰不丢），因此整段 100 s
数据与 1 s 窗口的绘制成本同阶。缺口桶画灰色竖带。X 轴相对测量起点，
Y 轴自动量程、线性/对数可切换；网格与刻度标签 nA/µA/mA/A 自适应。
悬停读数由最近一次 paint 的几何（`_Frame`）反查 `bucket_at(index)`。

### 4. `view.py` / `module.py` —— 面板与入口

`Ppk2ToolPane(api, *, confirmer=None, parent=None)`：控制条、图表、
统计面板；控件可用性随 `ProbeSnapshot` 状态机变化
（CONNECTED 才能配置、STREAMING 才能停止、CONNECTING / STREAMING 不能刷新）。
`confirmer` 是硬件安全确认的注入点（默认 `QMessageBox.question`，测试注入桩函数）。

`Ppk2ToolModule(api, *, confirmer=None, notifier=None)`：activate 时建桥接并 start、
`api.subscribe`、`host.add_pane(PaneSpec(..., pane_id="ppk2.main",
area=RIGHT))` 并把桥接信号分发到面板；deactivate 退订、停桥接、
`api.disconnect()`（**不调 `api.shutdown()`**，由组合根负责），幂等。
离开探针时的规则：DUT 正带电 → 问"是否先断电"；没有连接但 `dut_power_may_persist`
→ 用 `notifier`（默认 `QMessageBox.warning`）提示一次，并在工作台日志留一行；
供电确知已断 → 什么都不说。

### 有界策略一览

| 缓冲 | 上限 | 溢出行为 | 数据影响 |
| --- | --- | --- | --- |
| 桥接事件队列 | 20 000 事件 | 丢最旧 + `overflow_notice` | 仅显示，测量/落盘不受影响 |
| 包络环形队列 | 200 000 桶（约 100 s） | 丢最旧 + `dropped` 计数 | 仅显示；npz 落盘全量 |
| 曲线绘制 | ≤ 2000 像素列 | 聚合，不丢弃 | 无 |

### 性能实测

offscreen 平台、900×420 控件，一次喂入 1 s 数据（100 000 样本 →
2 000 桶）：**包络抽取约 11 ms + 全量重绘约 3 ms**（进程首次绘制额外
含一次性 Qt 字体栈预热约 105 ms，非每帧成本），合计远低于 500 ms 的
预算（`tests/gui/ppk2/test_chart.py::TestPerformance`）。

### 设置键

当前版本无持久化设置（时间窗 / 对数轴等是会话内显示偏好，工具不写
`SettingsService`）；后续如需记忆，建议键前缀 `ppk2.`（如
`ppk2.window_seconds`、`ppk2.log_scale`），在 `activate` 读取、变更时写回。

### 测试

全部离线：Qt 走 `offscreen` 平台，测试门面是 `tests/gui/ppk2/fake_api.py`。

- `tests/unit/ppk2/test_envelope.py`：桶压缩、NaN 缺口、环形裁剪、窗口切片、非单调防护。
- `tests/gui/ppk2/test_bridge.py`：工作线程 → GUI 线程、溢出提示与逐出次序、stop 语义。
- `tests/gui/ppk2/test_chart.py`：渲染像素对比、窗口/对数切换、缺口、悬停、性能冒烟。
- `tests/gui/ppk2/test_view.py`：安全守卫（拒确认不调用 / 确认后带 `confirmed=True`、带电改压、
  断电免确认）、状态徽标与控件可用性、刷新按钮随状态、统计数值与"–"、未校准提示、api 抛错。
- `tests/gui/ppk2/test_module.py`：activate/分发/退订/disconnect/幂等/面板关闭、离开带电探针
  （问是否断电 / 供电未确认时提示 / 确知已断时沉默）。
- `tests/gui/ppk2/test_fake_parity.py`：**替身与真实服务逐格对拍**——把两者置于同样的 5 个
  状态、发同样的 14 种请求，断言抛同类异常或都不抛。测试替身一旦比服务宽松或更严
  （评审发现过四处），这里就会变红；对拍测试本身经变异验证（把漂移放回去即失败）。
