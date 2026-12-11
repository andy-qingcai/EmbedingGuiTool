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
                                  │ Qt queued signal / PlotBridge
                                  ▼
                         PlotPane (GUI) — source/local -> global slot
                                  │
                                  ▼
                         SeriesBuffer (per curve, thread-safe)
                          raw ring 1M points + min/max history
                                  │  minMaxBuckets / valueAt
                                  ▼
                         PlotChart (QPainter, 60/30 Hz)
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

`PlotChart` 不接触任何源；它持有每曲线的 `SeriesBuffer`，固定频率重绘：

- `minMaxBuckets(xMin,xMax,plotWidth)` 返回每像素 min/max；
- 绘制包络竖线和中心线；
- hover 通过 `valueAt(x)` 二分查找；
- x/y 坐标、缩放、平移、跟随最新、双击跟随最新。

`SeriesBuffer` 的 y 变换为 `y' = y * gain + offset`，原始点不改写。

## 3. 有界预算

| 缓冲/集合 | 上限 | 超限行为 |
|---|---|---|
| 每源原始队列 | 256 块 / 8 MiB | 丢最旧，计 `droppedBytes`，标 gap |
| 每源文本缓冲 | 1 MiB | 丢头部字节，标 gap |
| 每批解析行数 | 4000 | 余量留到下一 drain |
| 文件 | 64 MiB / 200 万行 | 拒绝/停止并提示 |
| 曲线原始环 | 1,048,576 点/曲线 | 折入 256 点历史块 |
| 历史块 | 8192/曲线 | 两两合并，保留 x 范围 min/max |
| 全局曲线 | 8（当前） | 新曲线忽略 |
| 刷新 | 60/30 Hz | 面板隐藏时停止 |

## 4. 空洞与丢失

`SeriesBatch.gap` 表示这一批数据之前有已知缺口。当前已由源队列/文本缓冲溢出和
`RawChunk.gap` 产生；消费者应在曲线中打断连线，而不是跨空洞连接。显示侧仍未完全
消费该标志，属于 P0 的剩余工作。

## 5. 当前性能事实

- 画布不遍历百万点：每像素只画 min/max。
- 但 `SeriesBuffer::minMaxBuckets()` 仍会扫描全部历史块和全部原始点，即使视口只占
  很小一段；这是当前最重要的 GUI 线程代价。
- `valueAt()` 对原始环是二分查找，hover 很便宜。
- 60/30 Hz 固定重绘与数据频率解耦；数据静态时仍会重绘，可以用 revision + render cache 跳过。
- 每源一个线程/定时器，源多时线程数线性增长。

## 6. 优化阶段

### P0（正在做）

1. **可见区间索引**：原始环按 x 二分定位视口首尾；历史块 lower_bound/提前结束；
   窄视口不再扫全部点。
2. **revision/render cache**：`SeriesBuffer` 提供数据版本；GUI 缓存
   `(xMin,xMax,width,revision,transforms)` 对应的渲染结果，静态画面不重复聚合。
3. **有界 PlotBridge**：worker → GUI 之间 512 批次/16 MiB，溢出丢最旧并标 gap；
   GUI 卡顿不会让 Qt 事件队列无限增长。
4. **gap 进入绘制**：中心线在 gap 处断开；状态栏/曲线计数可见。

### P1

1. **SeriesCatalog**：`(sourceId,localIndex) -> global slot` 动态分配，超过 8 条、
   独立颜色/可见性/增益/偏移/来源名，替代 PlotPane 的硬编码映射。
2. **SourceHub**：串口、网络、文件统一发布为 `SourceInfo`/push/pull 源；绘图不再
   私有持有网络实现，网络调试等工具打开的会话可以被绘图接入。
3. **每源 ParserSpec**：source → parser 配置表；不同串口/网络会话使用不同格式。
4. 多文件源、源断开自动收敛、按源暂停/恢复。

### P2

1. 多源映射、gap、队列/桥溢出、窄视口查询的回归测试。
2. 8×1M 点 + 窄视口 + 多源基准，纳入 CI 阈值。
3. 解析长行/正则复杂度上限、pattern cache 上限。
4. 可选把聚合移到独立 plot store 线程，GUI 只画不可变 RenderFrame。
5. 需要时再把 `ISeriesRenderer` 换成 QRhi/OpenGL；当前优先数据查询而不是画布。

## 7. 验收标准

- 8×1M 点、窄视口，单帧聚合不随总点数线性增长（P0 索引）。
- GUI 卡顿 1 s 后恢复，桥队列有界且曲线有可见 gap（P0 桥）。
- 两个源使用两种 printf 格式，各自曲线名/数值正确（P0/P1 parser）。
- 32 条曲线仍可分配 slot，颜色/可见性独立（P1 catalog）。
- 所有测试离线；测试不打开真实端口。
