# 打包：把 EGT 冻结成可分发的应用

本仓库用 **PyInstaller** 构建冻结应用（macOS `.app` + 同内容 `onedir`），并提供构建与冒烟脚本。
本文先比较 Python 生态里的可选方案，再说明这里的构建、验证与限制。

## 1. 方案对比

| 方案 | 产物 | 真编译？ | PyQt6 支持 | 构建速度 | 启动 | 跨平台 | 适用判断 |
|---|---|---|---|---|---|---|---|
| **PyInstaller**（本仓库选用） | onedir / onefile / macOS `.app` | 否（打包解释器 + 字节码） | hooks 成熟，Qt 插件自动收集 | 快（本项目约 30–60 s） | onedir 快；onefile 每次解压 | macOS / Windows / Linux | 最快拿到可分发产物；缺点是源码可提取、体积大、杀软偶有误报 |
| **Nuitka** | standalone / onefile / `.app` | 是（生成 C 再编译） | 有 `pyqt6` 插件 | 慢（分钟级，需 C 编译器） | 通常更快 | macOS / Windows / Linux | 想要真编译、启动/体积更好时的下一步；构建链更重，新 Python 版本适配常滞后 |
| **cx_Freeze** | 目录 / 安装包 | 否 | 可用，钩子少于 PyInstaller | 快 | 快 | 三平台 | 简单应用尚可；Qt 插件与边角依赖要自己补 |
| **Briefcase (BeeWare)** | `.app` / `.dmg` / `.msi` / AppImage | 否（打包解释器） | 可用 | 中 | 快 | 三平台 | 想要“脚手架 + 安装器”一条龙；要求按它的项目布局组织，改动大 |
| **py2app / py2exe** | macOS `.app` / Windows exe | 否 | 可用 | 快 | 快 | 各自单平台 | 只做一个平台、且接受各自维护节奏时可用 |
| **PyOxidizer** | 单文件内嵌解释器 | 部分（Rust 嵌入） | 支持较弱 | 慢 | 快 | 三平台 | 项目活跃度与 Qt 支持都不如前两者，不建议 |
| **shiv / pex / zipapp** | `.pyz` / 可执行 zip | 否 | 需要目标机有 Python 与依赖 | 快 | 中 | 有 Python 即可 | 不是“二进制”；适合内部有 Python 环境的部署 |
| **Docker / 远程桌面** | 容器 / 远端 | —— | —— | —— | —— | 服务器 | 不是桌面分发方案；本工具需要本地串口/USB |

**结论**：先用 PyInstaller 把“可分发”跑通；若之后对启动时间、体积或源码保护有硬要求，再评估
Nuitka（先在一个分支上做同样三条冒烟：`--version`、`--open crc`、`--demo`）。

## 2. 本仓库的构建

```bash
# 一次性：把构建工具装进仓库 venv（不是运行时依赖）
.venv/bin/pip install -e ".[packaging]"

# 构建（macOS 产出 dist/EGT.app 与 dist/EGT/；Windows/Linux 产出 dist/EGT/）
.venv/bin/python scripts/build_binary.py

# 冒烟：版本、crc 插件发现、四工具演示；全程 offscreen + mock，不碰真实端口
.venv/bin/python scripts/smoke_binary.py
```

相关文件：

| 文件 | 作用 |
|---|---|
| `packaging/egt_entry.py` | 冻结入口：调用 `egt.app.cli.main`（与 `python -m egt` 同一条 CLI） |
| `packaging/EGT.spec` | onedir + macOS `.app`；`copy_metadata("egt")` 带上 `egt.tools` 入口点元数据；`egt.plugins.crc.module` 作为隐藏导入 |
| `scripts/build_binary.py` | 清理旧产物、调用 PyInstaller、打印产物与可执行文件路径 |
| `scripts/smoke_binary.py` | 三条冻结冒烟；临时 `EGT_CONFIG_DIR` / `--workspace`，`QT_QPA_PLATFORM=offscreen` |
| `pyproject.toml` 的 `packaging` extra | `pyinstaller>=6.16,<7`，只用于构建 |

**为什么 `crc` 要特殊处理**：内置的串口/PPK2/绘图/热图由组合根显式注册，静态 import 可见；
`crc` 走 `egt.tools` entry point，PyInstaller 的静态分析看不到它，所以既复制了 `egt` 的
distribution metadata（入口点定义），又加了隐藏导入（模块本身）。

