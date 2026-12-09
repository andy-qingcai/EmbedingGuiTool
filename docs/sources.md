# 共享字节源内核 `egt.shared.sources`

`egt.shared.sources` 是"字节从哪来"的共享词汇表：数据源的值对象、出站端口、文件块读取器、
以及各适配器自己产生的中文句子。它只依赖标准库——没有 Qt、没有 pyserial、不认识任何工具。

**它不是一个框架。** 一个工具仍然拥有自己的端口、工作线程、有界队列与处理流水线；共享的
只是那些两个工具曾经各写一份、且 85–95% 相同的东西：两份约 1 400 行的重复实现收敛成约
1 000 行的单份实现（净减约 480 行），后续只需维护一份。

## 1. 为什么存在

绘图与热图都从"一条串口会话或一个文件"读字节。归一化前，每个工具各有一套：

| 部件 | 归一化前 | 归一化后 |
|---|---|---|
| 源 DTO（`SourceKind` / `SourceInfo` / `SourcePort` / `RawChunk`） | 两份（`plot`、`heatmap` 的 `application/dtos.py`） | 一份：`egt.shared.sources.model`；两个工具重新导出 |
| 源端口（`SerialSourcePort` / `FileSourcePort` / `RawSourceListener` / `SourceError`） | 两份（各 88 行，仅 18 行不同） | 一份：`egt.shared.sources.ports` |
| 串口门面适配器 | 两份（各 189 行，44 行不同） | 一份：`egt.tools.serial.application.serial_source`（串口工具发布） |
| 文件适配器 | 两份（75 / 79 行，14 行不同） | 一份：`egt.shared.sources.file.FileSource` |
| 适配器中文消息 | 两份 | 一份：`egt.shared.sources.messages`；工具消息模块重新导出 |
| 打开串口对话框 | 两份（261 / 288 行，71 行不同） | 一份：`egt.platform.presentation.serial_endpoint_dialog`；工具只给前缀与措辞 |
| 去重守卫 | —— | `tests/unit/shared/test_sources.py` 断言两个工具指向同一实现；架构规则新增共享内核与平台对话框的正反例 |

## 2. 组成

```
egt/shared/sources/
├── model.py       SourceKind · SourcePort · SourceInfo · RawChunk
├── ports.py       SourceError · Unsubscribe · RawSourceListener · SerialSourcePort · FileSourcePort
├── messages.py    适配器自己产生的中文句子
└── file.py        FileSource（64 KiB 块；上限；错误分类）
```

串口一侧的适配器是**串口工具发布的消费套件**：

```
egt/tools/serial/application/serial_source.py
    SerialFacadeSource(serial_api, *, tool_name="本工具")
        列会话 / 列端口 / 开（capture=True）/ 关 / 订阅
```

平台的端点对话框：

```
egt/platform/presentation/serial_endpoint_dialog.py
    SerialEndpointDialog(api, settings, *, settings_prefix, title,
                         endpoint_placeholder, label_placeholder, thread_name, parent)
        只收集 endpoint / baudrate / label；后台枚举端口；自己不打开任何东西
```

两个工具各留一个薄包装（`plot|heatmap/infrastructure/serial_source.py`、
`.../file_source.py`、`presentation/open_dialog.py`），保持既有 import 路径与各自的名字；
实现只有一份。

## 3. 规则

1. **端口属主不变。** `open` 永远经串口服务；共享适配器不碰 pyserial，也不自己 `open()` 端口。
2. **所有权与落盘语义留在适配器。** 串口工具发布的自开会话默认 `capture=True`；`detach` / 换源 /
   `shutdown` 关闭自开的会话，只读的会话不动。这些规则没有因为共享而泛化。
3. **适配器只搬字节。** `RawChunk` 不解释内容；行 / 帧 / 数值属于消费工具的 domain + application。
4. **不增加运行时层。** 共享的是类型与实现位置，不是线程或队列：字节仍在串口会话线程上到达，
   适配器仍只入消费工具自己的有界队列。对象数量与拷贝次数不变（甚至因为类型合并而更少）。
5. **`SourceInfo` 的文本提示是消费者提示。** `encoding` / `line_framed` 只对读文本的工具（绘图）
   有意义，字节工具（热图）忽略；串口适配器为两类消费者都填好。
6. **平台不 import 工具。** 端点对话框只认一个两方法的协议（`list_serial_ports` /
   `is_endpoint_busy`）与共享的 `SourcePort`；它通过 `PLATFORM_API_MODULES` 发布给工具的显示层。

## 4. 新增一种来源 / 一个消费者

* **新增一种字节来源**（例如采集文件回放）：加一个 `SourceKind` 值、一个实现 `SerialSourcePort`
  或 `FileSourcePort` 形状的适配器（或一个新的端口协议），在组合根注入；消费工具只在
  `snapshot().sources` / 源栏里多一种显示。不复制 DTO，不复制 FileSource。
* **新增一个字节消费者**（第三个工具）：依赖 `egt.shared.sources` 的类型与端口；串口来源直接使用
  `SerialFacadeSource(serial_api, tool_name="…")`；文件来源使用共享 `FileSource`；自己的流水线与
  工作线程照旧。
* **PPK2 不进来**：它不是字节流（设备命令、电源状态、采样语义），继续使用自己的 `ProbeGateway`。

## 5. 测试地图

| 文件 | 钉住什么 |
|---|---|
| `tests/unit/shared/test_sources.py` | 去重本身：两个工具指向同一 DTO / 端口 / `FileSource`；串口适配器只发布一次；`SourceInfo` 的默认提示 |
| `tests/unit/plot/test_serial_source.py`、`tests/unit/heatmap/test_serial_source.py` | 两个消费者各自的串口适配器期望（映射、开/关、筛选、退订、可重入；绘图的 `encoding` / `line_framed`） |
| `tests/unit/plot/test_file_source.py`、`tests/unit/heatmap/test_file_source.py` | 文件适配器：精确字节、上限、首块之前的错误、句柄关闭、NUL 路径 |
| `tests/gui/platform/test_serial_endpoint_dialog.py` | 共享对话框：前缀、超长波特率、错形状设置、端口枚举、自己不打开 |
| `tests/gui/{plot,heatmap}/test_open_dialog.py` | 两个工具的前缀 / 标题 / 措辞与既有行为 |
| `tests/architecture/test_layering.py` | 共享内核只依赖标准库；平台对话框只被显示层取用；平台仍不 import 工具 |
