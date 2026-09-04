# AiStone dGPU 托盘控制

这是 `ec_dgpu_ctrl.py` 的原生 Win32 托盘版本。程序直接通过 COM/WMI 访问 `ROOT\\WMI` 中的 `AcpiTest_MULong.GetSetULong`，不调用 Python 或 PowerShell。

程序清单启用了 PerMonitorV2 高 DPI 感知，并要求管理员权限。

## 构建

在 Windows 的 MinGW/LLVM 环境中双击 `build.bat`，或在 Visual Studio Developer Command Prompt 中运行它。脚本会优先使用 `gcc`、其次使用 `clang`，最后尝试 `cl`，生成的 `AiStoneDgpuTray.exe` 位于本目录。

可在启动时附加 `--auto-disable-dgpu-on-launch`。程序会先检查独显：如果 NVIDIA High Definition Audio 设备不存在，视为独显已经禁用，直接跳过；否则启动一个每 3 秒执行一次的自动禁用流程，最多检查 10 次。自动流程中菜单里的启用/禁用项会替换为当前进度提示，成功、已禁用或达到上限后均静默结束。

## 使用

程序必须以管理员身份运行；未提升时会显示错误并退出。启动后只显示托盘图标，右键菜单包含：

- `EC状态：...`（可切换、不可切换、未知或读取失败）
- 分割线
- `启用独显`
- `禁用独显`
- 分割线
- `退出`

EC 返回 `0x55` 时视为可切换，`0xAA` 时视为不可切换。执行操作前程序会重新读取状态；如果不是 `0x55`（或读取失败），会显示“强制启用/强制禁用 / 重试 / 取消”对话框。“重试”只重新检查条件，不写入 EC；强制按钮才会忽略条件并执行写入。确认后直接写入目标值；正常状态下沿用 Python 版本的轮询（最多 10 次、每次 3 秒）。禁用独显还保留了 Python 版本对 NVIDIA High Definition Audio 未就绪时跳过写入的保护。成功或失败均不弹出完成提示，托盘仅静默刷新状态。
