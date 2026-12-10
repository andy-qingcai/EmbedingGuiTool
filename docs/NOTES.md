# NOTES — 怪癖与坑

> 每条都是踩过并**实测确认**的，不是推测。新场景先查这里，再怀疑自己的代码。
> 相关：[反思日志](LEARNINGS.md) · [架构总览](architecture.md)

## 1. 串口与硬件

* **绝不打开系统端口**：`/dev/cu.debug-console`、`/dev/cu.Bluetooth-Incoming-Port`（macOS）。
  测试与探针脚本只在用户显式给 `--port` 时才碰真实硬件；枚举端口不算"打开"。
* **自检脚本的"无破坏性"自述要对过行为**：`probe_ppk2.py` 曾把参数说明写成"无破坏性"，实际
  不带参数就对全部候选口 `open` + 发 `0x19`——与项目纪律（真机验证必须显式 `--port`）相反。
  现在发现需 `--discover`；两个脚本的"默认不打开任何真实端口"由
  `tests/integration/test_probe_scripts.py` 钉住。写"只 / 永不 / 必须"之前，沿着代码路径走一遍。
* **打开串口会翻转 DTR**。Arduino / ESP32 这类板子的自动复位电路就挂在 DTR/RTS 上：
  对它们 `open()` 一下就等于按了复位键。所以 PPK2 的自动发现只打开 USB 描述符表明是 Nordic
  设备的端口（见 §4），而不是"名字像 usbmodem 的都试一遍"。**这条规则认的是"Nordic 设备"
  而不是"PPK2"**：Nordic 自家开发板（nRF52 DK、Dongle 等）同属 `vid == 0x1915`，也在扫描
  范围内，点「刷新」会打开它们的串口一次。没有真机可核实更窄的判据，所以暂时如此。
* **探测 = 打开 + 清输入缓冲 + 写命令**，对一条开着的会话做这些等于往采样流里塞命令：
  允许二次打开的平台会把流搞乱，不允许的平台直接把会话拆掉（本仓库的 mock 两次"打开"拿到
  的是同一个端口对象，一关就都关了）。所以 PPK2 的发现不重探已连接的口；测量中根本不执行
  发现——发现与读流在同一条线程上串行跑，每探一个候选口读流就停将近一秒，设备缓冲溢出丢样。
* **按口名识别设备不可靠也不跨平台**：PPK2 在 macOS 上是 `/dev/cu.usbmodem*`，在 Linux 上是
  `/dev/ttyACM*`（名字里没有 usbmodem）。pyserial 在三个平台上都填数值型的 `vid` / `pid` /
  `product` / `manufacturer`（macOS 来自 IOKit 的 `idVendor` 等），按这些字段识别才稳。
* **PPK2 暴露两个 CDC 口，只有一个应答命令**（参考项目实测：`…F2` 与 `…F4`）。发现时对候选口
  发 `0x19`，以"是否回出以 `END` 结尾的元数据"为准；跳过静默口是正常路径。
* **0x20 RESET 会让 PPK2 重新枚举 USB**——本仓库的网关根本没有这条命令的编码路径，`close()`
  也不发。
* **关闭 PPK2 的串口不等于停止给 DUT 供电**，而且设备除"写没出错"之外不给任何应答。所以
  "DUT 是否带电"只能在"刚有一条电源命令被探针收下"时才敢陈述；其余时候快照带
  `dut_power_may_persist=True`，界面常驻提示（详见 [ADR-0010](adr/0010-ppk2-ported-protocol-stack-numpy-only-in-infrastructure.md)）。
* **写 npz 的耗时与采集时长成正比**：约每采集 1 秒 10 ms（不重复的仿真电流数据实测：1 分钟
  0.6 s、10 分钟 6.0 s、30 分钟 18 s）。退出路径若只等固定几秒，长采集就会在 npz 写完前被
  进程退出打断（spool 还在、样本没丢，但没有 npz 也没人知道）。重复模式的数据测不出来——
  2000 样本一循环的模式被 zlib 压到几乎为零，第一次测得的"10 分钟 0.5 秒"是假象。
* **退出时 `shutdown` 不能只让线程退出**：PPK2 的工作线程在测量态收到 close 曾直接返回，
  不停测量、不完结 npz、不关网关。串口那边的同一位置有"关闭流程"，这边漏了。
