# 无头运行与 MCP（`egt_headless`）

> `egt_headless` 是 C++/Qt6 工程的无头组合根：复用产测自动化的计划解析、执行、判定与报告，
> 但只构造 `QCoreApplication`，不初始化 GUI。它给 CI、脚本和 MCP 客户端提供同一条执行路径；
> **没有新增任何计划语义**，计划仍由 `autotest/domain/plan.py` 的 C++ 对应实现校验。

## 1. 构建与运行

```bash
./cpp/scripts/build.sh                 # 全量构建，包含 egt_headless 与 tst_headless
./cpp/build/egt_headless --help
./cpp/build/egt_headless --version
```

CLI：

```bash
./cpp/build/egt_headless --plan plan.json --source sim://echo \
  --out /tmp/egt-run --json run.json --junit junit.xml --timeout-ms 300000
```

| 参数 | 含义 |
|---|---|
| `--plan <file>` | 产测计划 JSON；先用现有 `parsePlan` 校验，非法计划退出 2 |
| `--source <endpoint>` | **只接受 `sim://`**；`sim://echo` 是安全回显，不需要硬件 |
| `--port <endpoint>` | 用户点名的真实串口端点；不指定时不会打开任何真实端口 |
| `--baud <n>` | 1..50,000,000，默认 115200（模拟端点忽略） |
| `--out <dir>` | 工作区根目录；报告写到 `<dir>/sessions/autotest_<时间戳>/` |
| `--json <file>` | 额外写运行摘要 JSON（`egt-headless/run/v1`） |
| `--junit <file>` | 额外写 JUnit XML，供 CI 直接消费 |
| `--timeout-ms <n>` | 整体运行超时，100..3,600,000 ms，默认 300,000 |

退出码：**0** 全部通过；**1** 有失败/超时/运行错误；**2** 用法、计划或输出错误。

## 2. 报告

无论是否指定 `--json` / `--junit`，每次运行都写：

```
<out>/sessions/autotest_<时间戳>/
├── report.csv
├── transcript.log
├── plan.json
├── summary.txt
└── error.txt          # 仅在有运行级错误时出现
```

串口采集仍按串口工具自己的规则落在 `<out>/sessions/serial_*`。界面/日志只引用路径，
不把整份报告塞进 stdout。

`--json` 顶层字段：`schema`、`tool`（名称/版本）、`plan`（路径/名称/步骤数/重复/失败即停）、
`run`（status/state/exit_code/source/baud/起止时间/耗时/通过失败跳过数/是否超时/丢弃计数/
report_dir/error）、`results[]`（iteration/index/name/verdict/passed/attempts/elapsed_ms/
sent_hex/received_hex/error/path）。

`--junit` 生成 `<testsuites>` / `<testsuite>`；运行级错误写 `<error>`，超时写 `<system-err>`，
跳过的动作以合成 `<skipped>` 用例表示。

## 3. MCP（stdio）

```bash
./cpp/build/egt_headless --mcp stdio
```

一行一个 JSON-RPC 2.0 消息；stdout 只输出协议行，日志写 stderr；stdin EOF 退出 0。
已实现 `initialize`、`notifications/initialized`、`ping`、`tools/list`、`tools/call`。

| 工具 | 作用 | 边界 |
|---|---|---|
| `run_autotest` | 在 `sim://` 端点上运行计划，返回摘要 JSON | **拒绝真实端口**；完整报告写 `<outputDir>/sessions/` |
| `list_plans` | 列出目录下 `*.json` 计划 | 只读、不递归、条数有上限 |
| `version` | 返回工具名与版本 | 无副作用 |

请求串行执行（一次只跑一个计划），没有并发；没有 PPK2、烧录、擦除、上电、网络工具。
真实设备运行必须走 CLI 的 `--port`，由用户显式点名端点。

## 4. 安全边界

- 激活/构造不打开任何端口；只有显式 `--port` 或 `--source sim://` 才会创建会话。
- `--source` 的其它协议一律拒绝（包括 `tcp://` / `telnet://` / `udp://`）。
- MCP 的 `run_autotest` 同样只接受 `sim://`；这是只读自动化的硬边界，不提供“放开真实端口”的开关。
- 超时后先请求停止、等待 worker 收尾；报告与串口日志仍按已发生的数据落盘。
- 所有测试离线：`tst_headless` 用 `sim://` 与临时目录，不碰真实串口。

## 5. 已知边界

- 输出摘要内联最多 50 条结果，完整数据在 `report_dir`。
- MCP 消息串行处理；stdout 不能混入调试输出（日志必须走 stderr）。
- `egt_headless` 经 `egt_tool_autotest` / `egt_platform` 间接链接了 Qt Widgets，但只创建
  `QCoreApplication`，不会初始化 GUI。
- 未在 Windows/Linux 上执行；真实串口行为仍以 `scripts/probe_device.py` 与用户点名的
  `--port` 为准。
