# 架构决策记录（ADR）

每个决策一篇：背景、决策、后果、被否决的方案。决策被取代时新增一篇并在旧文标注"已被 ADR-xxxx 取代"，不删旧文。

| 编号 | 决策 | 一句话 |
|---|---|---|
| [0001](0001-ddd-four-layers-per-bounded-context.md) | 按限界上下文划分，上下文内 DDD 四层 | 边界先于实现存在 |
| [0002](0002-ingest-process-display-one-way-pipeline.md) | 载入 → 处理 → 显示单向三段管线 | 三个类型钉死三段 |
| [0003](0003-single-owner-worker-thread-per-session.md) | 每个会话一个独占工作线程 | 唯一属主，领域对象无锁 |
| [0004](0004-bridge-between-worker-and-gui.md) | 有界队列 + 定时器攒批的桥接 | 显示可有损但显式，采集无损 |
| [0005](0005-plugin-contract-dock-panes.md) | 插件契约与停靠面板 | 用 QMainWindow 的停靠体系 |
| [0006](0006-sampling-data-always-lands-on-disk.md) | 采样数据一律落盘 | 挂在处理段，默认开启 |
| [0007](0007-pyserial-behind-transport-port.md) | pyserial 藏在端口之后 + 虚拟后端 | `EGT_MOCK=1` 无硬件全功能 |
| [0008](0008-architecture-tests-enforce-layering.md) | 可执行的架构测试 | 走捷径会让测试变红 |
| [0009](0009-short-polling-reads-not-cross-thread-cancel.md) | 短超时轮询读 | 不做跨线程取消 |
| [0010](0010-ppk2-ported-protocol-stack-numpy-only-in-infrastructure.md) | PPK2：自研协议栈（从 ppk2_mcp 移植），numpy 只在基础设施层，供电操作必须确认 | 唯一会动硬件的工具，多说“不知道” |
| [0011](0011-plot-reads-the-serial-facade-qpainter-chart-top-strip.md) | 绘图：经串口门面取数（从不自己开端口），QPainter 自绘，X 轴按行序号，面板停靠为顶部横带 | 消费兄弟上下文的发布语言，不占有硬件 |
| [0012](0012-heatmap-fixed-frames-worker-thread-tabbed-strip.md) | 热图：二进制定长帧、帧数据不过桥、一条工作线程、顶部横带里的标签 | 一次只显示一帧，序号比数据便宜 |
| [0013](0013-shared-source-kernel.md) | 共享字节源内核：一份 DTO / 端口 / 适配器，两个消费者 | 共享词汇与实现位置，不共享运行时 |
| [0014](0014-vscode-shell-activity-bar-editor-tabs.md) | VS Code 式工作台：活动栏、侧栏、编辑器页签、底部面板 | 固定层级替代可拖拽 dock |
| [0015](0015-editor-columns-and-multi-connection-socket.md) | 每个 `SPLIT` 面板一列；网络调试每个连接一个独立服务 | 串口/网络连接真正同时可见 |
| [0016](0016-autotest-json-plans-worker-reports.md) | 产测自动化：JSON 计划、一条 worker、报告自动落盘 | 指令用数据扩展，结论自动留证据 |
| [0017](0017-autotest-variables-control-flow-visual-editor.md) | 产测变量、条件/循环与可视化编辑器 | 读-判-写可表达，流程可点出来 |
| [0018](0018-cpp-qt6-static-modules-and-plot-history.md) | C++/Qt6：静态模块、源 ADT、多分辨率绘图历史 | 旧数据降分辨率不丢区间，工具并行迁移 |
