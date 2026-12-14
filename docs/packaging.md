# 打包：把 EGT 冻结成可分发的应用

本仓库用 **PyInstaller** 构建冻结应用（macOS `.app` + 同内容 `onedir`），用 **Nuitka** 做了
A/B 对照，并提供构建、冒烟、文件日志与 CI 矩阵。本文先比较 Python 生态里的可选方案，再说明
这里的构建、验证与限制。

## 1. 方案对比

| 方案 | 产物 | 真编译？ | PyQt6 支持 | 构建速度 | 启动 | 跨平台 | 适用判断 |
|---|---|---|---|---|---|---|---|
| **PyInstaller**（本仓库默认） | onedir / onefile / macOS `.app` | 否（打包解释器 + 字节码） | hooks 成熟，Qt 插件自动收集 | 快（本项目约 30–60 s） | onedir 快；onefile 每次解压 | macOS / Windows / Linux | 最快拿到可分发产物；缺点是源码可提取、体积大、杀软偶有误报 |
| **Nuitka**（A/B 已验证） | standalone / onefile / `.app` | 是（生成 C 再编译） | 有 `pyqt6` 插件 | 慢（本项目约 5–6 分钟，需 C 编译器） | `--version` 冷启动本机实测更快（0.16–0.18 s；见 §3） | macOS / Windows / Linux | 真编译；产物与 PyInstaller 同量级，但构建慢、最低系统版本受构建 SDK 影响，保留为可选 |
| **cx_Freeze** | 目录 / 安装包 | 否 | 可用，钩子少于 PyInstaller | 快 | 快 | 三平台 | 简单应用尚可；Qt 插件与边角依赖要自己补 |
| **Briefcase (BeeWare)** | `.app` / `.dmg` / `.msi` / AppImage | 否（打包解释器） | 可用 | 中 | 快 | 三平台 | 想要“脚手架 + 安装器”一条龙；要求按它的项目布局组织，改动大 |
| **py2app / py2exe** | macOS `.app` / Windows exe | 否 | 可用 | 快 | 快 | 各自单平台 | 只做一个平台、且接受各自维护节奏时可用 |
| **PyOxidizer** | 单文件内嵌解释器 | 部分（Rust 嵌入） | 支持较弱 | 慢 | 快 | 三平台 | 项目活跃度与 Qt 支持都不如前两者，不建议 |
| **shiv / pex / zipapp** | `.pyz` / 可执行 zip | 否 | 需要目标机有 Python 与依赖 | 快 | 中 | 有 Python 即可 | 不是“二进制”；适合内部有 Python 环境的部署 |
| **Docker / 远程桌面** | 容器 / 远端 | —— | —— | —— | —— | 服务器 | 不是桌面分发方案；本工具需要本地串口/USB |

**结论**：默认继续用 PyInstaller。0.7.0 的 A/B（同一条 entry、同三条冒烟）在 macOS arm64 /
Python 3.14.7 上，Nuitka `--version` 冷启动略快（0.21–0.23 s vs 0.27–0.41 s），产物同一量级
（97.4 MB vs 83.3 MB）、构建慢一个数量级且需要 C 工具链，产物的最低 macOS 还被钉在构建机 SDK
（本机 26.0）——用于分发不划算，因此**不切换**；若将来 Python/Qt 版本或 Nuitka 优化改变这个结论，
`scripts/build_binary_nuitka.py` 与 `--backend nuitka` 的冒烟随时可以重跑。

## 2. 本仓库的构建

```bash
# 一次性：把构建工具装进仓库 venv（不是运行时依赖）
.venv/bin/pip install -e ".[packaging]"

# PyInstaller（macOS 产出 dist/EGT.app 与 dist/EGT/；Windows/Linux 产出 dist/EGT/）
.venv/bin/python scripts/build_binary.py
.venv/bin/python scripts/smoke_binary.py

# Nuitka A/B（可选，慢，需 C 编译器）
.venv/bin/pip install -e ".[packaging-nuitka]"
.venv/bin/python scripts/build_binary_nuitka.py
.venv/bin/python scripts/smoke_binary.py --backend nuitka
```

`smoke_binary.py` 也接受 `--binary path/to/executable`，任何冻结产物都能用同一套检查。

相关文件：

