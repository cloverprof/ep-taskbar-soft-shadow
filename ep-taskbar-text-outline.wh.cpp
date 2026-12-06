// ==WindhawkMod==
// @id              ep-taskbar-text-outline
// @name            ExplorerPatcher Taskbar Soft Shadow & Transparency
// @description     为 ExplorerPatcher (ep_taskbar) 透明任务栏添加微阴影与零轮询全透明（支持工作目录下 Worker DLL + settings.ini 自动热更新，后续无需再进 Windhawk 手动改代码）
// @version         3.0.0
// @author          Custom
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -luxtheme -lgdi32 -luser32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# ExplorerPatcher Taskbar Soft Shadow & Transparency (v3.0.0 热更新桥接版)

本 Mod 在 Windhawk 中一次性挂载底层 Hook，并自动加载与监听以下目录的 Worker DLL 与配置：
`D:\AAA_Ddesk\Antigravity_Total\TaskbarTextOutline`

* **`taskbar_shadow_worker.dll`**：负责全部任务栏文字（含动态跳秒时钟、按钮标题、`中` 输入法）、白色托盘图标的柔化微阴影渲染，以及零轮询全透明。
* **`settings.ini`**：当 `useIniOverride=1` 时，外部修改 `settings.ini` 或替换 `taskbar_shadow_worker.dll` 后约 0.2 秒自动无感热重载并重绘任务栏，**以后无需再打开 Windhawk 复制粘贴**。
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- shadowScope: all
  $name: 微阴影作用范围（仅当 settings.ini 未接管时生效）
  $options:
  - all: 全部文字 + 托盘图标 + 任务栏图标（推荐）
  - tray_and_text: 全部文字 + 仅右侧托盘区图标
  - text_only: 仅任务栏文字（时间、标题）
- shadowStrength: 78
  $name: 微阴影浓度 (0~100%)
- blurPasses: 1
  $name: 阴影柔化半径 (1~2)
- keepTransparent: true
  $name: 内置零轮询全透明任务栏（替代 BlurClear）
- stopBlurClear: true
  $name: 自动结束后台 Private.BlurClear.exe
*/
// ==/WindhawkModSettings==

#ifndef PSAPI_VERSION
#define PSAPI_VERSION 2
#endif

#include <windows.h>
#include <commctrl.h>
#include <psapi.h>
#include <uxtheme.h>

#include <atomic>
#include <cstdint>
#include <cwchar>

namespace abi {

constexpr uint32_t kAbiVersion = 3;
constexpr size_t kMaxImageListSlots = 4;

using DrawThemeTextEx_t = HRESULT(WINAPI*)(HTHEME,
                                           HDC,
                                           int,
                                           int,
                                           LPCWSTR,
                                           int,
                                           DWORD,
                                           LPRECT,
                                           const DTTOPTS*);
using DrawIconEx_t =
    BOOL(WINAPI*)(HDC, int, int, HICON, int, int, UINT, HBRUSH, UINT);
using GdiAlphaBlend_t = BOOL(WINAPI*)(HDC,
                                      int,
                                      int,
                                      int,
                                      int,
                                      HDC,
                                      int,
                                      int,
                                      int,
                                      int,
                                      BLENDFUNCTION);
using ImageList_DrawIndirect_t = BOOL(WINAPI*)(IMAGELISTDRAWPARAMS*);
using BeginBufferedPaint_t = HPAINTBUFFER(WINAPI*)(HDC,
                                                   const RECT*,
                                                   BP_BUFFERFORMAT,
                                                   BP_PAINTPARAMS*,
                                                   HDC*);
using EndBufferedPaint_t = HRESULT(WINAPI*)(HPAINTBUFFER, BOOL);
using BeginPaint_t = HDC(WINAPI*)(HWND, LPPAINTSTRUCT);
using EndPaint_t = BOOL(WINAPI*)(HWND, const PAINTSTRUCT*);
using SetWindowCompositionAttribute_t = BOOL(WINAPI*)(HWND, void*);
using LoadLibraryExW_t = HMODULE(WINAPI*)(LPCWSTR, HANDLE, DWORD);

struct ImageListSlot {
    HMODULE moduleHandle;
    ImageList_DrawIndirect_t origFn;
};

struct HostApi {
    uint32_t version;
    uint32_t structSize;
    PCWSTR baseDir;