* **`splitDockWidget` / `tabifyDockWidget` 对从未 `show()` 过的面板静默无效**（offscreen 实测）。

## 2. pyserial

* `serial.Serial.open()` 默认拉高 DTR/RTS；CDC 设备（如 PPK2）忽略调制解调器线，别的设备未必。
* `serial.tools.list_ports.ListPortInfo` 在 `serial.tools.list_ports_common` 里，不在
  `list_ports` 里——`from serial.tools.list_ports import ListPortInfo` 会 `ImportError`。
* pyserial 把 `OSError` 原样包进 `SerialException` 的消息（`[Errno 16] ...`）：分类时要同时看
  异常链上的 `errno` 属性和消息里的 `[Errno N]`。

## 3. Qt（PyQt6 6.12 / Qt 6.12，macOS arm64，offscreen 实测）

* **`QMainWindow.splitDockWidget()` 在 PyQt6 里没有返回值**（C++ 的 void）。把它当"失败返回
  False"用会让代码恒走回退分支——面板被切开又被 `addDockWidget` 叠回去。
* **`splitDockWidget` 的 `orientation` 是字面语义**：`Horizontal` 左右并排，`Vertical` 上下堆叠
  （按真实几何比对过）。曾因为上面那个 bug 误以为方向反了。
* **中央控件隐藏后，窗口增高得到的高度全部进底部停靠区**：实测窗口 +400 px → 日志面板
  +400 px，工具面板 +0 px。而且**事后 `resizeDocks()` 不起作用**（下一轮布局会冲掉；窗口的
  `resizeEvent` 到来时日志面板已经被重排完，"先记旧高度再恢复"根本记不到旧值）。
  正解是让中央区域**始终可见**且可伸展（一个 1 px 宽的占位容器），只隐藏里面的欢迎文字。
* **只靠尺寸提示，Qt 仍会给中央区域留出约 250 px 宽**（尺寸提示是 0×0 也一样）；宽度必须显式
  钉死（`setFixedWidth(1)`）。`QSizePolicy.Ignored` 横向仍会吞掉剩余宽度。
* **从普通 Python 线程调用 `QTimer.singleShot` 永远不触发**——那个线程没有 Qt 事件循环。
  跨线程回 GUI 线程要用信号（队列连接），或者工作线程只写共享缓冲、GUI 线程用 QTimer 轮询
  （本仓库的 `SessionBridge` / `ProbeBridge` 就是这个模式）。
* **模态对话框只能在事件循环运行期间弹**：`app.exec()` 返回之后再 `QMessageBox.question` 会
  挂死在退出路径上。所以"退出前要问用户"必须在窗口的 `closeEvent` 里发生，系统级 Quit
  （macOS Cmd+Q）要改道到窗口关闭；且窗口已关之后的第二个 Quit 请求必须放行，否则应用永远
  退不出去。
* **pytest-qt 的 `waitUntil` 回调返回 `None` 即视为成功**：写
  `lambda: x == 1 and pane.foo()` 这类会短路成 `None` 的回调会在占位态直接通过。回调必须
  返回真布尔值。
* **pytest-qt 的 `TimeoutError` 是它自己的类**，不是内建 `TimeoutError` 的子类，
  `except TimeoutError` 接不住它。
* **信号接不到"不能被弱引用"的对象的绑定方法上**：`@dataclass(frozen=True, slots=True)` 没有
  `__weakref__`，`app.aboutToQuit.connect(services.shutdown)` 报的是
  `SystemError: <class 'PyQt6.QtCore.QMetaObject.Connection'> returned a result with an exception set`
  ——真正的原因（`TypeError: cannot create weak reference to 'AppServices' object`）被盖住了。
  接一个普通函数或闭包即可（`egt/app/cli.py` 的 `stop_everything`）。
* **槽里未处理的异常会结束整个程序**（qFatal → SIGABRT；本仓库没有 `sys.excepthook`）。会失败的调用
  在槽里必须自己兜住并报告——最典型的是写设置：`SettingsService.set` 在盘不可写时抛 `SettingsError`。
  进程内的测试只能证明"异常没有逃出槽"；"程序没有结束"要靠独立进程跑真实入口来证明
  （`tests/gui/test_app_smoke.py` 里把设置目录 `chmod` 成只读的那一条）。
