# 绘图数据流与性能架构

> 本文描述 C++ 版绘图的当前数据流、线程/缓冲边界、失败语义和优化路线。
> 代码入口：`tools/plot/`、`core/SeriesBuffer.*`、`core/RawSource.h`。

## 1. 目标

1. 一个图里同时显示多个来源（串口、TCP、Telnet、UDP、文件）的多条曲线。
2. 同一字节流里的不同消息（printf/正则/key=value/分隔列）能识别为不同曲线。
3. 数据规模增长时，GUI 不搬运、不遍历全部点；缩放到任意旧区间仍有数据。
4. 每个增长中的缓冲都有上限；丢弃必须显式可见，不能假成功。
5. 数据源、解析、聚合、绘制四段之间只通过 DTO 交互。

## 2. 数据流

```text
serial worker ─┐
network worker ─┼─ RawChunk ──→ PlotSourceWorker (per source, QThread)
file worker ───┘                  │  bounded queue 256 chunks / 8 MiB
                                  │  16 ms drain
                                  │  text buffer 1 MiB, 4000 lines/drain
                                  │  ParserSpec -> ParsedRow
                                  │  local series names -> 0..N
                                  ▼
                         SeriesBatch{series, name, sourceId, gap}
                                  │ Qt queued signal
                                  ▼
                         PlotBridge (512 批 / 16 MiB, 40 ms)
                                  │ 溢出丢最旧 + gap
                                  ▼
                         PlotPane (GUI) — SeriesCatalog 分配全局 slot
                                  │  name/color/visible/gain/offset
                                  ▼
                         SeriesBuffer (per slot, thread-safe)
                          raw ring 1M points + min/max history + gaps
                                  │  minMaxBuckets / valueAt
                                  ▼
                         PlotChart (QPainter, 60/30 Hz, ≤32 slots)
```

### 2.1 载入层

- 串口通过 `egt::IRawSource` 发布 RX 字节；网络源实现同一接口。
- 文件源由 `PlotFileWorker` 读取，当前旁路 `IRawSource`。
- 源只产生字节，不解释格式。

### 2.2 处理层

`PlotSourceWorker` 每源一个线程：

- 生产者线程回调只做 `QMutex` + 有界入队；
- 16 ms 定时器 drain；
- 文本缓冲、按行切分、丢弃串口 capture 的 TX/SYS 前缀；
- `parseRow()` 生成 `(name, value)`；
- 本地 series 名最多 8 条；
- 输出有界 `SeriesBatch`。

`PlotFileWorker` 在独立线程读 64 MiB 以内的文件，最多 200 万行。

### 2.3 显示层

`PlotChart` 不接触任何源；它持有每 slot 的 `SeriesBuffer`，固定频率重绘：

- `SeriesCatalog` 把 `(sourceId, localIndex)` 映射到稳定 slot，保留名称、颜色、
  显示开关、增益与偏移；slot 按需分配，最多 32；
- `minMaxBuckets(xMin,xMax,plotWidth)` 返回每像素 min/max 和 `gapBefore`；
- 绘制包络竖线和中心线；遇到 gap 先 flush 当前折线，缺口后的第一个样本另起一段；
- hover 通过 `valueAt(x)` 二分查找；隐藏曲线不参与自动量程与读数；
- x/y 坐标、缩放、平移、跟随最新、双击跟随最新。

`SeriesBuffer` 的 y 变换为 `y' = y * gain + offset`，原始点不改写。`revision()` 在
追加、清空、接受变换与 gap 时递增，供后续渲染缓存使用。

### 2.4 悬停联动串口文本

`PlotSourceWorker` 在解析每行时记录 `TextAnchor{x, chunk.monotonicNs}`，随该轮第一条
`SeriesBatch` 过桥。`PlotPane` 按源保留有界锚点（20 万条）。`PlotChart` 在鼠标移动时
选出离指针最近的可见曲线并发出 `hovered(slot, x, y, inside)`；`PlotPane` 用 slot 找到
源，二分锚点得到时间戳，再经 `platform/IRecordHighlighter` 请求串口工具定位。串口
`SerialSessionView` 只保留最近 2000 条记录，并把每条记录存成**从未淘汰坐标系的绝对块号**；
查询时减去累计淘汰块数。新批次继续追加或前面的最大块数淘汰都不会让旧锚点漂移。
命中后选中记录、`centerCursor()` 滚动并加 1.4 s 高亮。鼠标离开图表时清除高亮，并在
原本跟随最新行的情况下滚回底部。

串口视图的暂停会经 `platform/StreamPause.h` 通知所有消费者：绘图关闭跟随最新，
x 轴不再随新数据移动，但数据继续进入 `SeriesBuffer`，所以继续后曲线已包含暂停期间
的全部数据。串口文本把暂停期间的记录放进有界缓冲（20000 条 / 4 MiB），继续时按显示
预算补回；超过缓冲上限的旧记录会提示并依赖落盘文件。这样悬停 x、串口文本和高亮在
暂停期间静止，可以逐点比对，继续后两边都不会缺一段。

