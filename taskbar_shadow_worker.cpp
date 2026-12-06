#ifndef PSAPI_VERSION
#define PSAPI_VERSION 2
#endif

#include <windows.h>
#include <commctrl.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <uxtheme.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>

// ============================================================================
// Shared Host <-> Worker C ABI (must stay identical to ep-taskbar-text-outline.wh.cpp)
// ============================================================================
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

}  // namespace abi

// ============================================================================
// Worker Implementation (Zero external C++ runtime dependencies)
// ============================================================================
namespace {

enum class ShadowScope : int {
    All = 0,
    TrayAndText = 1,
    TextOnly = 2,
};

enum WINDOWCOMPOSITIONATTRIB : DWORD {
    WCA_ACCENT_POLICY = 19,
};

enum ACCENT_STATE : int {
    ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
};

struct ACCENT_POLICY {
    int AccentState;
    int AccentFlags;
    DWORD GradientColor;
    int AnimationId;
};

struct WINDOWCOMPOSITIONATTRIBDATA {
    DWORD Attrib;
    PVOID pvData;
    SIZE_T cbData;
};

struct BpFrame {
    HPAINTBUFFER handle;
    int8_t kind;  // +1 taskbar, -1 non-taskbar, 0 unknown
    bool isTaskList;
};

struct PaintFrame {
    HWND hwnd;
    int8_t kind;  // +1 taskbar, -1 non-taskbar
    bool isTaskList;
};

constexpr int kStackCap = 16;

struct ThreadState {
    int bpDepth;
    BpFrame bpStack[kStackCap];
    int paintDepth;
    PaintFrame paintStack[kStackCap];
    int inInternalDraw;
    int inEndBufferedPaint;
};

struct ScratchBuffer {
    uint8_t* ptr = nullptr;
    size_t capacity = 0;

    uint8_t* Ensure(size_t bytes) {
        if (bytes <= capacity && ptr) return ptr;
        void* next = ptr ? HeapReAlloc(GetProcessHeap(), 0, ptr, bytes)
                         : HeapAlloc(GetProcessHeap(), 0, bytes);
        if (!next) return nullptr;
        ptr = static_cast<uint8_t*>(next);
        capacity = bytes;
        return ptr;
    }

    ~ScratchBuffer() {
        if (ptr) {
            HeapFree(GetProcessHeap(), 0, ptr);
            ptr = nullptr;
            capacity = 0;
        }
    }
};

abi::HostApi g_host{};

std::atomic<int> g_shadowScope{static_cast<int>(ShadowScope::All)};
std::atomic<int> g_strength255{199};  // 78%
std::atomic<int> g_blurPasses{1};
std::atomic<bool> g_keepTransparent{true};
std::atomic<bool> g_stopBlurClear{true};

std::atomic<uintptr_t> g_epBase{0};
std::atomic<uintptr_t> g_epEnd{0};
std::atomic<uintptr_t> g_thumbDrawStart{0};
std::atomic<uintptr_t> g_thumbDrawEnd{0};
std::atomic<uintptr_t> g_thumbPaintStart{0};
std::atomic<uintptr_t> g_thumbPaintEnd{0};
std::atomic<uintptr_t> g_thumbOverlayStart{0};
std::atomic<uintptr_t> g_thumbOverlayEnd{0};

// Thread-local state (only POD + HeapFree destructor on TLS slot)
thread_local ScratchBuffer g_tlsScratch;

ThreadState& GetTls() {
    thread_local ThreadState state{};
    return state;
}

struct IntScopeGuard {
    int& counter;
    explicit IntScopeGuard(int& c) : counter(c) { ++counter; }
    ~IntScopeGuard() { --counter; }
};

inline int ClampInt(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

inline bool IsValidShadowIconSize(int w, int h) {
    if (w < 4 || w > 64 || h < 4 || h > 80) return false;
    if (h <= 4 && w >= h * 4) return false;  // Skip thin button underlines.
    return true;
}

using DrawThemeBackground_t =
    HRESULT(WINAPI*)(HTHEME, HDC, int, int, LPCRECT, LPCRECT);

std::atomic<void**> g_epDrawThemeBgSlot{nullptr};
DrawThemeBackground_t g_drawThemeBgOrig = nullptr;
std::atomic<long> g_internalIatCalls{0};

struct AtomicLongGuard {
    std::atomic<long>& counter;
    explicit AtomicLongGuard(std::atomic<long>& c) : counter(c) {
        counter.fetch_add(1, std::memory_order_acquire);
    }
    ~AtomicLongGuard() {
        counter.fetch_sub(1, std::memory_order_release);
    }
};

HRESULT WINAPI DrawThemeBackground_EpHook(HTHEME hTheme,
                                          HDC hdc,
                                          int iPartId,
                                          int iStateId,
                                          LPCRECT pRect,
                                          LPCRECT pClipRect);

bool IsEpTaskbarModule(HMODULE hMod) {
    if (!hMod) return false;
    WCHAR path[MAX_PATH];
    DWORD len = GetModuleFileNameW(hMod, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;

    PCWSTR fileName = wcsrchr(path, L'\\');
    fileName = fileName ? (fileName + 1) : path;
    return _wcsnicmp(fileName, L"ep_taskbar.", 11) == 0;
}

void HookEpDrawThemeBackground(HMODULE hMod) {
    if (!hMod) return;

    HMODULE hUxTheme = GetModuleHandleW(L"uxtheme.dll");
    if (!hUxTheme) return;
    auto realProc = reinterpret_cast<DrawThemeBackground_t>(
        GetProcAddress(hUxTheme, "DrawThemeBackground"));
    if (!realProc) return;

    MODULEINFO uxMi{};
    uintptr_t uxBase = 0, uxEnd = 0;
    if (K32GetModuleInformation(GetCurrentProcess(), hUxTheme, &uxMi,
                                sizeof(uxMi))) {
        uxBase = reinterpret_cast<uintptr_t>(uxMi.lpBaseOfDll);
        uxEnd = uxBase + static_cast<uintptr_t>(uxMi.SizeOfImage);
    }

    auto base = reinterpret_cast<uintptr_t>(hMod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;

    const auto& dir =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress || !dir.Size) return;

    auto* desc =
        reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; desc->Name; ++desc) {
        const char* dllName = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(dllName, "UxTheme.dll") != 0) continue;

        DWORD origRva =
            desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        auto* origThunk =
            reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + origRva);
        auto* iatSlot = reinterpret_cast<void**>(base + desc->FirstThunk);

        for (; origThunk->u1.AddressOfData; ++origThunk, ++iatSlot) {
            if (IMAGE_SNAP_BY_ORDINAL64(origThunk->u1.Ordinal)) continue;
            auto* ibn = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                base + origThunk->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(ibn->Name),
                       "DrawThemeBackground") != 0) {
                continue;
            }