    DrawThemeTextEx_t drawThemeTextExOrig;
    DrawIconEx_t drawIconExOrig;
    GdiAlphaBlend_t gdiAlphaBlendOrig;
    BeginBufferedPaint_t beginBufferedPaintOrig;
    EndBufferedPaint_t endBufferedPaintOrig;
    BeginPaint_t beginPaintOrig;
    EndPaint_t endPaintOrig;
    SetWindowCompositionAttribute_t setWcaOrig;
    LoadLibraryExW_t loadLibraryExWOrig;

    uint32_t imageListSlotCount;
    ImageListSlot imageListSlots[kMaxImageListSlots];

    int whShadowScope;
    int whShadowStrength;
    int whBlurPasses;
    int whKeepTransparent;
    int whStopBlurClear;
};

struct WorkerDispatch {
    uint32_t version;
    uint32_t structSize;

    HRESULT(WINAPI* onDrawThemeTextEx)(HTHEME,
                                       HDC,
                                       int,
                                       int,
                                       LPCWSTR,
                                       int,
                                       DWORD,
                                       LPRECT,
                                       const DTTOPTS*,
                                       uintptr_t callerRetAddr);
    BOOL(WINAPI* onDrawIconEx)(HDC,
                               int,
                               int,
                               HICON,
                               int,
                               int,
                               UINT,
                               HBRUSH,
                               UINT,
                               uintptr_t callerRetAddr);
    BOOL(WINAPI* onGdiAlphaBlend)(HDC,
                                  int,
                                  int,
                                  int,
                                  int,
                                  HDC,
                                  int,
                                  int,
                                  int,
                                  int,
                                  BLENDFUNCTION,
                                  uintptr_t callerRetAddr);
    BOOL(WINAPI* onImageListDrawIndirect)(uint32_t slotIndex,
                                            IMAGELISTDRAWPARAMS* pimldp,
                                            uintptr_t callerRetAddr);
    HPAINTBUFFER(WINAPI* onBeginBufferedPaint)(HDC,
                                               const RECT*,
                                               BP_BUFFERFORMAT,
                                               BP_PAINTPARAMS*,
                                               HDC*,
                                               uintptr_t callerRetAddr);
    HRESULT(WINAPI* onEndBufferedPaint)(HPAINTBUFFER, BOOL);
    HDC(WINAPI* onBeginPaint)(HWND, LPPAINTSTRUCT);
    BOOL(WINAPI* onEndPaint)(HWND, const PAINTSTRUCT*);
    BOOL(WINAPI* onSetWindowCompositionAttribute)(HWND, void*);
    HMODULE(WINAPI* onLoadLibraryExW)(LPCWSTR, HANDLE, DWORD);

    void(__cdecl* onSettingsChanged)(const HostApi* api);
    void(__cdecl* onUninit)();
};

using WorkerInit_t = const WorkerDispatch*(__cdecl*)(const HostApi*);

}  // namespace abi

namespace {

constexpr PCWSTR kWorkerBaseDir =
    L"D:\\AAA_Ddesk\\Antigravity_Total\\TaskbarTextOutline";

abi::HostApi g_host{};
std::atomic<const abi::WorkerDispatch*> g_dispatch{nullptr};
std::atomic<long> g_activeCalls{0};

HMODULE g_workerModule = nullptr;
WCHAR g_workerRuntimePath[MAX_PATH]{};
uint64_t g_workerSeq = 0;

FILETIME g_lastWorkerWrite{};
DWORD g_lastWorkerSize = 0;
FILETIME g_lastIniWrite{};

HANDLE g_stopEvent = nullptr;
HANDLE g_watchThread = nullptr;
CRITICAL_SECTION g_reloadLock;
bool g_lockInited = false;

struct ActiveCallGuard {
    ActiveCallGuard() { g_activeCalls.fetch_add(1, std::memory_order_acquire); }
    ~ActiveCallGuard() {
        g_activeCalls.fetch_sub(1, std::memory_order_release);
    }
};

void PopulateHostSettings(abi::HostApi& host) {
    host.version = abi::kAbiVersion;
    host.structSize = sizeof(abi::HostApi);
    host.baseDir = kWorkerBaseDir;

    int scope = 0;
    PCWSTR scopeStr = Wh_GetStringSetting(L"shadowScope");
    if (scopeStr) {
        if (wcscmp(scopeStr, L"tray_and_text") == 0) {
            scope = 1;
        } else if (wcscmp(scopeStr, L"text_only") == 0) {
            scope = 2;
        }
        Wh_FreeStringSetting(scopeStr);
    }

    host.whShadowScope = scope;
    host.whShadowStrength = Wh_GetIntSetting(L"shadowStrength");
    host.whBlurPasses = Wh_GetIntSetting(L"blurPasses");
    host.whKeepTransparent = Wh_GetIntSetting(L"keepTransparent") != 0 ? 1 : 0;
    host.whStopBlurClear = Wh_GetIntSetting(L"stopBlurClear") != 0 ? 1 : 0;
}

bool GetFileStamp(PCWSTR path, FILETIME& outWrite, DWORD& outSize) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) {
        return false;
    }
    outWrite = fad.ftLastWriteTime;
    outSize = fad.nFileSizeLow;
    return true;
}

