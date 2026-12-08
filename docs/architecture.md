# EGT 架构总览

> 本文是架构的**唯一权威入口**。细节文档都从这里链出去；本文与代码不一致时以代码为准，并应立即修正本文。
> 相关：[限界上下文地图](ddd/01-context-map.md) · [串口工具领域模型](ddd/02-serial-tool-model.md) · [架构决策记录](adr/) · [串口工具核心](serial-core.md) · [串口基础设施](serial-infrastructure.md) · [串口工具使用说明](serial-tool.md) · [平台](platform.md) · [插件开发指南](plugins.md)

## 1. 目标与铁律

EGT（Embedded GUI Toolbench）是一个**跨平台、可插拔**的嵌入式 GUI 工具箱：一个工作台外壳 + N 个工具。
首个工具是多串口同时调试。

全项目只有一条铁律，其它一切都为它让路：

> **数据的载入 / 处理 / 显示必须分离解耦。数据流严格单向，任何一层不得反向依赖或跨段调用。**

```
载入 Ingest ──▶ 处理 Process ──▶ 显示 Display
 DataChunk       StreamRecord        str
 (原始字节)      (与显示无关的记录)   (已格式化文本)
```

这条铁律不是口头约定：[`tests/architecture/test_layering.py`](../tests/architecture/test_layering.py)
把 `src/egt` 下每一条 `import` 都对照规则检查，走捷径会让测试变红（见 [ADR-0008](adr/0008-architecture-tests-enforce-layering.md)）。

## 2. 限界上下文地图

```mermaid
flowchart LR
    subgraph SK["共享内核 egt.shared"]
        Clock["Clock"]
        Bus["EventBus"]
        Codecs["codecs"]
        Paths["paths / errors"]
    end
    subgraph PL["平台上下文 egt.platform（工具无关）"]
        Shell["工作台外壳<br/>注册 · 发现 · 激活 · 停靠面板 · 设置"]
    end
    subgraph T1["串口工具 egt.tools.serial"]
        S["多串口调试"]
    end
    subgraph T2["插件 egt.plugins.*"]
        CRC["CRC 计算"]
        More["…未来工具"]
    end
    App["组合根<br/>egt.app"]
    SK --> PL
    SK --> T1
    SK --> T2
    Shell -. "插件契约 ToolModule / ToolHost<br/>（唯一的依赖方向）" .-> T1
    Shell -.-> T2
    T2 -. "发布语言：domain / application" .-> T1
    App ==> PL
    App ==> T1
    App ==> T2
```

| 上下文 | 职责 | 它**不知道**的事 |
|---|---|---|
| **共享内核** `egt.shared` | 时钟、事件总线、通用编解码、路径、错误基类 | 任何业务概念；只依赖标准库 |
| **平台** `egt.platform` | 工具是什么、如何注册/发现/激活、面板如何停靠、设置 | 存在哪些工具、工具做什么 |
| **工具** `egt.tools.<name>` / `egt.plugins.<name>` | 一个工具的完整业务 | 其它工具的界面与实现（只能经由对方的 domain/application） |
| **组合根** `egt.app` | 唯一知道所有具体类的地方；装配对象图 | ——（唯一允许被所有人"不知道"的模块） |

平台与工具之间只有一个接触面：[`egt/platform/presentation/api.py`](../src/egt/platform/presentation/api.py)。
平台永不 import 工具；工具通过它拿到 `ToolHost` 来添加面板。

## 3. 分层与依赖规则

每个上下文内部严格四层，**依赖只能向内、向下**：

