# EGT — 项目指路（给在此仓库工作的 AI agent）

> 先读这一页，再按链接深入。公约来源：`~/mcp_gen/PLATFORM-CONVENTIONS.md`（开发公约）与 `~/study/AI嵌入式平台/多agent评审框架.md`（评审标准）。

## 这是什么

EGT（Embedded GUI Toolbench）：跨平台、可插拔的嵌入式 GUI 工具箱（PyQt6 + pyserial）。
一个工具无关的工作台外壳 + N 个工具。当前工具：**串口调试**（多串口同时收发）、**CRC 计算**（示例插件）。

## 铁律（高于一切）

**数据的载入 / 处理 / 显示必须分离解耦。** `DataChunk → StreamRecord → str` 单向流动。

- 领域层纯 Python，零第三方依赖；Qt 只准出现在 `presentation` 与组合根；pyserial 只准出现在 `egt/tools/serial/infrastructure`。
- 串口显示层对应用层只准 import `facade` / `dtos` / `ports`。
- 平台永不 import 工具；工具之间只准到达对方的 `domain` / `application`。
- **这些不是口头约定**：`tests/architecture/test_layering.py` 检查每一条 import。改完代码先跑它。

## 常用命令

```bash
cd /Users/andylos/project/embeding_gui_tool
.venv/bin/python -m pytest -q                          # 全量测试（全离线，Qt 用 offscreen）
.venv/bin/python -m pytest tests/architecture -q       # 只跑分层规则
.venv/bin/ruff check src tests                         # 必须 0 error
.venv/bin/python -m egt                                # 启动工作台（真实串口）
EGT_MOCK=1 .venv/bin/python -m egt --demo              # 无硬件：自动打开三个模拟串口会话
.venv/bin/python scripts/probe_device.py               # 真机/环境自检（PASS/SKIP/FAIL/WARN）
```

依赖只装进本仓库 `.venv`（`python3 -m venv .venv && .venv/bin/pip install -e ".[dev]"`）。**不要新增第三方依赖**，除非用户明确要求；标准库能解决的不加依赖。

## 改代码前必读（契约）

| 要改什么 | 先读 |
|---|---|
| 插件/工具如何接入 | `src/egt/platform/presentation/api.py` → [docs/plugins.md](docs/plugins.md) |
| 串口的用例门面（显示层唯一允许对话的接口） | `src/egt/tools/serial/application/facade.py`（docstring 即规格） |
| 字节来源 / 落盘 / 枚举的端口 | `src/egt/tools/serial/application/ports.py` |
| 串口的值对象与数据模型 | `src/egt/tools/serial/domain/{config,stream,session}.py` |
| 整体设计与"为什么这样" | [docs/architecture.md](docs/architecture.md) → [docs/adr/](docs/adr/README.md) |
| 统一语言（术语表） | [docs/ddd/02-serial-tool-model.md](docs/ddd/02-serial-tool-model.md) |

**契约只增不改**：上述文件的公开名字与签名已被多层依赖；要改就做增量扩展并同步所有使用方与文档。

## "我想做 X，应该动哪里"

| X | 动哪里 | 不许动 |
|---|---|---|
| 新增一个工具 | 新建 `egt/tools/<x>/` 或 `egt/plugins/<x>/`，四层照抄；自足工具走 entry point `egt.tools`，需要注入服务的在 `egt/app/bootstrap.py` 显式注册 | 平台代码 |
| 新的字节来源（TCP、USB…） | `serial/infrastructure` 新增 `TransportFactory`，在组合根的 `CompositeTransportFactory` 里登记 | domain / application / presentation |
| 新的切包规则（协议帧） | `serial/domain/framing.py` 新增 `Framer` + `create_framer` 分支 | 其它一切 |
| 新的显示格式 | `serial/presentation/formatters.py` 新增 `RecordFormatter` | 处理与载入 |
| 改界面文案 | 各 presentation 模块里的中文字符串；会话生命周期文案集中在 `serial/application/messages.py` | —— |
| 改落盘格式 | `serial/infrastructure/binlog.py`（同步改文档与往返测试） | —— |

## 线程模型（改串口代码前必须理解）

每个会话一个工作线程，**独占** transport、聚合根、分帧器、落盘 sink（所以它们无锁）。
GUI 线程只经门面发请求（命令队列进）；工作线程经 `SessionListener` 回调出——**回调在工作线程上**，表示层必须经 `SessionBridge` 搬到 GUI 线程。详见 [ADR-0003](docs/adr/0003-single-owner-worker-thread-per-session.md)、[ADR-0004](docs/adr/0004-bridge-between-worker-and-gui.md)。

## 测试纪律

- 全部离线可跑；**绝不打开真实串口**，尤其不要碰 `/dev/cu.debug-console` 与 `/dev/cu.Bluetooth-Incoming-Port` 这类系统端口。真机验证只走 `scripts/probe_device.py` 且必须由用户显式指定 `--port`。
- GUI 测试用 pytest-qt（`qtbot`）+ offscreen；表示层测试用 Fake 门面（`tests/gui/serial/fake_api.py`），不接真服务。无界面的端到端测试用 `tests/support/fake_transport.py` 或 `sim://`。
- 每个模块覆盖 正常 / 边界 / 失败；等待用轮询 helper（≤3 s），不用固定 sleep。
- 任何随数据增长的缓冲都要有上限并在超限时显式标记。

## 约定

- 代码标识符/注释/docstring 用英文；**用户可见文案与文档用简体中文**。
- 开发机可能是 3.12/3.14，但代码必须兼容 **Python 3.10**（不用 `StrEnum`、`tomllib`、`typing.Self`、PEP 695 语法等）。
- 采样数据一律落盘到 `<workspace>/sessions/<工具>_<时间戳>/`；网络服务若有的话只绑 127.0.0.1。
- 失败绝不假成功：同步请求抛错，异步事件如实到达界面。
- 提交：原子提交，信息写清"做了什么 + 为什么"；无 remote 不 push。
- **不要把本仓库自行注册进 ZCode 配置**（`~/.zcode/`），由用户评审后决定。

## 文档索引

| 文档 | 内容 |
|---|---|
| [docs/architecture.md](docs/architecture.md) | 架构总览（权威入口） |
| [docs/ddd/](docs/ddd/) | 上下文地图、串口工具领域模型、平台模型 |
| [docs/adr/](docs/adr/README.md) | 9 篇架构决策记录 |
| [docs/serial-tool.md](docs/serial-tool.md) | 串口工具用户指南 + 显示阶段设计 |
| [docs/serial-core.md](docs/serial-core.md) | 串口领域模型与应用层实现 |
| [docs/serial-infrastructure.md](docs/serial-infrastructure.md) | 适配器、错误分类、binlog 格式、虚拟端点 |
| [docs/platform.md](docs/platform.md) · [docs/plugins.md](docs/plugins.md) | 平台设计 · 插件开发指南 |
| [docs/crc-tool.md](docs/crc-tool.md) | CRC 插件（最小可用插件参考实现） |
| [docs/NOTES.md](docs/NOTES.md) · [docs/LEARNINGS.md](docs/LEARNINGS.md) | 怪癖与坑 · 反思日志 |
