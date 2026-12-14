# C++ 工具插件开发

> EGT-CPP 的“插件”是**静态工具模块**：每个工具一个 `egt_tool_<id>` 静态库，组合根在启动时
> 显式登记；没有 `QPluginLoader`，也没有运行时下载。这样打包、分层检查和离线测试都能在
> 编译期完成。新增工具不需要改平台代码。

## 1. 最小目录

```text
cpp/tools/<id>/
├── CMakeLists.txt          # add_library(egt_tool_<id> ...) + tst_<id>
├── module.h                # std::unique_ptr<IToolModule> create<Id>Module();
├── module.cpp              # id()/title()/activate()/deactivate()
├── domain/                 # 纯 QtCore，协议/算法/值对象
├── application/            # 用例、worker、端口、DTO
├── infrastructure/         # socket/serial/file 适配器
├── presentation/           # QWidget 面板、桥、格式化
└── tests/tst_<id>.cpp      # 离线 QtTest
```

工具之间不互相链接；需要串口/文件等共享能力时，使用 `core/RawSource.h` 的 `IRawSource`
或 `platform/ServiceRegistry` 里发布的服务。

## 2. 注册

1. `cpp/tools/CMakeLists.txt` 的发现列表加入 `<id>`（目录不存在时自动跳过）。
2. `cpp/app/BuiltinTools.cpp` 用 `__has_include("tools/<id>/module.h")` 包住 include 与
   `registry.add(create<Id>Module())`。
3. `module.cpp` 的 `activate()` 只建面板/服务，**绝不打开硬件**；`deactivate()` 停 worker、
   关自己打开的会话、取消订阅，且可重复调用。
4. 面板 id 用 `<id>.main`；设置 key 用 `<id>/...`；用户可见文案用简体中文。

## 3. 线程与桥

- GUI 线程只做控件与门面调用；IO/解析在 `QThread` worker 上。
- worker → GUI 用**有界**队列 + 定时器（参考 `PlotBridge` 40 ms / 512 批），溢出丢最旧并
  在界面显式提示，不能无限增长。
- 回调只入队/拷贝；锁内不调监听器、不碰控件。
- 所有增长缓冲有上限；采样/原始字节落盘由生产者负责，界面只引用路径。

## 4. 测试

- `tst_<id>` 链接 `egt_tool_<id>` + `Qt6::Test`，`QT_QPA_PLATFORM=offscreen`。
- 协议工具用**黄金向量**（CRC、帧、字段）和假 transport/GDB server；不要打开真实端口。
- UI 测试用 `findChild` + 轮询（≤3 s），不要固定 sleep。
- `python3 cpp/scripts/check_layers.py` 必须通过；新增顶层目录/传输 include 先看门禁规则。

## 5. 当前工具

| id | 名称 | 说明 |
|---|---|---|
| `serial` | 串口调试 | 多会话、分帧、落盘、暂停/保留文本 |
| `plot` | 绘图 | 多源、每源解析、32 slot、gap、悬停联动 |
| `heatmap` | 热图 | 二进制定长帧、回放 |
| `ppk2` | PPK2 | 功耗采集/统计 |
| `socket` | 网络调试 | TCP/UDP 回环 |
| `firmware` | 固件分析 | ELF/map |
| `rtt` | RTT 终端 | GDB Server |
| `hci` | HCI 日志 | btsnoop |
| `autotest` | 产测自动化 | JSON/可视化流程 |
| `crc` | CRC | 示例插件 |
| `debug` | GDB 调试 | 寄存器/内存/断点/单步/ELF 符号 |
| `blebridge` | BLE 桥 | nRF52840 UART 桥协议 |
| `imu` | IMU 调试 | AMSP 帧/曲线/姿态 |
| `svd` | SVD 寄存器 | CMSIS-SVD 解析/解码 |
| `qlog` | QuickLog | 压缩日志 + ELF 字典 |
| `tsprof` | 时间戳剖析 | TSTRP v2 |
| `probe` | 调试探针 | 外部 pyOCD/OpenOCD + 烧录 |
| `bus` | 总线分析 | CSV/VCD → UART/I2C/SPI |
| `fwmerge` | 固件合并 | HEX/BIN 稀疏镜像 |
| `modbus` | Modbus 主站 | TCP/RTU、PDU/CRC/MBAP |

> `cpp/headless/` 不是插件，是复用产测/串口工具的组合根（CLI + 只读 MCP），不提供
> `IToolModule`，也不应在工具列表里注册。

> 新插件的验收以“全量构建 + 自己的 tst_<id> + 层门禁”为准；没有真机的路径必须在界面/文档
> 中写明“未接真机”，不得用 mock 通过冒充硬件已验证。