            void* curVal = *iatSlot;
            uintptr_t curAddr = reinterpret_cast<uintptr_t>(curVal);
            if (uxBase && curAddr >= uxBase && curAddr < uxEnd) {
                g_drawThemeBgOrig =
                    reinterpret_cast<DrawThemeBackground_t>(curVal);
            } else {
                g_drawThemeBgOrig = realProc;
            }

            DWORD oldProt = 0;
            if (VirtualProtect(iatSlot, sizeof(void*), PAGE_READWRITE,
                               &oldProt)) {
                InterlockedExchangePointer(
                    iatSlot, reinterpret_cast<void*>(&DrawThemeBackground_EpHook));
                VirtualProtect(iatSlot, sizeof(void*), oldProt, &oldProt);
                FlushInstructionCache(GetCurrentProcess(), iatSlot,
                                      sizeof(void*));
                g_epDrawThemeBgSlot.store(iatSlot, std::memory_order_release);
            }
            return;
        }
    }
}

void UnhookEpDrawThemeBackground() {
    void** slot = g_epDrawThemeBgSlot.exchange(nullptr, std::memory_order_acq_rel);
    if (slot && g_drawThemeBgOrig) {
        void* cur = *slot;
        if (cur == reinterpret_cast<void*>(&DrawThemeBackground_EpHook)) {
            DWORD oldProt = 0;
            if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                InterlockedExchangePointer(
                    slot, reinterpret_cast<void*>(g_drawThemeBgOrig));
                VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
                FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void*));
            }
        }
    }

    for (int i = 0; i < 400; ++i) {
        if (g_internalIatCalls.load(std::memory_order_acquire) == 0) break;
        Sleep(2);
    }
}

void UpdateEpTaskbarModuleBounds(HMODULE hMod) {
    MODULEINFO mi{};
    if (!K32GetModuleInformation(GetCurrentProcess(), hMod, &mi, sizeof(mi))) {
        return;
    }

    uintptr_t base = reinterpret_cast<uintptr_t>(mi.lpBaseOfDll);
    uintptr_t end = base + static_cast<uintptr_t>(mi.SizeOfImage);

    auto setRange = [&](PCSTR sym, SIZE_T span,
                        std::atomic<uintptr_t>& outStart,
                        std::atomic<uintptr_t>& outEnd) {
        FARPROC p = GetProcAddress(hMod, sym);
        if (p) {
            uintptr_t addr = reinterpret_cast<uintptr_t>(p);
            outStart.store(addr, std::memory_order_relaxed);
            outEnd.store(addr + span, std::memory_order_relaxed);
        } else {
            outStart.store(0, std::memory_order_relaxed);
            outEnd.store(0, std::memory_order_relaxed);
        }
    };

    setRange(
        "?_DrawText@CTaskListThumbnailWnd@@AEAAXPEAUHDC__@@HPEBUtagRECT@@_N22@Z",
        0x400, g_thumbDrawStart, g_thumbDrawEnd);
    setRange(
        "?_HandlePaint@CTaskListThumbnailWnd@@AEAAXPEAUHDC__@@UtagRECT@@@Z",
        0x900, g_thumbPaintStart, g_thumbPaintEnd);
    setRange("?_PaintOverlay@CTaskListThumbnailWnd@@AEAAXXZ", 0x400,
             g_thumbOverlayStart, g_thumbOverlayEnd);

    g_epEnd.store(end, std::memory_order_release);
    g_epBase.store(base, std::memory_order_release);

    HookEpDrawThemeBackground(hMod);
}

void ScanLoadedModulesForEpTaskbar() {
    HMODULE mods[1024];
    DWORD needed = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) {
        return;
    }
    DWORD count = needed / sizeof(HMODULE);
    if (count > 1024) count = 1024;
    for (DWORD i = 0; i < count; ++i) {
        if (IsEpTaskbarModule(mods[i])) {
            UpdateEpTaskbarModuleBounds(mods[i]);
            break;
        }
    }
}

bool IsAddrInEpTaskbar(uintptr_t addr, bool& outInThumbnail) {
    outInThumbnail = false;
    uintptr_t base = g_epBase.load(std::memory_order_acquire);
    uintptr_t end = g_epEnd.load(std::memory_order_relaxed);
    if (!base || addr < base || addr >= end) return false;

    auto inRange = [&](const std::atomic<uintptr_t>& s,
                       const std::atomic<uintptr_t>& e) {
        uintptr_t sv = s.load(std::memory_order_relaxed);
        uintptr_t ev = e.load(std::memory_order_relaxed);
        return sv != 0 && addr >= sv && addr < ev;
    };

    outInThumbnail = inRange(g_thumbDrawStart, g_thumbDrawEnd) ||
                     inRange(g_thumbPaintStart, g_thumbPaintEnd) ||
                     inRange(g_thumbOverlayStart, g_thumbOverlayEnd);
    return true;
}

