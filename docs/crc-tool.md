# CRC 计算工具（`egt.plugins.crc`）

内置示例插件：一方面证明 EGT 插件机制成立（第二个独立工具走同一条 entry point 注册路径），另一方面对嵌入式工程师实用——拼串口帧时快速算 CRC 校验值。

## 用途与用法

页面进入中间编辑器页签（`PaneArea.RIGHT`），标题「CRC 计算」：

1. **输入数据**：默认按十六进制解析，支持空格/逗号/分号/冒号/连字符分隔和 `0x` 前缀（复用共享内核 `egt.shared.codecs.parse_hex`）。输入非法（非十六进制字符、奇数位长）时红字提示并清空结果，改对后自动恢复。
2. **按 ASCII 文本计算**：勾选后输入框内容整体按 UTF-8 编码参与计算（适合对字符串求 CRC）。
3. **算法**：下拉框选择内置目录中的模型，默认 CRC-16/MODBUS（串口帧最常用）；输入或算法变化实时重算。
4. **结果**：按位宽补零的大写十六进制（8/16/32 位 → 2/4/8 个字符）；「复制」按钮写入剪贴板。
5. **结果大小端预览**：同时给出小端（低字节在前）与大端字节序列，可直接追加到帧尾。例：Modbus 帧 `01 03 00 00 00 0A` → CRC = `CDC5`，帧尾追加小端字节 `C5 CD`。

### 内置算法目录

参数与校验值（输入 ASCII `"123456789"`）取自 CRC RevEng catalogue 语义，单测逐一断言，另与标准库 `zlib.crc32`、`binascii.crc_hqx` 交叉验证：

| 名称 | width | poly | init | refin | refout | xorout | check |
| --- | --- | --- | --- | --- | --- | --- | --- |
| CRC-8 | 8 | 0x07 | 0x00 | — | — | 0x00 | 0xF4 |
| CRC-8/MAXIM | 8 | 0x31 | 0x00 | ✓ | ✓ | 0x00 | 0xA1 |
| CRC-16/MODBUS | 16 | 0x8005 | 0xFFFF | ✓ | ✓ | 0x0000 | 0x4B37 |
| CRC-16/CCITT-FALSE | 16 | 0x1021 | 0xFFFF | — | — | 0x0000 | 0x29B1 |
| CRC-16/XMODEM | 16 | 0x1021 | 0x0000 | — | — | 0x0000 | 0x31C3 |
| CRC-16/X25 | 16 | 0x1021 | 0xFFFF | ✓ | ✓ | 0xFFFF | 0x906E |
| CRC-32 | 32 | 0x04C11DB7 | 0xFFFFFFFF | ✓ | ✓ | 0xFFFFFFFF | 0xCBF43926 |

## 作为「最小可用插件」的参考实现

CRC 工具是一个独立的小型限界上下文，只依赖插件契约（`egt.platform.presentation.api`）与共享内核（`egt.shared`），不 import 任何其他工具或平台内部。

### 1. 领域层 `domain/crc.py`：纯 Python，零依赖

- `CrcModel`：frozen dataclass，七个字段（name/width/poly/init/refin/refout/xorout）即参数即文档；`__post_init__` 校验位宽（8..64）与参数必须落在位宽内，坏参数在构造时就报错。
- `compute(model, data)`：逐位算法（正确优先，不做查表优化）。`refin` 模型用等价的 LSB-first 镜像寄存器实现：字节直接异或进低位、右移、用反射多项式反馈、以反射后的 init 起步；`refout`/`xorout` 按目录语义收尾。
- `CATALOG`：有序元组（下拉框顺序），`get_model(name)` 精确名字查找，未知名称抛 `UnknownCrcModelError`（继承共享内核 `EgtError`，错误信息列出可选名字）。
- 本层不出现 Qt、不出现平台层——这是分层铁律的示范。

### 2. 表示层 `presentation/`：Qt 只在这里

- `widget.py` 定义 `CrcWidget(QWidget)`：全部简体中文 UI 文案集中在此；计算一律走领域函数与共享内核 codec，widget 不自己实现算法。
- `module.py` 定义 `CrcToolModule(ToolModule)`：工具的「插件入口」，继承平台契约里唯一的平台模块 `egt.platform.presentation.api`。

### 3. 无参构造与 entry point 注册

- 入口类**必须无参构造**：壳层通过 `importlib.metadata.entry_points(group="egt.tools")` 发现工具，`ep.load()` 拿到类后直接 `CrcToolModule()` 实例化。
- `pyproject.toml` 声明：`crc = "egt.plugins.crc.module:CrcToolModule"`。顶层 `src/egt/plugins/crc/module.py` 是薄转发模块（re-export 表示层实现），让 entry point 路径与分层路径指向同一个类——entry point 字符串由 pyproject 固定，插件内部布局不必迁就它。
- 无需注入平台应用服务的工具走 entry point；需要平台装配的工具由组合根（`egt.app.bootstrap`）显式注册。

### 4. activate 添加面板；deactivate 幂等释放

- `activate(host)` 创建 `CrcWidget` 并 `host.add_pane(PaneSpec(widget=..., title="CRC 计算", pane_id="crc.main", area=PaneArea.RIGHT))`；`pane_id` 约定为 `<tool_id>.<pane>`。
- `deactivate()` 幂等：正常路径下面板已被壳层移除（最后一个面板关闭触发 deactivate），此时只清空引用；若面板仍在（应用退出路径）则补一次 `host.remove_pane`。之后再次 `activate` 会拿到全新的 host。
- 生命周期参考测试：`tests/gui/plugins/test_crc_widget.py` 用 `tests/gui/plugins/fake_host.py` 的 `FakeToolHost`（实现完整 ToolHost 协议的最小替身）驱动 activate/deactivate，不依赖真实的 MainWindow。

## 已知限制

- 逐位算法为 O(数据位数)，适合帧级输入；整文件级别的批量计算请用查表实现（未做）。
- 非法输入的红色提示以中文开头，细节文案来自共享内核 `parse_hex`（英文），属可接受的技术性附注。