bool SameStamp(const FILETIME& a, const FILETIME& b) {
    return a.dwLowDateTime == b.dwLowDateTime &&
           a.dwHighDateTime == b.dwHighDateTime;
}

void CleanupOldRuntimeCopies(PCWSTR runtimeDir, PCWSTR keepPath) {
    WCHAR pattern[MAX_PATH];
    _snwprintf(pattern, MAX_PATH, L"%s\\worker_*.dll", runtimeDir);
    pattern[MAX_PATH - 1] = L'\0';

    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileW(pattern, &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        WCHAR fullPath[MAX_PATH];
        _snwprintf(fullPath, MAX_PATH, L"%s\\%s", runtimeDir, ffd.cFileName);
        fullPath[MAX_PATH - 1] = L'\0';
        if (!keepPath || _wcsicmp(fullPath, keepPath) != 0) {
            DeleteFileW(fullPath);
        }
    } while (FindNextFileW(hFind, &ffd));
    FindClose(hFind);
}

void WaitForActiveCallsDrain() {
    for (int i = 0; i < 400; ++i) {
        if (g_activeCalls.load(std::memory_order_acquire) == 0) return;
        Sleep(2);
    }
}

bool LoadOrReloadWorkerLocked() {
    WCHAR srcDll[MAX_PATH];
    WCHAR runtimeDir[MAX_PATH];
    _snwprintf(srcDll, MAX_PATH, L"%s\\taskbar_shadow_worker.dll",
               kWorkerBaseDir);
    srcDll[MAX_PATH - 1] = L'\0';
    _snwprintf(runtimeDir, MAX_PATH, L"%s\\runtime", kWorkerBaseDir);
    runtimeDir[MAX_PATH - 1] = L'\0';

    FILETIME ftWrite{};
    DWORD sz = 0;
    if (!GetFileStamp(srcDll, ftWrite, sz)) {
        Wh_Log(L"Worker DLL not found: %s", srcDll);
        return false;
    }

    CreateDirectoryW(runtimeDir, nullptr);

    WCHAR copyPath[MAX_PATH];
    ++g_workerSeq;
    _snwprintf(copyPath, MAX_PATH, L"%s\\worker_%lu_%llu.dll", runtimeDir,
               static_cast<unsigned long>(GetTickCount()),
               static_cast<unsigned long long>(g_workerSeq));
    copyPath[MAX_PATH - 1] = L'\0';

    BOOL copied = FALSE;
    for (int retry = 0; retry < 5; ++retry) {
        if (CopyFileW(srcDll, copyPath, FALSE)) {
            copied = TRUE;
            break;
        }
        Sleep(40);
    }
    if (!copied) {
        Wh_Log(L"Failed to copy worker DLL (err=%lu)", GetLastError());
        return false;
    }

    HMODULE newMod = LoadLibraryW(copyPath);
    if (!newMod) {
        Wh_Log(L"LoadLibraryW failed for %s (err=%lu)", copyPath,
               GetLastError());
        DeleteFileW(copyPath);
        return false;
    }

    auto initFn =
        reinterpret_cast<abi::WorkerInit_t>(GetProcAddress(newMod, "Worker_Init"));
    if (!initFn) {
        Wh_Log(L"Worker_Init export missing");
        FreeLibrary(newMod);
        DeleteFileW(copyPath);
        return false;
    }

    PopulateHostSettings(g_host);
    const abi::WorkerDispatch* newDispatch = initFn(&g_host);
    if (!newDispatch || newDispatch->version != abi::kAbiVersion ||
        newDispatch->structSize != sizeof(abi::WorkerDispatch)) {
        Wh_Log(L"Worker ABI mismatch");
        FreeLibrary(newMod);
        DeleteFileW(copyPath);
        return false;
    }

    HMODULE oldMod = g_workerModule;
    WCHAR oldPath[MAX_PATH];
    wcsncpy(oldPath, g_workerRuntimePath, MAX_PATH);
    oldPath[MAX_PATH - 1] = L'\0';

    g_dispatch.store(newDispatch, std::memory_order_release);
    if (oldMod) {
        WaitForActiveCallsDrain();
        FreeLibrary(oldMod);
        if (oldPath[0]) {
            DeleteFileW(oldPath);
        }
    }

    g_workerModule = newMod;
    wcsncpy(g_workerRuntimePath, copyPath, MAX_PATH);
    g_workerRuntimePath[MAX_PATH - 1] = L'\0';
    g_lastWorkerWrite = ftWrite;
    g_lastWorkerSize = sz;

    WCHAR iniPath[MAX_PATH];
    _snwprintf(iniPath, MAX_PATH, L"%s\\settings.ini", kWorkerBaseDir);
    iniPath[MAX_PATH - 1] = L'\0';
    DWORD iniSz = 0;
    GetFileStamp(iniPath, g_lastIniWrite, iniSz);

    CleanupOldRuntimeCopies(runtimeDir, g_workerRuntimePath);
    Wh_Log(L"Loaded worker DLL: %s", g_workerRuntimePath);
    return true;
}