| 文件 | 作用 |
|---|---|
| `packaging/egt_entry.py` | 冻结入口：调用 `egt.app.cli.main`（与 `python -m egt` 同一条 CLI） |
| `packaging/EGT.spec` | PyInstaller：onedir + macOS `.app`；通过 `plugin_discovery` 收集所有已安装的 `egt.tools` 入口点 |
| `packaging/plugin_discovery.py` | 纯标准库：把已安装的 `egt.tools` entry point 变成 `(distribution, module)` 目标 |
| `scripts/build_binary.py` | PyInstaller 构建：清理旧产物、打印插件与产物、可执行文件路径 |
| `scripts/build_binary_nuitka.py` | Nuitka 构建：同一插件收集、`--enable-plugins=pyqt6`、macOS `.app` |
| `scripts/smoke_binary.py` | 三条冻结冒烟 + 日志文件检查；临时配置/日志/工作区，offscreen + mock |
| `pyproject.toml` 的 `packaging` / `packaging-nuitka` extra | 构建工具，只用于构建，不是运行时依赖 |
| `.github/workflows/ci.yml` | 三平台测试 + 三平台冻结构建与冒烟（已准备，未在 GitHub 上执行） |

## 2.1 Windows x64 构建（0.7.0 已实际产出）

PyQt6 只发布 `win_amd64` 轮子，**没有 32 位 Windows 版本**；这里的 “Windows x86” 指
x86-64（Intel/AMD 64 位）。Windows 构建必须在 Windows 上（或 Wine）执行，PyInstaller /
Nuitka 都不支持从 macOS 直接交叉编译。

0.7.0 在 macOS 上用 **Wine 11.23（x86_64）+ Windows Python 3.12.10 embeddable**
实际构建并冒烟：

```bash
# 一次性准备（Wine、Windows Python、pip 见 WineHQ/ Python embeddable 文档）
wine python.exe -m pip install hatchling editables
wine python.exe -m pip install --no-build-isolation -e ".[packaging]"

# 构建 + 冒烟（在仓库根目录）
wine python.exe scripts/build_binary.py
wine python.exe scripts/smoke_binary.py --binary "dist\EGT\EGT.exe"
```

结果：

| 项 | 值 |
|---|---|
| 产物 | `dist/EGT/EGT.exe`（PE32+ GUI x86-64）+ `_internal/`，onedir 约 **123.0 MB** |
| 分发 zip | `EGT-0.7.0-windows-x64.zip`，约 **46 MB** |
| `--version` / `--open crc` / `--demo` | 三条冒烟全部 PASS（Wine 报告 Windows 10 19045） |
| 运行库 | 随包携带 Qt/Python；Windows 10/11 x64 直接解压运行 |

Windows 原生构建与 CI：在 Windows 上执行同样的 `scripts/build_binary.py` +
`scripts/smoke_binary.py`；`.github/workflows/ci.yml` 的 `package` 任务覆盖
`windows-latest`（当前仓库无 remote，尚未在 Actions 上执行）。产物尚未在真实 Windows
机器上验证；Wine 通过不等于真实 Windows 通过。

## 3. 已验证（macOS arm64）

环境：macOS arm64、Python 3.14.7、PyQt6 6.12.1；PyInstaller 6.22.3、Nuitka 4.4.2。

| 项 | PyInstaller | Nuitka（A/B） |
|---|---|---|
| 产物 | `dist/EGT.app` / `dist/EGT` 约 **83.3 MB** | `dist-nuitka/egt_entry.app` 约 **97.4 MB**（脚本按去重 inode 统计；`du` 93 MB），整个 `dist-nuitka/` 约 340 MB（含构建目录） |
| `--version` | `egt 0.7.0`，冷启动约 **0.27–0.41 s** | `egt 0.7.0`，冷启动约 **0.21–0.23 s** |
| `--open crc` | 退出码 0；日志文件含 `已激活工具 crc` | 退出码 0；同一日志证据 |
| `--demo` | 退出码 0；4 组串口日志 + 1 个 npz + 非空日志文件 | 退出码 0；同样 4 + 1 + 日志 |
| 架构 / 签名 | arm64；ad-hoc 签名、未公证；最低 macOS 12.0 | arm64；ad-hoc 签名、未公证；最低 macOS 由构建 SDK 决定（本机 26.0） |
| 构建耗时 | 约 30–60 s | 约 5–6 分钟（0.7.0 ccache 268 命中/121 未命中，共 390 个 C 文件；冷缓存更久） |

