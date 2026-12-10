# EGT-CPP — C++/Qt6 性能工程（实验）

这是 EGT 的 **新 C++/Qt6 工程**，目标是长期性能优化；Python 版（仓库根目录）继续用于
快速实现功能和作为行为参照。当前 C++ 版是 **0.1.0 垂直切片**，不是功能对等版。

## 现在有什么

| 模块 | 状态 | 说明 |
|---|---|---|
| 工作台 shell | 可用 | 左侧工具栏（串口 / 绘图 / 热图）、中央页签、底部日志、状态栏 |
| 串口调试 | 可用 | `QSerialPort` 在独立线程；4 MiB 有界环形缓冲；GUI 16 ms 批量抽取；原始 `.bin` 落盘；内置 `sim://perf` 约 6.5 MB/s 模拟源 |
| 绘图（性能） | 可用 | C++ `SeriesBuffer`（100 万点/曲线环形）；每像素 min/max 包络；滚轮缩放、拖动平移、双击复位；1M 点基准按钮 |
| 热图（性能） | 可用 | 64×64（可调 8–256）× 60 fps 合成帧；`QImage` 最近邻绘制 |
| 插件契约 / 其余工具 | **未移植** | CRC、PPK2、网络、固件、RTT、HCI、产测等仍在 Python 版 |

## 性能设计

* **串口线程独占端口与落盘**：GUI 只从有界 ring 读，永不阻塞 `QSerialPort`；
  ring 满时丢最旧字节并计数（界面显示“丢弃”），而不是让内存无限增长。
* **显示按帧批量**：16 ms 定时器一次最多取 64 KiB；高吞吐时允许显示落后，
  采集线程不受影响。
* **绘图不在 paint 里遍历百万点**：`SeriesBuffer::minMaxBuckets` 在锁内把可见窗口
  折成“每像素一个 min/max”，paint 只画 ~1 个像素宽的竖线；滚轮/拖动只改 x 范围。
* **热图一帧一个 `QImage`**：单元格写入 `scanLine`，绘制一次 `drawImage`，不做逐格控件。
* 所有随数据增长的缓冲都有上限（ring/series/显示块数）。

## 构建（macOS arm64，已验证）

依赖：CMake ≥ 3.21、Ninja、C++20 编译器、Qt 6.5+（Widgets + SerialPort + Test）。
本机：

```bash
brew install qtbase qtserialport ninja cmake
./cpp/scripts/build.sh
```

或手动：

```bash
cmake -S cpp -B cpp/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="/opt/homebrew/opt/qtbase;/opt/homebrew/opt/qtserialport" \
  -DQt6SerialPort_DIR=/opt/homebrew/opt/qtserialport/lib/cmake/Qt6SerialPort
cmake --build cpp/build --parallel
ctest --test-dir cpp/build --output-on-failure
```

Windows x64（需在 Windows 上）：

```bat
cmake -S cpp -B cpp\build -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_PREFIX_PATH=C:\Qt\6.8.0\msvc2022_64
cmake --build cpp\build --parallel
ctest --test-dir cpp\build --output-on-failure
```

## 运行 / 基准

```bash
./cpp/build/egt_cpp                         # 工作台
./cpp/build/egt_cpp --demo                  # 串口模拟源 + 绘图 + 热图
./cpp/build/egt_cpp --demo --tab 1          # 直接看绘图
QT_QPA_PLATFORM=offscreen ./cpp/build/egt_bench
```

0.1.0 本机实测（macOS arm64，Release，Qt 6.12.1）：

| 操作 | 结果 |
|---|---|
| 追加 1,000,000 点 | 0.31 ms |
| 1,000,000 点折成 1200 个像素桶 | 中位 4.11 ms，p95 4.45 ms |
| 绘制 8 条 × 200,000 点 @1400×700 | 中位 1.29 ms，p95 1.51 ms |

这些是 C++ 路径的基准，不等于所有工具都已优化；串口真实高波特率、Windows 原生构建、
真实矩阵/绘图数据仍需实测。

## 目录

```
cpp/
├── CMakeLists.txt
├── app/                 main + benchmark
├── core/                RingBuffer、SeriesBuffer、LogBus
├── shell/               MainWindow
├── tools/serial/        SerialWorker / SerialSession / SerialPane
├── tools/plot/          PlotChart / PlotPane
├── tools/heatmap/       HeatmapWidget / HeatmapPane
├── tests/               QtTest（ring / series / buckets）
└── scripts/build.sh
```

## 从 Python 版迁移的路线

Python 版的行为、领域问题和测试是规格来源；不要照搬它的线程/对象布局。

1. **平台壳 + 插件契约**：`ToolModule`/`PaneSpec` 对应成 C++ 接口 + `QPluginLoader`
   （或静态注册），先只注册内置工具。
2. **串口核心**（最高优先）：分帧、落盘 binlog、会话状态机、发送队列；用 QtTest
   对拍 Python 的 `tests/unit/serial`。
3. **绘图 / 热图**：当前原型已具备性能骨架；接真实串口会话与解析器、回放/量程/配色。
4. **网络 / RTT / 固件 / HCI**：各自线程 + 有界桥；可参考 Python 的 `QThread`/队列设计。
5. **PPK2 / 产测自动化**：PPK2 需要协议栈与 npz 兼容性核对；产测可先做 JSON 解析 +
   变量/条件/循环执行器。
6. **打包**：macOS `macdeployqt`、Windows `windeployqt`；签名/公证仍待处理。

## 已知边界

* 未在真实串口/PPK2 上验证；串口路径只跑过 `sim://perf` 合成源。
* 没有插件动态加载、设置持久化、主题、布局持久化、i18n。
* 串口落盘只有原始 `.bin`，没有 Python 版的可读 `.log` 与 binlog 帧头。
* 绘图目前是性能演示（合成数据），尚未接串口行/帧解析；热图是合成帧。
* 只在 macOS arm64 构建过；Windows/Linux 需要对应 Qt 工具链与 CI 验证。
* Qt 6 使用 LGPLv3/GPL/商业授权；闭源分发需按 LGPL 动态链接或购买商业授权。