bool IsTrayTopLevelWindow(HWND hWnd) {
    if (!hWnd) return false;
    WCHAR cls[64];
    int len = GetClassNameW(hWnd, cls, 64);
    if (len <= 0) return false;
    return wcscmp(cls, L"Shell_TrayWnd") == 0 ||
           wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

bool IsTaskbarWindowOrChild(HWND hWnd) {
    if (!hWnd) return false;
    HWND root = GetAncestor(hWnd, GA_ROOT);
    if (!root) root = hWnd;
    return IsTrayTopLevelWindow(root);
}

bool IsTaskListWindow(HWND hWnd) {
    for (HWND cur = hWnd; cur != nullptr; cur = GetParent(cur)) {
        WCHAR cls[64];
        int len = GetClassNameW(cur, cls, 64);
        if (len <= 0) break;
        if (wcscmp(cls, L"MSTaskListWClass") == 0 ||
            wcscmp(cls, L"MSTaskSwWClass") == 0) {
            return true;
        }
        if (wcscmp(cls, L"Shell_TrayWnd") == 0 ||
            wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
            break;
        }
    }
    return false;
}

bool ClassifyDrawContext(HDC hdc, uintptr_t /*retAddr*/, bool& outIsTaskList) {
    outIsTaskList = false;

    if (hdc) {
        HWND hw = WindowFromDC(hdc);
        if (hw) {
            if (IsTaskbarWindowOrChild(hw)) {
                outIsTaskList = IsTaskListWindow(hw);
                return true;
            }
            return false;
        }
    }

    ThreadState& ts = GetTls();
    if (ts.bpDepth > 0) {
        const BpFrame& top = ts.bpStack[ts.bpDepth - 1];
        if (top.kind != 0) {
            outIsTaskList = top.isTaskList;
            return top.kind > 0;
        }
    }

    if (ts.paintDepth > 0) {
        const PaintFrame& top = ts.paintStack[ts.paintDepth - 1];
        if (top.kind != 0) {
            outIsTaskList = top.isTaskList;
            return top.kind > 0;
        }
    }

    return false;
}

inline bool ShouldShadowIcon(bool isTaskList) {
    ShadowScope scope =
        static_cast<ShadowScope>(g_shadowScope.load(std::memory_order_relaxed));
    if (scope == ShadowScope::TextOnly) return false;
    if (scope == ShadowScope::TrayAndText && isTaskList) return false;
    return true;
}

// ============================================================================
// Dilated Soft Micro-Shadow on Isolated 32-bit Premultiplied Top-Down DIB
// ============================================================================
void ApplyDilatedSoftShadow(uint32_t* px, int w, int h) {
    if (!px || w <= 0 || h <= 0) return;

    const int strength255 = g_strength255.load(std::memory_order_relaxed);
    if (strength255 <= 0) return;

    const int blurPasses = g_blurPasses.load(std::memory_order_relaxed);
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (n > 2u * 1024u * 1024u) return;

    uint8_t* scratch = g_tlsScratch.Ensure(n * 3);
    if (!scratch) return;

    uint8_t* dil = scratch;
    uint8_t* tmp = scratch + n;
    uint8_t* blur = scratch + n * 2;

    int minX = w, minY = h, maxX = -1, maxY = -1;
    for (int y = 0; y < h; ++y) {
        const uint32_t* row = px + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            if ((row[x] >> 24) > 0) {
                if (x < minX) minX = x;
                if (x > maxX) maxX = x;
                if (y < minY) minY = y;
                if (y > maxY) maxY = y;
            }
        }
    }
    if (maxX < minX) return;

    const int margin = 2 + blurPasses * 2;
    const int roiMinX = ClampInt(minX - margin, 0, w - 1);
    const int roiMinY = ClampInt(minY - margin, 0, h - 1);
    const int roiMaxX = ClampInt(maxX + margin, 0, w - 1);
    const int roiMaxY = ClampInt(maxY + margin, 0, h - 1);

    // Step 1: 1px soft-octagon dilation (cardinal=100%, diagonal=70%)
    for (int y = roiMinY; y <= roiMaxY; ++y) {
        const int ym = (y > 0) ? (y - 1) : y;
        const int yp = (y + 1 < h) ? (y + 1) : y;
        const uint32_t* rM = px + static_cast<size_t>(ym) * w;
        const uint32_t* rC = px + static_cast<size_t>(y) * w;
        const uint32_t* rP = px + static_cast<size_t>(yp) * w;
        uint8_t* dRow = dil + static_cast<size_t>(y) * w;

        for (int x = roiMinX; x <= roiMaxX; ++x) {
            const int xm = (x > 0) ? (x - 1) : x;
            const int xp = (x + 1 < w) ? (x + 1) : x;

            int m = static_cast<int>(rC[x] >> 24);
            int c1 = static_cast<int>(rM[x] >> 24);
            int c2 = static_cast<int>(rP[x] >> 24);
            int c3 = static_cast<int>(rC[xm] >> 24);
            int c4 = static_cast<int>(rC[xp] >> 24);
            int cMax = c1 > c2 ? c1 : c2;
            if (c3 > cMax) cMax = c3;
            if (c4 > cMax) cMax = c4;
            if (cMax > m) m = cMax;

            int d1 = static_cast<int>(rM[xm] >> 24);
            int d2 = static_cast<int>(rM[xp] >> 24);
            int d3 = static_cast<int>(rP[xm] >> 24);
            int d4 = static_cast<int>(rP[xp] >> 24);
            int dMax = d1 > d2 ? d1 : d2;
            if (d3 > dMax) dMax = d3;
            if (d4 > dMax) dMax = d4;
            dMax = (dMax * 180) >> 8;
            if (dMax > m) m = dMax;

            dRow[x] = static_cast<uint8_t>(m);
        }
    }

    // Step 2: Separable [1, 2, 1] / 4 Gaussian blur
    const uint8_t* srcPlane = dil;
    for (int pass = 0; pass < blurPasses; ++pass) {
        for (int y = roiMinY; y <= roiMaxY; ++y) {
            const uint8_t* sRow = srcPlane + static_cast<size_t>(y) * w;
            uint8_t* tRow = tmp + static_cast<size_t>(y) * w;
            for (int x = roiMinX; x <= roiMaxX; ++x) {
                int c0 = (x > roiMinX) ? sRow[x - 1] : 0;
                int c1 = sRow[x];
                int c2 = (x < roiMaxX) ? sRow[x + 1] : 0;
                tRow[x] = static_cast<uint8_t>((c0 + (c1 << 1) + c2 + 2) >> 2);
            }
        }
        for (int y = roiMinY; y <= roiMaxY; ++y) {
            const uint8_t* r0 =
                (y > roiMinY) ? (tmp + static_cast<size_t>(y - 1) * w) : nullptr;
            const uint8_t* r1 = tmp + static_cast<size_t>(y) * w;
            const uint8_t* r2 =
                (y < roiMaxY) ? (tmp + static_cast<size_t>(y + 1) * w) : nullptr;
            uint8_t* bRow = blur + static_cast<size_t>(y) * w;
            for (int x = roiMinX; x <= roiMaxX; ++x) {
                int v0 = r0 ? r0[x] : 0;
                int v1 = r1[x];
                int v2 = r2 ? r2[x] : 0;
                bRow[x] = static_cast<uint8_t>((v0 + (v1 << 1) + v2 + 2) >> 2);
            }
        }
        srcPlane = blur;
    }

    // Step 3: Premultiplied Source-OVER BlackShadow(0, 0, 0, shA) with +1px gravity
    for (int y = roiMinY; y <= roiMaxY; ++y) {
        uint32_t* pRow = px + static_cast<size_t>(y) * w;
        const uint8_t* bRow = blur + static_cast<size_t>(y) * w;
        const uint8_t* bUp =
            (y > roiMinY) ? (blur + static_cast<size_t>(y - 1) * w) : nullptr;

        for (int x = roiMinX; x <= roiMaxX; ++x) {
            uint32_t p = pRow[x];
            int srcA = static_cast<int>(p >> 24);
            if (srcA >= 255) continue;

            int bCenter = bRow[x];
            int bDrop = bUp ? ((bUp[x] * 220) >> 8) : 0;
            int bMix = (bCenter > bDrop) ? bCenter : bDrop;
            if (bMix <= 0) continue;

            int shA = (bMix * strength255 + 127) / 255;
            if (shA <= 0) continue;

            int outA = srcA + ((shA * (255 - srcA) + 127) / 255);
            pRow[x] = (p & 0x00FFFFFFu) | (static_cast<uint32_t>(outA) << 24);
        }
    }
}

