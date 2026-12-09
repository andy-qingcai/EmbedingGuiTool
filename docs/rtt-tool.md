# RTT 终端（`rtt`）

通过 **GDB Server** 接入 SEGGER RTT：不直接占用探针，J-Link GDB Server、pyOCD
GDB Server、OpenOCD 的 GDB stub 都可以；DAPLink/CMSIS-DAP 可以用
`pyocd gdbserver` 暴露出来，再让本工具连接。

## 1. 使用

1. 启动 GDB Server（默认 `127.0.0.1:2331`）。例如：
   * J-Link：`JLinkGDBServer -device <型号> -if SWD -speed 4000`
   * DAPLink/CMSIS-DAP：`pyocd gdbserver -t <target>`
   * OpenOCD：`openocd -f interface/... -f target/...`
2. 打开「RTT 终端」（Ctrl+8），填 GDB Server 地址/端口，点「连接」。
3. 填扫描起始地址与大小（默认 `0x20000000` / `0x20000`），点「扫描」找
   `SEGGER RTT` 控制块；找到后通道表列出 up/down 通道。
4. 点「开始接收」流式读取 up 通道；终端支持文本/HEX、时间戳、自动滚动、清屏。
   「显示通道」可只看某个 up 通道；终端保留有界历史，切换通道或显示格式会重绘最近数据。
5. 发送行选择 down 通道，文本/HEX 写入目标环形缓冲。

设置键（`rtt.`）：`rtt.host` `rtt.port` `rtt.scan_start` `rtt.scan_size`
`rtt.send_channel` `rtt.display_channel`（`-1` = 全部）。构造只读、坏值回退；连接/扫描/
发送通道/显示通道变化时写入，写失败在面板提示。扫描范围下拉提供
`0x20000000 / 128 KiB`（Cortex-M）与 `0x10000000 / 64 KiB` 预设，只填字段、不自动扫描。

**安全**：连接、扫描、开始接收、发送都只由用户点击触发；激活工具不打开 socket。
扫描会经 GDB 读目标内存并更新 up 缓冲的 `RdOff`；发送会写目标内存的 down 缓冲。
不直接碰探针，因此不会和 IDE/J-Link 抢设备——但 GDB Server 本身对目标的控制
（halt/运行）由它的启动方式决定。

## 2. 支持的 RTT 布局

* 控制块：`acID[16] == "SEGGER RTT"`、`MaxNumUpBuffers` / `MaxNumDownBuffers`、
  通道描述符表；32/64 位指针、32 位小端字段。
* 两种描述符布局自动探测：
  * **SEGGER**（官方 `SEGGER_RTT.h`）：`sName, pBuffer, SizeOfBuffer, WrOff, RdOff, Flags`；
  * **SIMPLE**（简化/测试布局）：`name, Size, Flags, WrOff, RdOff`，数据环紧跟描述符表。
* 环形缓冲：`used = (WrOff - RdOff) mod Size`；保留 1 字节，`free = Size - 1 - used`；
  支持 wrap、空/满、部分写。
* GDB RSP：`$payload#checksum`、转义/RLE、`m`/`M`、`qSupported`、ACK/NAK。

## 3. 线程与错误

一条 `rtt-worker` 线程独占 GDB socket 与轮询循环；GUI 经有界桥接收事件。连接失败、
扫描未找到、轮询失败、Down 缓冲满都会如实显示在红色标签与日志。重连不自动进行。

## 4. 已知边界（真机未验证）

* 未接触真实 J-Link / GDB Server / 探针；全部测试使用合成内存与 loopback fake GDB Server。
* J-Link GDB Server 对 `m`/`M` 的包大小限制、是否 RLE、目标运行时行为未实测。
* 官方布局的自动识别是启发式的；极低地址的小 RAM 目标可能误判，代码支持显式布局但面板未暴露。
* 目标 down 缓冲消费、名称字符串、halt 时行为未在真机验证。
* 不做 SWO/ITM、寄存器/断点/内存浏览；这些是后续可扩展项。

## 5. 测试

`tests/unit/rtt`：控制块/32/64 位/两种布局、环形缓冲、RSP 编解码、fake GDB server、服务；
`tests/gui/rtt`：Fake API、终端/通道/错误/断开、模块、fake/real 对拍。
