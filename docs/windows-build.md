# 在 Windows 上构建 / 运行 EGT-CPP

> 目标：用一台 Windows 10/11 x64 机器构建 `cpp/` 的 C++/Qt6 工作台，先跑
> `--demo`（无硬件模拟），再按需接真实串口/探针。**目前 Windows 构建尚未在真机验证**，
> 这份文档是待验证的操作步骤，不是“已验证”的声明。

## 1. 前置

| 依赖 | 要求 |
|---|---|
| Visual Studio 2022 | “使用 C++ 的桌面开发”工作负载（MSVC v143 + Windows SDK） |
| CMake | ≥ 3.21（VS 自带或独立安装） |
| Qt | 6.8.x **MSVC 2022 64-bit**；必须勾选 **Qt Serial Port** |
| 可选 | Ninja、`pyocd` / `openocd`（只有用调试探针时才需要） |

Qt 安装器默认路径类似 `C:\Qt\6.8.0\msvc2022_64`。确认该目录下有
`bin\windeployqt.exe` 与 `lib\cmake\Qt6`。

## 2. 一条命令构建 + 测试 + 演示

在仓库根目录打开 PowerShell（建议使用 “x64 Native Tools Command Prompt for VS 2022”，
或确保 `cl.exe`/CMake 在 PATH 中）：

```powershell
$env:QT_ROOT_DIR = "C:\Qt\6.8.0\msvc2022_64"
powershell -ExecutionPolicy Bypass -File cpp\scripts\build_windows.ps1 -RunDemo
```

脚本会：

1. `cmake -S cpp -B cpp\build -A x64 -DCMAKE_PREFIX_PATH=<Qt>`
2. `cmake --build cpp\build --config Release --parallel`
3. `ctest --test-dir cpp\build -C Release --output-on-failure`
4. 运行 `cpp\build\Release\egt_cpp.exe --demo`

`--demo` 只使用 `sim://` 模拟源，不打开真实串口；界面会打开串口/绘图/热图等演示会话。

## 3. 手动构建

```powershell
cmake -S cpp -B cpp\build -A x64 -DCMAKE_PREFIX_PATH="$env:QT_ROOT_DIR"
cmake --build cpp\build --config Release --parallel
ctest --test-dir cpp\build -C Release --output-on-failure
.\cpp\build\Release\egt_cpp.exe --demo
```

只构建 GUI：

```powershell
cmake --build cpp\build --config Release --target egt_cpp --parallel
```

只构建无头运行器：

```powershell
cmake --build cpp\build --config Release --target egt_headless --parallel
.\cpp\build\Release\egt_headless.exe --version
.\cpp\build\Release\egt_headless.exe --plan plan.json --source sim://echo
```

## 4. 打包 Windows zip

```powershell
powershell -ExecutionPolicy Bypass -File cpp\scripts\package_windows.ps1 `
  -QtPrefix "$env:QT_ROOT_DIR" -SkipBuild
```

产出 `cpp\dist\EGT-CPP-windows-x64.zip`。脚本用 `windeployqt --release
--compiler-runtime` 部署 Qt DLL 与 VC 运行库；`-SkipBuild` 表示复用刚才的 Release 构建。
不加 `-SkipBuild` 时脚本会自行配置/构建/测试。

## 5. 测试说明

- 全部测试离线，不打开真实端口；GUI 测试使用 `QT_QPA_PLATFORM=offscreen`。
  若 Qt 安装缺少 `offscreen` 插件，可先设 `$env:QT_QPA_PLATFORM = "windows"` 再跑 ctest。
- `tst_probe` 的 5 个运行时用例、`tst_debug` 的 3 个 `addr2line` 假脚本用例使用 POSIX
  shell 脚本，在 Windows 上会 `QSKIP`；其余用例应正常执行。
- 固件/绘图/热图/Modbus 等文件与回环测试不需要硬件。
- 真实串口、探针、BLE 桥、IMU、Modbus 从站未验证；`addr2line` 需要 Windows 版
  （例如 `arm-none-eabi-addr2line.exe`），在 GDB 调试面板里显式填路径。

## 5.1 子进程不弹控制台窗口

`egt_cpp.exe` 是 GUI 子系统程序。Windows 会为每个**控制台子进程**新建一个命令行窗口，
所以探针（pyOCD/OpenOCD）与 GDB 的 `addr2line` 都通过
`cpp/platform/ProcessUtils.h::hideChildConsole()` 以 `CREATE_NO_WINDOW` 启动：

- 不出现命令行窗口；
- 子进程的 stdout/stderr 仍经管道进入探针日志面板、GDB 源码定位结果与 `sessions/` 日志；
- 只影响 Windows；macOS/Linux 上是空操作。

如果仍看到窗口，说明运行的是旧构建：重新执行 `build_windows.ps1`；不要通过关闭日志/
改 `PATH` 绕过。

## 6. 常见问题

| 现象 | 处理 |
|---|---|
| `Could not find Qt6Config.cmake` | `-DCMAKE_PREFIX_PATH` 指向 MSVC kit 根目录，不是 `bin` |
| `Qt6SerialPort` 找不到 | Qt 安装器里给同一套件勾选 Qt Serial Port |
| `windeployqt.exe` 找不到 | 确认 `-QtPrefix` 是 MSVC 套件；MinGW 套件不能用 MSVC 构建 |
| 双击 exe 没有窗口 | `egt_cpp` 是 GUI 子系统程序；日志在工作台底部面板 |
| `ctest` 在 `tst_probe` 失败 | 旧版本没有 Windows 跳过；用当前源码，或先只跑 `ctest -E "tst_probe"` |
| 中文乱码 | 控制台用 UTF-8；GUI 文案本身是 UTF-8 源码 |

## 7. 验证边界

- 本仓库只在 macOS arm64 上实际构建/测试过；Windows 脚本与 CI 已准备但**未执行**。
- 如果 Windows 构建/测试失败，请把完整错误（CMake/Qt 路径、`cl.exe` 版本、失败测试名）
  带回来；不要根据 macOS 的结果推断 Windows 已通过。