struct TempDib {
    HDC hdc = nullptr;
    HBITMAP hbm = nullptr;
    HGDIOBJ oldBm = nullptr;
    uint32_t* bits = nullptr;
    int width = 0;
    int height = 0;

    bool Create(int w, int h) {
        if (w <= 0 || h <= 0) return false;
        hdc = CreateCompatibleDC(nullptr);
        if (!hdc) return false;

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* rawBits = nullptr;
        hbm = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &rawBits, nullptr, 0);
        if (!hbm || !rawBits) {
            Destroy();
            return false;
        }
        oldBm = SelectObject(hdc, hbm);
        bits = reinterpret_cast<uint32_t*>(rawBits);
        width = w;
        height = h;
        return true;
    }

    void Destroy() {
        if (hdc && oldBm) {
            SelectObject(hdc, oldBm);
            oldBm = nullptr;
        }
        if (hbm) {
            DeleteObject(hbm);
            hbm = nullptr;
        }
        if (hdc) {
            DeleteDC(hdc);
            hdc = nullptr;
        }
        bits = nullptr;
        width = 0;
        height = 0;
    }

    ~TempDib() { Destroy(); }
};

bool IsWhiteMonochromeIcon(const uint32_t* px,
                           int stride,
                           int pad,
                           int innerW,
                           int innerH) {
    int maxAlpha = 0;
    int borderTotal = 0;
    int borderOpaque = 0;
    int totalVisible = 0;
    int strongColorPixels = 0;
    int darkPixels = 0;
    int lightGlyphPixels = 0;

    for (int y = 0; y < innerH; ++y) {
        const uint32_t* row = px + static_cast<size_t>(y + pad) * stride + pad;
        bool isEdgeY = (y == 0 || y == innerH - 1);
        for (int x = 0; x < innerW; ++x) {
            uint32_t p = row[x];
            int a = static_cast<int>(p >> 24);
            if (a > maxAlpha) maxAlpha = a;
            if (isEdgeY || x == 0 || x == innerW - 1) {
                ++borderTotal;
                if (a >= 96) ++borderOpaque;
            }
            if (a >= 140) {
                ++totalVisible;
                int r = static_cast<int>((p >> 16) & 0xFF);
                int g = static_cast<int>((p >> 8) & 0xFF);
                int b = static_cast<int>(p & 0xFF);
                int maxC = r > g ? r : g;
                if (b > maxC) maxC = b;
                int minC = r < g ? r : g;
                if (b < minC) minC = b;
                int chroma = maxC - minC;

                if (chroma * 255 > a * 85) {
                    ++strongColorPixels;
                }
                if (a >= 190 && maxC < 85) {
                    ++darkPixels;
                }
                if (maxC * 255 >= a * 185 && minC * 255 >= a * 110 &&
                    chroma * 255 <= a * 115) {
                    ++lightGlyphPixels;
                }
            }
        }
    }

    if (maxAlpha < 180 || totalVisible <= 0) return false;
    if (borderTotal > 0 && (borderOpaque * 100) >= (borderTotal * 85)) {
        return false;
    }
    if (strongColorPixels * 12 >= totalVisible) return false;
    if (darkPixels * 5 >= totalVisible) return false;
    if (lightGlyphPixels * 2 < totalVisible) return false;
    return true;
}

void NeutralizeClearTypeFringes(uint32_t* px, int w, int h) {
    if (!px || w <= 0 || h <= 0) return;
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    for (size_t i = 0; i < n; ++i) {
        uint32_t p = px[i];
        int a = static_cast<int>(p >> 24);
        if (a <= 0) continue;

        int r = static_cast<int>((p >> 16) & 0xFF);
        int g = static_cast<int>((p >> 8) & 0xFF);
        int b = static_cast<int>(p & 0xFF);
        int maxC = r > g ? r : g;
        if (b > maxC) maxC = b;
        int minC = r < g ? r : g;
        if (b < minC) minC = b;
        int chroma = maxC - minC;

        if (chroma > 0 && chroma * 255 <= a * 125 && maxC * 255 >= a * 140) {
            int lum = (r * 77 + g * 150 + b * 29 + 128) >> 8;
            int gray = lum > maxC ? lum : ((lum + maxC + 1) >> 1);
            if (gray > a) gray = a;
            px[i] = (static_cast<uint32_t>(a) << 24) |
                    (static_cast<uint32_t>(gray) << 16) |
                    (static_cast<uint32_t>(gray) << 8) |
                    static_cast<uint32_t>(gray);
        }
    }
}

BOOL BlitTrayDibUnclipped(HDC hdcDest,
                          int x,
                          int y,
                          const TempDib& dib,
                          bool isTaskList) {
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;

    if (isTaskList) {
        return g_host.gdiAlphaBlendOrig(hdcDest, x, y, dib.width, dib.height,
                                        dib.hdc, 0, 0, dib.width, dib.height,
                                        bf);
    }

    HRGN savedRgn = CreateRectRgn(0, 0, 0, 0);
    int hasClip = savedRgn ? GetClipRgn(hdcDest, savedRgn) : -1;
    if (hasClip == 1) {
        SelectClipRgn(hdcDest, nullptr);
    }

    BOOL ok = g_host.gdiAlphaBlendOrig(hdcDest, x, y, dib.width, dib.height,
                                       dib.hdc, 0, 0, dib.width, dib.height,
                                       bf);

    if (hasClip == 1) {
        SelectClipRgn(hdcDest, savedRgn);
    }
    if (savedRgn) {
        DeleteObject(savedRgn);
    }
    return ok;
}

void LoadSettingsFromSource(const abi::HostApi* api) {
    int scope = api->whShadowScope;
    int strength = api->whShadowStrength;
    int passes = api->whBlurPasses;
    int keepTrans = api->whKeepTransparent;
    int stopBlur = api->whStopBlurClear;

    if (api->baseDir) {
        WCHAR iniPath[MAX_PATH];
        _snwprintf(iniPath, MAX_PATH, L"%s\\settings.ini", api->baseDir);
        iniPath[MAX_PATH - 1] = L'\0';
        if (GetPrivateProfileIntW(L"settings", L"useIniOverride", 0, iniPath) !=
            0) {
            scope = static_cast<int>(
                GetPrivateProfileIntW(L"settings", L"shadowScope", scope, iniPath));
            strength = static_cast<int>(GetPrivateProfileIntW(
                L"settings", L"shadowStrength", strength, iniPath));
            passes = static_cast<int>(GetPrivateProfileIntW(
                L"settings", L"blurPasses", passes, iniPath));
            keepTrans = static_cast<int>(GetPrivateProfileIntW(
                L"settings", L"keepTransparent", keepTrans, iniPath));
            stopBlur = static_cast<int>(GetPrivateProfileIntW(
                L"settings", L"stopBlurClear", stopBlur, iniPath));
        }
    }

    scope = ClampInt(scope, 0, 2);
    strength = ClampInt(strength, 0, 100);
    passes = ClampInt(passes, 1, 2);

    g_shadowScope.store(scope, std::memory_order_relaxed);
    g_strength255.store((strength * 255 + 50) / 100, std::memory_order_relaxed);
    g_blurPasses.store(passes, std::memory_order_relaxed);
    g_keepTransparent.store(keepTrans != 0, std::memory_order_relaxed);
    g_stopBlurClear.store(stopBlur != 0, std::memory_order_relaxed);
}