| 层 | 放什么 | 可以依赖 | 禁止 |
|---|---|---|---|
| `domain` | 值对象、聚合根、领域服务、领域事件 | 标准库、共享内核、本上下文 domain | 任何第三方库、I/O、Qt |
| `application` | 用例（门面）、处理流水线、出站端口（`ports.py`）、线程运行时 | 标准库、共享内核、本上下文 domain/application | Qt、pyserial、infrastructure、presentation |
| `infrastructure` | 适配器：pyserial、虚拟传输、文件落盘 | 第三方库、共享内核、本上下文 domain/application/infrastructure | presentation、Qt |
| `presentation` | 界面：纯格式化器、桥接、Qt 控件 | Qt、共享内核、插件契约、本上下文 domain/application/presentation | **infrastructure** |

两条更细的规则，专门保护"显示"这一段：

- **串口显示层只能 import 应用层的 `facade` / `dtos` / `ports` 三个模块**——它认识门面接口 `SerialToolApi`，不认识其背后的运行时。
- 表示层通过**注入**拿到 `SerialToolApi` 的实现（生产是 `SerialSessionService`，GUI 测试是 Fake），自己从不构造它。

## 4. 载入 → 处理 → 显示：三段契约

| 阶段 | 产物类型 | 归属模块 | 运行线程 | 它**绝不**做 |
|---|---|---|---|---|
| **载入** | `DataChunk`（方向、时间戳、原始字节） | `application/ports.py` 定义端口 `Transport`；`infrastructure/` 实现 | 会话工作线程 | 解释字节的含义 |
| **处理** | `StreamRecord`（序号、种类、字节、解码文本） | `domain/framing.py`、`application/pipeline.py` | 会话工作线程 | 认识控件、决定怎么画 |
| **显示** | `str`（一行行文本） | `presentation/formatters.py`（纯 Python）→ `record_buffer.py` → `bridge.py` → Qt 控件 | GUI 线程 | 碰 transport、解析协议 |

```mermaid
sequenceDiagram
    participant T as Transport<br/>(infrastructure)
    participant W as 会话工作线程<br/>runtime + pipeline
    participant B as SessionBridge<br/>(presentation)
    participant V as ReceiveView<br/>(Qt 控件)
    loop 每 ≤ read_timeout
        W->>T: read(timeout)
        T-->>W: bytes
    end
    Note over W: DataChunk → 分帧 → 解码 → StreamRecord<br/>统计、落盘在此完成
    W->>B: listener.on_records(records)
    Note over B: 仅入有界队列，立即返回
    loop 每 40 ms（GUI 线程）
        B->>B: 取空队列、攒成一批
        B-->>V: records_ready(sid, records)
        V->>V: 追加进 ReceiveBuffer（有界）
        V->>V: formatter 批量格式化 → appendPlainText
    end
```

**这段设计要点的"为什么"**，都记录在 ADR 里：

- [ADR-0002](adr/0002-ingest-process-display-one-way-pipeline.md)：三段为什么是三个类型、三条模块边界。
- [ADR-0003](adr/0003-single-owner-worker-thread-per-session.md)：为什么每个会话一个独占的工作线程。
- [ADR-0004](adr/0004-bridge-between-worker-and-gui.md)：为什么是"有界队列 + 定时器攒批"而不是直接发信号。
- [ADR-0006](adr/0006-sampling-data-always-lands-on-disk.md)：为什么落盘挂在处理段而不是显示段。

**解耦的可观察后果**（都有测试）：

- 点"暂停显示"：控件不再渲染，但载入、处理、落盘照常进行；恢复后全量重渲染，内容齐全。
- 显示跟不上时：桥接队列丢最旧的记录并显式补一条"已丢弃 N 条"提示；**载入与落盘不受影响**。
- 换显示模式 / 编码 / 分帧：只改处理参数或格式化器，transport 完全无感。
- 同一个 `SerialSessionService` 可以在没有 Qt 的情况下被脚本 `scripts/probe_device.py` 直接驱动。

## 5. 线程与属主模型

