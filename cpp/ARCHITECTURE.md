# EGT-CPP 架构（目标形态）

> 结论来自 2026-12-10 的调研：Qt Widgets 自绘 + 静态接口注册 + 分层静态库 +
> 每服务单属主线程。Python 版是行为规格，不是对象布局的模板。

## 1. 依赖方向

```
app (composition root: CLI, 注册模块, 关机)
 └─ shell (MainWindow: 页签/活动栏/日志/状态栏)
     └─ platform (IToolModule / IToolHost / ServiceRegistry)
         └─ core (SourceHub 源目录 / RingBuffer / SeriesBuffer / RawSource DTO / LogBus)
             └─ Qt Core

tools/<x> (静态库)
 ├─ domain        纯 C++/Qt Core，无 Widgets、无 I/O
 ├─ application   用例门面 + worker + 有界队列 + 快照；不链接 Widgets
 ├─ infrastructure 串口/文件/socket/Qt 适配器，实现 application 端口
 └─ presentation  QWidget/桥；只认本工具 facade 与 DTO

tools 之间：只经对方发布的 application 接口（当前是 `egt::IRawSource`）；
消费者在己方 infrastructure 写适配器。domain/application 不 import 别的工具。
平台与 core 永不 import 工具。`core/source` 的源目录是 P1 铺路，尚未接线（见 §3.1）。
```

每个工具的目标名固定为 `egt_tool_<id>`，对外只暴露模块工厂：

```cpp
std::unique_ptr<egt::IToolModule> createXxxModule();
```

shell 的组合根显式创建这些工厂；默认不做 `QPluginLoader`。

## 2. 插件/服务契约

* `egt::IToolModule`：`id/title/glyph`、`activate(IToolHost&)`、`deactivate()`。
  工具在 `activate` 里注册页签、启动服务；**不得打开硬件端口**。
* `egt::IToolHost`：加/删页签、改标题、报告错误、日志、workspace、`ServiceRegistry`。
* `egt::ServiceRegistry`：构造注入的 `type_index -> shared_ptr<void>`，没有进程单例。
* 页签用 `PaneSpec{id, title, factory}`；动态多面板（绘图/热图/多连接）由工具在
  用户动作后 `addPane` / `removePane`。

## 3. 线程与数据流

```
source worker (串口/FILE/socket)
  → RawChunk / frame notice (listener 在 worker 线程调用，只入有界队列)
  → tool worker (解析/聚合/存储)
  → shared_ptr<const Snapshot> / 序号通知
  → bridge (40 ms 定时器，有界队列)
  → GUI 只读快照 / 按序号取数据
```

* 每个会话或服务一个属主线程；端口、文件、解析器、存储归它独占。
* 所有入口队列有界；溢出丢最旧并计数，界面如实显示。
* 锁内不调监听器、不进上游 source；回调只做入队。
* 关机顺序固定：绘图 → 热图 → 产测 → 网络 → 串口 → PPK2（按依赖调整）。

### 3.1 源目录（SourceHub，P1 铺路，尚未接线）

`core/source/SourceHub` 把"谁能喂数据"从具体工具里拿出来：生产者注册
`ISourceProvider`，发布 `SourceInfo`（带 provider 命名空间的 `id`、原生 `sessionId`、
kind、标题、时基、投递方式、能力、状态、说明）；消费者按 id 接入，不需要知道
字节来自串口、socket、RTT 还是文件。

* **Push**：实时通道在**自己的 worker 线程**上回调监听器，消费者只入有界队列并
  接受丢弃；**Pull**：消费者在自己的 worker 上 `read()`，有限文件因此无损。
* 打开硬件/连接是独立的 `ISourceOpener`，只读的消费者不可能顺手把端口打开。
* `id` 与 `RawChunk::sessionId` 分开：`id` 是目录内的唯一名（`serial:serial-1`），
  `sessionId` 是生产者自己的名字，消费者按它过滤。
* 目录只保存 provider、转发调用；"`unsubscribe` 返回后不再有回调"由每个 provider
  自己保证（串口适配器在自己的锁内 fan-out）。
* 现在的接入顺序：组合根创建 hub → 注册 `FileSourceProvider` 与
  `SerialSourceProvider` → 串口模块把 `sessionChanged` 连到
  `SourceHub::notifySourcesChanged()` → 绘图/热图/产测的 worker 改用
  `SourceInfo` + `attach`/`read`。本次只落地库与测试，未改任何工具界面。

`FileSourceProvider` 带文件 I/O，却放在 core：它只依赖 QtCore，而 core 不允许
import 工具；每个消费者都要同一个文件源，不能为此链接串口工具。若文件源以后长出
真正的 infrastructure（跟随增长文件、监听目录、远端路径），把它移进独立的
`egt_source_file` 库即可，调用方只认 `ISourceProvider` / `ISourceReader`。