Nuitka 的 `--version` 冷启动更快，但产物与 PyInstaller 同一量级、构建慢一个数量级且需要 C 工具链，
产物的最低 macOS 被钉在构建机 SDK，bundle 名（`egt_entry.app`）与图标也未打磨；因此默认仍是
PyInstaller。0.7.0 的 PyInstaller 与 Nuitka 产物都重建并跑完了三条冒烟。

## 4. 文件日志（Finder 启动也能回溯）

`egt.app.cli.main` 在启动时调用 `setup_logging(..., log_file=default_log_file())`：

* 默认 `<用户数据目录>/logs/egt.log`：macOS `~/Library/Application Support/EGT/logs/egt.log`，
  Windows `%LOCALAPPDATA%\EGT\logs\egt.log`，Linux `~/.local/share/egt/logs/egt.log`；
* `EGT_LOG_DIR` 可覆盖目录（测试、CI、冻结冒烟都指向临时目录）；
* 轮转：**5 MB × 3 个备份**（`RotatingFileHandler`）；终端同时保留 stderr；
* 日志目录不可写时只在 stderr 说明，**不阻止应用启动**；
* 冻结包已验证：`--demo` 运行后临时日志文件非空（`smoke_binary.py` 检查）。

这样 `.app` 从 Finder 启动、没有终端时，第二天仍能读到启动与错误记录。日志里不写串口原始数据
（采样数据仍按 `<workspace>/sessions/...` 落盘）。

## 5. 外部插件打包策略

**构建时收集，运行期不能安装。** 冻结应用没有 pip、没有 entry point 安装器，所以策略是：

1. 构建时枚举**所有已安装**的 `egt.tools` entry point（`packaging/plugin_discovery.py`）；
2. 为每个 plugin distribution 复制 distribution metadata（entry point 表）并把它的模块加为
   隐藏导入（PyInstaller）/ `--include-module`（Nuitka）；
3. 第三方插件只要在**构建前** `pip install` 进构建环境，就会随包发布；没安装的不会被发现；
4. 不使用 entry point 的“插件”需要显式修改 spec / 构建命令，或改为组合根显式注册；
5. 已安装的 `crc` 是内置入口点工具的实例；`--open crc` 冒烟就是这条链的验证。

这比“只支持内置工具”多走一步，但比运行期插件市场简单得多；真正的安装/卸载/版本协商仍是后续工作。

## 5.1 C++/Qt6 工程（独立）

两个平台**分别打包**，产物分开命名：

```bash
# macOS：cpp/dist/EGT-CPP.app + cpp/dist/EGT-CPP-macOS-<arch>.zip
./cpp/scripts/package_macos.sh

# Windows x64：cpp/dist/EGT-CPP-windows-x64.zip
powershell -ExecutionPolicy Bypass -File cpp/scripts/package_windows.ps1
```

`package_macos.sh` 先跑完整构建与测试（`SKIP_BUILD=1` 可跳过），再把 `egt_cpp` 放进
`cpp/dist/EGT-CPP.app`、用 `macdeployqt` 部署 Qt 框架/插件并压缩。`package_windows.ps1`
用 MSVC + Qt kit 配置/构建/测试（`-SkipBuild` 可跳过），把 `Release/egt_cpp.exe` 复制为
`EGT-CPP.exe`，用 `windeployqt --release --compiler-runtime` 部署，再压缩为
`EGT-CPP-windows-x64.zip`。两个脚本都要求对应的原生 Qt 工具链，不能在一个平台上伪造
另一个平台的包。

- macOS 是 **ad-hoc** 产物：没有 Developer ID 签名/公证，换机首次打开可能被 Gatekeeper 拦。
- 只部署了 macOS cocoa 平台插件；`QT_QPA_PLATFORM=offscreen` 的冻结冒烟需要额外拷贝
  offscreen 插件，脚本没有做，因此冻结包只按“GUI 启动”验证。
- Windows 包未在本机验证（本机没有 MSVC/MinGW 与 Windows Qt）；CI 在 `windows-latest`
  上构建/测试/打包并上传 `EGT-CPP-windows-x64` artifact，但仓库无 remote，尚未实际执行。