* **回填控件前先阻塞信号**：`QSpinBox.setValue` / `QComboBox.setCurrentIndex` 会发 `valueChanged` /
  `currentIndexChanged`，接在上面的"保存设置"槽就会在构造函数里把默认值写回去。
* **`QSpinBox.setValue(10**12)` 抛 `OverflowError`**，不会夹到最大值。从设置文件读出来的数先在 Python
  里夹进控件范围。
* **嵌套子布局的 `minimumSizeHint()` 在没跑事件循环的测试里是陈旧的**：断言布局时取最内层那个控件的
  尺寸提示（如 `side_tabs.minimumSizeHint()`），并在改完布局后多跑几次 `processEvents()`。
* **`QImage(bytes, w, h, stride, Format_RGBA8888)` 能直接构造，且拷贝缓冲区**：字节序固定
  R、G、B、A（与本机字节序无关），构造之后把源 `bytes` 丢掉、让堆翻腾，像素仍然正确（实测）。
  32 × 32 一帧 0.28 ms，256 × 256（16 384 格）4.2 ms——纯 Python 拼字节 + 一次 `drawImage`
  就够画矩阵。`QImage` 没有 `is_null()`，判空用 `isNull()`。
* **`qtbot.addWidget` 只持弱引用**：一个没有父控件、测试又只经引用环活着的面板，会在测试函数
  返回后成为待回收的垃圾；回收若发生在**该面板自己的 paintEvent 里**（Python 代码分配内存），
  正在绘制的控件会连 C++ 对象一起销毁，下一笔 `QPainter.fillRect` 就是段错误——时有时无。
  确定性复现：强引用环 + 绘制中 `gc.collect()` 6/6 崩；环改成弱引用 0/6。修法：测试接线不形成
  强引用环、在被测模块停用后的安全时点 `gc.collect()`（`tests/gui/heatmap/conftest.py`），
  并留一条守卫测试（`tests/gui/heatmap/test_view.py::test_the_wire_keeps_the_pane_alive_by_no_cycle`）。
  信号槽也别用 lambda 包住面板的绑定方法：PyQt 强持有 lambda，面板就再也放不掉（热图面板的传输按钮
  因此改成直接连绑定方法）。绘图面板自己还有几处捕获 `self` 的 lambda（自绘控件），它的测试就地
  回收（`tests/gui/plot/conftest.py`）而不要求"立刻销毁"，守卫测试只拒绝**测试接线**强持有面板。
* **`QTimer.setInterval` 会重启正在运行的计时器**：`setInterval` 之后不需要再 `start()`；
  帧率改变的测试直接断言新间隔生效即可。
* **`signal.emit()` 不会把接收槽的异常抛回调用方**：直接 `emit()` 时 PyQt 自己打印 traceback
  （经 `sys.excepthook`）并继续，包裹 `emit` 的 `try/except` 抓不到槽里的异常。所以"Qt 槽里
  不得让异常逃出"只能靠槽函数自己的身体兜住——热图的桥接事件在模块的转发边界包住面板调用，
  而不是在 `emit` 外面包一层（试过，日志里什么也没有）。事件循环里未处理的槽异常仍会
  qFatal/abort（没有 `sys.excepthook` 时）。
* **`QScrollArea` 把每页包起来，面板的最小高度就不再随页内容增长**：热图侧栏三页曾把面板的
  最小高度抬到 362 px（其中「帧格式」页 120 px），窗口在 800 px 高的屏幕上被撑出屏幕。页内
  滚动 + 控件一行一个之后，无论哪一页最小高度都是 234 px（`tests/gui/heatmap/test_view.py::TestLayout`）。
* **`ruff` 的 E501 按显示宽度算**：中文按 2 计，一行中文注释比看上去更容易超。

## 4. 测试环境

* **`app.exec()` 在测试进程里返回之后，`qtbot` 的事件处理就不再派发定时器事件和跨线程排队事件**
  （实测四种变体全部超时；收尾阶段的 `processEvents()` 还可能永久阻塞）。所以真实入口测试
  用**子进程**跑（`python -m egt`），确实需要在进程内跑事件循环的测试打 `app_exec` 标记，
  由 `tests/gui/conftest.py` 强制排到最后。事件驱动的测试绝不能排在 `exec()` 测试之后。
* **单跑通过、连跑失败 = 状态残留**：先确认顺序依赖再怀疑代码。`-k` 挑出两个测试连跑，
  再用"即时写报告"的小插件把失败详情落盘——挂死时 pytest 的摘要永远等不到。