void ApplyTaskbarTransparencyToHwnd(HWND hWnd) {
    if (!g_host.setWcaOrig) return;
    if (!g_keepTransparent.load(std::memory_order_relaxed)) return;

    ACCENT_POLICY policy{};
    policy.AccentState = ACCENT_ENABLE_TRANSPARENTGRADIENT;
    policy.AccentFlags = 2;
    policy.GradientColor = 0x00000000u;
    policy.AnimationId = 0;

    WINDOWCOMPOSITIONATTRIBDATA data{};
    data.Attrib = WCA_ACCENT_POLICY;
    data.pvData = &policy;
    data.cbData = sizeof(policy);
    g_host.setWcaOrig(hWnd, &data);
}

void TerminateLegacyBlurClear() {
    if (!g_stopBlurClear.load(std::memory_order_relaxed)) return;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"Private.BlurClear.exe") == 0) {
                HANDLE hProc =
                    OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (hProc) {
                    TerminateProcess(hProc, 0);
                    CloseHandle(hProc);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

BOOL CALLBACK NotifyChildThemeChangedProc(HWND hChild, LPARAM) {
    SendMessageTimeoutW(hChild, WM_THEMECHANGED, 0, 0, SMTO_ABORTIFHUNG, 100,
                        nullptr);
    return TRUE;
}

BOOL CALLBACK RefreshTaskbarEnumProc(HWND hWnd, LPARAM lParam) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hWnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;

    if (IsTrayTopLevelWindow(hWnd)) {
        bool restoreTheme = (lParam != 0);
        EnumChildWindows(hWnd, NotifyChildThemeChangedProc, 0);
        SendMessageTimeoutW(hWnd, WM_THEMECHANGED, 0, 0, SMTO_ABORTIFHUNG, 200,
                            nullptr);
        if (!restoreTheme) {
            ApplyTaskbarTransparencyToHwnd(hWnd);
        }
        RedrawWindow(hWnd, nullptr, nullptr,
                     RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
    }
    return TRUE;
}

void RefreshTaskbars(bool restoreTheme) {
    EnumWindows(RefreshTaskbarEnumProc, restoreTheme ? 1 : 0);
}

// ============================================================================
// Hook Callbacks Invoked by Bridge
// ============================================================================
HPAINTBUFFER WINAPI OnBeginBufferedPaint(HDC hdcTarget,
                                         const RECT* prcTarget,
                                         BP_BUFFERFORMAT dwFormat,
                                         BP_PAINTPARAMS* pPaintParams,
                                         HDC* phdc,
                                         uintptr_t callerRetAddr) {
    ThreadState& ts = GetTls();
    if (ts.inInternalDraw) {
        return g_host.beginBufferedPaintOrig(hdcTarget, prcTarget, dwFormat,
                                             pPaintParams, phdc);
    }

    int8_t kind = 0;
    bool isTaskList = false;

    HWND hw = hdcTarget ? WindowFromDC(hdcTarget) : nullptr;
    if (hw) {
        if (IsTaskbarWindowOrChild(hw)) {
            kind = 1;
            isTaskList = IsTaskListWindow(hw);
        } else {
            kind = -1;
        }
    } else if (ts.bpDepth > 0) {
        kind = ts.bpStack[ts.bpDepth - 1].kind;
        isTaskList = ts.bpStack[ts.bpDepth - 1].isTaskList;
    } else if (ts.paintDepth > 0) {
        kind = ts.paintStack[ts.paintDepth - 1].kind;
        isTaskList = ts.paintStack[ts.paintDepth - 1].isTaskList;
    } else if (!hdcTarget || GetObjectType(hdcTarget) == OBJ_DC) {
        bool inThumb = false;
        if (IsAddrInEpTaskbar(callerRetAddr, inThumb)) {
            kind = inThumb ? -1 : 1;
        }
    }

    RECT expandedRc{};
    const RECT* actualRc = prcTarget;
    if (hw && kind == 1 && !isTaskList && prcTarget) {
        int reqW = prcTarget->right - prcTarget->left;
        if (reqW >= 4 && reqW <= 36) {
            RECT clientRc{};
            RECT clipRc{};
            int clipKind = GetClipBox(hdcTarget, &clipRc);
            if (GetClientRect(hw, &clientRc) &&
                (clientRc.right - clientRc.left) > reqW &&
                clipKind != ERROR &&
                (clipKind == NULLREGION ||
                 (clipRc.left <= prcTarget->left - 4 &&
                  clipRc.right >= prcTarget->right + 4))) {
                expandedRc.left = prcTarget->left - 4;
                if (expandedRc.left < clientRc.left) {
                    expandedRc.left = clientRc.left;
                }
                expandedRc.top = prcTarget->top;
                expandedRc.right = prcTarget->right + 4;
                if (expandedRc.right > clientRc.right) {
                    expandedRc.right = clientRc.right;
                }
                expandedRc.bottom = prcTarget->bottom;
                actualRc = &expandedRc;
            }
        }
    }

    HPAINTBUFFER hbp = g_host.beginBufferedPaintOrig(
        hdcTarget, actualRc, dwFormat, pPaintParams, phdc);
    if (!hbp) return hbp;

    if (ts.bpDepth < kStackCap) {
        ts.bpStack[ts.bpDepth++] = BpFrame{hbp, kind, isTaskList};
    } else {
        ++ts.bpDepth;
    }
    return hbp;
}

HRESULT WINAPI OnEndBufferedPaint(HPAINTBUFFER hBufferedPaint,
                                  BOOL fUpdateTarget) {
    ThreadState& ts = GetTls();
    if (!ts.inInternalDraw && ts.bpDepth > 0) {
        --ts.bpDepth;
        if (ts.bpDepth < kStackCap &&
            ts.bpStack[ts.bpDepth].handle != hBufferedPaint) {
            for (int i = ts.bpDepth - 1; i >= 0; --i) {
                if (ts.bpStack[i].handle == hBufferedPaint) {
                    ts.bpDepth = i;
                    break;
                }
            }
        }
    }

    IntScopeGuard endBpGuard(ts.inEndBufferedPaint);
    return g_host.endBufferedPaintOrig(hBufferedPaint, fUpdateTarget);
}

HDC WINAPI OnBeginPaint(HWND hWnd, LPPAINTSTRUCT lpPaint) {
    HDC hdc = g_host.beginPaintOrig(hWnd, lpPaint);
    if (hdc) {
        ThreadState& ts = GetTls();
        bool isTaskbar = IsTaskbarWindowOrChild(hWnd);
        if (ts.paintDepth < kStackCap) {
            ts.paintStack[ts.paintDepth++] = PaintFrame{
                hWnd, static_cast<int8_t>(isTaskbar ? 1 : -1),
                isTaskbar ? IsTaskListWindow(hWnd) : false};
        } else {
            ++ts.paintDepth;
        }
    }
    return hdc;
}

BOOL WINAPI OnEndPaint(HWND hWnd, const PAINTSTRUCT* lpPaint) {
    ThreadState& ts = GetTls();
    if (ts.paintDepth > 0) {
        --ts.paintDepth;
        if (ts.paintDepth < kStackCap && ts.paintStack[ts.paintDepth].hwnd != hWnd) {
            for (int i = ts.paintDepth - 1; i >= 0; --i) {
                if (ts.paintStack[i].hwnd == hWnd) {
                    ts.paintDepth = i;
                    break;
                }
            }
        }
    }
    return g_host.endPaintOrig(hWnd, lpPaint);
}

HRESULT WINAPI OnDrawThemeTextEx(HTHEME hTheme,
                                 HDC hdc,
                                 int iPartId,
                                 int iStateId,
                                 LPCWSTR pszText,
                                 int cchText,
                                 DWORD dwTextFlags,
                                 LPRECT pRect,
                                 const DTTOPTS* pOptions,
                                 uintptr_t callerRetAddr) {
    ThreadState& ts = GetTls();
    if (ts.inInternalDraw || ts.inEndBufferedPaint || !hdc || !pRect ||
        !pszText || cchText == 0 || (cchText < 0 && pszText[0] == L'\0') ||
        !g_host.gdiAlphaBlendOrig) {
        return g_host.drawThemeTextExOrig(hTheme, hdc, iPartId, iStateId,
                                          pszText, cchText, dwTextFlags, pRect,
                                          pOptions);
    }

    if ((dwTextFlags & DT_CALCRECT) ||
        (pOptions && (pOptions->dwFlags & (DTT_CALCRECT | DTT_CALLBACK)))) {
        return g_host.drawThemeTextExOrig(hTheme, hdc, iPartId, iStateId,
                                          pszText, cchText, dwTextFlags, pRect,
                                          pOptions);
    }

    bool isTaskList = false;
    if (!ClassifyDrawContext(hdc, callerRetAddr, isTaskList)) {
        return g_host.drawThemeTextExOrig(hTheme, hdc, iPartId, iStateId,
                                          pszText, cchText, dwTextFlags, pRect,
                                          pOptions);
    }

    if (g_strength255.load(std::memory_order_relaxed) <= 0) {
        return g_host.drawThemeTextExOrig(hTheme, hdc, iPartId, iStateId,
                                          pszText, cchText, dwTextFlags, pRect,
                                          pOptions);
    }

    int rcW = pRect->right - pRect->left;
    int rcH = pRect->bottom - pRect->top;
    if (rcW <= 0 || rcH <= 0 || rcW > 2048 || rcH > 256) {
        return g_host.drawThemeTextExOrig(hTheme, hdc, iPartId, iStateId,
                                          pszText, cchText, dwTextFlags, pRect,
                                          pOptions);
    }

    constexpr int kPad = 4;
    TempDib dib;
    if (!dib.Create(rcW + kPad * 2, rcH + kPad * 2)) {
        return g_host.drawThemeTextExOrig(hTheme, hdc, iPartId, iStateId,
                                          pszText, cchText, dwTextFlags, pRect,
                                          pOptions);
    }

    HGDIOBJ hFont = GetCurrentObject(hdc, OBJ_FONT);
    HGDIOBJ oldFont = hFont ? SelectObject(dib.hdc, hFont) : nullptr;

    DTTOPTS opts{};
    if (pOptions) {
        opts = *pOptions;
    }
    opts.dwSize = sizeof(DTTOPTS);
    opts.dwFlags |= DTT_COMPOSITED;

    RECT localRc{kPad, kPad, kPad + rcW, kPad + rcH};

    HRESULT hr = S_OK;
    {
        IntScopeGuard drawGuard(ts.inInternalDraw);
        hr = g_host.drawThemeTextExOrig(hTheme, dib.hdc, iPartId, iStateId,
                                        pszText, cchText, dwTextFlags,
                                        &localRc, &opts);
        if (SUCCEEDED(hr)) {
            ApplyDilatedSoftShadow(dib.bits, dib.width, dib.height);
            BLENDFUNCTION bf{};
            bf.BlendOp = AC_SRC_OVER;
            bf.SourceConstantAlpha = 255;
            bf.AlphaFormat = AC_SRC_ALPHA;
            g_host.gdiAlphaBlendOrig(hdc, pRect->left - kPad, pRect->top - kPad,
                                     dib.width, dib.height, dib.hdc, 0, 0,
                                     dib.width, dib.height, bf);
        }
    }

    if (oldFont) {
        SelectObject(dib.hdc, oldFont);
    }
    return hr;
}

BOOL WINAPI OnImageListDrawIndirect(uint32_t slotIndex,
                                    IMAGELISTDRAWPARAMS* pimldp,
                                    uintptr_t callerRetAddr) {
    auto orig = (slotIndex < g_host.imageListSlotCount)
                    ? g_host.imageListSlots[slotIndex].origFn
                    : nullptr;
    if (!orig) return FALSE;

    ThreadState& ts = GetTls();
    if (ts.inInternalDraw || ts.inEndBufferedPaint || !pimldp ||
        !pimldp->hdcDst || !g_host.gdiAlphaBlendOrig) {
        return orig(pimldp);
    }

    if (g_strength255.load(std::memory_order_relaxed) <= 0) {
        return orig(pimldp);
    }

    bool isTaskList = false;
    if (!ClassifyDrawContext(pimldp->hdcDst, callerRetAddr, isTaskList) ||
        !ShouldShadowIcon(isTaskList)) {
        return orig(pimldp);
    }

    int cx = pimldp->cx;
    int cy = pimldp->cy;
    if ((cx <= 0 || cy <= 0) && pimldp->himl) {
        int iw = 0, ih = 0;
        if (ImageList_GetIconSize(pimldp->himl, &iw, &ih)) {
            if (cx <= 0) cx = iw;
            if (cy <= 0) cy = ih;
        }
    }
    if (!IsValidShadowIconSize(cx, cy)) {
        return orig(pimldp);
    }

    constexpr int kPad = 4;
    TempDib dib;
    if (!dib.Create(cx + kPad * 2, cy + kPad * 2)) {
        return orig(pimldp);
    }

    IMAGELISTDRAWPARAMS local = *pimldp;
    local.hdcDst = dib.hdc;
    local.x = kPad;
    local.y = kPad;
    local.cx = cx;
    local.cy = cy;
    local.rgbBk = CLR_NONE;
    local.fStyle = (local.fStyle & ~ILD_MASK) | ILD_TRANSPARENT;

    BOOL ok = FALSE;
    {
        IntScopeGuard drawGuard(ts.inInternalDraw);
        ok = orig(&local);
        if (ok && IsWhiteMonochromeIcon(dib.bits, dib.width, kPad, cx, cy)) {
            NeutralizeClearTypeFringes(dib.bits, dib.width, dib.height);
            ApplyDilatedSoftShadow(dib.bits, dib.width, dib.height);
            return BlitTrayDibUnclipped(pimldp->hdcDst, pimldp->x - kPad,
                                        pimldp->y - kPad, dib, isTaskList);
        }
    }

    return orig(pimldp);
}

BOOL WINAPI OnDrawIconEx(HDC hdc,
                         int xLeft,
                         int yTop,
                         HICON hIcon,
                         int cxWidth,
                         int cyWidth,
                         UINT istepIfAniCur,
                         HBRUSH hbrFlickerFreeDraw,
                         UINT diFlags,
                         uintptr_t callerRetAddr) {
    ThreadState& ts = GetTls();
    if (ts.inInternalDraw || ts.inEndBufferedPaint || !(diFlags & DI_IMAGE) ||
        hbrFlickerFreeDraw || !hIcon || !g_host.gdiAlphaBlendOrig) {
        return g_host.drawIconExOrig(hdc, xLeft, yTop, hIcon, cxWidth, cyWidth,
                                     istepIfAniCur, hbrFlickerFreeDraw,
                                     diFlags);
    }

    if (g_strength255.load(std::memory_order_relaxed) <= 0) {
        return g_host.drawIconExOrig(hdc, xLeft, yTop, hIcon, cxWidth, cyWidth,
                                     istepIfAniCur, hbrFlickerFreeDraw,
                                     diFlags);
    }

    bool isTaskList = false;
    if (!ClassifyDrawContext(hdc, callerRetAddr, isTaskList) ||
        !ShouldShadowIcon(isTaskList)) {
        return g_host.drawIconExOrig(hdc, xLeft, yTop, hIcon, cxWidth, cyWidth,
                                     istepIfAniCur, hbrFlickerFreeDraw,
                                     diFlags);
    }

    int w = cxWidth > 0 ? cxWidth : GetSystemMetrics(SM_CXSMICON);
    int h = cyWidth > 0 ? cyWidth : GetSystemMetrics(SM_CYSMICON);
    if (!IsValidShadowIconSize(w, h)) {
        return g_host.drawIconExOrig(hdc, xLeft, yTop, hIcon, cxWidth, cyWidth,
                                     istepIfAniCur, hbrFlickerFreeDraw,
                                     diFlags);
    }

    constexpr int kPad = 4;
    TempDib dib;
    if (dib.Create(w + kPad * 2, h + kPad * 2)) {
        IntScopeGuard drawGuard(ts.inInternalDraw);
        if (g_host.drawIconExOrig(dib.hdc, kPad, kPad, hIcon, w, h,
                                  istepIfAniCur, nullptr, diFlags) &&
            IsWhiteMonochromeIcon(dib.bits, dib.width, kPad, w, h)) {
            NeutralizeClearTypeFringes(dib.bits, dib.width, dib.height);
            ApplyDilatedSoftShadow(dib.bits, dib.width, dib.height);
            return BlitTrayDibUnclipped(hdc, xLeft - kPad, yTop - kPad, dib,
                                        isTaskList);
        }
    }

    return g_host.drawIconExOrig(hdc, xLeft, yTop, hIcon, cxWidth, cyWidth,
                                 istepIfAniCur, hbrFlickerFreeDraw, diFlags);
}

BOOL WINAPI OnGdiAlphaBlend(HDC hdcDest,
                            int xOriginDest,
                            int yOriginDest,
                            int wDest,
                            int hDest,
                            HDC hdcSrc,
                            int xOriginSrc,
                            int yOriginSrc,
                            int wSrc,
                            int hSrc,
                            BLENDFUNCTION ftn,
                            uintptr_t callerRetAddr) {
    ThreadState& ts = GetTls();
    if (ts.inInternalDraw || ts.inEndBufferedPaint ||
        !(ftn.AlphaFormat & AC_SRC_ALPHA) || ftn.SourceConstantAlpha == 0) {
        return g_host.gdiAlphaBlendOrig(hdcDest, xOriginDest, yOriginDest,
                                        wDest, hDest, hdcSrc, xOriginSrc,
                                        yOriginSrc, wSrc, hSrc, ftn);
    }

    if (!IsValidShadowIconSize(wDest, hDest) ||
        g_strength255.load(std::memory_order_relaxed) <= 0) {
        return g_host.gdiAlphaBlendOrig(hdcDest, xOriginDest, yOriginDest,
                                        wDest, hDest, hdcSrc, xOriginSrc,
                                        yOriginSrc, wSrc, hSrc, ftn);
    }

    bool isTaskList = false;
    if (!ClassifyDrawContext(hdcDest, callerRetAddr, isTaskList) ||
        !ShouldShadowIcon(isTaskList)) {
        return g_host.gdiAlphaBlendOrig(hdcDest, xOriginDest, yOriginDest,
                                        wDest, hDest, hdcSrc, xOriginSrc,
                                        yOriginSrc, wSrc, hSrc, ftn);
    }

    constexpr int kPad = 4;
    TempDib dib;
    if (dib.Create(wDest + kPad * 2, hDest + kPad * 2)) {
        IntScopeGuard drawGuard(ts.inInternalDraw);
        BOOL ok = g_host.gdiAlphaBlendOrig(
            dib.hdc, kPad, kPad, wDest, hDest, hdcSrc, xOriginSrc, yOriginSrc,
            wSrc, hSrc, ftn);
        if (ok) {
            if (IsWhiteMonochromeIcon(dib.bits, dib.width, kPad, wDest,
                                      hDest)) {
                NeutralizeClearTypeFringes(dib.bits, dib.width, dib.height);
                ApplyDilatedSoftShadow(dib.bits, dib.width, dib.height);
                return BlitTrayDibUnclipped(hdcDest, xOriginDest - kPad,
                                            yOriginDest - kPad, dib,
                                            isTaskList);
            }
        }
    }

    return g_host.gdiAlphaBlendOrig(hdcDest, xOriginDest, yOriginDest, wDest,
                                    hDest, hdcSrc, xOriginSrc, yOriginSrc, wSrc,
                                    hSrc, ftn);
}

HRESULT WINAPI DrawThemeBackground_EpHook(HTHEME hTheme,
                                          HDC hdc,
                                          int iPartId,
                                          int iStateId,
                                          LPCRECT pRect,
                                          LPCRECT pClipRect) {
    AtomicLongGuard iatGuard(g_internalIatCalls);
    DrawThemeBackground_t orig = g_drawThemeBgOrig;
    if (!orig) return E_FAIL;

    ThreadState& ts = GetTls();
    if (ts.inInternalDraw || ts.inEndBufferedPaint || !hdc || !pRect ||
        !g_host.gdiAlphaBlendOrig ||
        g_strength255.load(std::memory_order_relaxed) <= 0) {
        return orig(hTheme, hdc, iPartId, iStateId, pRect, pClipRect);
    }

    ShadowScope scope =
        static_cast<ShadowScope>(g_shadowScope.load(std::memory_order_relaxed));
    if (scope == ShadowScope::TextOnly) {
        return orig(hTheme, hdc, iPartId, iStateId, pRect, pClipRect);
    }

    int rcW = pRect->right - pRect->left;
    int rcH = pRect->bottom - pRect->top;
    if (!IsValidShadowIconSize(rcW, rcH)) {
        return orig(hTheme, hdc, iPartId, iStateId, pRect, pClipRect);
    }

    uintptr_t retAddr =
        reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    bool isTaskList = false;
    if (!ClassifyDrawContext(hdc, retAddr, isTaskList) || isTaskList) {
        return orig(hTheme, hdc, iPartId, iStateId, pRect, pClipRect);
    }

    constexpr int kPad = 4;
    TempDib dib;
    if (dib.Create(rcW + kPad * 2, rcH + kPad * 2)) {
        RECT localRc{kPad, kPad, kPad + rcW, kPad + rcH};
        RECT localClip{};
        LPCRECT pLocalClip = nullptr;
        if (pClipRect) {
            localClip = *pClipRect;
            OffsetRect(&localClip, kPad - pRect->left, kPad - pRect->top);
            pLocalClip = &localClip;
        }

        HRESULT hr = S_OK;
        {
            IntScopeGuard drawGuard(ts.inInternalDraw);
            hr = orig(hTheme, dib.hdc, iPartId, iStateId, &localRc,
                      pLocalClip);
            if (SUCCEEDED(hr) &&
                IsWhiteMonochromeIcon(dib.bits, dib.width, kPad, rcW, rcH)) {
                NeutralizeClearTypeFringes(dib.bits, dib.width, dib.height);
                ApplyDilatedSoftShadow(dib.bits, dib.width, dib.height);
                BlitTrayDibUnclipped(hdc, pRect->left - kPad, pRect->top - kPad,
                                     dib, isTaskList);
                return hr;
            }
        }
    }

    return orig(hTheme, hdc, iPartId, iStateId, pRect, pClipRect);
}

BOOL WINAPI OnSetWindowCompositionAttribute(HWND hWnd, void* pDataRaw) {
    auto* pData = reinterpret_cast<WINDOWCOMPOSITIONATTRIBDATA*>(pDataRaw);
    if (g_keepTransparent.load(std::memory_order_relaxed) && pData &&
        pData->Attrib == WCA_ACCENT_POLICY && pData->pvData &&
        pData->cbData >= sizeof(ACCENT_POLICY) && IsTrayTopLevelWindow(hWnd)) {
        ACCENT_POLICY policy{};
        policy.AccentState = ACCENT_ENABLE_TRANSPARENTGRADIENT;
        policy.AccentFlags = 2;
        policy.GradientColor = 0x00000000u;
        policy.AnimationId = 0;

        WINDOWCOMPOSITIONATTRIBDATA customData{};
        customData.Attrib = WCA_ACCENT_POLICY;
        customData.pvData = &policy;
        customData.cbData = sizeof(policy);
        return g_host.setWcaOrig(hWnd, &customData);
    }
    return g_host.setWcaOrig(hWnd, pDataRaw);
}

HMODULE WINAPI OnLoadLibraryExW(LPCWSTR lpLibFileName,
                                HANDLE hFile,
                                DWORD dwFlags) {
    HMODULE hMod = g_host.loadLibraryExWOrig(lpLibFileName, hFile, dwFlags);
    if (hMod &&
        !(dwFlags & (LOAD_LIBRARY_AS_DATAFILE |
                     LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE |
                     LOAD_LIBRARY_AS_IMAGE_RESOURCE))) {
        if (IsEpTaskbarModule(hMod)) {
            UpdateEpTaskbarModuleBounds(hMod);
        }
    }
    return hMod;
}

void __cdecl OnSettingsChanged(const abi::HostApi* api) {
    if (!api) return;
    g_host = *api;
    LoadSettingsFromSource(api);
    TerminateLegacyBlurClear();
    RefreshTaskbars(!g_keepTransparent.load(std::memory_order_relaxed));
}

void __cdecl OnUninit() {
    UnhookEpDrawThemeBackground();
    g_keepTransparent.store(false, std::memory_order_relaxed);
    RefreshTaskbars(true);
}

const abi::WorkerDispatch g_dispatch = {
    abi::kAbiVersion,
    sizeof(abi::WorkerDispatch),
    OnDrawThemeTextEx,
    OnDrawIconEx,
    OnGdiAlphaBlend,
    OnImageListDrawIndirect,
    OnBeginBufferedPaint,
    OnEndBufferedPaint,
    OnBeginPaint,
    OnEndPaint,
    OnSetWindowCompositionAttribute,
    OnLoadLibraryExW,
    OnSettingsChanged,
    OnUninit,
};

}  // namespace

extern "C" __declspec(dllexport) const abi::WorkerDispatch* __cdecl Worker_Init(
    const abi::HostApi* api) {
    if (!api || api->version != abi::kAbiVersion ||
        api->structSize != sizeof(abi::HostApi)) {
        return nullptr;
    }

    g_host = *api;
    LoadSettingsFromSource(api);
    ScanLoadedModulesForEpTaskbar();
    TerminateLegacyBlurClear();
    RefreshTaskbars(false);
    return &g_dispatch;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
    } else if (reason == DLL_PROCESS_DETACH) {
        UnhookEpDrawThemeBackground();
    }
    return TRUE;
}
