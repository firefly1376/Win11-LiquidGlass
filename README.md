<p align="center">
  <img src="assets/liquid_glass_256.png" width="112" height="112" alt="Win11 Liquid Glass icon" />
</p>

<h1 align="center">Win11 Liquid Glass</h1>

<p align="center">
  <strong>iOS 26-style optical refractive Liquid Glass for Windows 11</strong><br />
  为 Windows 11 带来 iOS 26 风格的真实光学折射液态玻璃效果（任务栏、托盘、折叠图标、键盘布局浮窗、开始菜单及其头像/电源菜单、控制中心、通知中心与通知横幅）
</p>

<p align="center">
  <img alt="Platform" src="https://img.shields.io/badge/Platform-Windows%2011%2024H2%2F26H2%20x64-0ea5e9" />
  <img alt="Dependency" src="https://img.shields.io/badge/Requires-Windhawk-6366f1" />
  <img alt="Renderer" src="https://img.shields.io/badge/Renderer-D3D11%20%2B%20DirectComposition%20%2B%20WGC-38bdf8" />
  <img alt="License" src="https://img.shields.io/badge/License-MIT-22c55e" />
</p>

---

## ✨ 功能特性 / Features

| 系统界面 / Surface | 所属进程 / Process | 效果说明 |
| :--- | :--- | :--- |
| **任务栏主停靠胶囊** | `explorer.exe` | 动态读取可见图标包围盒并弹簧平滑伸缩，1:1 实时光学折射 |
| **系统托盘胶囊** | `explorer.exe` | 独立圆角玻璃胶囊，自动适应图标增减与输入法/状态图标 |
| **折叠托盘浮窗 (`^`)** | `explorer.exe` | `TopLevelWindowForOverflowXamlIsland` 玻璃背景与完整悬停/点击穿透 |
| **键盘布局浮窗 (`Win+Space` / 托盘语言按钮)** | `explorer.exe` | 支持系统滑入展开动画与完整悬停/点击穿透 |
| **开始菜单 & 搜索** | `StartMenuExperienceHost.exe` | 清空原生亚克力底板与阴影，统一渲染高通透水滴玻璃 |
| **开始菜单账户头像 & 电源弹出菜单** | `StartMenuExperienceHost.exe` | 底部锚定展开动画与约束弹窗命中修复（`ShouldConstrainToRootBounds` + 柔和暗底），悬停与点击完整准确 |
| **控制中心 & 媒体控制** | `ShellHost.exe` | 双卡片同步跟踪与淡入过渡，支持 `disableControlCenterExclude` 降级开关 |
| **通知中心 & 日历** | `ShellExperienceHost.exe` | 动态贴合动画与尺寸变化 |
| **浮动通知横幅 (Toast)** | `ShellExperienceHost.exe` | 实时捕获浮动通知并跟随按压缩放与右滑退出动画 |

### 核心亮点
- **零 `dwm.exe` 注入**：不修改系统核心合成器，避免更新崩桌面与 Wallpaper Engine MPO 冲突。
- **真实物理光学折射（HLSL v3.18）**：全分辨率 FP16 线性光连续高斯模糊（17-tap 等效；默认 `blurRadiusDip: 0.0` 完全清透），Apple 凸面超椭圆曲线严格向内 3D 斯涅尔折射（无跨缝采样出血），4× RGSS 高斯边缘采样消除圆角左上锯齿，亮度自适应高光/轮廓与无缝外阴影。
- **高刷低开销与全屏避让**：基于 `Windows.Graphics.Capture` `ReportAndRender` 脏矩形累积、`ID3D11DeviceContext1::ClearView`、空闲像素差分 (`PSDiff`) 与 `WM_LGP_WAKE` 弹窗即时唤醒；全屏视频/游戏自动隐藏任务栏玻璃并清帧，打开 Win11 搜索不误隐藏。
- **Toast 与浮窗动画跟随**：跟踪 `StateMachine` 按压缩放/右滑退场并抑制退场复位残影，同步跟随键盘布局与电源菜单展开动画。
- **完全穿透不挡点击**：双叠加窗均采用 `WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP` + `WM_NCHITTEST -> HTTRANSPARENT`。
- **热重载配置与便捷入口**：`config.json` 支持 JSONC（`//` / `/* */`）并内置全参数中英文注释，托盘右键菜单提供 **Reset to Defaults** 一键恢复默认；`Install.bat` 支持可选创建桌面启动快捷方式。
- **便携单程序**：静态链接 C++ 运行库，内嵌自定义多尺寸液态玻璃图标，相对自身目录读取配置与写入日志。

---

## 📋 环境要求 / Requirements