* **测试里不要枚举宿主机的真实端口**：`serial.tools.list_ports.comports()` 的结果依赖环境，
  必须打桩。
* HEX 视图每行 16 字节：**超过 16 字节的字符串在 ASCII 列会被切成两行**，"屏上出现整串"的
  断言要用短载荷。
* **空采集是合法的**：会话刚打开还没收到数据时，落盘文件只有文件头、零条记录。断言"文件里
  必须有记录"之前要等每个会话都收到数据。
* **对账基准要用 CLOSING 快照的字节计数**：关机前采样到的 `bytes_written` 在关机过程中还会
  增长，拿它去对文件大小是测试自己的竞态。
* fake 里持非可重入锁再调 `self.meta` 会真死锁（`faulthandler` 30 秒定位）：测试替身要么用
  `RLock`，要么在锁外取值。
* `QImage.constBits().asarray(n)` 是**视图不是拷贝**，别名共享 offscreen 的后备存储：下一次
  `grab()` 会让旧的"像素数组"跟着变，像素对比必须立即 `.copy()`。
* **pytest 的 `request` 是保留夹具名**，`@pytest.mark.parametrize("request", …)` 在收集阶段
  直接报错；参数换名（如 `request_name`），函数体里再取真正的可调用对象。
* **`--demo` 与 `EGT_DEMO=1` 必须一起测**：标志形式曾隐含 mock，环境变量形式只置了 demo，
  于是"演示"跑在生产后端上。README 里每一条启动命令都要真的敲一遍，两种拼写各敲一遍。
* **可编辑安装下，在别的 git 工作树里跑测试时 `egt` 仍从原仓库的 `src` 导入**（`python -c`
  打印的路径就是证据）：验证某个提交本身要显式 `PYTHONPATH=<工作树>/src`，并在 pytest 之外
  先打印一次 `egt.__file__` 确认。
* **命令链 `pytest … | tail -n 3 && git commit` 不看测试结果**（管道的退出码是 `tail` 的）：
  带着一条红测试提交过一次，事后只好改写提交。提交门禁要么不接管道，要么用 `set -o pipefail`。
* **测试自己形成引用环也会让"面板立刻销毁"的断言失败**：`make_pane` 里的文件/串口选择器闭包
  捕获了整个 `harness`，而 `harness.pane` 又是面板——`pane -> picker -> harness -> pane` 一圈，
  `del harness` 之后面板还活着。闭包只捕获它真正要用的列表（或让 `Harness.pane` 用弱引用）。
* **在真实窗口里量最小尺寸，才是"放不放得下"的证据**：offscreen 的字体与真实平台不同，
  同一组停靠面板的最小高度能差 20–60 px（热图短横带：offscreen 852 / 真实窗口 917）。

## 5. 契约与设计

* **行结束符必须进记录**：`LINE` 记录的 `data` 是"线上字节"（含行尾）。最初契约写成"行结束符
  不进入记录"，结果是 HEX 视图比字节计数少、也看不出对端发的是 `0A`、`0D 0A` 还是 `0D`。
  去掉行尾是 TEXT 视图（一行一条）的渲染决定，不是处理阶段的事（不变式 I10）。
* **分帧器的标记必须一路传到界面**：`FramedRecord.truncated` 曾在流水线里被丢掉，超长行被
  强制切开后与普通记录无法区分。现在 `StreamRecord.truncated` 贯通，三种显示模式都会标注。
* **`CaptureInfo.bytes_written` 是净荷字节**（不含帧头）：真实实现与假实现曾各执一词。
* **npz 的 `duration_s` 是标称样本轴时长** `n / 100000.0`（丢样在轴上是 NaN 占位），与
  `ppk2_mcp` 同义；**实测**采样率单独放在 `sample_rate`。落盘层曾用实测率去除，会悄悄改变
  这个字段对所有读方的含义。
* **PPK2 的 DUT 电源开关在测量中必须可用**：抓启动电流的标准做法就是"先开始测量，再给 DUT
  上电"。交付的应用层曾限制"只有 CONNECTED 能改配置，同官方约束"——这对切模式成立（网关
  本身就拒绝），对电源开关不成立，参考实现和官方库都没有这条限制。