## 3. 有界预算

| 缓冲/集合 | 上限 | 超限行为 |
|---|---|---|
| 每源原始队列 | 256 块 / 8 MiB | 丢最旧，计 `droppedBytes`，标 gap |
| 每源文本缓冲 | 1 MiB | 丢头部字节，标 gap |
| 每批解析行数 | 4000 | 余量留到下一 drain |
| 文件 | 64 MiB / 200 万行 | 拒绝/停止并提示 |
| 曲线原始环 | 1,048,576 点/曲线 | 折入 256 点历史块 |
| 历史块 | 8192/曲线 | 两两合并，保留 x 范围 min/max |
| 每曲线 gap 标记 | 4096 | 丢最旧标记（旧缺口可能重新连线） |
| PlotBridge | 512 批 / 16 MiB | 丢最旧，计数并标 gap |
| 全局曲线 | 32 slot | 新序列忽略并在状态行提示 |
| 刷新 | 60/30 Hz | 面板隐藏时停止 |

## 4. 空洞与丢失

`SeriesBatch.gap` 表示这一批数据之前有已知缺口，来源包括 `RawChunk.gap`、源队列
或文本缓冲溢出、`PlotBridge` 溢出。`SeriesBuffer` 保存有界 gap 列表，
`minMaxBuckets` 把 gap 标到下一像素列；`PlotChart` 在该列 flush 中心折线，缺口后
的第一个样本另起一段。若 gap 所在列没有样本，断线会一直挂起到下一个有样本的列。

## 5. 当前性能事实

- 画布不遍历百万点：每像素只画 min/max。
- 可见窗口查询已经是索引的：原始环二分、历史块 lower_bound，0.1% 视口约
  0.013 ms（8×1M 点）；全范围查询仍是 O(可见原始点)，约 1.9 ms/1M 点。
- `valueAt()` 对原始环是二分查找，hover 很便宜。
- 60/30 Hz 固定重绘与数据频率解耦；`PlotChart` 按 `(revision, xMin, xMax, 像素宽)`
  缓存每曲线桶数组，静态画面只重画、不重新折叠。32 条曲线、1400 px 时缓存约 1 MB。
- 每源一个线程/定时器，源多时线程数线性增长。

## 6. 已完成 / 待做

### 已完成（P0）

1. **可见区间索引**：原始环二分、历史块 lower_bound/提前结束。
2. **revision + 渲染缓存**：追加/清空/变换/gap 递增；`PlotChart` 按 revision 与
   视口缓存每曲线桶数组，空闲重绘不重新聚合。
3. **有界 PlotBridge**：512 批 / 16 MiB，40 ms 排空，溢出丢最旧并标 gap；
   源 worker 与文件 worker 都走它。
4. **gap 进入绘制**：中心折线在缺口处断开，状态栏显示桥丢弃批数。

### 已完成（P1）

1. **SeriesCatalog**：`(sourceId,localIndex) -> slot` 按需分配（≤32），带名称、
   颜色、可见性、增益、偏移；曲线对话框编辑全部字段；断开源时释放其 slot。
2. **每源 ParserSpec**：`ParserRegistry` 按源键保存并校验解析配置；接入时使用
   该源的配置，应用时只重配选中的运行源。
3. **SourceHub 库**：`egt_sources` + `SourceHub` + `FileSourceProvider` +
   `SerialSourceProvider` 及 18 个契约测试；工具界面尚未接入。

### 待做（P1/P2）

1. 把绘图/热图/产测的源接入 `SourceHub`；多文件源、源断开自动收敛、按源暂停。
2. 把 8×1M 窄视口基准纳入 CI 阈值；补多源/桥溢出的长时间压力测试。
4. 解析长行/正则复杂度上限、pattern cache 上限。
5. 可选把聚合移到独立 plot store 线程，GUI 只画不可变 RenderFrame。

## 7. 验收标准

- 8×1M 点、窄视口，单帧聚合不随总点数线性增长（`tst_core` + `egt_bench`）。
- 桥溢出后队列有界且下一批带 gap（`tst_plot_bridge`）。
- gap 标到正确像素列，中心线断开（`tst_core::gapsMarkTheBucketsTheyFallInto`、
  `tst_plot_bridge::marksTheNextDeliveryAfterOverflow`）。
- 两个源同时绘图、各自曲线名/数值正确（`tst_plot::paneShowsSerialAndNetworkSourcesTogether`）。
- 32 条曲线可分配 slot，颜色/可见性独立（`tst_plot::chartSupportsMoreThanEightSeries`、
  `tst_series_catalog`）。
- 所有测试离线；测试不打开真实端口。