- **操作系统**：Windows 11 **24H2 / 26H2** (x64)
- **前置工具**：[Windhawk](https://windhawk.net/)（安装路径与数据目录会被安装脚本自动探测，兼容标准安装及自定义盘符/便携版）
- **冲突提示**：Windows XAML Diagnostics **每个进程仅允许 1 个消费者**。安装脚本会自动备份注册表并禁用以下官方 Mod（卸载时可自动还原）：
  - `windows-11-taskbar-styler`
  - `windows-11-start-menu-styler`
  - `windows-11-notification-center-styler`

---

## 🚀 快速安装（推荐） / Quick Install

1. 前往 [Releases](../../releases) 下载最新 **`Win11-LiquidGlass-v1.2.2-x64.zip`** 并解压到任意固定目录（例如 `D:\Tools\Win11-LiquidGlass`）。
2. 双击 **`Install.bat`**（自动请求管理员权限），脚本会完成：
   - 自动探测 Windhawk 安装目录、`AppDataPath` 与注册表路径；
   - 备份现有 Windhawk Mod 注册表到 `backup\`；
   - 禁用冲突的官方 Styler 并部署统一桥接 Mod **`local@liquid-glass-panel-bridge` v3.1.15**；
   - 重启 Windhawk 与 3 个轻量级 Shell 弹窗宿主进程（不关闭你的文件夹窗口）；
   - 写入开机自启（`HKCU\Software\Microsoft\Windows\CurrentVersion\Run\LiquidGlassPanels`）并后台启动 `LiquidGlassPanels.exe`；
   - 安装完成后可选在桌面创建 **`Win11 Liquid Glass.lnk`** 启动快捷方式（卸载时会自动校验目标并清理；PowerShell 脚本亦提供 `-CreateDesktopShortcut` / `-RemoveDesktopShortcut` 开关）。

### 卸载与回滚 / Uninstall
双击 **`Uninstall.bat`**（自动请求管理员权限），会自动停止渲染器、删除开机自启、移除桥接 Mod 文件与注册表项、恢复安装前的 Windhawk 配置并重启 Windhawk。

> 可在 `Apply-Windhawk.ps1` / `Rollback-Windhawk.ps1` 中通过 `-WindhawkDir "C:\Path\To\Windhawk"` 手动指定 Windhawk 路径。

---

## ⚙️ 配置调参 (`config.json`)

渲染器每秒自动检测变更并热重载，`config.json` 支持 `//` 与 `/* */` 注释并已附带全参数中英文说明；右键系统托盘图标可暂停/恢复、重载配置、打开配置、**Reset to Defaults（恢复默认值，带确认框）** 或退出。

| 字段 | 默认值 | 说明 |
| :--- | :---: | :--- |
| `enabled` | `true` | 全局开关 |
| `maxFps` | `240` | 弹窗刷新上限 (15–240) |
| `blurRadiusDip` | `0.0` | 玻璃内部轻模糊半径（`0.0` 完全清透，0–32 DIP） |
| `bezelWidthDip` | `30.0` | 边缘透镜倒角宽度 (4–120 DIP) |
| `refractionStrengthDip` | `27.0` | 光学折射位移强度 (-80–80 DIP) |
| `dispersion` | `0.032` | RGB 色散强度 (0–0.6) |
| `saturation` | `1.00` | 玻璃内背景饱和度（`1.0` 原色，0–2.5） |
| `baseTintAlpha` / `maxTintAlpha` | `0.18` / `0.38` | 玻璃底色透明度区间 |
| `specularStrength` | `0.78` | 双侧 Fresnel 镜面高光强度 (0–2.0) |
| `shadowAlpha` / `shadowRadiusDip` | `0.30` / `16.0` | 外投影浓度与半径 |
| `excludePanelFromCapture` | `true` | 捕获时排除面板自身，防文字重影 |
| `logDiagnostics` | `true` | 是否写入 `logs\renderer.log` |

### Windhawk Mod 设置 (`local@liquid-glass-panel-bridge`)
- `excludePanelFromCapture`（默认 `true`）：为宿主机窗口设置 `WDA_EXCLUDEFROMCAPTURE`，避免文字/图标被折射进自身背景玻璃。
- `disableControlCenterExclude`（默认 `false`）：兼容性降级开关；若个别 Windows 11 预览版 DWM 仍阻止托盘折叠菜单点击，可开启此项并重载。
- `enableDiagLog`（默认 `false`）：开启后将桥接诊断日志写入 `%TEMP%\LiquidGlass_bridge_diag.log`。

---

## 🛠️ 从源码构建 / Build from Source

只要本机安装了 Windhawk（自带 Clang 工具链与 `windhawk.lib`），无需额外安装 Visual Studio 或 Windows SDK：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\scripts\Build.ps1 -Version 1.2.2 -SelfTest -Package
```

常用参数：
- `-WindhawkDir <path>`：手动指定 Windhawk 安装目录
- `-RegenerateIcon`：重新程序化生成 `assets\liquid_glass.ico` 及预览 PNG
- `-SelfTest`：构建后运行 `LiquidGlassPanels.exe --self-test`（校验无边框捕获、点击穿透、任务栏 Z-order 自愈 `zOrder`、差分查询、30 帧弹窗压测、内嵌图标与 JSONC 配置解析 `cfg`）
- `-Package`：生成便携分发包 `dist\Win11-LiquidGlass-v<Version>-x64.zip` 与 `dist\SHA256SUMS.txt`

---

## 🧠 架构概览 / Architecture

```text
explorer.exe ────────────────┐
StartMenuExperienceHost.exe ─┼──► local@liquid-glass-panel-bridge (Windhawk v3.1.15)
ShellHost.exe ───────────────┤         │  (Sole XAML Diagnostics consumer + Seqlock SHM)
ShellExperienceHost.exe ─────┘         ▼
                          LiquidGlassPanels.exe (D3D11 + DirectComposition + WGC)
                           ├─ LiquidGlassTaskbarWnd   (Taskbar Dock + Tray strip)
                           └─ LiquidGlassPanelsGlassWnd (Start / Control / Notif / Toast / Overflow)
```

- **Bridge Mod**：[mods/local@liquid-glass-panel-bridge.wh.cpp](mods/local@liquid-glass-panel-bridge.wh.cpp)
- **IPC 共享内存**：[src/panel_ipc.hpp](src/panel_ipc.hpp)
- **渲染器核心**：[src/renderer.hpp](src/renderer.hpp) / [src/main.cpp](src/main.cpp)
- **光学玻璃着色器**：[src/shader_hlsl.hpp](src/shader_hlsl.hpp)
- **便携配置加载器**：[src/config.hpp](src/config.hpp)
- **程序化图标生成与 PE 资源嵌入**：[scripts/Build-IconAndEmbed.ps1](scripts/Build-IconAndEmbed.ps1)

---

## ⚠️ 已知说明 / Notes

- 由于玻璃叠加窗与被接管面板启用了 `WDA_EXCLUDEFROMCAPTURE` 以防止自反馈折射模糊，**常规截图/录屏工具不会拍到液态玻璃层**（这是该零 `dwm.exe` 注入方案的固有设计取舍，物理屏幕显示完全正常）。
- 如果使用 **开始菜单/任务栏/通知中心** 其他 Windhawk 美化 Mod，请先禁用它们以免抢占 XAML Diagnostics 单消费者槽位。
- 如果同时使用 **Wallpaper Engine**，打开 Win11 搜索时若出现任务栏背景变黑/动态壁纸暂停，请在 Wallpaper Engine 中添加规则：`设置 → 性能 → 应用程序规则 → 添加 shellhost.exe → 条件：全屏时 → 动作：保持运行`。
- 本项目仅包含 `local@liquid-glass-panel-bridge` 与 `LiquidGlassPanels` 原创实现，不包含任何第三方 Windhawk Mod 源码。
- 对于双显机型，建议开启独显直连，集成显卡可能无法满足液态玻璃的渲染要求。

---

## 🐛 问题反馈 / Issue 提交规范

提交 Issue 时请尽量提供以下信息，方便快速定位问题：

1. **系统环境信息**
   - Windows 11 版本与完整内部版本号（运行 `winver` 或 `ver` 查看，例如 `26H2 / Build 26320.10270`）
   - 分辨率、刷新率、DPI 缩放比例（例如 `2560×1600 @ 240Hz, 150%`）
   - 显卡型号（如核显 / 独显双卡环境请同时注明）与 Windhawk 版本
   - 同时运行的相关美化或壁纸软件（如 Wallpaper Engine、TranslucentTB、StartAllBack 或其他 Windhawk Mod）
2. **复现步骤与现象**
   - 写清具体操作顺序（例如：*先按 `Win+A` 打开并关闭控制中心，再点击右下角 `^` 折叠图标*）
   - 明确问题属于**视觉渲染异常**、**掉帧卡顿**还是**点击/悬停无响应**
   - 若为视觉问题，建议附**手机实拍照片或短视频**（因 `WDA_EXCLUDEFROMCAPTURE` 设计，常规系统截屏/录屏拍不到液态玻璃层）
3. **关键日志**
   - `logs\renderer.log`：截取复现前后约 **100 行**（尽量包含 `Bridge connections`、`diag`、`Perf:` 行）
   - 安装或卸载异常：附上 `logs\apply.log` 或 `logs\rollback.log`
   - 若面板未被识别或命中异常：可在 Windhawk 中打开 `local@liquid-glass-panel-bridge` 设置，临时启用 **`enableDiagLog: true`**，复现后附上 `%TEMP%\LiquidGlass_bridge_diag.log`（排查完毕后建议重新关闭）
4. **自检结果**
   - 右键系统托盘图标退出 `LiquidGlassPanels.exe`，在项目目录运行 `bin\LiquidGlassPanels.exe --self-test`，并贴出 `logs\renderer.log` 末尾的 `SELF-TEST` 摘要行。
5. **隐私提示**
   - 上传日志或图片前，请自行检查并脱敏用户名、个人路径及敏感窗口标题。

---

## 📄 License

[MIT License](LICENSE) © 2026 Qinyue Tang (firefly1376)
