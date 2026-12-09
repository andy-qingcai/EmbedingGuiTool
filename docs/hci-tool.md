# HCI 日志（`hci`）

解析 Android `btsnoop_hci.log` 一类的 btsnoop 文件，做常用 HCI 解码，用于蓝牙连接、
扫描、GATT 流程的离线排查。纯标准库，只读文件。

## 1. 日志容器

* `btsnoop\0`、version 1、datalink 1002（HCI UART H4）；其它 datalink 如实显示、仍按 H4 尝试。
* 24 字节大端记录头：original/included length、flags、cumulative drops、timestamp（µs）；
  Unix 时间 = `timestamp - 0x00dcddb30f2f8000`。
* 可选 8 字节文件头 ISO 时间：格式无标志位，按记录头位置启发式探测。
* 坏 magic/version 抛中文错误；坏/截断记录保留之前已读记录，并给记录号与文件偏移。

## 2. HCI 解码（H4）

| 类型 | 解码 |
|---|---|
| 0x01 Command | opcode、OGF/OCF、参数 hex、约 50 个常见命令名；未知显示数字 |
| 0x04 Event | 约 35 个事件名；Command Complete/Status（opcode/status）、Disconnect/Connection Complete（含地址）、Number Of Completed Packets；LE Meta 约 24 个子事件，Advertising/LE Connection Complete 提取地址与状态 |
| 0x02 ACL | handle、PB/BC、data length、L2CAP length/CID、payload 摘要 |
| 0x03 SCO / 0x05 ISO | handle/length 摘要 |
| 其它 | 如实显示未知类型 |

表格列：序号、时间、方向、类型、长度、摘要；选中行显示全部字段与原始 hex
（超大记录 hex 上限 64 KiB 并标注）。

## 3. 界面与过滤

「打开日志…」异步读取（上限 64 MiB，`hci-worker` 线程）；统计记录数、命令/事件/
ACL/SCO/ISO/未知、时间范围、丢包。过滤支持类型组合、方向、摘要/地址/opcode 文本
（250 ms 防抖）。表格最多 5000 行，匹配总数仍完整统计并提示截断。

## 4. 已知边界

* 不重组 ACL 分片；L2CAP 只解长度/CID/摘要，不解析 ATT/SMP 语义；SCO/ISO 不解 payload。
* 名称表只覆盖常见命令/事件/LE 子事件，其余显示数字码。
* 遇到第一条损坏记录即停止（保留之前记录），不跳过损坏处继续。
* 未用真实 Android 抓包大样本验证；测试用 `struct` 构造 btsnoop/HCI 包。

## 5. 测试

`tests/unit/hci`：btsnoop 头/记录/时间、HCI 解码、文件读取、服务；
`tests/gui/hci`：Fake API、过滤/表格/详情/错误、模块、对拍。