DWORD WINAPI WatcherThreadProc(LPVOID) {
    HANDLE hNotif = FindFirstChangeNotificationW(
        kWorkerBaseDir, FALSE,
        FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
    if (hNotif == INVALID_HANDLE_VALUE) {
        return 0;
    }

    WCHAR dllPath[MAX_PATH];
    WCHAR iniPath[MAX_PATH];
    _snwprintf(dllPath, MAX_PATH, L"%s\\taskbar_shadow_worker.dll",
               kWorkerBaseDir);
    dllPath[MAX_PATH - 1] = L'\0';
    _snwprintf(iniPath, MAX_PATH, L"%s\\settings.ini", kWorkerBaseDir);
    iniPath[MAX_PATH - 1] = L'\0';

    HANDLE handles[2] = {g_stopEvent, hNotif};
    for (;;) {
        DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (wait == WAIT_OBJECT_0) {
            break;
        }
        if (wait != WAIT_OBJECT_0 + 1) {
            break;
        }

        // Debounce file writes (clang++ / editor saving).
        if (WaitForSingleObject(g_stopEvent, 160) == WAIT_OBJECT_0) {
            break;
        }

        EnterCriticalSection(&g_reloadLock);
        FILETIME ftDll{};
        DWORD szDll = 0;
        if (GetFileStamp(dllPath, ftDll, szDll) &&
            (!SameStamp(ftDll, g_lastWorkerWrite) || szDll != g_lastWorkerSize)) {
            LoadOrReloadWorkerLocked();
        } else {
            FILETIME ftIni{};
            DWORD szIni = 0;
            if (GetFileStamp(iniPath, ftIni, szIni) &&
                !SameStamp(ftIni, g_lastIniWrite)) {
                g_lastIniWrite = ftIni;
                PopulateHostSettings(g_host);
                const abi::WorkerDispatch* disp =
                    g_dispatch.load(std::memory_order_acquire);
                if (disp && disp->onSettingsChanged) {
                    disp->onSettingsChanged(&g_host);
                }
            }
        }
        LeaveCriticalSection(&g_reloadLock);

        if (!FindNextChangeNotification(hNotif)) {
            break;
        }
    }

    FindCloseChangeNotification(hNotif);
    return 0;
}

// ============================================================================
// Trampoline Hooks (Thin & Permanent inside Windhawk)
// ============================================================================
HRESULT WINAPI DrawThemeTextEx_Bridge(HTHEME hTheme,
                                      HDC hdc,
                                      int iPartId,
                                      int iStateId,
                                      LPCWSTR pszText,
                                      int cchText,
                                      DWORD dwTextFlags,
                                      LPRECT pRect,
                                      const DTTOPTS* pOptions) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onDrawThemeTextEx) {
        return disp->onDrawThemeTextEx(
            hTheme, hdc, iPartId, iStateId, pszText, cchText, dwTextFlags,
            pRect, pOptions,
            reinterpret_cast<uintptr_t>(__builtin_return_address(0)));
    }
    return g_host.drawThemeTextExOrig(hTheme, hdc, iPartId, iStateId, pszText,
                                      cchText, dwTextFlags, pRect, pOptions);
}