- 每次发布都要同时核对 `EGT-CPP-windows-x64.zip` 与 `EGT-CPP-macOS-<arch>.zip`；缺一个
  就如实说明，不能把同一压缩包改名交付。

## 6. CI 构建矩阵

`.github/workflows/ci.yml` 已准备（仓库暂无 remote，**尚未在 GitHub 上实际执行**）：

* `test`：ubuntu-latest（Python 3.10 与 3.12）、windows-latest、macos-14；ruff + 全量 pytest；
  Linux 先装 Qt offscreen 需要的系统库；
* `package`：同一三平台，`pip install -e ".[dev,packaging]"` → `scripts/build_binary.py` →
  `scripts/smoke_binary.py` → 上传 `dist/` 产物；
* 全部 offscreen + mock，不打开真实端口；构建产物不做 Developer ID 签名/公证（macOS 上为 ad-hoc 签名）。
* C++ 工程另见 `.github/workflows/cpp.yml`：三平台构建/测试，macOS 与 Windows runner 各自
  打包并上传 `EGT-CPP-macOS` / `EGT-CPP-windows-x64` 两个 artifact（尚未实际执行）。

真正跑通前，不要在 README 里声称 CI 绿；本机验证仍以“导出目录全量 pytest + 两条本机构建冒烟”
为准。

## 7. 已知限制（分发前要处理的）

1. **未签名/未公证**：换一台 Mac 首次打开可能被 Gatekeeper 拦。临时绕过是右键“打开”，
   或 `xattr -dr com.apple.quarantine /path/EGT.app`；正式分发需要 Apple Developer ID 签名 +
   notarytool 公证 + 装订（staple），本仓库没有这些凭据。
2. **macOS 只构建当前解释器的架构**：本机是 arm64 Python，所以只有 arm64；没有 universal2，
   也没有 Intel 版 macOS 产物。Windows x64 已用 Wine 构建（§2.1）；Windows 原生与 Linux
   构建仍未在本机跑过（CI 矩阵已准备）。
3. **Windows 构建只在 Wine 上验证**：0.7.0 的 `EGT.exe` 三条冒烟在 Wine 11.23 下通过，
   尚未在真实 Windows 10/11 上运行；32 位 Windows 不受支持（PyQt6 无 win32 轮子）。
4. **真实硬件未在冻结包里验证**：串口/PPK2 的实机路径与源码运行一样尚未验证；冒烟只覆盖
   `sim://` 与 mock PPK2。macOS 上 pyserial 的 IOKit/CoreFoundation 通过 ctypes 加载，
   PyInstaller 构建时有“只支持 basename”的警告，但没有影响模拟端点；真机枚举/打开需要在
   有设备的机器上补验。
5. **Finder 启动的工作目录不可用**：源码路径逻辑已回退到 `~/egt_workspace`；配置在
   `~/Library/Application Support/EGT`。从终端启动时仍是当前目录（或用 `--workspace`）。
6. **没有安装器/自动更新**：产物是目录/`.app`，可自行压缩成 zip 或做 dmg；没有签名安装包。
7. **没有在 Python 3.10 上构建**：CI 的测试矩阵有 3.10，但打包矩阵用 3.12；3.10 构建未实测。
8. **Nuitka 的 bundle**：产物是 `egt_entry.app`（内部可执行文件叫 `EGT`），不是 `EGT.app`；
   没有设置图标；构建日志显示最低 macOS 被钉在构建机 SDK（本机为 26.0）。仅作 A/B 用，
   未打磨发布命名/图标/部署目标。

## 8. 回归与测试

- `tests/integration/test_packaging_assets.py`：入口点调用真实 CLI、spec 的插件收集、构建/冒烟
  脚本、optional extra、CI 矩阵内容；不执行构建。
- `tests/unit/shared/test_logging_setup.py`：日志文件、轮转、不可写路径、`EGT_LOG_DIR` 默认值。
- `tests/gui/test_app_smoke.py`：真实入口子进程设置 `EGT_LOG_DIR`，并断言日志文件非空。
- 真正的构建与三条冻结冒烟不放进默认 pytest（需要可选依赖；PyInstaller 约一分钟、Nuitka
  数分钟），由 `scripts/build_binary.py` / `scripts/build_binary_nuitka.py` +
  `scripts/smoke_binary.py` 承担；两者都不打开真实端口。