| 线程 | 数量 | 拥有什么 | 允许碰什么 |
|---|---|---|---|
| **GUI 线程** | 1 | 所有 Qt 对象、`ToolHost`、设置 | 经门面发**请求**（`open_session` / `send` / `set_*` / `close_session`），读快照 |
| **会话工作线程** | 每会话 1 | transport、聚合根、分帧器、落盘 sink | 独占访问以上对象；调用 listener |
| 端口枚举线程 | 临时 | —— | 只做 `list_ports()`，结果经 Qt 信号回 GUI 线程 |

**唯一属主原则**：一个会话的 transport、聚合根、分帧器、落盘 sink 自始至终只被它自己的工作线程访问，
所以这些对象**不需要锁**。跨线程只通过两样东西：

1. **命令队列**（进）：GUI 线程把"发送 / 改分帧 / 关闭"放进 `queue.Queue`，工作线程串行处理。
2. **回调 + 快照**（出）：工作线程调用 `SessionListener`；会话表与快照字典由一把小锁保护，锁内不做 I/O。

门面 `SerialToolApi` 的方法因此分两类：**异步请求**（立即返回，结果经 listener 到达）和**短阻塞查询**
（`sessions()` / `session()` / `list_ports()` / `set_capture(True)` / `shutdown()`）。详见
[`facade.py`](../src/egt/tools/serial/application/facade.py) 的 docstring——它是显示层的完整规格。

## 6. 扩展点

| 想扩展什么 | 实现哪个接口 | 放在哪 | 内置实现 |
|---|---|---|---|
| 一个新工具 | `ToolModule`（`activate(host)` 里 `host.add_pane(...)`） | `egt.tools.<x>` 或 `egt.plugins.<x>` | 串口调试、CRC 计算 |
| 新的注册方式 | entry point 组 `egt.tools`（类或无参工厂） | 第三方包的 `pyproject.toml` | `crc` |
| 新的字节来源 | `Transport` / `TransportFactory` | `serial/infrastructure` | pyserial 设备与 URL、`pair://`、`sim://` |
| 新的切包规则 | `Framer`（`create_framer` 工厂） | `serial/domain/framing.py` | `ChunkFramer`、`LineFramer` |
| 新的显示格式 | `RecordFormatter` | `serial/presentation/formatters.py` | 文本、HEX、混合 |
| 工具间互通 | `ToolHost.get_service(key)` + 对方的 application 门面 | —— | `egt.serial.api` |

## 7. 目录结构

```
src/egt/
├── shared/            共享内核（clock · events · codecs · paths · errors · logging_setup）
├── platform/          平台上下文
│   ├── domain/          ToolDescriptor
│   ├── application/     ToolRegistry · 发现 · ToolActivator · SettingsService · ports
│   ├── infrastructure/  JsonFileStore · entry point / 目录发现
│   └── presentation/    api.py（插件契约）· 主窗口 · ToolHost 适配器 · 日志面板
├── tools/serial/      串口工具上下文
│   ├── domain/          config · stream · session · framing · codecs · rates · errors
│   ├── application/     ports · dtos · facade · pipeline · runtime · session_service · messages
│   ├── infrastructure/  pyserial_transport · port_scanner · virtual · binlog · capture_store
│   └── presentation/    formatters · record_buffer · bridge · receive_view · send_panel · …
├── plugins/crc/       内置示例插件（同样的四层）
└── app/               组合根：bootstrap（装配）· cli（入口）· demo（无硬件演示）
tests/
├── architecture/      分层规则（可执行）
├── unit/              领域 / 应用 / 适配器单测（无 Qt、无硬件）
├── integration/       真实 loop:// / pair:// / PTY / 文件往返
└── gui/               pytest-qt 控件测试（offscreen，用 Fake 门面）
docs/                  本目录
scripts/probe_device.py 真机自检（PASS / SKIP / FAIL / WARN）
```

## 8. 错误处理与有界处理

**绝不假成功**：失败要么抛出（同步请求），要么经快照/NOTICE 如实到达界面（异步事件）。读超时不是错误
（`read()` 返回 `b""`），设备断开才是。错误分类表见 [serial-core.md](serial-core.md) 与
[serial-infrastructure.md](serial-infrastructure.md)。