BOOL WINAPI DrawIconEx_Bridge(HDC hdc,
                              int xLeft,
                              int yTop,
                              HICON hIcon,
                              int cxWidth,
                              int cyWidth,
                              UINT istepIfAniCur,
                              HBRUSH hbrFlickerFreeDraw,
                              UINT diFlags) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onDrawIconEx) {
        return disp->onDrawIconEx(
            hdc, xLeft, yTop, hIcon, cxWidth, cyWidth, istepIfAniCur,
            hbrFlickerFreeDraw, diFlags,
            reinterpret_cast<uintptr_t>(__builtin_return_address(0)));
    }
    return g_host.drawIconExOrig(hdc, xLeft, yTop, hIcon, cxWidth, cyWidth,
                                 istepIfAniCur, hbrFlickerFreeDraw, diFlags);
}

BOOL WINAPI GdiAlphaBlend_Bridge(HDC hdcDest,
                                 int xOriginDest,
                                 int yOriginDest,
                                 int wDest,
                                 int hDest,
                                 HDC hdcSrc,
                                 int xOriginSrc,
                                 int yOriginSrc,
                                 int wSrc,
                                 int hSrc,
                                 BLENDFUNCTION ftn) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onGdiAlphaBlend) {
        return disp->onGdiAlphaBlend(
            hdcDest, xOriginDest, yOriginDest, wDest, hDest, hdcSrc, xOriginSrc,
            yOriginSrc, wSrc, hSrc, ftn,
            reinterpret_cast<uintptr_t>(__builtin_return_address(0)));
    }
    return g_host.gdiAlphaBlendOrig(hdcDest, xOriginDest, yOriginDest, wDest,
                                    hDest, hdcSrc, xOriginSrc, yOriginSrc, wSrc,
                                    hSrc, ftn);
}

template <uint32_t SlotIdx>
BOOL WINAPI ImageList_DrawIndirect_Bridge(IMAGELISTDRAWPARAMS* pimldp) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onImageListDrawIndirect) {
        return disp->onImageListDrawIndirect(
            SlotIdx, pimldp,
            reinterpret_cast<uintptr_t>(__builtin_return_address(0)));
    }
    return g_host.imageListSlots[SlotIdx].origFn(pimldp);
}

HPAINTBUFFER WINAPI BeginBufferedPaint_Bridge(HDC hdcTarget,
                                              const RECT* prcTarget,
                                              BP_BUFFERFORMAT dwFormat,
                                              BP_PAINTPARAMS* pPaintParams,
                                              HDC* phdc) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onBeginBufferedPaint) {
        return disp->onBeginBufferedPaint(
            hdcTarget, prcTarget, dwFormat, pPaintParams, phdc,
            reinterpret_cast<uintptr_t>(__builtin_return_address(0)));
    }
    return g_host.beginBufferedPaintOrig(hdcTarget, prcTarget, dwFormat,
                                         pPaintParams, phdc);
}

HRESULT WINAPI EndBufferedPaint_Bridge(HPAINTBUFFER hBufferedPaint,
                                       BOOL fUpdateTarget) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onEndBufferedPaint) {
        return disp->onEndBufferedPaint(hBufferedPaint, fUpdateTarget);
    }
    return g_host.endBufferedPaintOrig(hBufferedPaint, fUpdateTarget);
}

HDC WINAPI BeginPaint_Bridge(HWND hWnd, LPPAINTSTRUCT lpPaint) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onBeginPaint) {
        return disp->onBeginPaint(hWnd, lpPaint);
    }
    return g_host.beginPaintOrig(hWnd, lpPaint);
}

BOOL WINAPI EndPaint_Bridge(HWND hWnd, const PAINTSTRUCT* lpPaint) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onEndPaint) {
        return disp->onEndPaint(hWnd, lpPaint);
    }
    return g_host.endPaintOrig(hWnd, lpPaint);
}

