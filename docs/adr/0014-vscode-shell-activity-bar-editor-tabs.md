# ADR-0014：VS Code 式工作台——活动栏、侧栏、编辑器页签、底部面板

- 状态：已采纳（2026-12-10）
- 取代：[ADR-0005](0005-plugin-contract-dock-panes.md) 中的"用 QMainWindow 停靠体系"布局部分；
  [ADR-0011](0011-plot-reads-the-serial-facade-qpainter-chart-top-strip.md) 与
  [ADR-0012](0012-heatmap-fixed-frames-worker-thread-tabbed-strip.md) 的"顶部横带"措辞。
- 相关：[ADR-0008](0008-architecture-tests-enforce-layering.md) · [ADR-0013](0013-shared-source-kernel.md)

## 背景

旧壳层把工具面板做成可拖拽/浮动/并页的 `QDockWidget`：左侧工具箱 dock、顶部/右侧工具
dock、底部日志 dock、中央 1 px 占位。功能上可行，但用户反馈"布局不好看、不好操作"：

* 面板可被拖到任意边缘、浮动成窗口，恢复后位置难以预期；
* 串口会话用 `SPLIT` 并排，窗口最小宽度被多个面板叠加到 3900 px；
* 没有清晰的"工具—编辑器—日志"层级，活动工具只是左侧列表里加粗的一行。

VS Code 的布局是桌面工具的事实标准：活动栏选工具、侧栏放导航、编辑器页签放内容、
底部面板放日志、状态栏。用户明确要求按这种布局重做。

## 决策

1. **固定工作台，不再用 `QDockWidget` 布局工具面板。**
   * 左侧活动栏（52 px）：每个注册工具一个彩色圆角图标按钮，tooltip 带名称/快捷键；
   * 侧栏（可折叠/调宽）：只放该工具的 `PaneArea.LEFT` 面板；没有 LEFT 面板时隐藏
     （工具清单只在活动栏，不再重复一份）；
   * 编辑器：主页签组 + 分栏区。`TAB` 进主组；`SPLIT` 在分栏区新开一列
     （ADR-0015 把最初的“两组合一”扩展为每面板一列）；
   * 底部面板（可折叠/调高）：日志 tab + `PaneArea.BOTTOM` 面板；
   * 状态栏：工作区与临时错误。
2. **保持工具契约不变。** `PaneSpec.area/placement` 仍然表达工具意图：
   `LEFT → 侧栏`、`BOTTOM → 底部面板`、`TOP/RIGHT → 编辑器`、
   `SPLIT → 次编辑器组`。工具仍只通过 `ToolHost.add_pane` 拿页签。
3. **关闭语义不变。** 每个可关闭页签有一个主题化的小 ×；关闭 → 壳层移除页签并
   `deleteLater()` 面板 → `on_pane_closed` → 激活器记账 → 最后一个面板触发
   `module.deactivate()`。`handle.close()` 走同一条路。
4. **持久化改为 JSON。** `shell.geometry` 仍存窗口几何；`shell.state` 存侧栏/日志
   可见性、splitter 尺寸、当前编辑器页签、侧栏当前页签。损坏/缺字段容错。
5. **编辑器组的最小尺寸封顶。** QTabWidget 默认取最宽页面作为最小宽度；宽工具有
   701 px 的页面，两个组就会把窗口撑到 1500+。`_EditorTabs.minimumSizeHint` 返回
   180×120，窄窗口里页面裁切而不是把窗口撑出屏幕。
6. **主题样式表设在窗口，不设在 QApplication。** 应用级 stylesheet 在窗口销毁后
   仍持有 style animation，Qt 6.12 下下一次 `setStyleSheet` 会段错误（本仓库实测）。
   palette 仍设在 QApplication，QSS 由 `MainWindow.setStyleSheet` 下发。

## 后果

* **正向**：布局一眼可懂；活动栏/侧栏/页签/日志有明确层级；工具清单只有活动栏
  一处（侧栏只承载 LEFT 面板）；窗口最小宽度从
  3900 px 降到约 600 px；页签关闭/聚焦/布局持久化都有稳定身份；主题切换不重建面板。
* **代价**：
  * ~~`SPLIT` 不再意味着"每个面板都在屏"：次组只有一组页签，第 3 个串口会话仍是
    页签~~——已由 [ADR-0015](0015-editor-columns-and-multi-connection-socket.md)
    解决（每个 `SPLIT` 面板一列）。
  * 窄窗口里宽工具页面会被裁切（最小尺寸封顶的代价）。
  * 旧的 dock 拖拽/浮动能力被移除；用户不能再把面板拖到任意边缘。
  * 布局持久化不再是 `saveState()` 的不透明 base64，而是显式 JSON 字段；新布局
    字段要同步 `save_layout`/`restore_layout`。
  * 平台测试从"查 QDockWidget/停靠区域"改为"查侧栏/编辑器/底部页签"。

## 被否决的方案

| 方案 | 为什么没有采用 |
|---|---|
| 保留 docks，只换 QSS | 布局与操作问题不是配色；面板仍可拖乱、最小宽度仍叠加 |
| 只把右侧改成编辑器页签、保留左侧/底部 docks | 两套模型并存，用户仍要理解 dock 拖拽 |
| 引入 KDDockWidgets / Advanced Docking System | 新第三方依赖，且仍是"可拖拽 dock"而非 VS Code 固定层级 |
| 编辑器网格（任意行列切分） | 第一版只做两组；串口多会话先页签，后续再评估 |