落盘写失败**不算会话错误**：停止落盘、会话继续收发、快照里带 `CAPTURE_FAILED`、界面出现提示。

**一切随数据增长的东西都有界**，超限时显式标记而不是悄悄丢：

| 资源 | 上限 | 超限行为 |
|---|---|---|
| 行分帧的半行缓冲 | 4096 字节 | 强制切出一条记录，不丢字节 |
| 单次发送载荷 | 1 MiB | 拒绝（`ConfigError`） |
| `pair://` 每方向缓冲 | 1 MiB | 丢最旧字节并计数 |
| 桥接队列（工作线程 → GUI） | ≈20000 条记录 | 丢最旧并补发"已丢弃 N 条"NOTICE |
| 显示缓冲 `ReceiveBuffer` | 20000 条 / 4 MiB | 裁剪最旧并计数 |
| 接收控件文档块 | `setMaximumBlockCount` | Qt 自动丢弃最旧块 |
| 发送历史 / 定时重发 | 50 条 / 间隔 ≥ 20 ms | 拒绝或截断 |

## 9. 测试策略

| 层级 | 测什么 | 用什么替身 | 证明了什么 |
|---|---|---|---|
| `architecture` | 每一条 import | —— | 铁律没被破坏 |
| `unit` | 领域算法、聚合不变量、流水线、服务 | `FakeTransport`、`ManualClock` | 处理与载入逻辑正确，且不依赖 Qt |
| `unit`（表示层的纯部分） | 格式化器、记录缓冲 | —— | 显示段的文本逻辑正确，且不依赖 Qt |
| `integration` | 真实 pyserial `loop://`、`pair://`、PTY、落盘文件往返 | 无（真实适配器） | 适配器在真平台上成立 |
| `gui` | 控件行为、桥接线程切换、面板生命周期 | `FakeSerialApi`、`FakeToolHost` | 显示段只依赖门面；工作线程数据安全到达 GUI 线程 |
| `scripts/probe_device.py` | 真机环境 | 真实端口（需显式指定） | 部署环境可用 |

约定：全部离线可跑（`.venv/bin/python -m pytest -q`），Qt 测试用 `offscreen`，GUI 测试**从不**打开真实串口。
无硬件也能全功能演示：`EGT_MOCK=1`（见 [ADR-0007](adr/0007-pyserial-behind-transport-port.md)）。

## 10. 与平台开发公约的对应

| 公约条目 | 本仓库的落点 |
|---|---|
| 采样数据一律落盘到 `./sessions/<工具>_<时间戳>/` | `FileCaptureStore` → `<workspace>/sessions/serial_<时间戳>/*.bin|.log`，默认开启 |
| mock 后端全功能可跑 | `EGT_MOCK=1`：只列模拟设备，`sim://` 传输 |
| 真机自检四态协议、无硬件 SKIP 不报错 | `scripts/probe_device.py` |
| 绝不假成功、超时显式 | 写超时 `write_timeout`；错误显式分类；失败不吞 |
| 病态输入有界处理 | §8 的表 |
| 网络只绑 127.0.0.1 | 本原型不含任何监听服务（`socket://` 仅作为客户端连接） |
| 破坏性操作守卫 | MVP 不提供 DTR/RTS 手动控制等可能复位/影响硬件的操作（见 [NOTES](NOTES.md)） |

## 11. 原型阶段的已知边界

诚实地列出这个原型**没有**做的事：

- 只在 macOS（arm64）上做过实机验证；Windows / Linux 的代码路径按跨平台写但未实测。
- 布局持久化只覆盖窗口与壳层面板；串口会话面板是动态创建的，不记忆。
- 没有 DTR/RTS 手动控制、没有文件回放（`FileReplayTransport`）、没有协议解码器。
- 用户可见文案是硬编码简体中文，尚未做 i18n（文案已集中在 `messages.py`）。