BOOL WINAPI SetWindowCompositionAttribute_Bridge(HWND hWnd, void* pData) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onSetWindowCompositionAttribute) {
        return disp->onSetWindowCompositionAttribute(hWnd, pData);
    }
    return g_host.setWcaOrig(hWnd, pData);
}

HMODULE WINAPI LoadLibraryExW_Bridge(LPCWSTR lpLibFileName,
                                     HANDLE hFile,
                                     DWORD dwFlags) {
    ActiveCallGuard guard;
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onLoadLibraryExW) {
        return disp->onLoadLibraryExW(lpLibFileName, hFile, dwFlags);
    }
    return g_host.loadLibraryExWOrig(lpLibFileName, hFile, dwFlags);
}

void HookAllLoadedComctl32Modules() {
    HMODULE mods[1024];
    DWORD needed = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) {
        return;
    }

    static const abi::ImageList_DrawIndirect_t kSlotBridges[abi::kMaxImageListSlots] = {
        ImageList_DrawIndirect_Bridge<0>,
        ImageList_DrawIndirect_Bridge<1>,
        ImageList_DrawIndirect_Bridge<2>,
        ImageList_DrawIndirect_Bridge<3>,
    };

    DWORD count = needed / sizeof(HMODULE);
    if (count > 1024) count = 1024;
    for (DWORD i = 0; i < count; ++i) {
        if (g_host.imageListSlotCount >= abi::kMaxImageListSlots) break;

        WCHAR path[MAX_PATH];
        DWORD len = GetModuleFileNameW(mods[i], path, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) continue;

        PCWSTR fileName = wcsrchr(path, L'\\');
        fileName = fileName ? (fileName + 1) : path;
        if (_wcsicmp(fileName, L"comctl32.dll") != 0) continue;

        void* pDrawInd = reinterpret_cast<void*>(
            GetProcAddress(mods[i], "ImageList_DrawIndirect"));
        if (!pDrawInd) continue;

        uint32_t slot = g_host.imageListSlotCount;
        g_host.imageListSlots[slot].moduleHandle = mods[i];
        if (Wh_SetFunctionHook(
                pDrawInd, reinterpret_cast<void*>(kSlotBridges[slot]),
                reinterpret_cast<void**>(&g_host.imageListSlots[slot].origFn))) {
            ++g_host.imageListSlotCount;
        }
    }
}

}  // namespace

