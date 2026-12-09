# ADR-0013：共享字节源内核——一份 DTO / 端口 / 适配器，两个消费者

- 状态：已采纳（2026-12-10）
- 相关：[ADR-0002](0002-ingest-process-display-one-way-pipeline.md) · [ADR-0007](0007-pyserial-behind-transport-port.md) · [ADR-0008](0008-architecture-tests-enforce-layering.md) · [ADR-0011](0011-plot-reads-the-serial-facade-qpainter-chart-top-strip.md) · [ADR-0012](0012-heatmap-fixed-frames-worker-thread-tabbed-strip.md)

## 背景

绘图与热图都从"一条串口会话或一个文件"读字节。两个工具各自带了一份几乎相同的输入层：

| 文件 | plot | heatmap | 差异行 |
|---|---|---|---|
| `application/ports.py` | 88 行 | 88 行 | 18 |
| `infrastructure/serial_source.py` | 189 行 | 189 行 | 44 |
| `infrastructure/file_source.py` | 75 行 | 79 行 | 14 |
| `presentation/open_dialog.py` | 261 行 | 288 行 | 71 |

同一份缺陷（超长波特率、错形状设置、对话框泄漏）也修了两遍，其中绘图那份在评审后仍未同步。
"新增一种输入"要改两个工具的四层、两套 Fake 与对拍表，约 600–900 行 / 工具。

约束：载入 / 处理 / 显示分离；共享内核只依赖标准库；平台不 import 工具；工具之间只能到达对方的
`domain` / `application`；不新增第三方依赖；不改变已发布的工具门面。

## 决策

1. **共享词汇表放在 `egt.shared.sources`。** `SourceKind` / `SourceInfo` / `SourcePort` /
   `RawChunk`、`SourceError`、`RawSourceListener`、`SerialSourcePort` / `FileSourcePort` 只有一份；
   文件适配器 `FileSource` 与适配器消息也在这里。它只依赖标准库。
2. **串口工具发布现成的适配器。** `SerialFacadeSource` 移到
   `egt.tools.serial.application.serial_source`（串口上下文的 application 层，属于它对外的发布语言）：
   它包住 `SerialToolApi`，把记录筛成 `RawChunk`，把快照映射成 `SourceInfo`，并把会话的
   `encoding` / `line_framed` 填好。消费工具只给它一个 `tool_name`（用于一句"某工具打开的会话…"）。
   串口门面因此只在一个地方被认识，而不是两个。
3. **工具保留薄包装，不改既有 import。** `plot|heatmap/infrastructure/{serial_source,file_source}.py`
   与 `presentation/open_dialog.py` 变成 10–40 行的别名 / 子类；`application::{ports,dtos}.py`
   重新导出共享类型。工具门面的公开名字与签名不变，测试与文档里的路径继续有效。
4. **对话框上移到平台，作为可复用的端点 UI。** `SerialEndpointDialog` 只认一个两方法协议
   （`list_serial_ports` / `is_endpoint_busy`）与共享的 `SourcePort`；它自己不打开任何端口。
   它加入 `PLATFORM_API_MODULES`，工具的显示层可以取用；平台仍然不 import 工具。
5. **共享的是类型与实现位置，不是运行时。** 不加线程、不加队列、不加拷贝：字节仍在串口会话线程上
   到达，适配器仍只入消费工具自己的有界队列；`RawChunk` 与 `SourceInfo` 的对象数量不变。
6. **`SourceInfo` 的文本提示是可选字段。** `encoding` / `line_framed` 由串口适配器为所有消费者填写，
   读文本的绘图使用，读字节的热图忽略——避免为这两个字段再造一个子类型。

## 后果

* **正向**：
  * 两份约 1 400 行的重复输入实现（含两份适配器与两份对话框）收敛为约 1 000 行的单份实现
    （净减约 480 行）；两个工具不再各修一遍同一类缺陷
    （绘图对话框因此继承了热图评审里的位数上限、错形状设置与 `deleteLater` 修复）。
  * 以后新增字节来源（回放、TCP、BLE 透传）只写一个适配器 / 一个 provider 形状，两个消费者自动可用；
    新增消费者直接复用串口的消费套件。
  * `tests/unit/shared/test_sources.py` 用身份断言钉住"两个工具指向同一实现"，防止副本回潮。
* **代价与边界**：
  * `SourceInfo` 多了两个只对文本消费者有意义的字段；热图的快照比较会包含它们（默认值相同，
    只在会话编码/分帧变化时多一次结构快照）。
  * 平台的显示层多了一个串口端点对话框模块：它是 UI 工具，不含工具逻辑，但确实让平台多知道
    "串口端点"这一界面形态。
  * `SourceKind` 仍是封闭枚举（`SERIAL` / `FILE`）；能力化描述符（回放 / TCP 等）留给下一次扩展。
  * 两个工具各自的适配器测试仍保留（消费者一致性），共享测试只覆盖"同一实现"，不替代它们。

## 被否决的方案

| 方案 | 为什么没有采用 |
|---|---|
| 每个工具继续各写一份，只同步修复 | 复制品会继续漂移（本次评审已经出现：热图修了、绘图没修）；新增输入的成本仍是双份 |
| 共享内核里放串口适配器 | `egt.shared` 只依赖标准库，不能认识串口工具的 application |
| 把适配器放在 `egt.app` 或第三方包 | 组合根只装配，不应发布适配器；新包会破坏现有上下文边界 |
| 工具直接 import 另一个工具的 `infrastructure` | 违反分层规则（ADR-0008） |
| 在平台里做"源插件注册表 + 自动 UI" | 需要平台认识工具来源语义；本次只做共享内核，插件化留待第三个字节消费者出现时再评估 |
| 用共享的 `FakeApi` 代替两个工具各自的替身 | 两个门面（`PlotApi` / `HeatmapApi`）不同，替身必须逐格对拍各自的门面 |
