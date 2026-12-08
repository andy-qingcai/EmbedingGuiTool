# EGT — Embedded GUI Toolbench

> 占位版：完整 README（工具清单 / 快速开始 / 经冒烟验证的启动命令 / 架构导览）在原型验收阶段补全。

跨平台嵌入式 GUI 工具箱（PyQt6）。限界上下文采用 DDD 四层结构，
数据流严格单向：**载入 → 处理 → 显示**。首个工具：多串口同时调试。

```bash
cd /Users/andylos/project/embeding_gui_tool
.venv/bin/python -m egt              # 启动工作台
EGT_MOCK=1 .venv/bin/python -m egt   # 无硬件：模拟设备全功能可跑
.venv/bin/python -m pytest -q        # 全离线测试
```