BOOL Wh_ModInit() {
    Wh_Log(L"Initializing ep-taskbar-text-outline v3.0.0 bridge");

    InitializeCriticalSection(&g_reloadLock);
    g_lockInited = true;

    HMODULE hUxTheme = GetModuleHandleW(L"uxtheme.dll");
    if (!hUxTheme) hUxTheme = LoadLibraryW(L"uxtheme.dll");
    if (!hUxTheme) return FALSE;

    void* pBeginBp = reinterpret_cast<void*>(
        GetProcAddress(hUxTheme, "BeginBufferedPaint"));
    void* pEndBp =
        reinterpret_cast<void*>(GetProcAddress(hUxTheme, "EndBufferedPaint"));
    void* pDrawThemeTextEx =
        reinterpret_cast<void*>(GetProcAddress(hUxTheme, "DrawThemeTextEx"));
    if (!pBeginBp || !pEndBp || !pDrawThemeTextEx) return FALSE;

    if (!Wh_SetFunctionHook(
            pBeginBp, reinterpret_cast<void*>(BeginBufferedPaint_Bridge),
            reinterpret_cast<void**>(&g_host.beginBufferedPaintOrig)) ||
        !Wh_SetFunctionHook(
            pEndBp, reinterpret_cast<void*>(EndBufferedPaint_Bridge),
            reinterpret_cast<void**>(&g_host.endBufferedPaintOrig)) ||
        !Wh_SetFunctionHook(
            pDrawThemeTextEx, reinterpret_cast<void*>(DrawThemeTextEx_Bridge),
            reinterpret_cast<void**>(&g_host.drawThemeTextExOrig))) {
        return FALSE;
    }

    HMODULE hGdi32 = GetModuleHandleW(L"gdi32.dll");
    if (hGdi32) {
        void* pGdiAlphaBlend =
            reinterpret_cast<void*>(GetProcAddress(hGdi32, "GdiAlphaBlend"));
        if (pGdiAlphaBlend) {
            Wh_SetFunctionHook(
                pGdiAlphaBlend, reinterpret_cast<void*>(GdiAlphaBlend_Bridge),
                reinterpret_cast<void**>(&g_host.gdiAlphaBlendOrig));
        }
    }

    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    if (hUser32) {
        void* pBeginPaint =
            reinterpret_cast<void*>(GetProcAddress(hUser32, "BeginPaint"));
        void* pEndPaint =
            reinterpret_cast<void*>(GetProcAddress(hUser32, "EndPaint"));
        void* pDrawIconEx =
            reinterpret_cast<void*>(GetProcAddress(hUser32, "DrawIconEx"));
        void* pSetWca = reinterpret_cast<void*>(
            GetProcAddress(hUser32, "SetWindowCompositionAttribute"));

        if (pBeginPaint && pEndPaint) {
            Wh_SetFunctionHook(pBeginPaint,
                               reinterpret_cast<void*>(BeginPaint_Bridge),
                               reinterpret_cast<void**>(&g_host.beginPaintOrig));
            Wh_SetFunctionHook(pEndPaint,
                               reinterpret_cast<void*>(EndPaint_Bridge),
                               reinterpret_cast<void**>(&g_host.endPaintOrig));
        }
        if (pDrawIconEx) {
            Wh_SetFunctionHook(pDrawIconEx,
                               reinterpret_cast<void*>(DrawIconEx_Bridge),
                               reinterpret_cast<void**>(&g_host.drawIconExOrig));
        }
        if (pSetWca) {
            Wh_SetFunctionHook(
                pSetWca,
                reinterpret_cast<void*>(SetWindowCompositionAttribute_Bridge),
                reinterpret_cast<void**>(&g_host.setWcaOrig));
        }
    }

    HMODULE hKernelBase = GetModuleHandleW(L"kernelbase.dll");
    if (!hKernelBase) hKernelBase = GetModuleHandleW(L"kernel32.dll");
    if (hKernelBase) {
        void* pLoadLibraryExW = reinterpret_cast<void*>(
            GetProcAddress(hKernelBase, "LoadLibraryExW"));
        if (pLoadLibraryExW) {
            Wh_SetFunctionHook(
                pLoadLibraryExW,
                reinterpret_cast<void*>(LoadLibraryExW_Bridge),
                reinterpret_cast<void**>(&g_host.loadLibraryExWOrig));
        }
    }

    HookAllLoadedComctl32Modules();
    return TRUE;
}

void Wh_ModAfterInit() {
    EnterCriticalSection(&g_reloadLock);
    LoadOrReloadWorkerLocked();
    LeaveCriticalSection(&g_reloadLock);

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g_stopEvent) {
        g_watchThread =
            CreateThread(nullptr, 0, WatcherThreadProc, nullptr, 0, nullptr);
    }
}

void Wh_ModSettingsChanged() {
    EnterCriticalSection(&g_reloadLock);
    PopulateHostSettings(g_host);
    const abi::WorkerDispatch* disp = g_dispatch.load(std::memory_order_acquire);
    if (disp && disp->onSettingsChanged) {
        disp->onSettingsChanged(&g_host);
    }
    LeaveCriticalSection(&g_reloadLock);
}

void Wh_ModUninit() {
    if (g_stopEvent) {
        SetEvent(g_stopEvent);
    }
    if (g_watchThread) {
        WaitForSingleObject(g_watchThread, 2000);
        CloseHandle(g_watchThread);
        g_watchThread = nullptr;
    }
    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }

    if (g_lockInited) {
        EnterCriticalSection(&g_reloadLock);
    }

    const abi::WorkerDispatch* disp = g_dispatch.exchange(nullptr);
    WaitForActiveCallsDrain();
    if (disp && disp->onUninit) {
        disp->onUninit();
    }
    if (g_workerModule) {
        FreeLibrary(g_workerModule);
        g_workerModule = nullptr;
    }
    if (g_workerRuntimePath[0]) {
        DeleteFileW(g_workerRuntimePath);
        g_workerRuntimePath[0] = L'\0';
    }

    if (g_lockInited) {
        LeaveCriticalSection(&g_reloadLock);
        DeleteCriticalSection(&g_reloadLock);
        g_lockInited = false;
    }
}
