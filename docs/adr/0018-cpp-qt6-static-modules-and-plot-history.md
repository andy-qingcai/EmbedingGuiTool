# 0018. C++/Qt6 性能工程：静态模块、源 ADT 与多分辨率绘图历史

* 状态：已接受
* 日期：2026-12-10
* 相关：[0002](0002-ingest-process-display-one-way-pipeline.md)、[0003](0003-single-owner-worker-thread-per-session.md)、[0004](0004-bridge-between-worker-and-gui.md)、[0013](0013-shared-source-kernel.md)

## 背景

Python 版在串口高吞吐、百万点绘图、热图高帧率下到达瓶颈，同时绘图的缩放/平移出现
“数据量大时旧区间不渲染”。需要在不放弃 Python 快速迭代的前提下，建立一个长期优化的
C++/Qt6 工程，并把 Python 版的全部内置工具迁移过去。

调研结论（2026-12-10）：

* 百万点/屏幕列用 **QPainter 自绘 + 列聚合**足够；QtCharts 不可用，QCustomPlot/Qwt 引入
  GPL/商业与额外依赖，OpenGL/QRhi 复杂度高。渲染后置在 `ISeriesRenderer` 后即可替换。
* 工具全是一方代码，**静态接口注册**即可；`QPluginLoader` 带来 Qt/C++ ABI、路径、签名与
  部署成本，且没有进程内隔离，默认不做。
* 绘图丢数据的直接原因（C++ 原型）：原始环淘汰旧点后永久丢弃；绘制只画孤立 min/max 竖线，
  不画相邻列连线；`resetView` 又立即把 x 范围切回“最近 10 秒”。

## 决策

1. **独立 `cpp/` 工程**，Python 版继续作为行为规格与快速功能实现；C++ 版做长期性能优化。
2. **平台契约与组合根**：`IToolModule` / `IToolHost` / `ServiceRegistry` 静态注册，
   每工具一个静态库，工具间只经发布的 application 接口（当前 `egt::IRawSource`）。
   默认不动态加载插件。
3. **每服务/会话一个属主线程**：入口有界队列，监听器只入队；快照用不可变 DTO/序号通知；
   GUI 经 40 ms 桥批量取。锁内不调监听器、不进上游源。
4. **绘图数据层**：原始固定环 + 有界多分辨率 min/max 历史（256 点/块，8192 块封顶，
   超限两两合并）。淘汰点只降分辨率、不丢 x 区间；每像素桶保留 min/max 并绘制中心连线。
   `resetView` 显示完整保留区间并停止跟随最新，跟随只在“开始/显式跟随”时启用。
5. **工作台用 QDockWidget**：每个工具面板是可拖动/拆分/浮动的 dock，日志也是 dock；
   串口每个会话一个独立 dock。页签拖出即浮动，可同时看多个工具；不采用固定编辑器页签。
6. **worktree 并行迁移**：先冻结平台契约与串口 `IRawSource`，再按工具开独立 worktree
   并行移植；每个工具只改自己的目录，主线负责合并、组合根登记与文档。

## 后果

* **正向**：百万点缩放/平移仍有包络；工具边界可执行为 `cpp/scripts/check_layers.py`；
  六个 worktree 并行完成 PPK2/网络/固件/RTT/HCI/产测，13 个 QtTest 全绿。
* **代价/边界**：
  * C++ 版只在 macOS arm64 构建；Windows/Linux 由 CI 准备但未执行。
  * 真实串口/PPK2/J-Link 未验证；串口用 `sim://`、网络用 loopback、其余用合成文件。
  * 绘图解析仍是文本数值行/`key=value`，没有 Python 的二进制 struct 规格；热图历史在
    GUI 侧有界保存；产测计划/重复设置未持久化；网络没有主动 UDP connect 模式。
  * PPK2 NPZ 写出与 numpy 对拍通过，但 C++ 读取器只支持 stored ZIP（Python 产物通常是
    deflate），跨实现回读仍有限制。

## 被否决的方案

| 方案 | 为什么没有采用 |
|---|---|
| 继续优化 Python/Qt 绘图 | 每帧全量扫描与 Python 对象开销在百万点下不可控 |
| QtCharts / QCustomPlot / Qwt | 性能或授权/依赖不合适 |
| QOpenGLWidget/QRhi 起步 | 复杂度和平台兼容成本高，先保留接口后置 |
| 动态 `QPluginLoader` | 一方工具无收益，ABI/部署风险高 |
| 直接改写 Python 的线程/对象布局到 C++ | Python 是行为规格，不是架构模板 |

## 验证

* `cpp/tests/tst_plot.cpp::resetViewShowsEveryRetainedRegion`：110 万点写入 100 万环、
  淘汰 10 万后复位，检查整幅十个竖条都有系列像素（旧实现左端空洞）。
* `cpp/tests/tst_core.cpp::summarizedHistoryKeepsOldRanges`：淘汰点的旧 x 区间仍可折叠出桶。
* `cpp/scripts/check_layers.py`：工具间 import、Widgets 进入 domain/application、传输
  只出现在 infrastructure 的规则；`cpp/scripts/build.sh` 与 CI 都执行。
* `cpp/scripts/build.sh`：13 个 QtTest（core/serial/plot/heatmap/crc/shell/app/ppk2/
  socket/firmware/hci/rtt/autotest）全部通过。
* `cpp/scripts/smoke.sh`：offscreen `--demo` + 绘图基准。
