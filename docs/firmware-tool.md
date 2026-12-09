# 固件分析（`firmware`）

读编译器产物看内存布局与符号占用：**ELF32/ELF64** 与 **GNU ld map**。纯标准库解析，
不反汇编、不读 DWARF。

## 1. 支持范围

ELF：

* ELF32/ELF64、小端/大端；坏魔数/截断/非法 class 给中文错误。
* ELF header：类型、machine（ARM/Cortex-M、AArch64、RISC-V、x86-64、AVR、MSP430 等）、
  entry、flags、OSABI。
* section headers：名称、类型、ALLOC/EXEC/WRITE、addr/offset/size/entsize；
  program headers：LOAD 等、vaddr/paddr/filesz/memsz/flags。
* `.symtab`/`.dynsym`：name/value/size/type/bind/visibility/section；
  `.note.gnu.build-id` 解析为 hex。
* 概览统计：各节大小、ALLOC 合计、按节汇总符号字节/数量、全局 Top 符号、函数/对象数量。

GNU ld map：

* Memory Configuration（Name/Origin/Length/Attributes）；
* 输出段（含 load address 后缀）与符号行（`0xADDR name`、`name = expr`、
  `PROVIDE(...)`/`PROVIDE_HIDDEN(...)`、带 size 列）；
* 不认识的行跳过；完全无法识别时给行号错误。

## 2. 界面

「打开 ELF…」「打开 MAP…」分别加载；页签：

* **概览**：machine/type/entry/build-id、来源路径、节/段数量、Top 符号；
* **内存**：program headers 或 map 的内存区/段（名称、地址、大小、权限/属性）；
* **符号**：名称过滤 + 数值排序；表格最多 5000 行，超出有截断提示。
* **对比**：加载当前 ELF/map 后点「对比基线…」选另一份同类型文件，查看总量
  （ELF 的 alloc/code/data/bss，或 map 的段合计/各内存区）、段大小 delta 与符号
  delta（新增/删除/增长/缩小）。同名符号按最大已知大小合并，避免 `.symtab` 与
  `.dynsym` 重复计数；map 无 size 的符号只比较存在性。状态同时用文字（＋新增 / ↑增长）
  表达，不只靠颜色。表格最多 5000 行并提示截断。

文件读取有 64 MiB 上限；解析在 `firmware-worker` 线程，快照经桥回到 GUI。

## 3. 已知边界

* 不做 DWARF/行号、反汇编、重定位、压缩 section。
* `.symtab` 与 `.dynsym` 的重复符号各列一条；`SHN_XINDEX` 符号节显示 RESERVED。
* ELF `alloc_bytes` 是 ALLOC 节大小求和，重叠节（如 `.tbss`）会重复计入。
* map 没有 size 时 Top 符号按文件顺序取前 20，不按大小。
* 对比只看大小与存在性，不比较地址（地址变化是正常的）；也不做字节级 BIN/HEX diff。
* 未用真实厂商 ELF/map 大样本验证；测试用 `struct` 构造 ELF 与文本 map fixture。

## 4. 测试

`tests/unit/firmware`：ELF/MAP 解析、截断/坏文件、文件读取上限、服务/组合；
`tests/gui/firmware`：Fake API、打开/空状态/表格/过滤/错误、模块、对拍。
