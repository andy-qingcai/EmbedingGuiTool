# 串口调试工具（serial）使用指南与显示阶段设计

工具 ID：`serial`（模块 `egt.tools.serial.presentation.module.SerialToolModule`）。
多串口同时调试：每个会话一个停靠面板，收发互不干扰，支持文本/HEX/混合显示、
定时重发与无损落盘。

---

## 一、用户指南

### 1. 打开串口

- 点击工作台面板（`serial.workbench`）工具栏的 **打开串口…**。
- 对话框里可以先 **刷新** 枚举系统端口（枚举在后台线程执行，期间状态栏显示"枚举中…"，
  不会卡界面），也可以直接在"端点"框手动输入任意端点：
  - 设备名：`COM3`、`/dev/cu.usbserial-1420`
  - 虚拟端点 URL：`loop://`（回环）、`pair://名字#a` / `#b`（虚拟串口对）、
    `sim://sensor`（模拟设备）、`socket://127.0.0.1:9000`
- 波特率可下拉预置（9600…2000000）或直接输入；数据位/校验/停止位/流控/编码见下拉框；
  "会话名"留空时面板标题使用端点名。
- 勾选 **打开后开始记录** 会在打开成功的同时开始落盘。
- 输入非法（端点为空、波特率不是数字或超出 1…20000000）时"打开"按钮自动禁用。

### 2. 虚拟串口快捷方式

工作台工具栏的 **虚拟串口 ▾** 菜单：

| 菜单项 | 行为 |
| --- | --- |
| 回环 `loop://` | 发出去的字节原样回来，适合测试收发链路 |
| 虚拟串口对 #a | 自动命名（`egt1`、`egt2`…）打开 `pair://egtN#a` |
| 虚拟串口对 #b | 打开同名的 `#b` 端，与 #a 互为对端 |

同一（非虚拟）端点已被其它会话占用时，打开请求会失败并在状态栏显示
"打开串口失败：…"；虚拟端点允许被多个会话同时打开。

### 3. 显示模式与会话面板

每个会话面板顶部控制条从左到右：状态徽标、端点/参数、分帧（按块/按行）、
显示（**文本 / HEX / 混合**）、时间戳、自动滚动、暂停显示、清屏、导出…、落盘、关闭串口。

- **文本**：`[12:00:00.123] RX 你好`，按会话编码解码，不可解码字节显示为 `U+FFFD`。
- **HEX**：头部行 `[12:00:00.123] RX 20 字节`，每行 16 字节带偏移：
  `00000000  00 01 02 …`
- **混合**：类 xxd 布局，偏移 | 十六进制 | 可打印 ASCII（不可打印显示 `.`）：
  `00000000  41 42 00 43 …  |AB.C|`
- 工具自身的提示（如溢出警告）统一渲染为 `SYS` 系统行。

### 4. 发送

底部发送面板：格式（文本/HEX）、行结束符（无/LF/CRLF/CR）、文本输入框、
HEX 输入框（实时校验并显示字节数，非法时禁用发送并红字提示原因）、发送按钮、
定时重发（间隔下限 20 ms；次数 0 表示无限）、发送历史（最近 50 条，点选即回填）。

- 文本按会话编码发送（编码在打开串口时选择，面板上实时显示当前编码）；
  编码无法表示的字符以 `?` 代替，不会发送失败。
- **HEX 模式不追加行结束符**；支持空格、逗号、分号、冒号、连字符分隔和 `0x` 前缀。
- 会话状态非 OPEN（打开中/错误/已关闭）时整个发送面板禁用。

### 5. 定时重发

填好要发送的内容 → 设定间隔（≥20 ms）与次数（0 = 无限）→ **开始重发**。
重发的是点击开始那一刻的字节（之后修改输入不影响本次重发）；
随时点 **停止重发** 或次数归零自动停止。重发期间输入框锁定，防止误改。

### 6. 落盘（记录文件）

- 打开会话时勾选"打开后开始记录"，或会话面板勾选 **落盘**。
- 文件位置遵循平台工作区约定：`<工作区>/sessions/<工具>_<时间戳>/`，每个会话两个文件：
  - `*.bin`：无损的分帧字节日志
  - `*.log`：人类可读的文本行
- 面板底部状态栏实时显示当前记录文件名；工作区默认为 `EGT_WORKSPACE` 环境变量指定目录，
  否则可写的当前目录，否则 `~/egt_workspace`。

### 7. 暂停显示的语义

勾选 **暂停显示** 后：数据**照常接收、处理、进入显示缓冲并落盘**，只是不再上屏；
取消勾选时用缓冲中的全部记录一次性重绘，之前的内容一条不丢。
这是"载入/处理/显示分离"的直接体现——暂停只影响显示，不影响数据。

### 8. 快捷键

| 按键 | 作用 |
| --- | --- |
| `Enter` | 发送（勾选"Enter 发送"时，默认勾选） |
| `Ctrl+Enter` | 总是发送（无论复选框状态） |
| `Shift+Enter` | 文本框内换行 |
| 会话表行双击 | 聚焦该会话面板 |
| `清屏` | 只清显示与显示缓冲，不影响落盘文件 |

---

## 二、显示阶段设计