## 3. 已验证（macOS arm64）

环境：macOS arm64、Python 3.14.7、PyInstaller 6.22.3、PyQt6 6.12.1。

| 项 | 结果 |
|---|---|
| `--version` | `egt 0.3.2`，退出码 0；冷启动约 **0.24 s**（只到版本输出） |
| `--open crc` | 退出码 0，stderr 无“无法激活工具 crc”（入口点元数据确实进了包） |
| `--demo --workspace <临时目录>` | 退出码 0；4 组 `serial_*/*.log` + 1 个 `ppk2_*/*.npz`；三个窗口/面板在 offscreen 下正常构建 |
| 产物 | `dist/EGT.app` 与 `dist/EGT` 各约 **83 MB**（磁盘；框架符号链接只算一次） |
| 架构 / 签名 | Mach-O **arm64**；**ad-hoc 签名**（未用 Developer ID，未公证） |

## 4. 已知限制（分发前要处理的）

1. **未签名/未公证**：换一台 Mac 首次打开可能被 Gatekeeper 拦。临时绕过是右键“打开”，
   或 `xattr -dr com.apple.quarantine /path/EGT.app`；正式分发需要 Apple Developer ID 签名 +
   notarytool 公证 + 装订（staple），本仓库没有这些凭据。
2. **只构建当前解释器的架构**：本机是 arm64 Python，所以只有 arm64；没有 universal2，也没有
   Intel 版本。Windows/Linux 需要在对应系统上各跑一次构建（spec 已按平台分支）。
3. **外部入口点插件不会自动进包**：只有打包时已安装、且被 `copy_metadata` / 隐藏导入覆盖的
   插件会进包；`crc` 是唯一内置的入口点工具。第三方插件需要同样处理（或改为组合根显式注册）。
4. **真实硬件未在冻结包里验证**：串口/PPK2 的实机路径与源码运行一样尚未验证；冒烟只覆盖
   `sim://` 与 mock PPK2。macOS 上 pyserial 的 IOKit/CoreFoundation 通过 ctypes 加载，
   PyInstaller 构建时有“只支持 basename”的警告，但没有影响模拟端点；真机枚举/打开需要在
   有设备的机器上补验。
5. **Finder 启动的工作目录不可用**：源码路径逻辑已回退到 `~/egt_workspace`；配置在
   `~/Library/Application Support/EGT`。从终端启动时仍是当前目录（或用 `--workspace`）。
6. **日志只到 stderr**：`.app` 从 Finder 启动时看不到 stderr；长期方案是加文件日志（见 README
   “还差什么”一节的 P0）。当前排障请从终端启动冻结可执行文件。
7. **没有安装器/自动更新**：产物是目录/`.app`，可自行压缩成 zip 或做 dmg；没有签名安装包。
8. **没有在 Python 3.10 上构建**：`requires-python >= 3.10`，PyInstaller 6.22 支持 3.14；
   用 3.10/3.11/3.12 构建预期可行但未实测。

## 5. Nuitka 备选（未在本仓库实测）

```bash
.venv/bin/pip install nuitka
.venv/bin/python -m nuitka \
  --standalone --onefile \
  --enable-plugin=pyqt6 \
  --include-package=egt \
  --include-package=egt.plugins.crc \
  --include-distribution-metadata=egt \
  --macos-create-app-bundle --macos-app-name=EGT \
  packaging/egt_entry.py
```

要点：`--include-distribution-metadata=egt` 对应 PyInstaller 的 `copy_metadata`（crc 的入口点）；
`--enable-plugin=pyqt6` 负责 Qt 插件；`--include-package=egt` 保证动态导入的插件在包内。
Nuitka 的构建时间、onefile 启动解压、以及 Python 3.14 的适配都需要在目标机器上实测后再切换。

## 6. 回归与测试

- `tests/integration/test_packaging_assets.py`：入口点调用真实 CLI、spec 的元数据/隐藏导入、
  构建与冒烟脚本的路径、`pyinstaller` 只在 optional extra 里——这些在默认离线测试里跑。
- 真正的构建与三条冻结冒烟不放进默认 pytest（需要可选依赖、耗时约一分钟），由
  `scripts/build_binary.py` + `scripts/smoke_binary.py` 承担；两者都不打开真实端口。
