# ExplorerPatcher Taskbar Soft Shadow & Transparency

针对在 Windows 11 上通过 **ExplorerPatcher** 启用修改版 **Windows 10 任务栏**（`ep_taskbar`）并额外叠加**任务栏透明美化**的场景打造，彻底解决浅色或纯白壁纸（如 Wallpaper Engine 动态壁纸）下任务栏白色文字与纯白托盘图标融入背景、无法看清的问题。

Built for Windows 11 setups running ExplorerPatcher's Windows 10 taskbar (`ep_taskbar`) with transparent taskbar beautification. Adds a subtle dilated Gaussian micro-shadow to taskbar text and white monochrome tray icons so they stay crisp on bright or pure-white wallpapers while remaining invisible on dark wallpapers, paired with zero-polling full taskbar transparency.

## 核心特性 / Features

- **柔化微阴影渲染（亮壁纸清晰、暗壁纸隐形）**：将任务栏文字（动态跳秒时钟、窗口标题）与纯白单色托盘图标绘制到独立 32-bpp 离屏位图（`kPad = 4`），经 1px 软八角扩张、`[1, 2, 1]` 分离高斯模糊与 `+1px` 垂直微偏移合成阴影，100% 保留前景主体像素（`srcA == 255` 原样不动）。
- **智能图标过滤与彩边净化**：仅为纯白单色托盘图标（网络、音量、电池、操作中心、隐藏托盘折叠箭头 `^` 及 `中`/`英` 输入法指示器）补充柔化底影，自动中和 `InputSwitch.dll` 文字图标的 ClearType 蓝橙子像素彩边，并跳过 Chrome、文件夹、Clash 等自带色彩或深色描边的应用图标。
- **内置零轮询任务栏全透明**：通过 Hook `SetWindowCompositionAttribute` 事件驱动维持 `Shell_TrayWnd` 与 `Shell_SecondaryTrayWnd` 的 `ACCENT_ENABLE_TRANSPARENTGRADIENT` 全透明状态（待机 0% CPU），可直接接管并替代传统 `Private.BlurClear.exe` 的高频后台轮询进程。
- **200 ms 无感热更新**：基于 `FindFirstChangeNotificationW` 监听工作目录下的 `taskbar_shadow_worker.dll` 与 `settings.ini`，调参或重编译后约 200 ms 自动在 `explorer.exe` 内完成热替换与重绘，无需反复打开 Windhawk 重新编译。

## 环境依赖与致谢 / Environment & Acknowledgments

- **[Windhawk](https://github.com/ramensoftware/windhawk)**：运行时函数 Hook 与插件宿主框架。
- **[ExplorerPatcher](https://github.com/valinet/ExplorerPatcher)**：在 Windows 11 上恢复并提供自定义 Windows 10 风格任务栏（`ep_taskbar`）。
- **任务栏与资源管理器透明美化**：
  - **`Private.BlurClear.exe`（BlurClear）**：原机开机自启的任务栏全透明独立小工具（2017 年发布的闭源轻量程序，无官方 GitHub 仓库），为本项目的透明任务栏场景原型；本项目已内置零轮询透明逻辑可直接替代其后台循环进程。
  - **[ExplorerBlurMica](https://github.com/Maplespe/ExplorerBlurMica)**：同机搭配使用的资源管理器透明 / Acrylic / Mica 美化开源项目。
  - **[TranslucentTB](https://github.com/TranslucentTB/TranslucentTB)**：同生态主流开源任务栏透明美化工具（可在 `settings.ini` 中将 `keepTransparent` 设为 `0` 以交由外部透明工具接管）。

## 目录结构 / Repository Layout

- `ep-taskbar-text-outline.wh.cpp`：Windhawk Mod v3.0.0 桥接宿主源码（首次在 Windhawk 中编译安装一次即可）。
- `taskbar_shadow_worker.cpp`：离屏微阴影渲染、托盘折叠箭头 IAT Hook 与零轮询透明核心源码。
- `taskbar_shadow_worker.dll`：预编译 64 位 Worker DLL（仅依赖 Windows 系统原生 DLL）。
- `settings.ini`：实时热更新配置文件（支持调整作用范围 `shadowScope`、阴影浓度 `shadowStrength`、模糊半径 `blurPasses`、内置全透明 `keepTransparent` 等）。
- `LICENSE`：MIT 开源协议。

## 使用说明 / Usage

1. 将本仓库克隆到本地固定目录；若路径与 `D:\AAA_Ddesk\Antigravity_Total\TaskbarTextOutline` 不同，请同步修改 `ep-taskbar-text-outline.wh.cpp` 中的 `kWorkerBaseDir`。
2. 打开 Windhawk 新建空白 Mod，粘贴 `ep-taskbar-text-outline.wh.cpp` 并点击编译启用。
3. 日常调参直接修改 `settings.ini` 保存即可，约 200 ms 自动热生效。

## 从源码编译 Worker DLL / Build from Source

使用 Windhawk 自带的 Clang/LLVM-MinGW 工具链（`clang++.exe`）：

```powershell
clang++.exe -std=c++23 -O2 -shared -Wall -Wextra -Werror -fno-exceptions -fno-rtti -nostdlib++ `
  -DUNICODE -D_UNICODE taskbar_shadow_worker.cpp `
  -lgdi32 -luser32 -lcomctl32 -lmsvcrt -lkernel32 `
  -o taskbar_shadow_worker.dll
```

## License

Released under the [MIT License](./LICENSE).