### 1. 数据流与四段结构

载入 / 处理 / 显示严格分离，显示阶段内部再分四段，单向依赖、可独立测试：

```
工作线程(处理产物 StreamRecord)
   │  SessionListener 回调（任意线程）
   ▼
[1] formatters.py    纯格式化：StreamRecord -> list[str]     （无 Qt，无状态依赖）
[2] record_buffer.py 有界缓冲：保留最近记录供重渲染          （无 Qt）
[3] bridge.py        Qt 桥接：有界队列 + QTimer 攒批 + 线程切换
[4] receive_view.py  Qt 控件渲染：批量插入 + 按方向着色
```

任何 Qt 类型只出现在第 3、4 段；第 1、2 段是纯 Python，单元测试不依赖 Qt。

### 2. 桥接与线程模型

```mermaid
sequenceDiagram
    participant W as 会话工作线程
    participant B as SessionBridge
    participant Q as 有界队列(deque+锁, N=20000)
    participant T as QTimer(40ms, GUI线程)
    participant V as SessionView/ReceiveView

    W->>B: on_records/on_session_changed/on_stats
    B->>Q: 入队(带权重)后立即返回
    Q-->>Q: 满则丢最旧并计数
    T->>Q: 每 40ms 一次性排空（GUI 线程）
    Q->>B: 事件列表 + 本轮丢弃数
    B->>V: records_ready(sid, records) / session_changed / stats_updated
    B->>V: 队列溢出时补发合成 NOTICE（⚠ 显示跟不上，已丢弃 N 条…）
```

- 三个回调只做入队，**绝不碰控件、绝不做 I/O**，对回调来自任意线程（含 GUI 线程自身）安全。
- 40 ms 刷一批：低于人眼感知阈值，同时把 N 次信号合并成一次批量渲染。
- 丢弃计数只统计**显示路径**；载入与落盘不受影响，NOTICE 文案中明确告知。
- `stop()` 后定时器停止，队列保留但不再发信号；`start()`/`stop()` 幂等。

### 3. 有界策略（显示内存上限）

| 位置 | 上限 | 超限行为 |
| --- | --- | --- |
| `ReceiveBuffer` | 20000 条记录 或 4 MB（可配） | 移除**最旧**记录并累加 `dropped` 计数（仅显示缓冲，落盘无损） |
| `SessionBridge` 队列 | 20000 个事件 | 丢最旧事件并计数，排空后补发合成 NOTICE |
| `ReceiveView` | `setMaximumBlockCount(50000)` | Qt 兜底裁剪，防任何路径卡死界面 |

三层各自有界：即使处理层短暂失控，GUI 内存与帧率也有硬上限。

### 4. 颜色渲染方案实测结论（offscreen，5000 行批量）

| 方案 | 耗时 | 备注 |
| --- | --- | --- |
| **QTextCursor + QTextCharFormat（采用）** | **≈13 ms** | 逐行插入文本+字符格式，方向着色精确、语义可控 |
| `appendHtml` 每行一次（5000 次） | ≈154 ms | 慢 12 倍；且需转义任意串口文本 |
| `appendHtml` 一次性拼接 | ≈17 ms | `\n` 不产生新块（需 `<br>`），块语义不可靠 |
| `appendPlainText` 单批（无颜色，参考） | ≈3.6 ms | |

结论：**采用单 QTextCursor 批量插入 + 按方向缓存的三份 QTextCharFormat**
（RX 绿 `#1a7f37`、TX 蓝 `#0969da`、SYS/NOTICE 琥珀 `#9a6700`）。
端到端实测：SessionView 一次 `apply_records` 5000 条记录（含格式化、着色、滚动）
**≈23–24 ms**，测试断言上限 1000 ms（防 flaky）。

### 5. 设置 key 表（前缀 `serial.last.`，由 OpenSessionDialog 读写）

| Key | 含义 | 默认 |
| --- | --- | --- |
| `serial.last.endpoint` | 上次端点（设备名或 URL） | `""` |
| `serial.last.baudrate` | 上次波特率 | `115200` |
| `serial.last.bytesize` | 数据位 | `8` |
| `serial.last.parity` | 校验（`N`/`E`/`O`/`M`/`S`） | `"N"` |
| `serial.last.stopbits` | 停止位 | `1.0` |
| `serial.last.flow` | 流控（`none`/`xon_xoff`/`rts_cts`/`dsr_dtr`） | `"none"` |
| `serial.last.encoding` | 文本编码 | `"utf-8"` |
| `serial.last.label` | 会话名 | `""` |
| `serial.last.capture` | 是否勾选"打开后开始记录" | `false` |

### 6. 分层纪律

`presentation/` 只 import：

- 本上下文 `application/facade.py`、`application/dtos.py`、`domain/*`
- `egt.shared.*`（`codecs.parse_hex`、`errors.EgtError`）
- `egt.platform.presentation.api`（插件契约）与 `egt.platform.application.settings`

**不 import `infrastructure`，不 import 具体服务类**——真正的
`SerialSessionService` 由组合根构造后注入。门面 `api.*` 抛出的任何异常都在
会话面板内联以中文如实显示（不吞、不用模态框阻塞 GUI 线程）。