* **乐观更新的状态在失败时会失实**：`set_dut_power` 同步改了快照，命令却在工作线程上失败；
  "断电失败 + 用户已断开"曾经被"状态不在 CONNECTED"的判断静默吞掉。凡是"用户要求了一个
  影响硬件的动作"，它的失败必须以某种形式到达界面。
* **同源移植的测试会把错误的公式固化下来**：`missed_ratio` 移植时写成了
  `missed / (n + missed)`（n 本来就含 NaN 占位，丢失的样本被算了两遍，全部丢失只显示 50%），
  而两条测试按这个公式断言，其中一条的注释还写着"counts placeholders against n + missed"。
  上游 `ppk2_mcp` 是 `missed / n`，且无有效样本时均值为 `NaN` 而不是 0。**移植"已验证"的
  实现时，派生量（比例、均值、占比）要逐个与上游的定义对照**，测试通过不等于口径一致。
* **测试替身会朝两个方向漂移**：PPK2 的 GUI 替身比真身宽松三处（已上电时免确认上电、未连接
  也能 `set_vdd`、测量中能改配置），同时又比真身更严一处（测量中拒绝 `set_dut_power`，而
  真身是特意允许的——抓启动电流就靠它）。两个方向都会让界面代码沿着真身没有的路径通过测试。
  现在两个工具各有一份"逐格对拍"测试（`tests/gui/*/test_fake_parity.py`）钉住。
* **文档说"架构测试强制"、测试里却没有这条规则**：numpy 曾只受"第三方库属于外层"的通用
  条款约束，判定表里甚至明写着允许图表模块导入 numpy。现在 numpy 与 pyserial 一样有专属规则。
* **`PlotRuntime` 的锁是刻意不可重入的**（`Condition(Lock())`）：`_dispatch` 自己要取一次锁拷贝监听器
  列表，所以谁把监听器调用包进锁里，工作线程就当场死锁。这是防线，不要换成 `RLock`；真要换，
  至少留着 `test_no_lock_is_held_while_a_listener_runs`（它换成可重入锁之后才会派上用场）。
* **`SeriesStore` 的曲线数有上限（32）**：一行几千列或几千个键值对就是几千条曲线。第 33 条起不入存储，
  其数值计入 `undrawn_values`，快照的 `error` 报一次。
* **绘图适配器开会话用 `capture=True`**：这个会话是串口工具的会话，"采样数据一律落盘"不因是谁发起的
  打开而例外；`CaptureError` 翻成 `SourceError`，此时没有会话可关。
* **`--log-level debug` 对 `egt.*` 日志不生效**：主窗口构造时 `LogPanel.set_log_level(logging.INFO)`
  把 `egt` 命名空间 logger 固定在 INFO，CLI 的 DEBUG 级别只影响非 `egt` logger（根 logger 级别
  本身已设对，但子 logger 先把它挡住了）。应用内要看 DEBUG 用「视图 → 调试日志」。因此冻结冒烟
  不依赖 DEBUG 行：`--open` 成功激活会写一条 INFO `已激活工具 <id>`，窗口化构建也能在日志文件里
  验证入口点插件。

* **应用级 stylesheet 会在窗口销毁后留下 style animation**：Qt 6.12 下，若主题把 QSS
  设在 `QApplication` 上，主题测试创建/销毁多批窗口后，下一次 `setStyleSheet` 可能在
  `QScrollbarStyleAnimation` 里段错误（本仓库实测：主题测试后跑真实入口冒烟必崩）。
  现在 palette 设在 QApplication，QSS 只设在 `MainWindow` 自身（子控件继承、随窗口销毁）；
  `apply_theme(app, …)` 仍保留给测试/独立窗口用，但壳层不再调用它。

## 6. 环境

* 开发机：macOS arm64（darwin 27.2.0）、Homebrew Python 3.14.7、PyQt6 6.12.1 / Qt 6.12.0、
  pyserial 3.5、pytest 9.2.0、pytest-qt 4.5.0、numpy 2.5.5、ruff 0.17.6。
* **Windows / Linux 未实测**；docker daemon 在开发机上未运行（容器内验证未做）。
* 本机没有 USB 转串口设备在位：串口工具的真实设备路径、PPK2 的真机路径都未在本仓库内验证
  （见 [架构总览 §11](architecture.md)）。
* hatchling 要求 `README.md` 存在才能构建；`ruff` 的规则集为 E,F,W,I,UP,B，行宽 100。
