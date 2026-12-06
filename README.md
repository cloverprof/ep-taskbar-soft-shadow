# ExplorerPatcher Taskbar Soft Shadow & Transparency

Windhawk host bridge (`ep-taskbar-text-outline.wh.cpp`) + hot-reloadable worker DLL (`taskbar_shadow_worker.cpp`) for Windows 11 running ExplorerPatcher's Windows 10 taskbar (`ep_taskbar`). Keeps white taskbar text and white monochrome system-tray icons readable on bright or pure-white Wallpaper Engine wallpapers while remaining invisible on dark wallpapers, paired with zero-polling full taskbar transparency.

## Features

- **Dilated Gaussian micro-shadow**: Renders taskbar text (live clock, window titles) and white monochrome tray icons onto isolated offscreen 32-bpp DIBs (`kPad = 4`), applies 1px soft-octagon dilation + `[1, 2, 1]` separable blur + `+1px` vertical drop, and preserves 100% of interior foreground pixels (`srcA == 255` untouched).
- **Smart icon filtering**: Shadows white monochrome tray icons (network, volume, battery, Action Center, tray overflow chevron `^`, and `中`/`英` IME indicator with ClearType fringe neutralization) while skipping colorful app icons and dark-bordered icons.
- **Zero-polling taskbar transparency**: Hooks `SetWindowCompositionAttribute` to maintain `ACCENT_ENABLE_TRANSPARENTGRADIENT` on `Shell_TrayWnd` and `Shell_SecondaryTrayWnd` with 0% idle CPU, replacing legacy `Private.BlurClear.exe` polling loops.
- **200 ms live hot reload**: Watches `taskbar_shadow_worker.dll` and `settings.ini` via `FindFirstChangeNotificationW` so parameter tweaks and recompiled worker DLLs take effect in `explorer.exe` without reopening Windhawk.

## Repository Layout

- `ep-taskbar-text-outline.wh.cpp`: Windhawk Mod v3.0.0 bridge installed once into Windhawk.
- `taskbar_shadow_worker.cpp`: Core GDI/UxTheme offscreen shadow renderer, IAT chevron hook, and transparency logic.
- `taskbar_shadow_worker.dll`: Prebuilt x86-64 worker DLL (zero non-system runtime dependencies).
- `settings.ini`: Live runtime configuration (`shadowScope`, `shadowStrength`, `blurPasses`, `keepTransparent`, `stopBlurClear`).

## Usage

1. Clone this repository to a local folder. If your folder path differs from `D:\AAA_Ddesk\Antigravity_Total\TaskbarTextOutline`, update `kWorkerBaseDir` in `ep-taskbar-text-outline.wh.cpp`.
2. In Windhawk, create a new custom mod, paste `ep-taskbar-text-outline.wh.cpp`, and compile once.
3. Edit `settings.ini` at any time; changes apply automatically within ~200 ms.

## Build Worker DLL from Source

Using Windhawk's bundled Clang/LLVM-MinGW (`clang++.exe`):

```powershell
clang++.exe -std=c++23 -O2 -shared -Wall -Wextra -Werror -fno-exceptions -fno-rtti -nostdlib++ `
  -DUNICODE -D_UNICODE taskbar_shadow_worker.cpp `
  -lgdi32 -luser32 -lcomctl32 -lmsvcrt -lkernel32 `
  -o taskbar_shadow_worker.dll
```