## 4. 绘图/热图

* 渲染在 `QPainter`，列聚合在 GUI 查询层；GUI 只画 ≤ 屏幕宽度的桶。
* 原始环 + 多分辨率 min/max 历史（淘汰点不丢旧区间）；超过块上限两两合并。
* 可见窗口用二分索引：原始环按 x 定位首尾，历史块 `lower_bound` + 提前结束。
* 桶携带 first/last 与中心线，保证放大/平移时列间连续；gap 在桶上标
  `gapBefore`，中心折线在此断开。
* `SeriesCatalog` 按 `(sourceId, localIndex)` 分配稳定 slot（≤32），带颜色/
  可见性/增益/偏移；`PlotChart` 按 `SeriesBuffer::revision()` 与视口缓存桶数组。
* worker → GUI 经 `PlotBridge`（512 批 / 16 MiB / 40 ms），溢出丢最旧并标 gap。
* 绘图悬停经 `platform/RecordHighlighter.h` 跨工具导航：`PlotSourceWorker` 为每行数据
  带一个 `(x, 源 chunk 时间戳)` 锚点，`PlotPane` 按最近 x 找到时间戳，串口工具注册的
  `IRecordHighlighter` 在自己的文本视图里选中并滚动到最近记录。两边只认接口，不 import
  对方的 presentation。
* 绘图自己打开的串口/网络会话在断开时关闭；只接入（旁听）的会话保持原样。
* 串口视图的「暂停」只冻结显示：worker 继续接收、落盘，暂停期间的记录进入有界缓冲
  （20000 条 / 4 MiB），继续时按显示预算补回文本。暂停经 `platform/StreamPause.h`
  广播给绘图等消费者：绘图只关闭跟随最新，数据仍继续进入 `SeriesBuffer`，x 轴保持
  不动，鼠标才能稳定对应到文本记录；继续后曲线已包含暂停期间的全部数据。会话关闭后
  dock 不立即销毁，已收文本与高亮锚点保留供分析；用户再点「关闭面板」才移除。
* 未来换 `QOpenGLWidget`/QRhi 只改 `ISeriesRenderer` 实现，不动数据层。

## 5. 分层门禁

* CMake：`egt_tool_<id>` 不得链接 `egt_ui`/别的工具；application 不链接 Widgets。
* 测试：每个工具 `tst_<id>`；domain 用参考实现对拍；QImage 像素测试钉渲染；
  溢出/关机/线程属主各有测试。
* `cpp/tools/CMakeLists.txt` 只收录存在 `CMakeLists.txt` 的工具目录，新增工具不需要
  改根文件；shell 注册由组合根显式完成。

## 6. 迁移顺序

P0 平台契约（本文件）→ P1 串口（含 `IRawSource` 实现，最重，主线独占）→
P1' 绘图/热图接真实源（可先用 FakeRawSource 并行）→ P2 网络/固件/HCI（独立并行）→
P3 RTT/PPK2 → P4 产测（依赖串口与运行时）→ P5 主题/设置/布局/打包。

当前状态（2026-12-14）：P0/P1/P1'/P2/P3/P4 已完成并合入；P5 已有主题、设置持久化
与 macOS `.app` 打包，Windows 部署与签名未做。绘图 P0 优化（可见区间索引、
有界桥、gap 断线）与 P1（SeriesCatalog、每源 ParserRegistry）已合入并有测试；
`egt_sources` 源目录库与契约测试已合入，工具界面尚未接线。

新增九个静态工具插件（`cpp/tools/{debug,blebridge,imu,svd,qlog,tsprof,probe,bus,fwmerge}`）：
GDB 调试、BLE 桥、AMSP IMU、CMSIS-SVD、QuickLog、TSTRP 时间戳、调试探针、总线分析、
固件合并。各自一个 `egt_tool_<id>` 静态库，只经 `IToolModule`/`IToolHost` 与平台交互；
组合根用 `__has_include` 自动登记，新增目录不需要改 shell。离线测试由各自的 `tst_<id>`
覆盖；真实探针/BLE/IMU/烧录未验证，bus 仅 CSV/VCD，fwmerge 仅 HEX/BIN。

第三波补充：`debug` 增加 ELF 符号/`addr2line` 源码定位（domain 解析，infrastructure 读文件
与跑外部工具，application 只认端口）；`bus` 增加 VCD 与 Saleae 数字 CSV 导入；新增
`modbus` 主站插件（PDU/CRC/RTU/MBAP domain，一条 `modbus-worker`，TCP/RTU transport，
写功能警告）；新增 `headless/` 组合根：`egt_headless` 复用产测与串口工具，提供 CLI
（JSON/JUnit 报告）和只读 MCP stdio，只允许 `sim://` 端点，不碰真实硬件。
