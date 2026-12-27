// ==WindhawkMod==
// @id              local@liquid-glass-panel-bridge
// @name            Liquid Glass Panel Bridge
// @description     Unified sole XAML consumer for Taskbar Dock, System Tray, Overflow Icons, Start Menu, Control Center, Notification Center, and Toast banners -> LiquidGlassPanels.exe.
// @version         3.1.15
// @author          Local
// @include         explorer.exe
// @include         StartMenuExperienceHost.exe
// @include         ShellHost.exe
// @include         ShellExperienceHost.exe
// @architecture    x86-64
// @compilerOptions -lole32 -loleaut32 -lruntimeobject -lwindowsapp -luuid -luser32 -ldwmapi
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Liquid Glass Panel Bridge v3.0.0

Unified sole XAML Diagnostics consumer for all 4 Windows 11 shell processes:
- `explorer.exe`: dynamic Taskbar Dock pill + System Tray pill + Overflow icons popup (`TopLevelWindowForOverflowXamlIsland`)
- `StartMenuExperienceHost.exe`: Start Menu + Search
- `ShellHost.exe`: Control Center + Media Controls
- `ShellExperienceHost.exe`: Notification Center + Calendar + live floating Toast banners

Sets `WDA_EXCLUDEFROMCAPTURE` ONLY while `LiquidGlassPanels.exe` is alive and not in snapshot mode, guaranteeing 1:1 true optical refraction directly behind every surface with zero vertical offset. Immediately restores `WDA_NONE` and safe dark fallback styling if the renderer exits.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- excludePanelFromCapture: true
  $name: Exclude shell surfaces from capture
  $description: Prevents icons/text from blurring inside the glass lens behind them. Auto-restored when LiquidGlassPanels.exe exits or enters snapshot mode.
- disableControlCenterExclude: false
  $name: Disable capture exclusion on Control Center (fallback)
  $description: Optional fallback if Win11 26H2 DWM blocks tray overflow input even with sticky WDA on ControlCenterWindow.
- enableDiagLog: false
  $name: Enable diagnostic bridge log
  $description: Writes bridge diagnostics to %TEMP%\LiquidGlass_bridge_diag.log when enabled.
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#include <Unknwn.h>
#include <combaseapi.h>
#include <dwmapi.h>
#include <initguid.h>
#include <ocidl.h>
#include <roapi.h>
#include <weakreference.h>
#include <windows.h>
#include <xamlom.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#undef GetCurrentTime
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Media.Animation.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include <winrt/Windows.UI.Xaml.h>

namespace wf = winrt::Windows::Foundation;
namespace wui = winrt::Windows::UI;
namespace wuc = winrt::Windows::UI::Core;
namespace wucp = winrt::Windows::UI::Composition;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxa = winrt::Windows::UI::Xaml::Media::Animation;
namespace wuxc = winrt::Windows::UI::Xaml::Controls;
namespace wuxcp = winrt::Windows::UI::Xaml::Controls::Primitives;
namespace wuxh = winrt::Windows::UI::Xaml::Hosting;
namespace wuxi = winrt::Windows::UI::Xaml::Input;
namespace wuxm = winrt::Windows::UI::Xaml::Media;
namespace wuxs = winrt::Windows::UI::Xaml::Shapes;

// ============================================================================
// Shared memory IPC layout (must match src/panel_ipc.hpp)
// ============================================================================
static constexpr uint32_t kPanelBridgeMagic = 0x4C475042; // 'LGPB'
static constexpr uint32_t kPanelBridgeVersion = 1;
static constexpr uint32_t kMaxPanelCards = 8;
static constexpr wchar_t kRendererWndClass[] = L"LiquidGlassPanelsGlassWnd";
static constexpr wchar_t kBridgeNamePrefix[] = L"LiquidGlassPanelBridge_";

static constexpr uint32_t kDiagTapInjected  = 0x01;
static constexpr uint32_t kDiagTreeAdvised  = 0x02;
static constexpr uint32_t kDiagRenderHooked = 0x04;
static constexpr uint32_t kDiagCardTracked  = 0x08;
static constexpr uint32_t kDiagSnapMode     = 0x10;

#ifndef WDA_NONE
#define WDA_NONE 0x00000000
#endif
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

enum PanelKind : uint32_t {
    PANEL_NONE = 0,
    PANEL_START = 1,
    PANEL_CONTROL_CENTER = 2,
    PANEL_MEDIA_CONTROLS = 3,
    PANEL_NOTIFICATION_CENTER = 4,
    PANEL_CALENDAR_CENTER = 5,
    PANEL_SEARCH = 6,
    PANEL_OVERFLOW = 7,
    PANEL_TOAST = 8,
    PANEL_TASKBAR_DOCK = 9,
    PANEL_TASKBAR_TRAY = 10,
    PANEL_INPUT_SWITCHER = 11,
    PANEL_START_FLYOUT = 12,
};

struct PanelCard {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
    float cornerRadiusPx;
    float opacity;
    uint32_t kind;
    uint32_t flags;
    uint64_t hostHwnd;
};

struct PanelBridgeShared {
    uint32_t magic;
    uint32_t version;
    volatile LONG sequence;
    uint32_t pid;
    uint64_t timestampMs;
    uint32_t cardCount;
    uint32_t reserved;
    PanelCard cards[kMaxPanelCards];
};

static_assert(sizeof(PanelCard) == 40, "PanelCard layout mismatch");
static_assert(sizeof(PanelBridgeShared) == 32 + 40 * kMaxPanelCards, "PanelBridgeShared layout mismatch");

// {9E7A2C41-3B18-4D62-8F05-1C94A6B2D831}
static constexpr CLSID CLSID_LiquidGlassPanelBridgeTAP = {
    0x9e7a2c41, 0x3b18, 0x4d62, {0x8f, 0x05, 0x1c, 0x94, 0xa6, 0xb2, 0xd8, 0x31}
};

// {45D64A29-A63E-4CB6-B498-5781D298CB4F}
static constexpr GUID IID_ICoreWindowInteropLocal = {
    0x45d64a29, 0xa63e, 0x4cb6, {0xb4, 0x98, 0x57, 0x81, 0xd2, 0x98, 0xcb, 0x4f}
};

struct ICoreWindowInteropLocal : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE get_WindowHandle(HWND* hwnd) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_MessageHandled(unsigned char value) = 0;
};

static constexpr GUID IID_IXamlDiagnosticsTestHooks = {
    0x735941a2, 0x3ee3, 0x495a, {0x8d, 0xa9, 0x97, 0x26, 0x27, 0x00, 0x30, 0x75}
};

struct IXamlDiagnosticsTestHooks : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE UnregisterInstance(InstanceHandle handle) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryGetDispatcherQueueForObject(InstanceHandle handle, void** dispatcherQueue) = 0;
};

// ============================================================================
// Globals
// ============================================================================
enum class ProcessTarget {
    Unknown,
    Explorer,
    StartMenu,
    ShellHost,
    ShellExperienceHost,
};

static ProcessTarget g_target = ProcessTarget::Unknown;
static std::atomic<bool> g_excludeFromCapture{true};
static std::atomic<bool> g_disableControlCenterExclude{false};
static std::atomic<bool> g_enableDiagLog{false};
static std::atomic<bool> g_tapInitialized{false};
static std::atomic<bool> g_unloading{false};
static std::atomic<uint32_t> g_diagFlags{0};
static std::atomic<uint32_t> g_trackedCount{0};
static std::atomic<uint32_t> g_rejectBits{0};

static HANDLE g_hSharedMap = nullptr;
static PanelBridgeShared* g_shared = nullptr;
static std::mutex g_sharedMutex;

static HANDLE g_heartbeatThread = nullptr;
static HANDLE g_stopEvent = nullptr;

static std::mutex g_affinityMutex;
static std::unordered_set<HWND> g_excludedHwnds;

struct ToastAnimState;

struct FlyoutOpenAnim {
    bool active = false;
    bool done = false;
    bool anchorResolved = false;
    bool anchorBottom = true; // true: opens upward (bottom pinned); false: opens downward (top pinned)
    int dockEdge = 0;         // 0=Bottom, 1=Top, 2=Left, 3=Right (for InputSwitcher)
    int64_t startQpc = 0;
    int64_t qpcFreq = 0;
    double durMs = 0.0;

    void Reset() {
        active = false;
        done = false;
        anchorResolved = false;
        anchorBottom = true;
        dockEdge = 0;
        startQpc = 0;
        durMs = 0.0;
    }
};

struct TrackedEntry {
    winrt::weak_ref<wux::FrameworkElement> weakEl;
    uint32_t kind = PANEL_NONE;
    int priority = 0;
    DWORD threadId = 0;
    bool isOuterCanvas = true;
    bool isRectShape = false;
    bool isDockRepeater = false;
    bool isTrayFrame = false;
    bool isMenuFlyout = false;
    bool flyoutTemplateStyled = false;
    FlyoutOpenAnim flyoutAnim;
    std::shared_ptr<ToastAnimState> toastAnim;
    std::vector<winrt::weak_ref<wux::FrameworkElement>> auxClearEls;
};

static std::mutex g_trackedMutex;
static std::unordered_map<InstanceHandle, TrackedEntry> g_tracked;
static std::vector<winrt::weak_ref<wuxs::Rectangle>> g_taskbarBgFills;
static std::vector<winrt::weak_ref<wux::UIElement>> g_taskbarBgStrokes;
static std::unordered_map<DWORD, winrt::event_token> g_renderTokens;

struct ThreadPublishState {
    std::vector<PanelCard> cards;
    std::unordered_set<HWND> activeRoots;
    uint32_t rejectBits = 0;
    uint64_t updatedMs = 0;
};
static std::mutex g_publishMutex;
static std::vector<PanelCard> s_lastSentPopups; // Guarded by g_publishMutex
static constexpr UINT kWmLgpWake = WM_APP + 202;
static std::mutex g_threadStatesMutex;
static std::unordered_map<DWORD, ThreadPublishState> g_threadStates;
static std::atomic<uint32_t> g_overflowProbeLogged{0};
static std::atomic<bool> g_overflowBorderIsFront{false};
static winrt::weak_ref<wux::FrameworkElement> g_overflowRootGrid;

static thread_local bool g_reportCompositionDiagAsDisabled = false;
static thread_local bool g_renderingHookedOnThread = false;

static HMODULE GetCurrentModuleHandle() {
    HMODULE module = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&GetCurrentModuleHandle),
        &module);
    return module;
}

template <typename T>
static winrt::weak_ref<T> TryMakeWeak(T const& obj) {
    if (!obj) return nullptr;
    winrt::com_ptr<IWeakReferenceSource> source;
    HRESULT hr = reinterpret_cast<IUnknown*>(winrt::get_abi(obj))
                     ->QueryInterface(winrt::guid_of<IWeakReferenceSource>(), source.put_void());
    if (FAILED(hr) || !source) return nullptr;
    winrt::weak_ref<T> weak;
    winrt::com_ptr<IWeakReference> ref;
    if (SUCCEEDED(source->GetWeakReference(ref.put())) && ref) {
        winrt::copy_from_abi(weak, ref.get());
    }
    return weak;
}

static uint32_t ComposeReservedField() {
    uint32_t f = g_diagFlags.load() | (g_rejectBits.load() & 0xFF00u);
    uint32_t cnt = (std::min<uint32_t>)(g_trackedCount.load(), 0xFFFFu);
    if (cnt > 0) f |= kDiagCardTracked;
    return (cnt << 16) | (f & 0xFFFFu);
}

static bool IsRendererAliveAndSnap(bool& outSnapMode, HWND* outHwnd = nullptr) {
    HWND r = FindWindowW(kRendererWndClass, nullptr);
    if (outHwnd) *outHwnd = r;
    if (!r) {
        outSnapMode = false;
        return false;
    }
    LONG_PTR ud = GetWindowLongPtrW(r, GWLP_USERDATA);
    outSnapMode = (ud & 1) != 0;
    return true;
}

static bool PopupSubsetEqual(const std::vector<PanelCard>& a, const std::vector<PanelCard>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const auto& x = a[i];
        const auto& y = b[i];
        if (x.kind != y.kind || x.left != y.left || x.top != y.top ||
            x.right != y.right || x.bottom != y.bottom ||
            x.hostHwnd != y.hostHwnd ||
            std::fabs(x.opacity - y.opacity) > 0.005f ||
            std::fabs(x.cornerRadiusPx - y.cornerRadiusPx) > 0.25f) {
            return false;
        }
    }
    return true;
}

static void NotifyRendererWake() {
    if (HWND rendererHwnd = FindWindowW(kRendererWndClass, nullptr)) {
        PostMessageW(rendererHwnd, kWmLgpWake, static_cast<WPARAM>(GetCurrentProcessId()), 0);
    }
}

static void NotifyRendererIfPopupChangedLocked(const std::vector<PanelCard>& outCards) {
    std::vector<PanelCard> curPopups;
    curPopups.reserve(outCards.size());
    for (const auto& c : outCards) {
        if (c.kind != PANEL_TASKBAR_DOCK && c.kind != PANEL_TASKBAR_TRAY) {
            curPopups.push_back(c);
        }
    }
    if (!PopupSubsetEqual(s_lastSentPopups, curPopups)) {
        s_lastSentPopups = std::move(curPopups);
        NotifyRendererWake();
    }
}

// ============================================================================
// Shared memory & WDA helpers
// ============================================================================
static void BridgeLog(const wchar_t* fmt, ...) {
    if (!g_enableDiagLog.load()) return;
    wchar_t buf[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, fmt, ap);
    va_end(ap);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t line[640];
    swprintf_s(line, L"[%02u:%02u:%02u.%03u][PID %lu][T %d] %s\r\n",
               st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
               GetCurrentProcessId(), static_cast<int>(g_target), buf);

    wchar_t tempDir[MAX_PATH]{};
    DWORD nTemp = GetTempPathW(ARRAYSIZE(tempDir), tempDir);
    if (nTemp == 0 || nTemp >= ARRAYSIZE(tempDir)) return;
    std::wstring logPath = std::wstring(tempDir) + L"LiquidGlass_bridge_diag.log";

    HANDLE hf = CreateFileW(logPath.c_str(),
                            FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        char u8[768];
        int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, u8, sizeof(u8), nullptr, nullptr);
        if (n > 1) {
            DWORD written = 0;
            WriteFile(hf, u8, static_cast<DWORD>(n - 1), &written, nullptr);
        }
        CloseHandle(hf);
    }
}

static bool InitSharedMemory() {
    std::wstring fullName = L"Local\\" + std::wstring(kBridgeNamePrefix) + std::to_wstring(GetCurrentProcessId());
    g_hSharedMap = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(PanelBridgeShared), fullName.c_str());
    if (!g_hSharedMap) return false;
    void* p = MapViewOfFile(g_hSharedMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(PanelBridgeShared));
    if (!p) {
        CloseHandle(g_hSharedMap);
        g_hSharedMap = nullptr;
        return false;
    }
    g_shared = static_cast<PanelBridgeShared*>(p);
    std::memset(g_shared, 0, sizeof(PanelBridgeShared));
    g_shared->magic = kPanelBridgeMagic;
    g_shared->version = kPanelBridgeVersion;
    g_shared->pid = GetCurrentProcessId();
    g_shared->timestampMs = GetTickCount64();
    g_shared->reserved = ComposeReservedField();
    g_shared->sequence = 0;
    return true;
}

static void CloseSharedMemory() {
    std::lock_guard<std::mutex> lock(g_sharedMutex);
    if (g_shared) {
        InterlockedIncrement(&g_shared->sequence);
        MemoryBarrier();
        g_shared->cardCount = 0;
        g_shared->timestampMs = 0;
        g_shared->reserved = 0;
        MemoryBarrier();
        InterlockedIncrement(&g_shared->sequence);
        UnmapViewOfFile(g_shared);
        g_shared = nullptr;
    }
    if (g_hSharedMap) {
        CloseHandle(g_hSharedMap);
        g_hSharedMap = nullptr;
    }
}

static void PublishCards(const std::vector<PanelCard>& cards) {
    std::lock_guard<std::mutex> lock(g_sharedMutex);
    if (!g_shared) return;
    uint32_t count = static_cast<uint32_t>((std::min<size_t>)(cards.size(), kMaxPanelCards));
    InterlockedIncrement(&g_shared->sequence);
    MemoryBarrier();
    g_shared->magic = kPanelBridgeMagic;
    g_shared->version = kPanelBridgeVersion;
    g_shared->pid = GetCurrentProcessId();
    g_shared->timestampMs = GetTickCount64();
    g_shared->cardCount = count;
    g_shared->reserved = ComposeReservedField();
    for (uint32_t i = 0; i < count; ++i) {
        g_shared->cards[i] = cards[i];
    }
    MemoryBarrier();
    InterlockedIncrement(&g_shared->sequence);
}

static void RestoreAllAffinities();
static void UpdateAffinitiesForActiveHwnds(
    const std::unordered_set<HWND>& activeRoots, bool wantExclude, bool fromUiThread);

static bool IsWindowVisibleUncloaked(HWND hw) {
    if (!hw || !IsWindow(hw) || !IsWindowVisible(hw)) return false;
    DWORD cloaked = 0;
    DwmGetWindowAttribute(hw, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return cloaked == 0;
}

static void TouchTimestampAndPruneHidden(bool rendererAlive, bool snapMode) {
    if (snapMode) g_diagFlags.fetch_or(kDiagSnapMode);
    else g_diagFlags.fetch_and(~kDiagSnapMode);

    if (!rendererAlive) {
        std::lock_guard<std::mutex> pubLock(g_publishMutex);
        {
            std::lock_guard<std::mutex> tsLock(g_threadStatesMutex);
            g_threadStates.clear();
        }
        s_lastSentPopups.clear();
        RestoreAllAffinities();
        std::lock_guard<std::mutex> lock(g_sharedMutex);
        if (!g_shared) return;
        InterlockedIncrement(&g_shared->sequence);
        MemoryBarrier();
        g_shared->cardCount = 0;
        g_shared->timestampMs = GetTickCount64();
        g_shared->reserved = ComposeReservedField();
        MemoryBarrier();
        InterlockedIncrement(&g_shared->sequence);
        return;
    }

    std::lock_guard<std::mutex> pubLock(g_publishMutex);
    bool prunedAny = false;
    std::vector<PanelCard> mergedCards;
    std::unordered_set<HWND> mergedRoots;
    uint32_t mergedRej = 0;
    {
        std::lock_guard<std::mutex> tsLock(g_threadStatesMutex);
        for (auto& [tid, st] : g_threadStates) {
            std::vector<PanelCard> keptCards;
            keptCards.reserve(st.cards.size());
            std::unordered_set<HWND> keptRoots;
            for (const auto& c : st.cards) {
                HWND hw = reinterpret_cast<HWND>(static_cast<uintptr_t>(c.hostHwnd));
                if (IsWindowVisibleUncloaked(hw)) {
                    keptCards.push_back(c);
                    keptRoots.insert(hw);
                } else {
                    prunedAny = true;
                }
            }
            if (keptCards.size() != st.cards.size() || keptRoots.size() != st.activeRoots.size()) {
                prunedAny = true;
                st.cards.swap(keptCards);
                st.activeRoots.swap(keptRoots);
            }
            for (const auto& c : st.cards) {
                mergedCards.push_back(c);
            }
            for (HWND r : st.activeRoots) {
                if (IsWindowVisibleUncloaked(r)) mergedRoots.insert(r);
                else prunedAny = true;
            }
            mergedRej |= st.rejectBits;
        }
    }

    if (prunedAny) {
        std::vector<PanelCard> outCards;
        outCards.reserve(mergedCards.size());
        for (const auto& c : mergedCards) {
            bool dup = false;
            for (const auto& existing : outCards) {
                if (std::abs(c.left - existing.left) <= 6 &&
                    std::abs(c.top - existing.top) <= 6 &&
                    std::abs(c.right - existing.right) <= 6 &&
                    std::abs(c.bottom - existing.bottom) <= 6 &&
                    c.kind == existing.kind) {
                    dup = true;
                    break;
                }
            }
            if (dup) continue;
            outCards.push_back(c);
            if (outCards.size() >= kMaxPanelCards) break;
        }
        PanelCard* dockPtr = nullptr;
        PanelCard* trayPtr = nullptr;
        for (auto& c : outCards) {
            if (c.kind == PANEL_TASKBAR_DOCK) dockPtr = &c;
            else if (c.kind == PANEL_TASKBAR_TRAY) trayPtr = &c;
        }
        if (dockPtr && trayPtr && dockPtr->right + 10 > trayPtr->left) {
            dockPtr->right = (std::max)(dockPtr->left + 40, trayPtr->left - 10);
        }
        g_rejectBits.store(outCards.empty() ? mergedRej : 0);
        bool wantExclude = g_excludeFromCapture.load() && !snapMode;
        UpdateAffinitiesForActiveHwnds(mergedRoots, wantExclude, false);
        PublishCards(outCards);
        NotifyRendererIfPopupChangedLocked(outCards);
        return;
    }

    uint32_t newRes = ComposeReservedField();
    std::lock_guard<std::mutex> lock(g_sharedMutex);
    if (!g_shared) return;
    if (g_shared->reserved != newRes) {
        InterlockedIncrement(&g_shared->sequence);
        MemoryBarrier();
        g_shared->timestampMs = GetTickCount64();
        g_shared->reserved = newRes;
        MemoryBarrier();
        InterlockedIncrement(&g_shared->sequence);
    } else {
        g_shared->timestampMs = GetTickCount64();
    }
}

static void SetHostExcluded(HWND hwnd, bool exclude) {
    if (!hwnd || !IsWindow(hwnd)) return;
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (!root) root = hwnd;

    std::lock_guard<std::mutex> lock(g_affinityMutex);
    bool already = g_excludedHwnds.count(root) != 0;
    if (exclude && !already) {
        wchar_t cls[128]{};
        if (GetClassNameW(root, cls, ARRAYSIZE(cls)) &&
            _wcsicmp(cls, L"Xaml_WindowedPopupClass") == 0) {
            return;
        }
        BOOL ok = SetWindowDisplayAffinity(root, WDA_EXCLUDEFROMCAPTURE);
        if (ok) {
            g_excludedHwnds.insert(root);
        }
        if (g_target == ProcessTarget::ShellHost) {
            BridgeLog(L"WDA hwnd=%p exclude=%d ok=%d", root, 1, ok ? 1 : 0);
        }
    } else if (!exclude && already) {
        BOOL ok = SetWindowDisplayAffinity(root, WDA_NONE);
        g_excludedHwnds.erase(root);
        if (g_target == ProcessTarget::ShellHost) {
            BridgeLog(L"WDA hwnd=%p exclude=%d ok=%d", root, 0, ok ? 1 : 0);
        }
    }
}

static void RestoreAllAffinities() {
    std::lock_guard<std::mutex> lock(g_affinityMutex);
    for (auto it = g_excludedHwnds.begin(); it != g_excludedHwnds.end();) {
        HWND h = *it;
        if (!IsWindow(h)) {
            it = g_excludedHwnds.erase(it);
            continue;
        }
        // On Win11 26H2, calling SetWindowDisplayAffinity(WDA_NONE) on a hidden Band-4
        // ControlCenterWindow can wedge DWM/MIT hit-testing over the tray overflow popup.
        // Hidden windows are not capturable anyway; defer clearing until visible.
        if (g_target == ProcessTarget::ShellHost && !IsWindowVisible(h)) {
            ++it;
            continue;
        }
        BOOL ok = SetWindowDisplayAffinity(h, WDA_NONE);
        if (g_target == ProcessTarget::ShellHost) {
            BridgeLog(L"WDA hwnd=%p exclude=%d ok=%d", h, 0, ok ? 1 : 0);
        }
        it = g_excludedHwnds.erase(it);
    }
}

static void UpdateAffinitiesForActiveHwnds(
    const std::unordered_set<HWND>& activeRoots, bool wantExclude, bool fromUiThread) {
    if (!wantExclude) {
        RestoreAllAffinities();
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_affinityMutex);
        for (auto it = g_excludedHwnds.begin(); it != g_excludedHwnds.end();) {
            if (!IsWindow(*it)) it = g_excludedHwnds.erase(it);
            else ++it;
        }
    }
    if (!fromUiThread) return;
    if (g_target == ProcessTarget::ShellHost && g_disableControlCenterExclude.load()) return;
    for (HWND h : activeRoots) SetHostExcluded(h, true);
}

// ============================================================================
// XAML Styling helpers
// ============================================================================
static wuxm::SolidColorBrush MakeBrush(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    return wuxm::SolidColorBrush(wui::ColorHelper::FromArgb(a, r, g, b));
}

static void ApplyBorderBackground(wux::FrameworkElement const& el, wuxm::Brush const& bg) {
    try {
        if (auto b = el.try_as<wuxc::Border>()) b.Background(bg);
        else if (auto g = el.try_as<wuxc::Grid>()) g.Background(bg);
        else if (auto p = el.try_as<wuxc::Panel>()) p.Background(bg);
        else if (auto cp = el.try_as<wuxc::ContentPresenter>()) cp.Background(bg);
        else if (auto sv = el.try_as<wuxc::ScrollViewer>()) sv.Background(bg);
        else if (auto c = el.try_as<wuxc::Control>()) c.Background(bg);
    } catch (...) {}
}

static void ApplyCornerRadius(wux::FrameworkElement const& el, double r) {
    try {
        auto isNear = [&](wux::CornerRadius const& c) {
            return std::fabs(c.TopLeft - r) <= 0.05 &&
                   std::fabs(c.TopRight - r) <= 0.05 &&
                   std::fabs(c.BottomRight - r) <= 0.05 &&
                   std::fabs(c.BottomLeft - r) <= 0.05;
        };
        wux::CornerRadius cr{r, r, r, r};
        if (auto b = el.try_as<wuxc::Border>()) { if (!isNear(b.CornerRadius())) b.CornerRadius(cr); }
        else if (auto g = el.try_as<wuxc::Grid>()) { if (!isNear(g.CornerRadius())) g.CornerRadius(cr); }
        else if (auto cp = el.try_as<wuxc::ContentPresenter>()) { if (!isNear(cp.CornerRadius())) cp.CornerRadius(cr); }
        else if (auto c = el.try_as<wuxc::Control>()) { if (!isNear(c.CornerRadius())) c.CornerRadius(cr); }
    } catch (...) {}
}

static void ApplyBorderLine(wux::FrameworkElement const& el, double thickness, wuxm::Brush const& brush) {
    try {
        auto alreadyZero = [](wux::Thickness const& cur) {
            return std::fabs(cur.Left) <= 0.05 && std::fabs(cur.Top) <= 0.05 &&
                   std::fabs(cur.Right) <= 0.05 && std::fabs(cur.Bottom) <= 0.05;
        };
        wux::Thickness t{thickness, thickness, thickness, thickness};
        if (auto b = el.try_as<wuxc::Border>()) {
            if (thickness <= 0.0 && alreadyZero(b.BorderThickness())) return;
            b.BorderThickness(t);
            if (thickness > 0.0 && brush) b.BorderBrush(brush);
        } else if (auto g = el.try_as<wuxc::Grid>()) {
            if (thickness <= 0.0 && alreadyZero(g.BorderThickness())) return;
            g.BorderThickness(t);
            if (thickness > 0.0 && brush) g.BorderBrush(brush);
        } else if (auto cp = el.try_as<wuxc::ContentPresenter>()) {
            if (thickness <= 0.0 && alreadyZero(cp.BorderThickness())) return;
            cp.BorderThickness(t);
            if (thickness > 0.0 && brush) cp.BorderBrush(brush);
        } else if (auto c = el.try_as<wuxc::Control>()) {
            if (thickness <= 0.0 && alreadyZero(c.BorderThickness())) return;
            c.BorderThickness(t);
            if (thickness > 0.0 && brush) c.BorderBrush(brush);
        }
    } catch (...) {}
}

static void ClearShadow(wux::UIElement const& el) {
    try {
        if (el.Shadow() != nullptr) el.Shadow(nullptr);
    } catch (...) {}
}

static bool HasAncestorName(wux::DependencyObject const& obj, std::wstring_view targetName, int maxDepth = 5) {
    try {
        auto cur = wuxm::VisualTreeHelper::GetParent(obj);
        for (int i = 0; i < maxDepth && cur; ++i) {
            if (auto fe = cur.try_as<wux::FrameworkElement>()) {
                if (fe.Name() == targetName) return true;
            }
            cur = wuxm::VisualTreeHelper::GetParent(cur);
        }
    } catch (...) {}
    return false;
}

static bool HasAncestorTypeContains(wux::DependencyObject const& obj, std::wstring_view typeSub, int maxDepth = 5) {
    try {
        auto cur = wuxm::VisualTreeHelper::GetParent(obj);
        for (int i = 0; i < maxDepth && cur; ++i) {
            std::wstring tn = winrt::get_class_name(cur).c_str();
            if (tn.find(typeSub) != std::wstring::npos) return true;
            cur = wuxm::VisualTreeHelper::GetParent(cur);
        }
    } catch (...) {}
    return false;
}

static std::wstring SafeGetName(wux::FrameworkElement const& el) {
    try { return el.Name().c_str(); } catch (...) { return {}; }
}

static std::wstring SafeGetType(wf::IInspectable const& obj) {
    try { return winrt::get_class_name(obj).c_str(); } catch (...) { return {}; }
}

static double DefaultRadiusForKind(uint32_t kind) {
    switch (kind) {
        case PANEL_START:
        case PANEL_SEARCH:
            return 28.0;
        case PANEL_OVERFLOW:
        case PANEL_TOAST:
        case PANEL_INPUT_SWITCHER:
            return 20.0;
        case PANEL_START_FLYOUT:
            return 16.0;
        default:
            return 24.0;
    }
}

static constexpr uint8_t kStartFlyoutBgA = 0x5C;
static constexpr uint8_t kStartFlyoutBgR = 0x10;
static constexpr uint8_t kStartFlyoutBgG = 0x14;
static constexpr uint8_t kStartFlyoutBgB = 0x1E;

static void StyleCanvasForRendererState(wux::FrameworkElement const& el, uint32_t kind, bool rendererAlive) {
    // CRITICAL: WS_EX_NOREDIRECTIONBITMAP windows (Overflow, InputSwitcher, Xaml_WindowedPopupClass)
    // require alpha >= 1 (#01000000) so DWM/MIT hit-testing does not pass clicks straight through.
    double r = DefaultRadiusForKind(kind);
    if (!rendererAlive) {
        ApplyBorderBackground(el, MakeBrush(0xCC, 0x16, 0x18, 0x20));
    } else if (kind == PANEL_OVERFLOW) {
        if (!g_overflowBorderIsFront.load()) {
            ApplyBorderBackground(el, MakeBrush(1, 0, 0, 0));
            try { el.IsHitTestVisible(true); } catch (...) {}
        } else {
            ApplyBorderBackground(el, wuxm::Brush{nullptr});
            try { el.IsHitTestVisible(false); } catch (...) {}
            try {
                if (auto root = g_overflowRootGrid.get()) {
                    ApplyBorderBackground(root, MakeBrush(1, 0, 0, 0));
                }
            } catch (...) {}
        }
    } else if (kind == PANEL_INPUT_SWITCHER) {
        ApplyBorderBackground(el, MakeBrush(1, 0, 0, 0));
        try { el.IsHitTestVisible(true); } catch (...) {}
    } else if (kind == PANEL_START_FLYOUT) {
        ApplyBorderBackground(el, MakeBrush(kStartFlyoutBgA, kStartFlyoutBgR, kStartFlyoutBgG, kStartFlyoutBgB));
        try { el.IsHitTestVisible(true); } catch (...) {}
    } else {
        ApplyBorderBackground(el, MakeBrush(0, 0, 0, 0));
    }
    ApplyCornerRadius(el, r);
    ApplyBorderLine(el, 0.0, nullptr);
    ClearShadow(el);
}

static void EnsureElementBrushArgb(wux::FrameworkElement const& el, uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    auto checkAndSet = [&](auto const& ctrl) {
        bool ok = false;
        try {
            if (auto sb = ctrl.Background().template try_as<wuxm::SolidColorBrush>()) {
                auto col = sb.Color();
                ok = (col.A == a && col.R == r && col.G == g && col.B == b);
            } else if (a == 0 && !ctrl.Background()) {
                ok = true;
            }
            if (!ok) ctrl.Background(MakeBrush(a, r, g, b));
        } catch (...) {}
    };
    if (auto br = el.try_as<wuxc::Border>()) checkAndSet(br);
    else if (auto gr = el.try_as<wuxc::Grid>()) checkAndSet(gr);
    else if (auto pn = el.try_as<wuxc::Panel>()) checkAndSet(pn);
    else if (auto cp = el.try_as<wuxc::ContentPresenter>()) checkAndSet(cp);
    else if (auto sv = el.try_as<wuxc::ScrollViewer>()) checkAndSet(sv);
    else if (auto ct = el.try_as<wuxc::Control>()) checkAndSet(ct);
}

static void StyleFlyoutBorderElement(wux::FrameworkElement const& fe, bool rendererAlive) {
    auto br = fe.try_as<wuxc::Border>();
    bool isWrapper = false;
    if (br) {
        try { isWrapper = (br.Child() != nullptr); } catch (...) {}
    }
    if (!isWrapper) {
        // Front sibling overlay border (drawn ABOVE ScrollViewer & MenuFlyoutItems):
        // MUST have null Background and IsHitTestVisible=false so it never blocks pointer input or occludes text.
        if (br) {
            try { if (br.Background()) br.Background(wuxm::Brush{nullptr}); } catch (...) {}
        } else {
            ApplyBorderBackground(fe, wuxm::Brush{nullptr});
        }
        try { if (fe.IsHitTestVisible()) fe.IsHitTestVisible(false); } catch (...) {}
    } else {
        if (rendererAlive) EnsureElementBrushArgb(fe, kStartFlyoutBgA, kStartFlyoutBgR, kStartFlyoutBgG, kStartFlyoutBgB);
        else ApplyBorderBackground(fe, MakeBrush(0xCC, 0x16, 0x18, 0x20));
        try { if (!fe.IsHitTestVisible()) fe.IsHitTestVisible(true); } catch (...) {}
    }
    ApplyCornerRadius(fe, 16.0);
    ApplyBorderLine(fe, 0.0, nullptr);
    ClearShadow(fe);
}

static void StyleFlyoutTemplateChildren(wux::DependencyObject const& root, bool rendererAlive,
                                        std::vector<winrt::weak_ref<wux::FrameworkElement>>* outScrollViewers,
                                        int depth = 0) {
    if (!root || depth > 2) return;
    try {
        int n = wuxm::VisualTreeHelper::GetChildrenCount(root);
        for (int i = 0; i < n; ++i) {
            auto ch = wuxm::VisualTreeHelper::GetChild(root, i);
            if (!ch) continue;
            if (auto fe = ch.try_as<wux::FrameworkElement>()) {
                std::wstring cn = SafeGetName(fe);
                if (outScrollViewers) {
                    int hit = 0, hasBg = 0, hasChild = -1;
                    try { hit = fe.IsHitTestVisible() ? 1 : 0; } catch (...) {}
                    try {
                        if (auto b = fe.try_as<wuxc::Border>()) { hasBg = b.Background() ? 1 : 0; hasChild = b.Child() ? 1 : 0; }
                        else if (auto g = fe.try_as<wuxc::Grid>()) { hasBg = g.Background() ? 1 : 0; }
                        else if (auto p = fe.try_as<wuxc::Panel>()) { hasBg = p.Background() ? 1 : 0; }
                        else if (auto cp = fe.try_as<wuxc::ContentPresenter>()) { hasBg = cp.Background() ? 1 : 0; }
                        else if (auto sv = fe.try_as<wuxc::ScrollViewer>()) { hasBg = sv.Background() ? 1 : 0; }
                        else if (auto ct = fe.try_as<wuxc::Control>()) { hasBg = ct.Background() ? 1 : 0; }
                    } catch (...) {}
                    BridgeLog(L"FlyoutChild d=%d i=%d name='%s' type='%s' hit=%d hasBg=%d hasChild=%d",
                              depth, i, cn.c_str(), SafeGetType(ch).c_str(), hit, hasBg, hasChild);
                }
                if (cn == L"MenuFlyoutPresenterBorder" || cn == L"FlyoutPresenterBorder" ||
                    cn == L"HostedMenuFlyoutPresenterBorder") {
                    StyleFlyoutBorderElement(fe, rendererAlive);
                } else if (cn == L"MenuFlyoutPresenterScrollViewer" || cn == L"FlyoutPresenterScrollViewer") {
                    EnsureElementBrushArgb(fe, 0, 0, 0, 0);
                    if (outScrollViewers) {
                        if (auto wk = TryMakeWeak(fe)) outScrollViewers->push_back(wk);
                    }
                } else if (depth == 0) {
                    bool isRootBgHost = static_cast<bool>(fe.try_as<wuxc::Grid>());
                    if (!isRootBgHost) {
                        if (auto br = fe.try_as<wuxc::Border>()) {
                            try { isRootBgHost = (br.Child() != nullptr); } catch (...) {}
                        }
                    }
                    if (isRootBgHost) {
                        if (rendererAlive) EnsureElementBrushArgb(fe, kStartFlyoutBgA, kStartFlyoutBgR, kStartFlyoutBgG, kStartFlyoutBgB);
                        else ApplyBorderBackground(fe, MakeBrush(0xCC, 0x16, 0x18, 0x20));
                        ApplyBorderLine(fe, 0.0, nullptr);
                        ClearShadow(fe);
                    }
                }
            }
            StyleFlyoutTemplateChildren(ch, rendererAlive, outScrollViewers, depth + 1);
        }
    } catch (...) {}
}

static bool StyleAndCheckTrack(wux::FrameworkElement const& el, TrackedEntry& outEntry, wux::FrameworkElement& outTrackEl) {
    outTrackEl = el;
    if (!el) return false;
    std::wstring n = SafeGetName(el);
    std::wstring tn = SafeGetType(el);
    bool snapMode = false;
    bool rendererAlive = IsRendererAliveAndSnap(snapMode);

    if (g_target == ProcessTarget::Explorer) {
        // 1. Clear native taskbar background fill & top hairline (never touch hover flyout previews)
        if (n == L"BackgroundFill" && tn == L"Windows.UI.Xaml.Shapes.Rectangle") {
            if (!HasAncestorName(el, L"HoverFlyoutBackgroundControl", 4) &&
                HasAncestorTypeContains(el, L"TaskbarBackground", 4)) {
                if (auto rect = el.try_as<wuxs::Rectangle>()) {
                    rect.Fill(rendererAlive ? MakeBrush(0, 0, 0, 0) : MakeBrush(0xCC, 0x16, 0x18, 0x20));
                    std::lock_guard<std::mutex> lock(g_trackedMutex);
                    if (auto wk = TryMakeWeak(rect)) g_taskbarBgFills.push_back(wk);
                    BridgeLog(L"Cleared BackgroundFill (total=%zu)", g_taskbarBgFills.size());
                }
            }
            return false;
        }
        if (n == L"BackgroundStroke" && tn == L"Windows.UI.Xaml.Shapes.Rectangle") {
            if (!HasAncestorName(el, L"HoverFlyoutBackgroundControl", 4)) {
                try { el.Visibility(rendererAlive ? wux::Visibility::Collapsed : wux::Visibility::Visible); } catch (...) {}
                std::lock_guard<std::mutex> lock(g_trackedMutex);
                if (auto wk = TryMakeWeak(el.as<wux::UIElement>())) g_taskbarBgStrokes.push_back(wk);
            }
            return false;
        }
        // Subtle search box capsule outline on taskbar
        if (n == L"BackgroundElement" && HasAncestorTypeContains(el, L"SearchBoxButton", 4)) {
            ApplyBorderBackground(el, MakeBrush(0x1E, 0xFF, 0xFF, 0xFF));
            ApplyBorderLine(el, 1.0, MakeBrush(0x2E, 0xFF, 0xFF, 0xFF));
            ApplyCornerRadius(el, 18.0);
            return false;
        }
        // Dynamic main dock repeater
        if (n == L"TaskbarFrameRepeater") {
            BridgeLog(L"Matched TaskbarFrameRepeater type=%s", tn.c_str());
            outEntry.kind = PANEL_TASKBAR_DOCK;
            outEntry.priority = 100;
            outEntry.isOuterCanvas = false;
            outEntry.isDockRepeater = true;
            return true;
        }
        // Dynamic system tray frame
        if (tn == L"SystemTray.SystemTrayFrame") {
            BridgeLog(L"Matched SystemTrayFrame name=%s", n.c_str());
            outEntry.kind = PANEL_TASKBAR_TRAY;
            outEntry.priority = 100;
            outEntry.isOuterCanvas = false;
            outEntry.isTrayFrame = true;
            return true;
        }
        // Collapsed tray overflow popup (Issue #6)
        if (n == L"OverflowFlyoutBackgroundBorder") {
            auto b = el.try_as<wuxc::Border>();
            bool doLog = (g_overflowProbeLogged.fetch_or(1u) & 1u) == 0;
            try {
                auto par = wuxm::VisualTreeHelper::GetParent(el);
                if (par) {
                    if (auto pfe = par.try_as<wux::FrameworkElement>()) {
                        std::lock_guard<std::mutex> lock(g_trackedMutex);
                        g_overflowRootGrid = TryMakeWeak(pfe);
                    }
                    int count = wuxm::VisualTreeHelper::GetChildrenCount(par);
                    int myIdx = -1;
                    for (int i = 0; i < count; ++i) {
                        auto ch = wuxm::VisualTreeHelper::GetChild(par, i);
                        if (!ch) continue;
                        if (winrt::get_abi(ch) == winrt::get_abi(el) || ch == el) {
                            myIdx = i;
                        }
                        if (doLog) {
                            auto cfe = ch.try_as<wux::FrameworkElement>();
                            bool cHasBg = false, cHit = false;
                            if (cfe) {
                                try { cHit = cfe.IsHitTestVisible(); } catch (...) {}
                                try {
                                    if (auto cb = cfe.try_as<wuxc::Border>()) cHasBg = cb.Background() != nullptr;
                                    else if (auto cg = cfe.try_as<wuxc::Grid>()) cHasBg = cg.Background() != nullptr;
                                    else if (auto cp = cfe.try_as<wuxc::Panel>()) cHasBg = cp.Background() != nullptr;
                                } catch (...) {}
                            }
                            BridgeLog(L"OverflowTree child[%d]: name='%s' type='%s' hitTest=%d hasBg=%d",
                                      i, cfe ? SafeGetName(cfe).c_str() : L"",
                                      SafeGetType(ch).c_str(), cHit ? 1 : 0, cHasBg ? 1 : 0);
                        }
                    }
                    if (myIdx >= 0) {
                        g_overflowBorderIsFront.store(myIdx > 0);
                    }
                    if (doLog) {
                        BridgeLog(L"OverflowBorderProbe name='%s' myIdx=%d count=%d isFront=%d",
                                  n.c_str(), myIdx, count, (myIdx > 0) ? 1 : 0);
                    }
                } else if (doLog) {
                    bool hasChild = false, hasBg = false, hitTest = false;
                    if (b) { hasChild = b.Child() != nullptr; hasBg = b.Background() != nullptr; }
                    hitTest = el.IsHitTestVisible();
                    BridgeLog(L"OverflowBorderProbe name='%s' noParent hasChild=%d hasBg=%d hitTest=%d",
                              n.c_str(), hasChild ? 1 : 0, hasBg ? 1 : 0, hitTest ? 1 : 0);
                }
            } catch (...) {}
            outEntry.kind = PANEL_OVERFLOW;
            outEntry.priority = 100;
            outEntry.isOuterCanvas = true;
            StyleCanvasForRendererState(el, PANEL_OVERFLOW, rendererAlive);
            return true;
        }
        if (tn == L"Windows.UI.Xaml.Controls.Border" && HasAncestorName(el, L"OverflowRootGrid", 1)) {
            auto b = el.try_as<wuxc::Border>();
            bool hasBg = false;
            try { hasBg = b && (b.Background() != nullptr); } catch (...) {}
            if (!b || !hasBg) {
                return false;
            }
            if ((g_overflowProbeLogged.fetch_or(2u) & 2u) == 0) {
                bool hasChild = false, hitTest = false;
                try {
                    hasChild = b.Child() != nullptr;
                    hitTest = el.IsHitTestVisible();
                } catch (...) {}
                BridgeLog(L"OverflowBorderProbe name='%s' hasChild=%d hasBg=%d hitTest=%d",
                          n.c_str(), hasChild ? 1 : 0, hasBg ? 1 : 0, hitTest ? 1 : 0);
            }
            outEntry.kind = PANEL_OVERFLOW;
            outEntry.priority = 80;
            outEntry.isOuterCanvas = true;
            StyleCanvasForRendererState(el, PANEL_OVERFLOW, rendererAlive);
            return true;
        }
        // Keyboard Layout / Input Switcher (Win+Space / Tray language button)
        if (n == L"OverlayPanel" && HasAncestorTypeContains(el, L"InputSwitcher", 8)) {
            wux::FrameworkElement outerEl = el;
            std::vector<wux::FrameworkElement> chain;
            chain.push_back(el);
            try {
                auto cur = wuxm::VisualTreeHelper::GetParent(el);
                for (int hop = 0; hop < 3 && cur; ++hop) {
                    auto pfe = cur.try_as<wux::FrameworkElement>();
                    if (!pfe) break;
                    std::wstring ptn = SafeGetType(cur);
                    if (ptn.find(L"InputSwitcher") != std::wstring::npos) break;
                    if (ptn == L"Windows.UI.Xaml.Controls.Border" || ptn == L"Windows.UI.Xaml.Controls.Grid") {
                        outerEl = pfe;
                        chain.push_back(pfe);
                    } else {
                        break;
                    }
                    cur = wuxm::VisualTreeHelper::GetParent(cur);
                }
            } catch (...) {}
            for (const auto& item : chain) {
                if (winrt::get_abi(item) == winrt::get_abi(outerEl)) continue;
                ApplyBorderBackground(item, MakeBrush(0, 0, 0, 0));
                ApplyBorderLine(item, 0.0, nullptr);
                ClearShadow(item);
                if (auto wk = TryMakeWeak(item)) outEntry.auxClearEls.push_back(wk);
            }
            outTrackEl = outerEl;
            outEntry.kind = PANEL_INPUT_SWITCHER;
            outEntry.priority = 95;
            outEntry.isOuterCanvas = true;
            StyleCanvasForRendererState(outerEl, PANEL_INPUT_SWITCHER, rendererAlive);
            BridgeLog(L"Matched InputSwitcher OverlayPanel outer='%s' type='%s' aux=%zu",
                      SafeGetName(outerEl).c_str(), SafeGetType(outerEl).c_str(), outEntry.auxClearEls.size());
            return true;
        }
        if ((n == L"HeaderPanel" || n == L"Footer") && HasAncestorTypeContains(el, L"InputSwitcher", 8)) {
            ApplyBorderBackground(el, MakeBrush(0, 0, 0, 0));
            ApplyBorderLine(el, 0.0, nullptr);
            return false;
        }
        if (n == L"ContentRootGrid" && HasAncestorTypeContains(el, L"InputSwitcher", 10)) {
            outEntry.kind = PANEL_INPUT_SWITCHER;
            outEntry.priority = 85;
            outEntry.isOuterCanvas = true;
            StyleCanvasForRendererState(el, PANEL_INPUT_SWITCHER, rendererAlive);
            BridgeLog(L"Matched InputSwitcher ContentRootGrid type='%s'", tn.c_str());
            return true;
        }
        return false;
    }

    if (g_target == ProcessTarget::StartMenu) {
        try {
            if (auto btn = el.try_as<wuxc::Button>()) {
                if (auto f = btn.Flyout()) {
                    if (!f.ShouldConstrainToRootBounds()) f.ShouldConstrainToRootBounds(true);
                }
            }
            if (auto af = wuxcp::FlyoutBase::GetAttachedFlyout(el)) {
                if (!af.ShouldConstrainToRootBounds()) af.ShouldConstrainToRootBounds(true);
            }
            if (auto cf = el.ContextFlyout()) {
                if (!cf.ShouldConstrainToRootBounds()) cf.ShouldConstrainToRootBounds(true);
            }
        } catch (...) {}
        if (n == L"AcrylicOverlay" || n == L"StartDropShadow" || n == L"RootGridDropShadow" ||
            n == L"LayerBorder" || n == L"AccentLayerBorder") {
            try { el.Visibility(wux::Visibility::Collapsed); } catch (...) {}
            return false;
        }
        if (n == L"MenuFlyoutPresenterBorder" || n == L"FlyoutPresenterBorder" ||
            n == L"HostedMenuFlyoutPresenterBorder") {
            StyleFlyoutBorderElement(el, rendererAlive);
            return false;
        }
        if (n == L"MenuFlyoutPresenterScrollViewer" || n == L"FlyoutPresenterScrollViewer") {
            ApplyBorderBackground(el, MakeBrush(0, 0, 0, 0));
            return false;
        }
        if (tn == L"Windows.UI.Xaml.Controls.MenuFlyoutPresenter" ||
            tn == L"Windows.UI.Xaml.Controls.FlyoutPresenter") {
            int childCount = 0;
            try { childCount = wuxm::VisualTreeHelper::GetChildrenCount(el); } catch (...) {}
            StyleFlyoutTemplateChildren(el, rendererAlive, &outEntry.auxClearEls);
            outEntry.flyoutTemplateStyled = (childCount > 0);
            outEntry.kind = PANEL_START_FLYOUT;
            outEntry.priority = 90;
            outEntry.isOuterCanvas = true;
            outEntry.isMenuFlyout = (tn == L"Windows.UI.Xaml.Controls.MenuFlyoutPresenter");
            StyleCanvasForRendererState(el, PANEL_START_FLYOUT, rendererAlive);
            BridgeLog(L"Matched Start FlyoutPresenter type='%s' name='%s' children=%d aux=%zu",
                      tn.c_str(), n.c_str(), childCount, outEntry.auxClearEls.size());
            return true;
        }
        if (n == L"AcrylicBorder") {
            outEntry.kind = PANEL_START;
            outEntry.priority = 100;
            outEntry.isOuterCanvas = true;
            StyleCanvasForRendererState(el, PANEL_START, rendererAlive);
            return true;
        }
        if (n == L"AppBorder" || n == L"AccentAppBorder") {
            outEntry.kind = PANEL_SEARCH;
            outEntry.priority = 80;
            outEntry.isOuterCanvas = true;
            StyleCanvasForRendererState(el, PANEL_SEARCH, rendererAlive);
            return true;
        }
        if (tn == L"Windows.UI.Xaml.Controls.Border" && HasAncestorName(el, L"Root", 1) &&
            !HasAncestorTypeContains(el, L"FlyoutPresenter", 8)) {
            outEntry.kind = PANEL_START;
            outEntry.priority = 40;
            outEntry.isOuterCanvas = true;
            StyleCanvasForRendererState(el, PANEL_START, rendererAlive);
            return true;
        }
        if (n == L"NavPanePlaceholder") {
            ApplyBorderBackground(el, MakeBrush(0x1E, 0xFF, 0xFF, 0xFF));
            ApplyBorderLine(el, 1.0, MakeBrush(0x2E, 0xFF, 0xFF, 0xFF));
            ApplyCornerRadius(el, 22.0);
            return false;
        }
        if (n == L"BorderElement" && HasAncestorTypeContains(el, L"SearchBoxToggleButton", 4)) {
            ApplyBorderBackground(el, MakeBrush(0x1E, 0xFF, 0xFF, 0xFF));
            ApplyBorderLine(el, 1.0, MakeBrush(0x34, 0xFF, 0xFF, 0xFF));
            ApplyCornerRadius(el, 18.0);
            return false;
        }
        if (n == L"BackgroundBorder" && HasAncestorName(el, L"DroppedFlickerWorkaroundWrapper", 2)) {
            ApplyCornerRadius(el, 14.0);
            return false;
        }
        return false;
    }

    // ShellHost.exe & ShellExperienceHost.exe
    if (n == L"ControlCenterRegion") {
        outEntry.kind = PANEL_CONTROL_CENTER;
        outEntry.priority = 100;
        outEntry.isOuterCanvas = true;
        StyleCanvasForRendererState(el, PANEL_CONTROL_CENTER, rendererAlive);
        return true;
    }
    if (n == L"MediaTransportControlsRegion") {
        outEntry.kind = PANEL_MEDIA_CONTROLS;
        outEntry.priority = 95;
        outEntry.isOuterCanvas = true;
        StyleCanvasForRendererState(el, PANEL_MEDIA_CONTROLS, rendererAlive);
        return true;
    }
    if (n == L"NotificationCenterGrid") {
        outEntry.kind = PANEL_NOTIFICATION_CENTER;
        outEntry.priority = 100;
        outEntry.isOuterCanvas = true;
        StyleCanvasForRendererState(el, PANEL_NOTIFICATION_CENTER, rendererAlive);
        return true;
    }
    if (n == L"CalendarCenterGrid") {
        outEntry.kind = PANEL_CALENDAR_CENTER;
        outEntry.priority = 95;
        outEntry.isOuterCanvas = true;
        StyleCanvasForRendererState(el, PANEL_CALENDAR_CENTER, rendererAlive);
        return true;
    }
    if (n == L"MediaTransportControlsRoot" || n == L"FullScreenPageRoot" ||
        n == L"PageHeader" || n == L"PageContent" ||
        n == L"CalendarControlScrollViewer" || n == L"CalendarHeaderMinimizedOverlay" ||
        n == L"FocusGrid" || n == L"NotificationCenterTopBanner") {
        ApplyBorderBackground(el, MakeBrush(0, 0, 0, 0));
        return false;
    }
    if (tn == L"Windows.UI.Xaml.Controls.Border" &&
        (HasAncestorName(el, L"L1Grid", 1) || HasAncestorName(el, L"PageContent", 2))) {
        ApplyBorderBackground(el, MakeBrush(0, 0, 0, 0));
        return false;
    }
    // Floating Toast banners (Issue #7) vs in-panel notifications
    if (n == L"ToastBackgroundBorder" || n == L"ToastBackgroundBorder2") {
        bool isFloatingToast = HasAncestorName(el, L"ToastCenterMainGrid", 12) ||
                               HasAncestorTypeContains(el, L"ToastCenterPage", 12) ||
                               HasAncestorTypeContains(el, L"ToastCenterView", 12);
        if (isFloatingToast) {
            outEntry.kind = PANEL_TOAST;
            outEntry.priority = 92;
            outEntry.isOuterCanvas = true;
            StyleCanvasForRendererState(el, PANEL_TOAST, rendererAlive);
            // Also clear shadow on FlexibleToastView ancestor
            try {
                auto cur = wuxm::VisualTreeHelper::GetParent(el);
                for (int i = 0; i < 6 && cur; ++i) {
                    std::wstring atn = winrt::get_class_name(cur).c_str();
                    if (atn.find(L"FlexibleToastView") != std::wstring::npos) {
                        if (auto fe = cur.try_as<wux::FrameworkElement>()) {
                            ApplyBorderBackground(fe, MakeBrush(0, 0, 0, 0));
                            ClearShadow(fe);
                        }
                        break;
                    }
                    cur = wuxm::VisualTreeHelper::GetParent(cur);
                }
            } catch (...) {}
            return true;
        }
        ApplyBorderBackground(el, MakeBrush(0x28, 0x10, 0x14, 0x1E));
        ApplyBorderLine(el, 1.0, MakeBrush(0x2C, 0xFF, 0xFF, 0xFF));
        ApplyCornerRadius(el, 16.0);
        return false;
    }
    if (n == L"JumpListRestyledAcrylic") {
        ApplyBorderBackground(el, MakeBrush(0xC8, 0x12, 0x14, 0x1C));
        ApplyBorderLine(el, 1.0, MakeBrush(0x38, 0xFF, 0xFF, 0xFF));
        ApplyCornerRadius(el, 20.0);
        return false;
    }
    return false;
}

// ============================================================================
// Host HWND lookup
// ============================================================================
struct FindHostCtx {
    DWORD tid = 0;
    HWND best = nullptr;
    int bestScore = 0;
};

static HWND FindIslandChildOrigin(HWND hostRoot) {
    if (!hostRoot) return nullptr;
    HWND found = nullptr;
    EnumChildWindows(
        hostRoot,
        [](HWND child, LPARAM lp) -> BOOL {
            auto* out = reinterpret_cast<HWND*>(lp);
            wchar_t cls[128]{};
            if (!GetClassNameW(child, cls, ARRAYSIZE(cls))) return TRUE;
            if (_wcsicmp(cls, L"Windows.UI.Composition.DesktopWindowContentBridge") == 0 ||
                _wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
                RECT r{};
                if (GetWindowRect(child, &r) && (r.right - r.left) >= 24 && (r.bottom - r.top) >= 24) {
                    *out = child;
                    return FALSE;
                }
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found ? found : hostRoot;
}

static HWND FindProcessWindowByClass(const wchar_t* className) {
    HWND hw = FindWindowW(className, nullptr);
    if (hw && IsWindow(hw)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hw, &pid);
        if (pid == GetCurrentProcessId()) return hw;
    }
    HWND found = nullptr;
    struct Ctx { const wchar_t* cls; HWND out; } ctx{className, nullptr};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD pid = 0;
            if (!GetWindowThreadProcessId(h, &pid) || pid != GetCurrentProcessId()) return TRUE;
            wchar_t cls[128]{};
            if (!GetClassNameW(h, cls, ARRAYSIZE(cls))) return TRUE;
            if (_wcsicmp(cls, c->cls) == 0) {
                c->out = h;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    found = ctx.out;
    return found;
}

static HWND ResolveHostHwndForEntry(const TrackedEntry& entry, HWND& outOriginHwnd) {
    outOriginHwnd = nullptr;

    if (g_target == ProcessTarget::Explorer) {
        if (entry.kind == PANEL_OVERFLOW) {
            HWND ov = FindProcessWindowByClass(L"TopLevelWindowForOverflowXamlIsland");
            if (ov) {
                outOriginHwnd = FindIslandChildOrigin(ov);
                return ov;
            }
            return nullptr;
        }
        HWND tb = FindProcessWindowByClass(L"Shell_TrayWnd");
        if (tb) {
            outOriginHwnd = FindIslandChildOrigin(tb);
            return tb;
        }
        return nullptr;
    }

    if (g_target == ProcessTarget::ShellHost) {
        HWND cc = FindProcessWindowByClass(L"ControlCenterWindow");
        if (cc) {
            outOriginHwnd = FindIslandChildOrigin(cc);
            return cc;
        }
    }

    if (entry.threadId == GetCurrentThreadId()) {
        try {
            if (auto cw = wuc::CoreWindow::GetForCurrentThread()) {
                winrt::com_ptr<ICoreWindowInteropLocal> interop;
                if (SUCCEEDED(reinterpret_cast<IUnknown*>(winrt::get_abi(cw))
                                  ->QueryInterface(IID_ICoreWindowInteropLocal, interop.put_void())) &&
                    interop) {
                    HWND h = nullptr;
                    if (SUCCEEDED(interop->get_WindowHandle(&h)) && h && IsWindow(h)) {
                        HWND root = GetAncestor(h, GA_ROOT);
                        outOriginHwnd = h;
                        return root ? root : h;
                    }
                }
            }
        } catch (...) {}
    }

    FindHostCtx ctx{};
    ctx.tid = entry.threadId;
    EnumThreadWindows(
        entry.threadId,
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<FindHostCtx*>(lp);
            wchar_t cls[128]{};
            if (!GetClassNameW(h, cls, ARRAYSIZE(cls))) return TRUE;
            int score = 0;
            if (_wcsicmp(cls, L"ControlCenterWindow") == 0) score = 100;
            else if (_wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0) score = 90;
            else if (_wcsicmp(cls, L"Xaml_WindowedPopupClass") == 0) score = 60;
            if (score > 0 && IsWindowVisible(h)) score += 20;
            if (score > c->bestScore) {
                c->bestScore = score;
                c->best = h;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    if (ctx.best) {
        HWND root = GetAncestor(ctx.best, GA_ROOT);
        if (!root) root = ctx.best;
        outOriginHwnd = FindIslandChildOrigin(root);
        return root;
    }
    return nullptr;
}

static float ComputeEffectiveOpacity(wux::UIElement const& el, bool queryCompositionVisual = true) {
    float op = 1.0f;
    try {
        wux::DependencyObject cur = el;
        for (int depth = 0; depth < 16 && cur; ++depth) {
            if (auto u = cur.try_as<wux::UIElement>()) {
                if (u.Visibility() == wux::Visibility::Collapsed) return 0.0f;
                op *= static_cast<float>(u.Opacity());
                // Popup children must NOT materialize a HandOffVisual via GetElementVisual:
                // XAML's DCompPropertyChangedListener copies Popup's offset into UIElement_HandOffVisualTransform,
                // causing hit-testing to double-apply the popup offset and push the popup off-screen.
                if (queryCompositionVisual) {
                    try {
                        if (auto vis = wuxh::ElementCompositionPreview::GetElementVisual(u)) {
                            op *= vis.Opacity();
                        }
                    } catch (...) {}
                }
                if (op <= 0.01f) return 0.0f;
            }
            cur = wuxm::VisualTreeHelper::GetParent(cur);
        }
    } catch (...) {}
    return (std::clamp)(op, 0.0f, 1.0f);
}

static float ReadCornerRadiusDip(wux::FrameworkElement const& el, uint32_t kind) {
    try {
        if (auto b = el.try_as<wuxc::Border>()) {
            double r = b.CornerRadius().TopLeft;
            if (r > 0.5) return static_cast<float>(r);
        }
        if (auto g = el.try_as<wuxc::Grid>()) {
            double r = g.CornerRadius().TopLeft;
            if (r > 0.5) return static_cast<float>(r);
        }
        if (auto c = el.try_as<wuxc::Control>()) {
            double r = c.CornerRadius().TopLeft;
            if (r > 0.5) return static_cast<float>(r);
        }
    } catch (...) {}
    return static_cast<float>(DefaultRadiusForKind(kind));
}

static bool SameComObject(wf::IInspectable const& a, wf::IInspectable const& b) {
    if (!a || !b) return false;
    if (winrt::get_abi(a) == winrt::get_abi(b)) return true;
    winrt::com_ptr<IUnknown> ua, ub;
    reinterpret_cast<IUnknown*>(winrt::get_abi(a))->QueryInterface(IID_IUnknown, ua.put_void());
    reinterpret_cast<IUnknown*>(winrt::get_abi(b))->QueryInterface(IID_IUnknown, ub.put_void());
    return ua && ub && ua.get() == ub.get();
}

static bool IsElementInOpenPopup(wux::FrameworkElement const& el, wux::XamlRoot const& xr,
                                 bool& outHasPopup, bool& outConstrainedToRoot,
                                 bool* outIsConstrained = nullptr) {
    outHasPopup = false;
    outConstrainedToRoot = true;
    if (outIsConstrained) *outIsConstrained = true;
    if (!el) return false;
    wf::Collections::IVectorView<wuxcp::Popup> popups{nullptr};
    try {
        if (xr) popups = wuxm::VisualTreeHelper::GetOpenPopupsForXamlRoot(xr);
    } catch (...) {}
    try {
        if (!popups || popups.Size() == 0) {
            if (auto wnd = wux::Window::Current()) {
                popups = wuxm::VisualTreeHelper::GetOpenPopups(wnd);
            }
        }
    } catch (...) {}
    if (!popups || popups.Size() == 0) return false;

    std::vector<wuxcp::Popup> openPopups;
    std::vector<wux::UIElement> openChildren;
    try {
        uint32_t cnt = popups.Size();
        for (uint32_t i = 0; i < cnt; ++i) {
            auto pop = popups.GetAt(i);
            if (!pop) continue;
            bool isOpen = false;
            try { isOpen = pop.IsOpen(); } catch (...) {}
            if (!isOpen) continue;
            auto ch = pop.Child();
            if (!ch) continue;
            openPopups.push_back(pop);
            openChildren.push_back(ch);
        }
    } catch (...) {}
    if (openPopups.empty()) return false;

    try {
        wux::DependencyObject cur = el;
        for (int depth = 0; depth < 12 && cur; ++depth) {
            for (size_t i = 0; i < openChildren.size(); ++i) {
                if (SameComObject(cur, openChildren[i])) {
                    outHasPopup = true;
                    try {
                        outConstrainedToRoot = openPopups[i].ShouldConstrainToRootBounds();
                    } catch (...) {
                        outConstrainedToRoot = true;
                    }
                    if (outIsConstrained) {
                        try {
                            *outIsConstrained = openPopups[i].IsConstrainedToRootBounds();
                        } catch (...) {
                            *outIsConstrained = outConstrainedToRoot;
                        }
                    }
                    return true;
                }
            }
            cur = wuxm::VisualTreeHelper::GetParent(cur);
        }
    } catch (...) {}
    return false;
}

static bool ResolveWindowedPopupHostAndRect(
    DWORD tid, HWND coreOrOwnerHwnd, HWND originHwnd,
    wf::Rect rootRect, double scale, bool requireWindowedPopup,
    HWND& outRootHwnd, int32_t& outL, int32_t& outT, int32_t& outR, int32_t& outB) {
    outRootHwnd = coreOrOwnerHwnd;
    POINT origin{0, 0};
    ClientToScreen(originHwnd ? originHwnd : coreOrOwnerHwnd, &origin);
    double coreL = origin.x + rootRect.X * scale;
    double coreT = origin.y + rootRect.Y * scale;
    double coreR = origin.x + (rootRect.X + rootRect.Width) * scale;
    double coreB = origin.y + (rootRect.Y + rootRect.Height) * scale;
    double ew = coreR - coreL;
    double eh = coreB - coreT;

    struct PopupCand {
        HWND hwnd;
        RECT rect;
        int mode; // 1 = core coords inside popup, 2 = popup-local coords
        int areaDiff;
    };
    struct EnumCtx {
        double coreL, coreT, coreR, coreB, ew, eh, scale;
        wf::Rect rootRect;
        std::vector<PopupCand> cands;
    } ctx{coreL, coreT, coreR, coreB, ew, eh, scale, rootRect, {}};

    EnumThreadWindows(
        tid,
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lp);
            if (!IsWindowVisibleUncloaked(h)) return TRUE;
            wchar_t cls[128]{};
            if (!GetClassNameW(h, cls, ARRAYSIZE(cls))) return TRUE;
            if (_wcsicmp(cls, L"Xaml_WindowedPopupClass") != 0) return TRUE;
            RECT pr{};
            if (!GetWindowRect(h, &pr)) return TRUE;
            double pw = static_cast<double>(pr.right - pr.left);
            double ph = static_cast<double>(pr.bottom - pr.top);
            if (pw < c->ew - 8.0 || ph < c->eh - 8.0 ||
                pw > c->ew + 128.0 * c->scale || ph > c->eh + 128.0 * c->scale) {
                return TRUE;
            }
            int mode = 0;
            if (c->coreL >= pr.left - 16.0 && c->coreR <= pr.right + 16.0 &&
                c->coreT >= pr.top - 16.0 && c->coreB <= pr.bottom + 16.0) {
                mode = 1;
            } else if (c->rootRect.X >= -8.0 && c->rootRect.Y >= -8.0 &&
                       (c->rootRect.X + c->rootRect.Width) * c->scale <= pw + 16.0 &&
                       (c->rootRect.Y + c->rootRect.Height) * c->scale <= ph + 16.0) {
                mode = 2;
            }
            if (mode != 0) {
                int diff = static_cast<int>(std::lround(std::fabs(pw - c->ew) + std::fabs(ph - c->eh)));
                c->cands.push_back(PopupCand{h, pr, mode, diff});
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    if (!ctx.cands.empty()) {
        std::sort(ctx.cands.begin(), ctx.cands.end(), [](const PopupCand& a, const PopupCand& b) {
            if (a.mode != b.mode) return a.mode < b.mode;
            return a.areaDiff < b.areaDiff;
        });
        const auto& best = ctx.cands[0];
        outRootHwnd = best.hwnd;
        if (best.mode == 1) {
            outL = static_cast<int32_t>(std::lround(coreL));
            outT = static_cast<int32_t>(std::lround(coreT));
            outR = static_cast<int32_t>(std::lround(coreR));
            outB = static_cast<int32_t>(std::lround(coreB));
        } else {
            POINT po{0, 0};
            ClientToScreen(best.hwnd, &po);
            outL = static_cast<int32_t>(std::lround(po.x + rootRect.X * scale));
            outT = static_cast<int32_t>(std::lround(po.y + rootRect.Y * scale));
            outR = static_cast<int32_t>(std::lround(po.x + (rootRect.X + rootRect.Width) * scale));
            outB = static_cast<int32_t>(std::lround(po.y + (rootRect.Y + rootRect.Height) * scale));
        }
        return true;
    }

    if (requireWindowedPopup) {
        outRootHwnd = nullptr;
        return false;
    }
    outRootHwnd = coreOrOwnerHwnd;
    outL = static_cast<int32_t>(std::lround(coreL));
    outT = static_cast<int32_t>(std::lround(coreT));
    outR = static_cast<int32_t>(std::lround(coreR));
    outB = static_cast<int32_t>(std::lround(coreB));
    return true;
}

static HWND ResolveInputSwitcherHostHwnd(DWORD tid, double expectedW, double expectedH, HWND& outOriginHwnd) {
    outOriginHwnd = nullptr;
    struct Ctx {
        DWORD selfPid;
        double ew, eh;
        HWND best = nullptr;
        int bestScore = 0;
        bool bestIsPopup = false;
    } ctx{GetCurrentProcessId(), expectedW, expectedH};

    auto evalWindow = [](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        DWORD pid = 0;
        if (!GetWindowThreadProcessId(h, &pid) || pid != c->selfPid) return TRUE;
        if (!IsWindowVisibleUncloaked(h)) return TRUE;
        wchar_t cls[128]{};
        if (!GetClassNameW(h, cls, ARRAYSIZE(cls))) return TRUE;
        if (_wcsicmp(cls, L"Shell_TrayWnd") == 0 ||
            _wcsicmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0) {
            return TRUE;
        }
        int score = 0;
        bool isPopup = false;
        if (_wcsicmp(cls, L"Shell_InputSwitchTopLevelWindow") == 0) score = 300;
        else if (_wcsicmp(cls, L"XamlExplorerHostIslandWindow") == 0) score = 200;
        else if (_wcsicmp(cls, L"Xaml_WindowedPopupClass") == 0) { score = 150; isPopup = true; }
        else return TRUE;
        RECT r{};
        if (!GetWindowRect(h, &r)) return TRUE;
        int rw = r.right - r.left;
        int rh = r.bottom - r.top;
        if (rw < 80 || rh < 80) return TRUE;
        if (c->ew > 1.0 && c->eh > 1.0 &&
            std::fabs(rw - c->ew) <= 32.0 && std::fabs(rh - c->eh) <= 32.0) {
            score += 200;
        }
        if (score > c->bestScore) {
            c->bestScore = score;
            c->best = h;
            c->bestIsPopup = isPopup;
        }
        return TRUE;
    };

    EnumThreadWindows(tid, evalWindow, reinterpret_cast<LPARAM>(&ctx));
    if (!ctx.best) {
        EnumWindows(evalWindow, reinterpret_cast<LPARAM>(&ctx));
    }
    if (ctx.best) {
        outOriginHwnd = ctx.bestIsPopup ? ctx.best : FindIslandChildOrigin(ctx.best);
    }
    return ctx.best;
}

static bool RectContains(const PanelCard& outer, const PanelCard& inner) {
    return outer.left <= inner.left + 4 && outer.top <= inner.top + 4 &&
           outer.right >= inner.right - 4 && outer.bottom >= inner.bottom - 4;
}

// ============================================================================
// Dynamic Taskbar Dock & Tray Bounds (explorer.exe)
// ============================================================================
static bool IsDockButtonClass(const std::wstring& tn) {
    return tn.rfind(L"Taskbar.ExperienceToggleButton", 0) == 0 ||
           tn.rfind(L"Taskbar.SearchBoxButton", 0) == 0 ||
           tn.rfind(L"Taskbar.TaskListButton", 0) == 0 ||
           tn.rfind(L"Taskbar.OverflowToggleButton", 0) == 0 ||
           tn.rfind(L"SearchUx.", 0) == 0;
}

static bool ContainsTrayFrame(wux::DependencyObject const& root, int depth = 0) {
    if (!root || depth > 3) return false;
    try {
        int n = wuxm::VisualTreeHelper::GetChildrenCount(root);
        for (int i = 0; i < n; ++i) {
            auto ch = wuxm::VisualTreeHelper::GetChild(root, i);
            if (!ch) continue;
            std::wstring tn = SafeGetType(ch);
            if (tn.rfind(L"SystemTray.", 0) == 0) return true;
            if (ContainsTrayFrame(ch, depth + 1)) return true;
        }
    } catch (...) {}
    return false;
}

static void RefreshTaskbarBackgroundBrushes(bool rendererAlive) {
    if (g_target != ProcessTarget::Explorer) return;
    std::lock_guard<std::mutex> lock(g_trackedMutex);
    for (auto it = g_taskbarBgFills.begin(); it != g_taskbarBgFills.end();) {
        auto r = it->get();
        if (!r) { it = g_taskbarBgFills.erase(it); continue; }
        try {
            if (rendererAlive) {
                if (auto sb = r.Fill().try_as<wuxm::SolidColorBrush>()) {
                    if (sb.Color().A != 0) r.Fill(MakeBrush(0, 0, 0, 0));
                } else {
                    r.Fill(MakeBrush(0, 0, 0, 0));
                }
            } else {
                r.Fill(MakeBrush(0xCC, 0x16, 0x18, 0x20));
            }
        } catch (...) {}
        ++it;
    }
    for (auto it = g_taskbarBgStrokes.begin(); it != g_taskbarBgStrokes.end();) {
        auto u = it->get();
        if (!u) { it = g_taskbarBgStrokes.erase(it); continue; }
        try {
            u.Visibility(rendererAlive ? wux::Visibility::Collapsed : wux::Visibility::Visible);
        } catch (...) {}
        ++it;
    }
}

static bool ComputeDockPillFromRepeater(
    wux::FrameworkElement const& repeater, HWND trayHwnd, HWND originHwnd, double scale, PanelCard& outCard) {
    RECT trayRect{};
    if (!GetWindowRect(trayHwnd, &trayRect)) return false;

    POINT origin{0, 0};
    ClientToScreen(originHwnd ? originHwnd : trayHwnd, &origin);

    int32_t minL = INT32_MAX;
    int32_t maxR = INT32_MIN;
    int count = 0;
    try {
        int n = wuxm::VisualTreeHelper::GetChildrenCount(repeater);
        for (int i = 0; i < n; ++i) {
            auto chObj = wuxm::VisualTreeHelper::GetChild(repeater, i);
            auto ch = chObj.try_as<wux::FrameworkElement>();
            if (!ch) continue;
            if (ch.Visibility() == wux::Visibility::Collapsed) continue;
            std::wstring tn = SafeGetType(ch);
            bool include = IsDockButtonClass(tn);
            // Windows 11 26H2 wraps SearchBoxButton (and SystemTrayFrame) inside TaskbarExtensionElement
            if (!include && tn == L"Taskbar.TaskbarExtensionElement") {
                if (!ContainsTrayFrame(ch)) {
                    include = true;
                }
            }
            if (!include) continue;
            double aw = ch.ActualWidth();
            double ah = ch.ActualHeight();
            if (aw < 8.0 || ah < 8.0) continue;
            auto ttv = ch.TransformToVisual(nullptr);
            auto b = ttv.TransformBounds({0.0f, 0.0f, static_cast<float>(aw), static_cast<float>(ah)});
            int32_t l = static_cast<int32_t>(std::lround(origin.x + b.X * scale));
            int32_t r = static_cast<int32_t>(std::lround(origin.x + (b.X + b.Width) * scale));
            if (r - l < 8) continue;
            if (r <= trayRect.left || l >= trayRect.right) continue;
            minL = (std::min)(minL, l);
            maxR = (std::max)(maxR, r);
            ++count;
        }
    } catch (...) {
        return false;
    }
    if (count == 0 || maxR <= minL) return false;

    int32_t padX = static_cast<int32_t>(std::lround(12.0 * scale));
    int32_t pillTop = trayRect.top + static_cast<int32_t>(std::lround(3.0 * scale));
    int32_t pillBottom = trayRect.bottom - static_cast<int32_t>(std::lround(2.0 * scale));
    if (pillBottom - pillTop < 24) {
        pillTop = trayRect.top + 2;
        pillBottom = trayRect.bottom - 2;
    }
    outCard.left = (std::max<int32_t>)(trayRect.left + 2, minL - padX);
    outCard.right = (std::min<int32_t>)(trayRect.right - 2, maxR + padX);
    outCard.top = pillTop;
    outCard.bottom = pillBottom;
    outCard.cornerRadiusPx = static_cast<float>(pillBottom - pillTop) * 0.5f;
    outCard.opacity = 1.0f;
    outCard.kind = PANEL_TASKBAR_DOCK;
    outCard.flags = 1u;
    outCard.hostHwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(trayHwnd));
    return true;
}

static bool ComputeTrayPillFromFrame(
    wux::FrameworkElement const& frame, HWND trayHwnd, HWND originHwnd, double scale, PanelCard& outCard) {
    RECT trayRect{};
    if (!GetWindowRect(trayHwnd, &trayRect)) return false;
    double aw = frame.ActualWidth();
    double ah = frame.ActualHeight();
    if (aw < 20.0 || ah < 10.0) return false;

    POINT origin{0, 0};
    ClientToScreen(originHwnd ? originHwnd : trayHwnd, &origin);

    wf::Rect b{};
    try {
        b = frame.TransformToVisual(nullptr).TransformBounds({0.0f, 0.0f, static_cast<float>(aw), static_cast<float>(ah)});
    } catch (...) {
        return false;
    }

    int32_t l = static_cast<int32_t>(std::lround(origin.x + b.X * scale));
    int32_t r = static_cast<int32_t>(std::lround(origin.x + (b.X + b.Width) * scale));
    if (r - l < 24) return false;

    int32_t padLeft = static_cast<int32_t>(std::lround(8.0 * scale));
    int32_t padRight = static_cast<int32_t>(std::lround(4.0 * scale));
    int32_t pillTop = trayRect.top + static_cast<int32_t>(std::lround(3.0 * scale));
    int32_t pillBottom = trayRect.bottom - static_cast<int32_t>(std::lround(2.0 * scale));
    if (pillBottom - pillTop < 24) {
        pillTop = trayRect.top + 2;
        pillBottom = trayRect.bottom - 2;
    }
    outCard.left = (std::max<int32_t>)(trayRect.left + 2, l - padLeft);
    outCard.right = (std::min<int32_t>)(trayRect.right - static_cast<int32_t>(std::lround(3.0 * scale)), r - padRight);
    if (outCard.right < r) outCard.right = (std::min<int32_t>)(trayRect.right - 2, r + static_cast<int32_t>(std::lround(2.0 * scale)));
    outCard.top = pillTop;
    outCard.bottom = pillBottom;
    outCard.cornerRadiusPx = static_cast<float>(pillBottom - pillTop) * 0.5f;
    outCard.opacity = 1.0f;
    outCard.kind = PANEL_TASKBAR_TRAY;
    outCard.flags = 1u;
    outCard.hostHwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(trayHwnd));
    return true;
}

static void MergeAndPublishAllThreads(bool rendererAlive, bool snapMode) {
    std::lock_guard<std::mutex> pubLock(g_publishMutex);
    if (!rendererAlive) {
        {
            std::lock_guard<std::mutex> tsLock(g_threadStatesMutex);
            g_threadStates.clear();
        }
        s_lastSentPopups.clear();
        RestoreAllAffinities();
        PublishCards({});
        return;
    }

    std::vector<PanelCard> mergedCards;
    std::unordered_set<HWND> mergedRoots;
    uint32_t mergedRej = 0;
    {
        std::lock_guard<std::mutex> tsLock(g_threadStatesMutex);
        for (const auto& [tid, st] : g_threadStates) {
            for (const auto& c : st.cards) {
                HWND hw = reinterpret_cast<HWND>(static_cast<uintptr_t>(c.hostHwnd));
                if (IsWindowVisibleUncloaked(hw)) {
                    mergedCards.push_back(c);
                    mergedRoots.insert(hw);
                }
            }
            mergedRej |= st.rejectBits;
        }
    }

    std::vector<PanelCard> outCards;
    outCards.reserve(mergedCards.size());
    for (const auto& c : mergedCards) {
        bool dup = false;
        for (const auto& existing : outCards) {
            if (c.kind == existing.kind && RectContains(existing, c)) {
                dup = true;
                break;
            }
            if (std::abs(c.left - existing.left) <= 6 &&
                std::abs(c.top - existing.top) <= 6 &&
                std::abs(c.right - existing.right) <= 6 &&
                std::abs(c.bottom - existing.bottom) <= 6) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        outCards.push_back(c);
        if (outCards.size() >= kMaxPanelCards) break;
    }

    // Prevent dock pill from colliding with tray pill if taskbar is packed
    PanelCard* dockPtr = nullptr;
    PanelCard* trayPtr = nullptr;
    for (auto& c : outCards) {
        if (c.kind == PANEL_TASKBAR_DOCK) dockPtr = &c;
        else if (c.kind == PANEL_TASKBAR_TRAY) trayPtr = &c;
    }
    if (dockPtr && trayPtr && dockPtr->right + 10 > trayPtr->left) {
        dockPtr->right = (std::max)(dockPtr->left + 40, trayPtr->left - 10);
    }

    g_rejectBits.store(outCards.empty() ? mergedRej : 0);
    bool wantExclude = g_excludeFromCapture.load() && !snapMode;
    UpdateAffinitiesForActiveHwnds(mergedRoots, wantExclude, true);
    PublishCards(outCards);
    NotifyRendererIfPopupChangedLocked(outCards);
}

struct KeyframePt {
    double timeSec = 0.0;
    double value = 0.0;
    bool discrete = false;
    bool hasSpline = false;
    double c1x = 0.0, c1y = 0.0, c2x = 1.0, c2y = 1.0;
};

static double EvalCubicBezier1D(double u, double p1, double p2) {
    double inv = 1.0 - u;
    return 3.0 * inv * inv * u * p1 + 3.0 * inv * u * u * p2 + u * u * u;
}

static double EvalKeySpline(double t, double c1x, double c1y, double c2x, double c2y) {
    t = (std::clamp)(t, 0.0, 1.0);
    double lo = 0.0, hi = 1.0;
    double u = t;
    for (int i = 0; i < 8; ++i) {
        u = 0.5 * (lo + hi);
        double x = EvalCubicBezier1D(u, c1x, c2x);
        if (x < t) lo = u;
        else hi = u;
    }
    return (std::clamp)(EvalCubicBezier1D(u, c1y, c2y), 0.0, 1.0);
}

struct KeyframeTrack {
    std::vector<KeyframePt> pts;

    void Clear() { pts.clear(); }
    bool Empty() const { return pts.empty(); }

    void Sort() {
        std::sort(pts.begin(), pts.end(), [](const KeyframePt& a, const KeyframePt& b) {
            return a.timeSec < b.timeSec;
        });
    }

    double Evaluate(double tSec, double fallback) const {
        if (pts.empty()) return fallback;
        if (tSec <= pts.front().timeSec) return pts.front().value;
        if (tSec >= pts.back().timeSec) return pts.back().value;
        for (size_t i = 1; i < pts.size(); ++i) {
            const auto& a = pts[i - 1];
            const auto& b = pts[i];
            if (tSec <= b.timeSec) {
                if (b.discrete) return a.value;
                double span = b.timeSec - a.timeSec;
                if (span <= 1e-6) return b.value;
                double f = (tSec - a.timeSec) / span;
                if (b.hasSpline) {
                    f = EvalKeySpline(f, b.c1x, b.c1y, b.c2x, b.c2y);
                }
                return a.value + (b.value - a.value) * f;
            }
        }
        return pts.back().value;
    }
};

struct ToastAnimProfile {
    KeyframeTrack scaleX;
    KeyframeTrack scaleY;
    KeyframeTrack translateX;
    KeyframeTrack translateY;
    KeyframeTrack opacity;
    double totalDurationSec = 0.0;

    void Clear() {
        scaleX.Clear();
        scaleY.Clear();
        translateX.Clear();
        translateY.Clear();
        opacity.Clear();
        totalDurationSec = 0.0;
    }

    bool HasAnyTrack() const {
        return !scaleX.Empty() || !scaleY.Empty() || !translateX.Empty() ||
               !translateY.Empty() || !opacity.Empty();
    }
};

struct ToastAnimState {
    std::mutex mtx; // Strict leaf lock (never acquire g_trackedMutex while holding mtx)
    winrt::weak_ref<wux::FrameworkElement> weakMainGrid;
    winrt::weak_ref<wux::FrameworkElement> weakFlexView;
    std::wstring stateName;
    ToastAnimProfile profile;
    int64_t stateStartQpc = 0;
    int64_t qpcFreq = 0;
    bool isPressed = false;
    bool isReleasing = false;
    bool isExiting = false;
    bool exitCompleted = false;
    uint64_t exitCompletedMs = 0;
    double curSx = 1.0, curSy = 1.0, curTx = 0.0, curTy = 0.0, curOp = 1.0;
    bool hasRestRect = false;
    double restL = 0.0, restT = 0.0, restR = 0.0, restB = 0.0;
    float restRadiusPx = 30.0f;
    double restScale = 1.0;
    bool wasVisible = false;
    uint64_t lastVisibleMs = 0;
    uint64_t lastPointerMs = 0;
    winrt::weak_ref<wuxa::Storyboard> weakActiveSb;
    bool attached = false;
};

static int64_t QueryQpcNow(int64_t& freqOut) {
    if (freqOut <= 0) {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        freqOut = f.QuadPart > 0 ? f.QuadPart : 10000000LL;
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

static bool ExtractProfileFromStoryboard(wuxa::Storyboard const& sb, ToastAnimProfile& out) {
    out.Clear();
    if (!sb) return false;
    double maxDur = 0.0;
    try {
        auto children = sb.Children();
        for (auto const& tl : children) {
            if (!tl) continue;
            std::wstring prop;
            try { prop = wuxa::Storyboard::GetTargetProperty(tl).c_str(); } catch (...) { continue; }
            KeyframeTrack* dst = nullptr;
            double defVal = 0.0;
            if (prop.find(L"ScaleX") != std::wstring::npos) { dst = &out.scaleX; defVal = 1.0; }
            else if (prop.find(L"ScaleY") != std::wstring::npos) { dst = &out.scaleY; defVal = 1.0; }
            else if (prop.find(L"TranslateX") != std::wstring::npos) { dst = &out.translateX; defVal = 0.0; }
            else if (prop.find(L"TranslateY") != std::wstring::npos) { dst = &out.translateY; defVal = 0.0; }
            else if (prop.find(L"Opacity") != std::wstring::npos) { dst = &out.opacity; defVal = 1.0; }
            if (!dst) continue;

            if (auto kfAnim = tl.try_as<wuxa::DoubleAnimationUsingKeyFrames>()) {
                try {
                    for (auto const& kf : kfAnim.KeyFrames()) {
                        if (!kf) continue;
                        KeyframePt pt{};
                        pt.timeSec = static_cast<double>(kf.KeyTime().TimeSpan.count()) / 10000000.0;
                        pt.value = kf.Value();
                        if (kf.try_as<wuxa::DiscreteDoubleKeyFrame>()) {
                            pt.discrete = true;
                        } else if (auto skf = kf.try_as<wuxa::SplineDoubleKeyFrame>()) {
                            if (auto ks = skf.KeySpline()) {
                                auto p1 = ks.ControlPoint1();
                                auto p2 = ks.ControlPoint2();
                                pt.hasSpline = true;
                                pt.c1x = p1.X; pt.c1y = p1.Y;
                                pt.c2x = p2.X; pt.c2y = p2.Y;
                            }
                        }
                        dst->pts.push_back(pt);
                        if (pt.timeSec > maxDur) maxDur = pt.timeSec;
                    }
                } catch (...) {}
            } else if (auto da = tl.try_as<wuxa::DoubleAnimation>()) {
                try {
                    double durSec = 0.0;
                    auto d = da.Duration();
                    if (d.Type == wux::DurationType::TimeSpan) {
                        durSec = static_cast<double>(d.TimeSpan.count()) / 10000000.0;
                    }
                    double vFrom = defVal;
                    double vTo = defVal;
                    bool hasFrom = false, hasTo = false;
                    if (auto f = da.From()) { vFrom = f.Value(); hasFrom = true; }
                    if (auto t = da.To()) { vTo = t.Value(); hasTo = true; }
                    if (hasFrom || hasTo) {
                        KeyframePt p0{}; p0.timeSec = 0.0; p0.value = hasFrom ? vFrom : defVal;
                        KeyframePt p1{}; p1.timeSec = durSec; p1.value = hasTo ? vTo : vFrom;
                        dst->pts.push_back(p0);
                        dst->pts.push_back(p1);
                        if (durSec > maxDur) maxDur = durSec;
                    }
                } catch (...) {}
            }
        }
    } catch (...) {}

    out.scaleX.Sort();
    out.scaleY.Sort();
    out.translateX.Sort();
    out.translateY.Sort();
    out.opacity.Sort();
    out.totalDurationSec = maxDur;
    return out.HasAnyTrack() && maxDur > 0.001;
}

static ToastAnimProfile BuildFallbackToastProfile(
    const std::wstring& stateName, double curSx, double curSy, double curTx, double curTy, double curOp) {
    ToastAnimProfile p;
    auto pushSpline = [](KeyframeTrack& tr, double t, double v) {
        KeyframePt pt{};
        pt.timeSec = t; pt.value = v;
        pt.hasSpline = true; pt.c1x = 0.1; pt.c1y = 0.9; pt.c2x = 0.2; pt.c2y = 1.0;
        tr.pts.push_back(pt);
    };
    auto pushLin = [](KeyframeTrack& tr, double t, double v) {
        KeyframePt pt{}; pt.timeSec = t; pt.value = v;
        tr.pts.push_back(pt);
    };

    if (stateName == L"Pressed") {
        pushLin(p.scaleX, 0.0, curSx); pushSpline(p.scaleX, 0.10, 0.90);
        pushLin(p.scaleY, 0.0, curSy); pushSpline(p.scaleY, 0.10, 0.90);
        pushLin(p.translateX, 0.0, curTx);
        pushLin(p.translateY, 0.0, curTy);
        pushLin(p.opacity, 0.0, curOp > 0.05 ? curOp : 1.0);
        p.totalDurationSec = 0.50;
    } else if (stateName.rfind(L"Activated", 0) == 0) {
        // Matches ElementStoryboardWin11.xaml (XBF #265): press/hold 0.90 then slide right +400 DIP
        pushLin(p.scaleX, 0.0, curSx); pushSpline(p.scaleX, 0.333, 0.90);
        pushLin(p.scaleY, 0.0, curSy); pushSpline(p.scaleY, 0.333, 0.90);
        pushLin(p.translateX, 0.0, curTx); pushLin(p.translateX, 0.50, curTx); pushSpline(p.translateX, 0.667, 400.0);
        pushLin(p.translateY, 0.0, curTy);
        pushLin(p.opacity, 0.0, 1.0); pushLin(p.opacity, 0.58, 1.0); pushLin(p.opacity, 0.667, 0.0);
        p.totalDurationSec = 0.68;
    } else if (stateName == L"Dismissed" || stateName == L"Decayed") {
        pushLin(p.scaleX, 0.0, curSx);
        pushLin(p.scaleY, 0.0, curSy);
        pushLin(p.translateX, 0.0, curTx); pushSpline(p.translateX, 0.167, 400.0);
        pushLin(p.translateY, 0.0, curTy);
        pushLin(p.opacity, 0.0, 1.0); pushLin(p.opacity, 0.12, 1.0); pushLin(p.opacity, 0.167, 0.0);
        p.totalDurationSec = 0.18;
    } else {
        // Visible / Focused / Normal / Released / NotDragging / CancelingDrag
        pushLin(p.scaleX, 0.0, curSx); pushSpline(p.scaleX, 0.14, 1.0);
        pushLin(p.scaleY, 0.0, curSy); pushSpline(p.scaleY, 0.14, 1.0);
        pushLin(p.translateX, 0.0, curTx); pushSpline(p.translateX, 0.18, 0.0);
        pushLin(p.translateY, 0.0, curTy); pushSpline(p.translateY, 0.18, 0.0);
        pushLin(p.opacity, 0.0, 1.0);
        p.totalDurationSec = 0.18;
    }
    return p;
}

static wuxa::Storyboard LookupStoryboardInResources(wux::ResourceDictionary const& res, const std::wstring& key) {
    if (!res) return nullptr;
    try {
        auto k = winrt::box_value(winrt::hstring(key));
        if (res.HasKey(k)) {
            if (auto sb = res.Lookup(k).try_as<wuxa::Storyboard>()) {
                return sb;
            }
        }
    } catch (...) {}
    return nullptr;
}

static void EvalToastProfileLocked(ToastAnimState& st, double tSec,
                                   double& outSx, double& outSy, double& outTx, double& outTy, double& outOp) {
    outSx = st.profile.scaleX.Evaluate(tSec, st.curSx);
    outSy = st.profile.scaleY.Evaluate(tSec, st.curSy);
    outTx = st.profile.translateX.Evaluate(tSec, st.curTx);
    outTy = st.profile.translateY.Evaluate(tSec, st.curTy);
    outOp = (std::clamp)(st.profile.opacity.Evaluate(tSec, st.curOp), 0.0, 1.0);
}

static double GetToastElapsedSecLocked(ToastAnimState& st) {
    try {
        if (auto sb = st.weakActiveSb.get()) {
            double sbSec = static_cast<double>(sb.GetCurrentTime().count()) / 10000000.0;
            if (sbSec > 0.0 && sbSec < 5.0) return sbSec;
        }
    } catch (...) {}
    int64_t now = QueryQpcNow(st.qpcFreq);
    if (st.stateStartQpc <= 0 || now <= st.stateStartQpc) return 0.0;
    return static_cast<double>(now - st.stateStartQpc) / static_cast<double>(st.qpcFreq);
}

static void ApplyToastStateTransition(
    const std::shared_ptr<ToastAnimState>& anim,
    const std::wstring& oldName,
    const std::wstring& newName,
    wuxa::Storyboard const& directSb,
    wux::VisualStateGroup const& group) {
    if (!anim || newName.empty()) return;

    wuxa::Storyboard chosenSb{directSb};
    if (!chosenSb && group) {
        try {
            for (auto const& tr : group.Transitions()) {
                if (!tr) continue;
                std::wstring to = tr.To().c_str();
                std::wstring from = tr.From().c_str();
                if (to == newName && (from.empty() || from == oldName)) {
                    if (auto tsb = tr.Storyboard()) {
                        chosenSb = tsb;
                        break;
                    }
                }
            }
        } catch (...) {}
    }
    if (!chosenSb) {
        std::wstring k1 = L"ToastStoryboard_" + newName;
        std::wstring k2 = L"ElementStoryboard_" + newName;
        auto tryDict = [&](wux::ResourceDictionary const& rd) {
            if (!chosenSb) chosenSb = LookupStoryboardInResources(rd, k1);
            if (!chosenSb) chosenSb = LookupStoryboardInResources(rd, k2);
        };
        try {
            if (auto mg = anim->weakMainGrid.get()) tryDict(mg.Resources());
        } catch (...) {}
        try {
            if (auto fv = anim->weakFlexView.get()) tryDict(fv.Resources());
        } catch (...) {}
        try {
            if (auto app = wux::Application::Current()) tryDict(app.Resources());
        } catch (...) {}
    }

    ToastAnimProfile extracted{};
    bool hasExtracted = chosenSb && ExtractProfileFromStoryboard(chosenSb, extracted);

    std::lock_guard<std::mutex> lock(anim->mtx);
    // Snapshot current interpolated state before overwriting profile
    if (anim->isPressed || anim->isReleasing || anim->isExiting) {
        double tPrev = GetToastElapsedSecLocked(*anim);
        EvalToastProfileLocked(*anim, tPrev, anim->curSx, anim->curSy, anim->curTx, anim->curTy, anim->curOp);
    }

    bool prevActive = anim->isPressed || std::fabs(anim->curSx - 1.0) > 0.005 || std::fabs(anim->curTx) > 0.5;
    bool wasExiting = anim->isExiting || anim->exitCompleted;
    std::wstring prevName = anim->stateName;
    anim->stateName = newName;
    anim->stateStartQpc = QueryQpcNow(anim->qpcFreq);
    anim->weakActiveSb = hasExtracted ? TryMakeWeak(chosenSb) : nullptr;

    if (hasExtracted) {
        anim->profile = std::move(extracted);
        // Prevent snap-up from pressed scale 0.90 -> 1.0 at t=0 of Activated*
        if (newName.rfind(L"Activated", 0) == 0 && anim->curSx < 0.99) {
            if (!anim->profile.scaleX.pts.empty() && anim->profile.scaleX.pts[0].timeSec <= 0.001) {
                anim->profile.scaleX.pts[0].value = anim->curSx;
            }
            if (!anim->profile.scaleY.pts.empty() && anim->profile.scaleY.pts[0].timeSec <= 0.001) {
                anim->profile.scaleY.pts[0].value = anim->curSy;
            }
        }
    } else {
        anim->profile = BuildFallbackToastProfile(
            newName, anim->curSx, anim->curSy, anim->curTx, anim->curTy, anim->curOp);
    }

    if (newName == L"Appearing") {
        anim->isPressed = false;
        anim->isReleasing = false;
        anim->isExiting = false;
        anim->exitCompleted = false;
        anim->exitCompletedMs = 0;
        anim->curSx = anim->curSy = 1.0;
        anim->curTx = anim->curTy = 0.0;
        anim->curOp = 1.0;
    } else if (newName == L"Pressed") {
        if (!wasExiting) {
            anim->isPressed = true;
            anim->isReleasing = false;
            anim->isExiting = false;
            anim->exitCompleted = false;
            anim->exitCompletedMs = 0;
            anim->lastPointerMs = GetTickCount64();
        }
    } else if (newName.rfind(L"Activated", 0) == 0 || newName == L"Dismissed" || newName == L"Decayed") {
        if (!anim->exitCompleted) {
            anim->isPressed = false;
            anim->isReleasing = false;
            anim->isExiting = true;
        }
    } else if (wasExiting) {
        // Suppress post-exit Reset/Normal/Visible while CoreWindow waits to cloak
        anim->isPressed = false;
        anim->isReleasing = false;
        anim->isExiting = false;
        anim->exitCompleted = true;
        if (anim->exitCompletedMs == 0) anim->exitCompletedMs = GetTickCount64();
    } else if (newName == L"Reset") {
        anim->isPressed = false;
        anim->isReleasing = false;
        anim->isExiting = false;
        anim->curSx = anim->curSy = 1.0;
        anim->curTx = anim->curTy = 0.0;
        anim->curOp = 1.0;
    } else {
        if (prevActive) {
            anim->isPressed = false;
            anim->isReleasing = true;
            anim->isExiting = false;
        } else {
            anim->isPressed = false;
            anim->isReleasing = false;
            anim->isExiting = false;
            anim->curSx = anim->curSy = 1.0;
            anim->curTx = anim->curTy = 0.0;
            anim->curOp = 1.0;
        }
    }
    BridgeLog(L"ToastState '%s' -> '%s' hasSb=%d dur=%.3f",
              prevName.c_str(), newName.c_str(), hasExtracted ? 1 : 0, anim->profile.totalDurationSec);
}

static void AttachToastAnimTracker(wux::FrameworkElement const& el, TrackedEntry& entry) {
    if (g_target != ProcessTarget::ShellExperienceHost || entry.kind != PANEL_TOAST || !el) return;
    if (entry.toastAnim) return;

    auto anim = std::make_shared<ToastAnimState>();
    anim->attached = true;
    wux::FrameworkElement mainGrid{nullptr};
    wux::FrameworkElement flexView{nullptr};
    wux::VisualStateGroup stateMachine{nullptr};

    try {
        wux::DependencyObject cur = el;
        for (int depth = 0; depth < 7 && cur; ++depth) {
            if (auto fe = cur.try_as<wux::FrameworkElement>()) {
                std::wstring nm = SafeGetName(fe);
                std::wstring tn = SafeGetType(fe);
                if (!mainGrid && nm == L"MainGrid") mainGrid = fe;
                if (!flexView && tn.find(L"FlexibleToastView") != std::wstring::npos) flexView = fe;
                if (!stateMachine) {
                    try {
                        auto groups = wux::VisualStateManager::GetVisualStateGroups(fe);
                        for (auto const& g : groups) {
                            if (g && g.Name() == L"StateMachine") {
                                stateMachine = g;
                                break;
                            }
                        }
                    } catch (...) {}
                }
            }
            cur = wuxm::VisualTreeHelper::GetParent(cur);
        }
    } catch (...) {}

    anim->weakMainGrid = TryMakeWeak(mainGrid);
    anim->weakFlexView = TryMakeWeak(flexView);

    std::weak_ptr<ToastAnimState> weakAnim = anim;
    if (stateMachine) {
        auto weakGroup = TryMakeWeak(stateMachine);
        try {
            stateMachine.CurrentStateChanging([weakAnim, weakGroup](wf::IInspectable const&, wux::VisualStateChangedEventArgs const& args) {
                auto a = weakAnim.lock();
                if (!a || !args) return;
                std::wstring oldN, newN;
                wuxa::Storyboard sb{nullptr};
                try { if (auto os = args.OldState()) oldN = os.Name().c_str(); } catch (...) {}
                try {
                    if (auto ns = args.NewState()) {
                        newN = ns.Name().c_str();
                        sb = ns.Storyboard();
                    }
                } catch (...) {}
                ApplyToastStateTransition(a, oldN, newN, sb, weakGroup.get());
            });
        } catch (...) {}
        try {
            stateMachine.CurrentStateChanged([weakAnim, weakGroup](wf::IInspectable const&, wux::VisualStateChangedEventArgs const& args) {
                auto a = weakAnim.lock();
                if (!a || !args) return;
                std::wstring oldN, newN;
                wuxa::Storyboard sb{nullptr};
                try { if (auto os = args.OldState()) oldN = os.Name().c_str(); } catch (...) {}
                try {
                    if (auto ns = args.NewState()) {
                        newN = ns.Name().c_str();
                        sb = ns.Storyboard();
                    }
                } catch (...) {}
                bool needApply = false;
                {
                    std::lock_guard<std::mutex> lock(a->mtx);
                    needApply = (a->stateName != newN);
                }
                if (needApply && !newN.empty()) {
                    ApplyToastStateTransition(a, oldN, newN, sb, weakGroup.get());
                }
            });
        } catch (...) {}
    }

    wux::FrameworkElement ptrTarget = mainGrid ? mainGrid : (flexView ? flexView : el);
    if (ptrTarget) {
        try {
            auto onDown = wuxi::PointerEventHandler([weakAnim](wf::IInspectable const&, wuxi::PointerRoutedEventArgs const&) {
                auto a = weakAnim.lock();
                if (!a) return;
                std::lock_guard<std::mutex> lock(a->mtx);
                a->lastPointerMs = GetTickCount64();
                if (!a->isPressed && !a->isExiting && !a->exitCompleted) {
                    if (a->isReleasing) {
                        double tPrev = GetToastElapsedSecLocked(*a);
                        EvalToastProfileLocked(*a, tPrev, a->curSx, a->curSy, a->curTx, a->curTy, a->curOp);
                    }
                    a->stateName = L"Pressed";
                    a->stateStartQpc = QueryQpcNow(a->qpcFreq);
                    a->weakActiveSb = nullptr;
                    a->profile = BuildFallbackToastProfile(L"Pressed", a->curSx, a->curSy, a->curTx, a->curTy, a->curOp);
                    a->isPressed = true;
                    a->isReleasing = false;
                }
            });
            auto onUp = wuxi::PointerEventHandler([weakAnim](wf::IInspectable const&, wuxi::PointerRoutedEventArgs const&) {
                auto a = weakAnim.lock();
                if (!a) return;
                std::lock_guard<std::mutex> lock(a->mtx);
                a->lastPointerMs = GetTickCount64();
                if (a->isPressed && !a->isExiting) {
                    double tPrev = GetToastElapsedSecLocked(*a);
                    EvalToastProfileLocked(*a, tPrev, a->curSx, a->curSy, a->curTx, a->curTy, a->curOp);
                    a->stateName = L"Released";
                    a->stateStartQpc = QueryQpcNow(a->qpcFreq);
                    a->weakActiveSb = nullptr;
                    a->profile = BuildFallbackToastProfile(L"Released", a->curSx, a->curSy, a->curTx, a->curTy, a->curOp);
                    a->isPressed = false;
                    a->isReleasing = true;
                }
            });
            ptrTarget.AddHandler(wux::UIElement::PointerPressedEvent(), winrt::box_value(onDown), true);
            ptrTarget.AddHandler(wux::UIElement::PointerReleasedEvent(), winrt::box_value(onUp), true);
            ptrTarget.AddHandler(wux::UIElement::PointerCanceledEvent(), winrt::box_value(onUp), true);
            ptrTarget.AddHandler(wux::UIElement::PointerCaptureLostEvent(), winrt::box_value(onUp), true);
            ptrTarget.AddHandler(wux::UIElement::PointerExitedEvent(), winrt::box_value(onUp), true);
        } catch (...) {}
    }

    BridgeLog(L"AttachToastAnimTracker mainGrid=%d flexView=%d stateMachine=%d",
              mainGrid ? 1 : 0, flexView ? 1 : 0, stateMachine ? 1 : 0);
    entry.toastAnim = std::move(anim);
}

static double ReadInputSwitcherAnimationMs() {
    static std::mutex s_mtx;
    static uint64_t s_lastReadMs = 0;
    static double s_cachedMs = 88.0;
    uint64_t now = GetTickCount64();
    std::lock_guard<std::mutex> lock(s_mtx);
    if (s_lastReadMs != 0 && (now - s_lastReadMs) < 5000) {
        return s_cachedMs;
    }
    s_lastReadMs = now;
    double val = 88.0; // Default from InputSwitch.dll (0x58)
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Keyboard Layout\\Toggle", 0, KEY_READ, &hKey) == ERROR_SUCCESS && hKey) {
        DWORD type = 0;
        DWORD dwVal = 0;
        DWORD cb = sizeof(dwVal);
        if (RegQueryValueExW(hKey, L"InputSwitcherAnimationTime", nullptr, &type,
                             reinterpret_cast<LPBYTE>(&dwVal), &cb) == ERROR_SUCCESS &&
            type == REG_DWORD && cb == sizeof(DWORD)) {
            val = static_cast<double>(dwVal);
        }
        RegCloseKey(hKey);
    }
    s_cachedMs = (std::clamp)(val, 50.0, 300.0);
    return s_cachedMs;
}

static int DetectTaskbarDockEdge(HWND refHwnd) {
    HWND trayHwnd = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!trayHwnd || !IsWindow(trayHwnd)) return 0;
    RECT trayRect{};
    if (!GetWindowRect(trayHwnd, &trayRect)) return 0;
    HMONITOR hMon = MonitorFromWindow(refHwnd && IsWindow(refHwnd) ? refHwnd : trayHwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) return 0;
    const RECT& mr = mi.rcMonitor;
    int trayW = trayRect.right - trayRect.left;
    int trayH = trayRect.bottom - trayRect.top;
    if (trayW > trayH) {
        return ((trayRect.top + trayRect.bottom) >= (mr.top + mr.bottom)) ? 0 : 1; // Bottom : Top
    }
    return ((trayRect.left + trayRect.right) < (mr.left + mr.right)) ? 2 : 3; // Left : Right
}

static void EvaluateAndPublish() {
    if (g_unloading.load()) return;
    thread_local RECT g_lastStartCardRect{0, 0, 0, 0};

    bool snapMode = false;
    bool rendererAlive = IsRendererAliveAndSnap(snapMode);
    if (snapMode) g_diagFlags.fetch_or(kDiagSnapMode);
    else g_diagFlags.fetch_and(~kDiagSnapMode);

    static std::atomic<bool> lastRendererAlive{true};
    bool rendererJustToggled = (lastRendererAlive.exchange(rendererAlive) != rendererAlive);
    if (rendererJustToggled || g_target == ProcessTarget::Explorer) {
        RefreshTaskbarBackgroundBrushes(rendererAlive);
    }

    if (!rendererAlive) {
        if (g_target == ProcessTarget::StartMenu) {
            g_lastStartCardRect = RECT{0, 0, 0, 0};
        }
        MergeAndPublishAllThreads(false, snapMode);
        return;
    }

    struct Candidate {
        PanelCard card;
        int priority;
        HWND rootHwnd;
    };
    DWORD curTid = GetCurrentThreadId();
    bool hasAnyForThread = false;
    std::vector<Candidate> localCandidates;
    std::vector<InstanceHandle> deadKeys;
    uint32_t localRej = 0;

    {
        std::lock_guard<std::mutex> lock(g_trackedMutex);
        for (auto& [handle, entry] : g_tracked) {
            if (entry.threadId != curTid) continue;
            wux::FrameworkElement el{nullptr};
            try { el = entry.weakEl.get(); } catch (...) { deadKeys.push_back(handle); continue; }
            if (!el) { deadKeys.push_back(handle); continue; }
            hasAnyForThread = true;

            try {
                if (rendererJustToggled && entry.isOuterCanvas) {
                    StyleCanvasForRendererState(el, entry.kind, rendererAlive);
                }

                // Enforce crystal transparency on outer panel canvas while renderer runs
                // (PANEL_OVERFLOW keeps alpha=1 #01000000 behind icons for DWM/MIT hit-testing!)
                if (entry.isOuterCanvas) {
                    if (entry.kind == PANEL_OVERFLOW) {
                        if (!g_overflowBorderIsFront.load()) {
                            auto ensureAlpha1 = [&](auto const& ctrl) {
                                bool ok = false;
                                if (auto sb = ctrl.Background().template try_as<wuxm::SolidColorBrush>()) {
                                    ok = (sb.Color().A == 1 && sb.Color().R == 0 && sb.Color().G == 0 && sb.Color().B == 0);
                                }
                                if (!ok) ctrl.Background(MakeBrush(1, 0, 0, 0));
                            };
                            if (auto b = el.try_as<wuxc::Border>()) ensureAlpha1(b);
                            else if (auto g = el.try_as<wuxc::Grid>()) ensureAlpha1(g);
                            try { if (!el.IsHitTestVisible()) el.IsHitTestVisible(true); } catch (...) {}
                        } else {
                            if (auto b = el.try_as<wuxc::Border>()) {
                                if (b.Background()) b.Background(wuxm::Brush{nullptr});
                            } else if (auto g = el.try_as<wuxc::Grid>()) {
                                if (g.Background()) g.Background(wuxm::Brush{nullptr});
                            }
                            try { if (el.IsHitTestVisible()) el.IsHitTestVisible(false); } catch (...) {}
                            try {
                                if (auto root = g_overflowRootGrid.get()) {
                                    if (auto rg = root.try_as<wuxc::Grid>()) {
                                        bool ok = false;
                                        if (auto sb = rg.Background().try_as<wuxm::SolidColorBrush>()) {
                                            ok = (sb.Color().A == 1 && sb.Color().R == 0 && sb.Color().G == 0 && sb.Color().B == 0);
                                        }
                                        if (!ok) rg.Background(MakeBrush(1, 0, 0, 0));
                                    } else {
                                        ApplyBorderBackground(root, MakeBrush(1, 0, 0, 0));
                                    }
                                }
                            } catch (...) {}
                        }
                    } else if (entry.kind == PANEL_INPUT_SWITCHER) {
                        EnsureElementBrushArgb(el, 1, 0, 0, 0);
                        ApplyBorderLine(el, 0.0, nullptr);
                        ClearShadow(el);
                        try { if (!el.IsHitTestVisible()) el.IsHitTestVisible(true); } catch (...) {}
                        for (auto itAux = entry.auxClearEls.begin(); itAux != entry.auxClearEls.end();) {
                            auto aux = itAux->get();
                            if (!aux) { itAux = entry.auxClearEls.erase(itAux); continue; }
                            EnsureElementBrushArgb(aux, 0, 0, 0, 0);
                            ApplyBorderLine(aux, 0.0, nullptr);
                            ClearShadow(aux);
                            ++itAux;
                        }
                    } else if (entry.kind == PANEL_START_FLYOUT) {
                        EnsureElementBrushArgb(el, kStartFlyoutBgA, kStartFlyoutBgR, kStartFlyoutBgG, kStartFlyoutBgB);
                        ApplyBorderLine(el, 0.0, nullptr);
                        ClearShadow(el);
                        try { if (!el.IsHitTestVisible()) el.IsHitTestVisible(true); } catch (...) {}
                        if (!entry.flyoutTemplateStyled || rendererJustToggled) {
                            int cc = 0;
                            try { cc = wuxm::VisualTreeHelper::GetChildrenCount(el); } catch (...) {}
                            if (cc > 0) {
                                entry.auxClearEls.clear();
                                StyleFlyoutTemplateChildren(el, true, &entry.auxClearEls);
                                entry.flyoutTemplateStyled = true;
                            }
                        }
                        for (auto itAux = entry.auxClearEls.begin(); itAux != entry.auxClearEls.end();) {
                            auto aux = itAux->get();
                            if (!aux) { itAux = entry.auxClearEls.erase(itAux); continue; }
                            EnsureElementBrushArgb(aux, 0, 0, 0, 0);
                            ApplyBorderLine(aux, 0.0, nullptr);
                            ClearShadow(aux);
                            ++itAux;
                        }
                    } else {
                        if (auto b = el.try_as<wuxc::Border>()) {
                            if (auto sb = b.Background().try_as<wuxm::SolidColorBrush>()) {
                                if (sb.Color().A != 0) b.Background(MakeBrush(0, 0, 0, 0));
                            } else if (b.Background()) {
                                b.Background(MakeBrush(0, 0, 0, 0));
                            }
                        } else if (auto g = el.try_as<wuxc::Grid>()) {
                            if (auto sb = g.Background().try_as<wuxm::SolidColorBrush>()) {
                                if (sb.Color().A != 0) g.Background(MakeBrush(0, 0, 0, 0));
                            } else if (g.Background()) {
                                g.Background(MakeBrush(0, 0, 0, 0));
                            }
                        }
                    }
                }

                if (entry.kind == PANEL_TOAST && entry.toastAnim) {
                    auto& anim = *entry.toastAnim;
                    HWND originHwnd = nullptr;
                    HWND rootHwnd = ResolveHostHwndForEntry(entry, originHwnd);
                    DWORD cloaked = 0;
                    bool hostValid = rootHwnd && IsWindow(rootHwnd) && IsWindowVisible(rootHwnd);
                    if (hostValid) {
                        DwmGetWindowAttribute(rootHwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
                    }
                    if (!hostValid || cloaked != 0) {
                        {
                            std::lock_guard<std::mutex> alock(anim.mtx);
                            anim.isExiting = false;
                            anim.exitCompleted = false;
                            anim.exitCompletedMs = 0;
                            anim.isPressed = false;
                            anim.isReleasing = false;
                            anim.hasRestRect = false;
                            anim.wasVisible = false;
                            anim.curSx = anim.curSy = 1.0;
                            anim.curTx = anim.curTy = 0.0;
                            anim.curOp = 1.0;
                        }
                        localRej |= (!hostValid) ? 0x0800 : 0x1000;
                        continue;
                    }

                    auto xr = el.XamlRoot();
                    double scale = 1.0;
                    if (xr) {
                        scale = xr.RasterizationScale();
                        if (scale <= 0.1 || scale > 8.0) scale = 1.0;
                    }
                    bool visOk = (el.Visibility() != wux::Visibility::Collapsed);
                    double aw = 0.0, ah = 0.0;
                    float rawOpacity = 0.0f;
                    bool hasRawRect = false;
                    double rawL = 0.0, rawT = 0.0, rawR = 0.0, rawB = 0.0;
                    if (visOk) {
                        aw = el.ActualWidth();
                        ah = el.ActualHeight();
                        if (aw >= 36.0 && ah >= 36.0) {
                            rawOpacity = ComputeEffectiveOpacity(el);
                            auto ttv = el.TransformToVisual(nullptr);
                            wf::Rect rr = ttv.TransformBounds({0.0f, 0.0f, static_cast<float>(aw), static_cast<float>(ah)});
                            POINT origin{0, 0};
                            ClientToScreen(originHwnd ? originHwnd : rootHwnd, &origin);
                            rawL = origin.x + rr.X * scale;
                            rawT = origin.y + rr.Y * scale;
                            rawR = origin.x + (rr.X + rr.Width) * scale;
                            rawB = origin.y + (rr.Y + rr.Height) * scale;
                            if (rawR - rawL >= 24.0 && rawB - rawT >= 24.0) hasRawRect = true;
                        }
                    }

                    uint64_t nowMs = GetTickCount64();
                    double outL = rawL, outT = rawT, outR = rawR, outB = rawB;
                    float outRad = ReadCornerRadiusDip(el, entry.kind) * static_cast<float>(scale);
                    float outOp = rawOpacity;
                    bool emit = false;

                    {
                        std::lock_guard<std::mutex> alock(anim.mtx);
                        bool suppressed = false;
                        if (anim.exitCompleted) {
                            // Safety escape only if a new Toast reuses the slot without cloaking or Appearing
                            if ((nowMs - anim.exitCompletedMs) > 350 && visOk && hasRawRect && rawOpacity > 0.5f &&
                                (anim.stateName == L"Visible" || anim.stateName == L"Focused" || anim.stateName == L"Appearing")) {
                                anim.exitCompleted = false;
                                anim.exitCompletedMs = 0;
                            } else {
                                suppressed = true;
                                localRej |= 0x2000;
                            }
                        }

                        // Defeat instant-vanish when DComp opacity drops to 0 at t=0 of click/dismiss
                        if (!suppressed && !anim.isExiting && anim.wasVisible && (nowMs - anim.lastVisibleMs) < 150 &&
                            rawOpacity <= 0.01f && anim.hasRestRect) {
                            bool recentClick = (nowMs - anim.lastPointerMs) < 600;
                            std::wstring trig = recentClick ? L"Activated" : L"Dismissed";
                            anim.stateName = trig;
                            anim.stateStartQpc = QueryQpcNow(anim.qpcFreq);
                            anim.weakActiveSb = nullptr;
                            anim.profile = BuildFallbackToastProfile(
                                trig, anim.curSx, anim.curSy, anim.curTx, anim.curTy, 1.0);
                            anim.isExiting = true;
                            anim.isPressed = false;
                            anim.isReleasing = false;
                            BridgeLog(L"ToastExit fallback triggered (%s, rawOp=%.2f)", trig.c_str(), rawOpacity);
                        }

                        if (suppressed) {
                            // Keep suppressing empty post-exit glass card until CoreWindow cloaks
                        } else if (anim.isExiting && anim.hasRestRect) {
                            double elapsedSec = GetToastElapsedSecLocked(anim);
                            if (elapsedSec >= anim.profile.totalDurationSec + 0.04) {
                                anim.isExiting = false;
                                anim.exitCompleted = true;
                                anim.exitCompletedMs = nowMs;
                                anim.wasVisible = false;
                                anim.hasRestRect = false;
                                localRej |= 0x2000;
                            } else {
                                double restW = anim.restR - anim.restL;
                                double rawW = rawR - rawL;
                                bool liveMoved = hasRawRect &&
                                    (std::fabs(rawL - anim.restL) > 2.5 ||
                                     (restW > 1.0 && std::fabs(rawW / restW - 1.0) > 0.01));
                                double sx = 1.0, sy = 1.0, tx = 0.0, ty = 0.0, op = 1.0;
                                EvalToastProfileLocked(anim, elapsedSec, sx, sy, tx, ty, op);
                                anim.curSx = sx; anim.curSy = sy; anim.curTx = tx; anim.curTy = ty; anim.curOp = op;
                                if (liveMoved) {
                                    outL = rawL; outT = rawT; outR = rawR; outB = rawB;
                                } else {
                                    double cx = 0.5 * (anim.restL + anim.restR);
                                    double cy = 0.5 * (anim.restT + anim.restB);
                                    double hw = 0.5 * (anim.restR - anim.restL) * sx;
                                    double hh = 0.5 * (anim.restB - anim.restT) * sy;
                                    double dxPx = tx * anim.restScale;
                                    double dyPx = ty * anim.restScale;
                                    outL = cx - hw + dxPx;
                                    outR = cx + hw + dxPx;
                                    outT = cy - hh + dyPx;
                                    outB = cy + hh + dyPx;
                                }
                                outRad = anim.restRadiusPx * static_cast<float>((std::min)(sx, sy));
                                outOp = static_cast<float>(op);
                                if (outOp <= 0.01f) {
                                    anim.isExiting = false;
                                    anim.exitCompleted = true;
                                    anim.exitCompletedMs = nowMs;
                                    anim.wasVisible = false;
                                    anim.hasRestRect = false;
                                    localRej |= 0x2000;
                                } else {
                                    emit = true;
                                }
                            }
                        } else if (!visOk || aw < 36.0 || ah < 36.0) {
                            localRej |= visOk ? 0x0200 : 0x0100;
                        } else if (!xr) {
                            localRej |= 0x0400;
                        } else if (rawOpacity <= 0.01f || !hasRawRect) {
                            localRej |= (rawOpacity <= 0.01f) ? 0x2000 : 0x0200;
                        } else {
                            anim.wasVisible = true;
                            anim.lastVisibleMs = nowMs;
                            if (anim.isPressed || anim.isReleasing) {
                                double elapsedSec = GetToastElapsedSecLocked(anim);
                                if (anim.isReleasing && elapsedSec >= anim.profile.totalDurationSec) {
                                    anim.isReleasing = false;
                                    anim.curSx = anim.curSy = 1.0;
                                    anim.curTx = anim.curTy = 0.0;
                                    anim.curOp = rawOpacity;
                                    anim.restL = rawL; anim.restT = rawT; anim.restR = rawR; anim.restB = rawB;
                                    anim.restRadiusPx = outRad;
                                    anim.restScale = scale;
                                    anim.hasRestRect = true;
                                } else {
                                    double sx = 1.0, sy = 1.0, tx = 0.0, ty = 0.0, op = 1.0;
                                    EvalToastProfileLocked(anim, elapsedSec, sx, sy, tx, ty, op);
                                    anim.curSx = sx; anim.curSy = sy; anim.curTx = tx; anim.curTy = ty;
                                    double restW = anim.hasRestRect ? (anim.restR - anim.restL) : (rawR - rawL);
                                    bool liveScaled = anim.hasRestRect && restW > 1.0 &&
                                        std::fabs((rawR - rawL) / restW - 1.0) > 0.01;
                                    if (!liveScaled) {
                                        double baseL = anim.hasRestRect ? anim.restL : rawL;
                                        double baseT = anim.hasRestRect ? anim.restT : rawT;
                                        double baseR = anim.hasRestRect ? anim.restR : rawR;
                                        double baseB = anim.hasRestRect ? anim.restB : rawB;
                                        double cx = 0.5 * (baseL + baseR);
                                        double cy = 0.5 * (baseT + baseB);
                                        double hw = 0.5 * (baseR - baseL) * sx;
                                        double hh = 0.5 * (baseB - baseT) * sy;
                                        double dxPx = tx * (anim.hasRestRect ? anim.restScale : scale);
                                        double dyPx = ty * (anim.hasRestRect ? anim.restScale : scale);
                                        outL = cx - hw + dxPx;
                                        outR = cx + hw + dxPx;
                                        outT = cy - hh + dyPx;
                                        outB = cy + hh + dyPx;
                                        outRad = (anim.hasRestRect ? anim.restRadiusPx : outRad) *
                                                 static_cast<float>((std::min)(sx, sy));
                                    }
                                }
                            } else {
                                anim.restL = rawL; anim.restT = rawT; anim.restR = rawR; anim.restB = rawB;
                                anim.restRadiusPx = outRad;
                                anim.restScale = scale;
                                anim.hasRestRect = true;
                                anim.curSx = anim.curSy = 1.0;
                                anim.curTx = anim.curTy = 0.0;
                                anim.curOp = rawOpacity;
                            }
                            outOp = rawOpacity;
                            emit = true;
                        }

                        if (emit) {
                            int32_t left = static_cast<int32_t>(std::lround(outL));
                            int32_t top = static_cast<int32_t>(std::lround(outT));
                            int32_t right = static_cast<int32_t>(std::lround(outR));
                            int32_t bottom = static_cast<int32_t>(std::lround(outB));
                            int vLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
                            int vTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
                            int vRight = vLeft + GetSystemMetrics(SM_CXVIRTUALSCREEN);
                            int vBottom = vTop + GetSystemMetrics(SM_CYVIRTUALSCREEN);
                            if (right - left >= 24 && bottom - top >= 24 &&
                                right > vLeft + 2 && left < vRight - 2 && bottom > vTop + 2 && top < vBottom - 2) {
                                PanelCard card{};
                                card.left = left;
                                card.top = top;
                                card.right = right;
                                card.bottom = bottom;
                                card.cornerRadiusPx = (std::max)(outRad, 4.0f);
                                card.opacity = (std::clamp)(outOp, 0.0f, 1.0f);
                                card.kind = entry.kind;
                                card.flags = 1u;
                                card.hostHwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(rootHwnd));
                                localCandidates.push_back(Candidate{card, entry.priority, rootHwnd});
                            } else if (anim.isExiting && left >= vRight - 2) {
                                anim.isExiting = false;
                                anim.exitCompleted = true;
                                anim.exitCompletedMs = nowMs;
                                anim.wasVisible = false;
                                anim.hasRestRect = false;
                            }
                        }
                    }
                    continue;
                }

                if (entry.kind == PANEL_START_FLYOUT || entry.kind == PANEL_INPUT_SWITCHER) {
                    bool isLoaded = false;
                    try { isLoaded = el.IsLoaded(); } catch (...) {}
                    if (!isLoaded || el.Visibility() == wux::Visibility::Collapsed) {
                        entry.flyoutAnim.Reset();
                        localRej |= 0x0100;
                        continue;
                    }
                    auto xr = el.XamlRoot();
                    if (!xr) {
                        entry.flyoutAnim.Reset();
                        localRej |= 0x0400;
                        continue;
                    }
                    double scale = xr.RasterizationScale();
                    if (scale <= 0.1 || scale > 8.0) scale = 1.0;

                    double aw = el.ActualWidth();
                    double ah = el.ActualHeight();
                    if (aw < 36.0 || ah < 36.0) {
                        entry.flyoutAnim.Reset();
                        localRej |= 0x0200;
                        continue;
                    }

                    bool hasPopup = false;
                    bool constrained = true;
                    bool isConstrainedActual = true;
                    IsElementInOpenPopup(el, xr, hasPopup, constrained, &isConstrainedActual);
                    if (entry.kind == PANEL_START_FLYOUT && !hasPopup) {
                        entry.flyoutAnim.Reset();
                        localRej |= 0x0800;
                        continue;
                    }

                    auto ttv = el.TransformToVisual(nullptr);
                    wf::Rect rootRect = ttv.TransformBounds({0.0f, 0.0f, static_cast<float>(aw), static_cast<float>(ah)});

                    HWND rootHwnd = nullptr;
                    HWND coreHwndForAnchor = nullptr;
                    int32_t left = 0, top = 0, right = 0, bottom = 0;
                    if (entry.kind == PANEL_START_FLYOUT) {
                        HWND originHwnd = nullptr;
                        HWND coreHwnd = ResolveHostHwndForEntry(entry, originHwnd);
                        coreHwndForAnchor = coreHwnd;
                        if (!coreHwnd || !IsWindow(coreHwnd)) {
                            entry.flyoutAnim.Reset();
                            localRej |= 0x0800;
                            continue;
                        }
                        if (!ResolveWindowedPopupHostAndRect(
                                entry.threadId, coreHwnd, originHwnd, rootRect, scale,
                                /*requireWindowedPopup=*/!constrained,
                                rootHwnd, left, top, right, bottom)) {
                            entry.flyoutAnim.Reset();
                            localRej |= 0x0800;
                            continue;
                        }
                        if (!IsWindowVisibleUncloaked(rootHwnd)) {
                            entry.flyoutAnim.Reset();
                            localRej |= 0x1000;
                            continue;
                        }
                    } else {
                        if (hasPopup && !constrained) {
                            HWND ownerOrigin = nullptr;
                            HWND ownerHwnd = ResolveHostHwndForEntry(entry, ownerOrigin);
                            if (!ResolveWindowedPopupHostAndRect(
                                    entry.threadId, ownerHwnd, ownerOrigin, rootRect, scale,
                                    /*requireWindowedPopup=*/true,
                                    rootHwnd, left, top, right, bottom)) {
                                rootHwnd = nullptr;
                            }
                        }
                        if (!rootHwnd) {
                            double ew = 0.0, eh = 0.0;
                            try {
                                auto xsz = xr.Size();
                                ew = xsz.Width * scale;
                                eh = xsz.Height * scale;
                            } catch (...) {}
                            HWND originHwnd = nullptr;
                            rootHwnd = ResolveInputSwitcherHostHwnd(entry.threadId, ew, eh, originHwnd);
                            if (!rootHwnd || !IsWindowVisibleUncloaked(rootHwnd)) {
                                entry.flyoutAnim.Reset();
                                localRej |= 0x0800;
                                continue;
                            }
                            POINT origin{0, 0};
                            ClientToScreen(originHwnd ? originHwnd : rootHwnd, &origin);
                            left = static_cast<int32_t>(std::lround(origin.x + rootRect.X * scale));
                            top = static_cast<int32_t>(std::lround(origin.y + rootRect.Y * scale));
                            right = static_cast<int32_t>(std::lround(origin.x + (rootRect.X + rootRect.Width) * scale));
                            bottom = static_cast<int32_t>(std::lround(origin.y + (rootRect.Y + rootRect.Height) * scale));
                        }
                    }

                    if (right - left < 36 || bottom - top < 36) {
                        entry.flyoutAnim.Reset();
                        localRej |= 0x0200;
                        continue;
                    }

                    if (!entry.flyoutAnim.active) {
                        entry.flyoutAnim.active = true;
                        entry.flyoutAnim.done = false;
                        entry.flyoutAnim.startQpc = QueryQpcNow(entry.flyoutAnim.qpcFreq);
                        if (entry.kind == PANEL_START_FLYOUT) {
                            BridgeLog(L"StartFlyout open isMenu=%d root=%p shouldConstrain=%d isConstrained=%d rect=(%d,%d)-(%d,%d)",
                                      entry.isMenuFlyout ? 1 : 0, rootHwnd,
                                      constrained ? 1 : 0, isConstrainedActual ? 1 : 0,
                                      left, top, right, bottom);
                        }
                        if (entry.kind == PANEL_INPUT_SWITCHER) {
                            entry.flyoutAnim.dockEdge = DetectTaskbarDockEdge(rootHwnd);
                            entry.flyoutAnim.durMs = ReadInputSwitcherAnimationMs();
                        } else {
                            entry.flyoutAnim.durMs = entry.isMenuFlyout ? 240.0 : 150.0;
                            RECT refRect{};
                            bool haveRef = false;
                            if (g_lastStartCardRect.bottom > g_lastStartCardRect.top) {
                                refRect = g_lastStartCardRect;
                                haveRef = true;
                            } else if (coreHwndForAnchor && GetWindowRect(coreHwndForAnchor, &refRect) &&
                                       refRect.bottom > refRect.top) {
                                haveRef = true;
                            } else {
                                HMONITOR hm = MonitorFromWindow(rootHwnd, MONITOR_DEFAULTTONEAREST);
                                MONITORINFO mi{};
                                mi.cbSize = sizeof(mi);
                                if (GetMonitorInfoW(hm, &mi)) {
                                    refRect = mi.rcMonitor;
                                    haveRef = true;
                                }
                            }
                            if (haveRef) {
                                int32_t flyCenterY = (top + bottom) / 2;
                                int32_t refCenterY = (refRect.top + refRect.bottom) / 2;
                                entry.flyoutAnim.anchorBottom = (flyCenterY >= refCenterY);
                            } else {
                                entry.flyoutAnim.anchorBottom = true;
                            }
                            entry.flyoutAnim.anchorResolved = true;
                        }
                    }

                    int64_t nowQpc = QueryQpcNow(entry.flyoutAnim.qpcFreq);
                    double elapsedMs = (entry.flyoutAnim.qpcFreq > 0)
                        ? (static_cast<double>(nowQpc - entry.flyoutAnim.startQpc) * 1000.0 /
                           static_cast<double>(entry.flyoutAnim.qpcFreq))
                        : 1000.0;

                    float baseOpacity = ComputeEffectiveOpacity(el, /*queryCompositionVisual=*/false);
                    if (baseOpacity <= 0.01f) {
                        if (entry.kind == PANEL_START_FLYOUT && elapsedMs < 60.0) {
                            baseOpacity = 1.0f; // Bridge MenuPopupThemeTransition's 1-frame vis.Opacity=0 tick
                        } else {
                            localRej |= 0x2000;
                            continue;
                        }
                    }

                    if (!entry.flyoutAnim.done) {
                        if (entry.kind == PANEL_INPUT_SWITCHER) {
                            constexpr double kLeadInMs = 18.0;
                            if (elapsedMs < kLeadInMs) continue;
                            double animT = elapsedMs - kLeadInMs;
                            double dur = (std::max)(entry.flyoutAnim.durMs, 50.0);
                            double u = (std::clamp)(animT / dur, 0.0, 1.0);
                            double ease = EvalKeySpline(u, 0.1, 0.9, 0.2, 1.0);
                            if (entry.flyoutAnim.dockEdge == 0) {
                                int32_t dy = static_cast<int32_t>(std::lround((1.0 - ease) * static_cast<double>(bottom - top)));
                                top += dy;
                            } else if (entry.flyoutAnim.dockEdge == 1) {
                                int32_t dy = static_cast<int32_t>(std::lround((1.0 - ease) * static_cast<double>(bottom - top)));
                                bottom -= dy;
                            } else if (entry.flyoutAnim.dockEdge == 2) {
                                int32_t dx = static_cast<int32_t>(std::lround((1.0 - ease) * static_cast<double>(right - left)));
                                right -= dx;
                            } else {
                                int32_t dx = static_cast<int32_t>(std::lround((1.0 - ease) * static_cast<double>(right - left)));
                                left += dx;
                            }
                            float opRamp = static_cast<float>((std::clamp)(animT / 35.0, 0.0, 1.0));
                            baseOpacity *= opRamp;
                            if (u >= 1.0) entry.flyoutAnim.done = true;
                        } else {
                            constexpr double kLeadInMs = 12.0;
                            if (elapsedMs < kLeadInMs) continue;
                            double animT = elapsedMs - kLeadInMs;
                            double dur = (std::max)(entry.flyoutAnim.durMs, 80.0);
                            double u = (std::clamp)(animT / dur, 0.0, 1.0);
                            double ease = EvalKeySpline(u, 0.1, 0.9, 0.2, 1.0);
                            if (entry.isMenuFlyout) {
                                double h = static_cast<double>(bottom - top);
                                double frac = 0.42 + 0.58 * ease;
                                int32_t curH = static_cast<int32_t>(std::lround(h * frac));
                                if (entry.flyoutAnim.anchorBottom) {
                                    top = bottom - curH;
                                } else {
                                    bottom = top + curH;
                                }
                                baseOpacity *= static_cast<float>((std::clamp)(animT / 75.0, 0.0, 1.0));
                            } else {
                                int32_t dy = static_cast<int32_t>(std::lround((1.0 - ease) * 14.0 * scale)) *
                                             (entry.flyoutAnim.anchorBottom ? 1 : -1);
                                top += dy;
                                bottom += dy;
                                baseOpacity *= static_cast<float>((std::clamp)(animT / 65.0, 0.0, 1.0));
                            }
                            if (u >= 1.0) entry.flyoutAnim.done = true;
                        }
                    }

                    if (right - left < 20 || bottom - top < 20 || baseOpacity <= 0.01f) {
                        continue;
                    }
                    int vLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
                    int vTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
                    int vRight = vLeft + GetSystemMetrics(SM_CXVIRTUALSCREEN);
                    int vBottom = vTop + GetSystemMetrics(SM_CYVIRTUALSCREEN);
                    if (right <= vLeft + 2 || left >= vRight - 2 || bottom <= vTop + 2 || top >= vBottom - 2) {
                        localRej |= 0x4000;
                        continue;
                    }

                    float maxRad = 0.5f * static_cast<float>((std::min)(right - left, bottom - top));
                    PanelCard card{};
                    card.left = left;
                    card.top = top;
                    card.right = right;
                    card.bottom = bottom;
                    card.cornerRadiusPx = (std::min)(ReadCornerRadiusDip(el, entry.kind) * static_cast<float>(scale), maxRad);
                    card.opacity = baseOpacity;
                    card.kind = entry.kind;
                    card.flags = 1u;
                    card.hostHwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(rootHwnd));
                    localCandidates.push_back(Candidate{card, entry.priority, rootHwnd});
                    continue;
                }

                if (el.Visibility() == wux::Visibility::Collapsed) { localRej |= 0x0100; continue; }
                auto xr = el.XamlRoot();
                if (!xr) { localRej |= 0x0400; continue; }
                double scale = xr.RasterizationScale();
                if (scale <= 0.1 || scale > 8.0) scale = 1.0;

                HWND originHwnd = nullptr;
                HWND rootHwnd = ResolveHostHwndForEntry(entry, originHwnd);
                if (!rootHwnd || !IsWindow(rootHwnd) || !IsWindowVisible(rootHwnd)) {
                    if (entry.kind == PANEL_START) g_lastStartCardRect = RECT{0, 0, 0, 0};
                    localRej |= 0x0800;
                    continue;
                }

                DWORD cloaked = 0;
                DwmGetWindowAttribute(rootHwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
                if (cloaked != 0) {
                    if (entry.kind == PANEL_START) g_lastStartCardRect = RECT{0, 0, 0, 0};
                    localRej |= 0x1000;
                    continue;
                }

                if (entry.isDockRepeater) {
                    PanelCard dockCard{};
                    if (ComputeDockPillFromRepeater(el, rootHwnd, originHwnd, scale, dockCard)) {
                        localCandidates.push_back(Candidate{dockCard, entry.priority, rootHwnd});
                    } else {
                        localRej |= 0x0200;
                    }
                    continue;
                }
                if (entry.isTrayFrame) {
                    PanelCard trayCard{};
                    if (ComputeTrayPillFromFrame(el, rootHwnd, originHwnd, scale, trayCard)) {
                        localCandidates.push_back(Candidate{trayCard, entry.priority, rootHwnd});
                    } else {
                        localRej |= 0x0200;
                    }
                    continue;
                }

                double aw = el.ActualWidth();
                double ah = el.ActualHeight();
                if (aw < 36.0 || ah < 36.0) { localRej |= 0x0200; continue; }

                float opacity = ComputeEffectiveOpacity(el);
                if (opacity <= 0.01f) { localRej |= 0x2000; continue; }

                auto ttv = el.TransformToVisual(nullptr);
                wf::Rect rootRect = ttv.TransformBounds({0.0f, 0.0f, static_cast<float>(aw), static_cast<float>(ah)});

                POINT origin{0, 0};
                ClientToScreen(originHwnd ? originHwnd : rootHwnd, &origin);

                int32_t left = static_cast<int32_t>(std::lround(origin.x + rootRect.X * scale));
                int32_t top = static_cast<int32_t>(std::lround(origin.y + rootRect.Y * scale));
                int32_t right = static_cast<int32_t>(std::lround(origin.x + (rootRect.X + rootRect.Width) * scale));
                int32_t bottom = static_cast<int32_t>(std::lround(origin.y + (rootRect.Y + rootRect.Height) * scale));

                if (right - left < 36 || bottom - top < 36) { localRej |= 0x0200; continue; }

                int vLeft = GetSystemMetrics(SM_XVIRTUALSCREEN);
                int vTop = GetSystemMetrics(SM_YVIRTUALSCREEN);
                int vRight = vLeft + GetSystemMetrics(SM_CXVIRTUALSCREEN);
                int vBottom = vTop + GetSystemMetrics(SM_CYVIRTUALSCREEN);
                if (right <= vLeft + 2 || left >= vRight - 2 || bottom <= vTop + 2 || top >= vBottom - 2) {
                    localRej |= 0x4000;
                    continue;
                }

                if (entry.kind == PANEL_START) {
                    g_lastStartCardRect = RECT{left, top, right, bottom};
                }
                PanelCard card{};
                card.left = left;
                card.top = top;
                card.right = right;
                card.bottom = bottom;
                card.cornerRadiusPx = ReadCornerRadiusDip(el, entry.kind) * static_cast<float>(scale);
                card.opacity = opacity;
                card.kind = entry.kind;
                card.flags = 1u;
                card.hostHwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(rootHwnd));
                localCandidates.push_back(Candidate{card, entry.priority, rootHwnd});
            } catch (...) {}
        }
        for (auto k : deadKeys) g_tracked.erase(k);
        g_trackedCount.store(static_cast<uint32_t>(g_tracked.size()));
    }

    std::sort(localCandidates.begin(), localCandidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.priority != b.priority) return a.priority > b.priority;
        int64_t areaA = int64_t(a.card.right - a.card.left) * (a.card.bottom - a.card.top);
        int64_t areaB = int64_t(b.card.right - b.card.left) * (b.card.bottom - b.card.top);
        return areaA > areaB;
    });

    std::vector<PanelCard> localCards;
    std::unordered_set<HWND> localActiveRoots;
    for (const auto& cand : localCandidates) {
        bool dup = false;
        for (const auto& existing : localCards) {
            if (cand.card.kind == existing.kind && RectContains(existing, cand.card)) {
                dup = true;
                break;
            }
            if (std::abs(cand.card.left - existing.left) <= 6 &&
                std::abs(cand.card.top - existing.top) <= 6 &&
                std::abs(cand.card.right - existing.right) <= 6 &&
                std::abs(cand.card.bottom - existing.bottom) <= 6) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        localCards.push_back(cand.card);
        localActiveRoots.insert(cand.rootHwnd);
        if (localCards.size() >= kMaxPanelCards) break;
    }

    {
        std::lock_guard<std::mutex> tsLock(g_threadStatesMutex);
        if (hasAnyForThread) {
            g_threadStates[curTid] = ThreadPublishState{
                std::move(localCards),
                std::move(localActiveRoots),
                localRej,
                GetTickCount64()
            };
        } else {
            g_threadStates.erase(curTid);
        }
    }

    MergeAndPublishAllThreads(true, snapMode);
}

static std::atomic<bool> g_startFlyoutHooksInstalled{false};
using IFlyoutBase_ShowAt_t = HRESULT(STDMETHODCALLTYPE*)(void* pThis, void* placementTarget);
using IFlyoutBase5_ShowAt_t = HRESULT(STDMETHODCALLTYPE*)(void* pThis, void* placementTarget, void* showOptions);
using IMenuFlyout2_ShowAt_t = HRESULT(STDMETHODCALLTYPE*)(void* pThis, void* targetElement, wf::Point point);
static IFlyoutBase_ShowAt_t IFlyoutBase_ShowAt_Original = nullptr;
static IFlyoutBase5_ShowAt_t IFlyoutBase5_ShowAt_Original = nullptr;
static IMenuFlyout2_ShowAt_t IMenuFlyout2_ShowAt_Original = nullptr;

static void ConstrainFlyoutToRoot(void* pThis) {
    if (!pThis || g_unloading.load()) return;
    try {
        wf::IInspectable insp{nullptr};
        winrt::copy_from_abi(insp, pThis);
        if (auto fb6 = insp.try_as<wuxcp::IFlyoutBase6>()) {
            bool before = fb6.ShouldConstrainToRootBounds();
            if (!before) {
                fb6.ShouldConstrainToRootBounds(true);
            }
            if (g_enableDiagLog.load()) {
                bool after = fb6.ShouldConstrainToRootBounds();
                BridgeLog(L"StartMenu ConstrainFlyoutToRoot pThis=%p before=%d after=%d",
                          pThis, before ? 1 : 0, after ? 1 : 0);
            }
        }
    } catch (...) {}
}

static HRESULT STDMETHODCALLTYPE IFlyoutBase_ShowAt_Hook(void* pThis, void* placementTarget) {
    ConstrainFlyoutToRoot(pThis);
    return IFlyoutBase_ShowAt_Original(pThis, placementTarget);
}

static HRESULT STDMETHODCALLTYPE IFlyoutBase5_ShowAt_Hook(void* pThis, void* placementTarget, void* showOptions) {
    ConstrainFlyoutToRoot(pThis);
    return IFlyoutBase5_ShowAt_Original(pThis, placementTarget, showOptions);
}

static HRESULT STDMETHODCALLTYPE IMenuFlyout2_ShowAt_Hook(void* pThis, void* targetElement, wf::Point point) {
    ConstrainFlyoutToRoot(pThis);
    return IMenuFlyout2_ShowAt_Original(pThis, targetElement, point);
}

static void EnsureStartMenuFlyoutHooks() {
    if (g_target != ProcessTarget::StartMenu || g_unloading.load() || g_startFlyoutHooksInstalled.load()) return;
    try {
        wuxc::MenuFlyout probe;
        auto fb = probe.as<wuxcp::IFlyoutBase>();
        auto fb5 = probe.as<wuxcp::IFlyoutBase5>();
        auto mf2 = probe.as<wuxc::IMenuFlyout2>();
        void* pShowAt1 = (*reinterpret_cast<void***>(winrt::get_abi(fb)))[14];
        void* pShowAt5 = (*reinterpret_cast<void***>(winrt::get_abi(fb5)))[12];
        void* pMenuShowAt2 = (*reinterpret_cast<void***>(winrt::get_abi(mf2)))[6];

        if (g_startFlyoutHooksInstalled.exchange(true)) return;
        int registered = 0;
        if (pShowAt1) {
            if (Wh_SetFunctionHook(pShowAt1, reinterpret_cast<void*>(IFlyoutBase_ShowAt_Hook),
                                   reinterpret_cast<void**>(&IFlyoutBase_ShowAt_Original))) {
                ++registered;
            }
        }
        if (pShowAt5 && pShowAt5 != pShowAt1) {
            if (Wh_SetFunctionHook(pShowAt5, reinterpret_cast<void*>(IFlyoutBase5_ShowAt_Hook),
                                   reinterpret_cast<void**>(&IFlyoutBase5_ShowAt_Original))) {
                ++registered;
            }
        }
        if (pMenuShowAt2 && pMenuShowAt2 != pShowAt1 && pMenuShowAt2 != pShowAt5) {
            if (Wh_SetFunctionHook(pMenuShowAt2, reinterpret_cast<void*>(IMenuFlyout2_ShowAt_Hook),
                                   reinterpret_cast<void**>(&IMenuFlyout2_ShowAt_Original))) {
                ++registered;
            }
        }
        BOOL applied = FALSE;
        if (registered > 0) {
            applied = Wh_ApplyHookOperations();
        }
        BridgeLog(L"EnsureStartMenuFlyoutHooks p1=%p p5=%p pm2=%p registered=%d applied=%d",
                  pShowAt1, pShowAt5, pMenuShowAt2, registered, applied ? 1 : 0);
    } catch (...) {
        BridgeLog(L"EnsureStartMenuFlyoutHooks EXCEPTION");
    }
}

static void EnsureRenderingHookOnCurrentThread() {
    if (g_target == ProcessTarget::StartMenu) {
        EnsureStartMenuFlyoutHooks();
    }
    if (g_renderingHookedOnThread || g_unloading.load()) return;
    try {
        auto token = wuxm::CompositionTarget::Rendering([](wf::IInspectable const&, wf::IInspectable const&) {
            EvaluateAndPublish();
        });
        DWORD tid = GetCurrentThreadId();
        {
            std::lock_guard<std::mutex> lock(g_trackedMutex);
            g_renderTokens[tid] = token;
        }
        g_renderingHookedOnThread = true;
        g_diagFlags.fetch_or(kDiagRenderHooked);
    } catch (...) {}
}

// ============================================================================
// VisualTreeWatcher & TAP boilerplate
// ============================================================================
class VisualTreeWatcher : public winrt::implements<VisualTreeWatcher, IVisualTreeServiceCallback2, winrt::non_agile> {
public:
    explicit VisualTreeWatcher(winrt::com_ptr<IUnknown> site)
        : m_XamlDiagnostics(site.as<IXamlDiagnostics>()) {
        m_XamlDiagnostics->QueryInterface(
            IID_IXamlDiagnosticsTestHooks, m_XamlDiagnosticsTestHooks.put_void());

        HANDLE thread = CreateThread(
            nullptr, 0,
            [](LPVOID lpParam) -> DWORD {
                auto* watcher = reinterpret_cast<VisualTreeWatcher*>(lpParam);
                auto service = watcher->m_XamlDiagnostics.as<IVisualTreeService3>();
                g_reportCompositionDiagAsDisabled = true;
                HRESULT hr2 = service->AdviseVisualTreeChange(watcher);
                g_reportCompositionDiagAsDisabled = false;
                if (SUCCEEDED(hr2)) {
                    g_diagFlags.fetch_or(kDiagTreeAdvised);
                    PublishCards({});
                    NotifyRendererWake();
                    BridgeLog(L"AdviseVisualTreeChange S_OK");
                } else {
                    BridgeLog(L"AdviseVisualTreeChange FAILED hr=0x%08X", static_cast<unsigned>(hr2));
                }
                watcher->Release();
                return 0;
            },
            this, 0, nullptr);
        if (thread) {
            AddRef();
            CloseHandle(thread);
        }
    }

    void UnadviseVisualTreeChange() {
        try { m_XamlDiagnostics.as<IVisualTreeService3>()->UnadviseVisualTreeChange(this); } catch (...) {}
    }

private:
    HRESULT STDMETHODCALLTYPE OnVisualTreeChange(
        ParentChildRelation /*relation*/,
        VisualElement element,
        VisualMutationType mutationType) override try {
        if (mutationType == Add) {
            wf::IInspectable obj;
            HRESULT hr = m_XamlDiagnostics->GetIInspectableFromHandle(
                element.Handle, reinterpret_cast<::IInspectable**>(winrt::put_abi(obj)));
            if (g_target == ProcessTarget::Explorer && element.Name &&
                (wcscmp(element.Name, L"TaskbarFrameRepeater") == 0 ||
                 wcscmp(element.Name, L"BackgroundFill") == 0 ||
                 wcscmp(element.Name, L"SystemTrayFrameGrid") == 0)) {
                auto feTest = obj ? obj.try_as<wux::FrameworkElement>() : wux::FrameworkElement{nullptr};
                BridgeLog(L"ExpProbe name='%s' type='%s' hr=0x%08X obj=%d fe=%d feName='%s'",
                          element.Name, element.Type ? element.Type : L"",
                          static_cast<unsigned>(hr), obj ? 1 : 0, feTest ? 1 : 0,
                          feTest ? SafeGetName(feTest).c_str() : L"");
            }
            if (SUCCEEDED(hr) && obj) {
                if (auto el = obj.try_as<wux::FrameworkElement>()) {
                    TrackedEntry entry;
                    wux::FrameworkElement trackEl{nullptr};
                    if (StyleAndCheckTrack(el, entry, trackEl)) {
                        auto targetEl = trackEl ? trackEl : el;
                        if (auto weak = TryMakeWeak(targetEl)) {
                            entry.weakEl = weak;
                            entry.threadId = GetCurrentThreadId();
                            if (g_target == ProcessTarget::ShellExperienceHost && entry.kind == PANEL_TOAST) {
                                AttachToastAnimTracker(targetEl, entry);
                            }
                            {
                                std::lock_guard<std::mutex> lock(g_trackedMutex);
                                g_tracked[element.Handle] = std::move(entry);
                                g_trackedCount.store(static_cast<uint32_t>(g_tracked.size()));
                            }
                            try {
                                targetEl.SizeChanged([](wf::IInspectable const&, wux::SizeChangedEventArgs const&) {
                                    EvaluateAndPublish();
                                });
                            } catch (...) {}
                            EnsureRenderingHookOnCurrentThread();
                            EvaluateAndPublish();
                        }
                    }
                }
            }
            if (m_XamlDiagnosticsTestHooks && g_target != ProcessTarget::Explorer) {
                m_XamlDiagnosticsTestHooks->UnregisterInstance(element.Handle);
            }
        } else if (mutationType == Remove) {
            DWORD removedTid = 0;
            bool tidEmpty = false;
            {
                std::lock_guard<std::mutex> lock(g_trackedMutex);
                auto it = g_tracked.find(element.Handle);
                if (it != g_tracked.end()) {
                    removedTid = it->second.threadId;
                    g_tracked.erase(it);
                    tidEmpty = true;
                    for (const auto& [hk, ev] : g_tracked) {
                        if (ev.threadId == removedTid) {
                            tidEmpty = false;
                            break;
                        }
                    }
                }
                g_trackedCount.store(static_cast<uint32_t>(g_tracked.size()));
            }
            if (tidEmpty && removedTid != 0) {
                std::lock_guard<std::mutex> tsLock(g_threadStatesMutex);
                g_threadStates.erase(removedTid);
            }
        }
        return S_OK;
    } catch (...) {
        HRESULT hr = winrt::to_hresult();
        if (g_target == ProcessTarget::Explorer) {
            BridgeLog(L"ExpVTC EXCEPTION 0x%08X on name='%s'", static_cast<unsigned>(hr), element.Name ? element.Name : L"");
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnElementStateChanged(
        InstanceHandle, VisualElementState, LPCWSTR) noexcept override {
        return S_OK;
    }

    winrt::com_ptr<IXamlDiagnostics> m_XamlDiagnostics;
    winrt::com_ptr<IXamlDiagnosticsTestHooks> m_XamlDiagnosticsTestHooks;
};

static winrt::com_ptr<VisualTreeWatcher> g_visualTreeWatcher;
static SRWLOCK g_visualTreeWatcherLock = SRWLOCK_INIT;

static winrt::com_ptr<VisualTreeWatcher> ExchangeVisualTreeWatcher(winrt::com_ptr<VisualTreeWatcher> watcher) {
    AcquireSRWLockExclusive(&g_visualTreeWatcherLock);
    std::swap(g_visualTreeWatcher, watcher);
    ReleaseSRWLockExclusive(&g_visualTreeWatcherLock);
    return watcher;
}

class PanelBridgeTAP : public winrt::implements<PanelBridgeTAP, IObjectWithSite, winrt::non_agile> {
public:
    HRESULT STDMETHODCALLTYPE SetSite(IUnknown* pUnkSite) override try {
        BridgeLog(L"PanelBridgeTAP::SetSite pUnkSite=%p", pUnkSite);
        if (auto prev = ExchangeVisualTreeWatcher(nullptr)) prev->UnadviseVisualTreeChange();
        m_site.copy_from(pUnkSite);
        if (m_site) {
            FreeLibrary(GetCurrentModuleHandle());
            ExchangeVisualTreeWatcher(winrt::make_self<VisualTreeWatcher>(m_site));
        }
        return S_OK;
    } catch (...) {
        HRESULT hr = winrt::to_hresult();
        BridgeLog(L"SetSite THREW 0x%08X", static_cast<unsigned>(hr));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetSite(REFIID riid, void** ppvSite) noexcept override {
        return m_site.as(riid, ppvSite);
    }
private:
    winrt::com_ptr<IUnknown> m_site;
};

template <class T>
struct SimpleFactory : winrt::implements<SimpleFactory<T>, IClassFactory, winrt::non_agile> {
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject) override try {
        if (!pUnkOuter) {
            *ppvObject = nullptr;
            return winrt::make<T>().as(riid, ppvObject);
        }
        return CLASS_E_NOAGGREGATION;
    } catch (...) {
        return winrt::to_hresult();
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL) noexcept override { return S_OK; }
};

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdll-attribute-on-redeclaration"

extern "C" __declspec(dllexport) HRESULT STDAPICALLTYPE
DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) try {
    if (rclsid == CLSID_LiquidGlassPanelBridgeTAP) {
        *ppv = nullptr;
        return winrt::make<SimpleFactory<PanelBridgeTAP>>().as(riid, ppv);
    }
    return CLASS_E_CLASSNOTAVAILABLE;
} catch (...) {
    return winrt::to_hresult();
}

extern "C" __declspec(dllexport) HRESULT STDAPICALLTYPE DllCanUnloadNow() {
    return winrt::get_module_lock() ? S_FALSE : S_OK;
}

#pragma clang diagnostic pop

using PFN_INITIALIZE_XAML_DIAGNOSTICS_EX = decltype(&InitializeXamlDiagnosticsEx);

static HRESULT InjectTAP() noexcept {
    HMODULE module = GetCurrentModuleHandle();
    if (!module) return HRESULT_FROM_WIN32(GetLastError());

    WCHAR location[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(module, location, ARRAYSIZE(location));
    if (len == 0 || len >= ARRAYSIZE(location)) return HRESULT_FROM_WIN32(GetLastError());

    HMODULE wux = LoadLibraryExW(L"Windows.UI.Xaml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!wux) return HRESULT_FROM_WIN32(GetLastError());

    auto ixde = reinterpret_cast<PFN_INITIALIZE_XAML_DIAGNOSTICS_EX>(
        GetProcAddress(wux, "InitializeXamlDiagnosticsEx"));
    if (!ixde) return HRESULT_FROM_WIN32(GetLastError());

    HRESULT hr = E_FAIL;
    for (int i = 0; i < 10000; ++i) {
        WCHAR connName[128];
        wsprintfW(connName, L"VisualDiagConnection%d", i + 1);
        hr = ixde(connName, GetCurrentProcessId(), L"", location, CLSID_LiquidGlassPanelBridgeTAP, nullptr);
        if (hr != HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
            BridgeLog(L"ixde(%s) -> 0x%08X", connName, static_cast<unsigned>(hr));
            break;
        }
    }
    return hr;
}

static void InitializeTapOnce() {
    if (g_unloading.load()) return;
    if (g_tapInitialized.exchange(true)) return;
    HRESULT hr = InjectTAP();
    if (SUCCEEDED(hr)) {
        g_diagFlags.fetch_or(kDiagTapInjected);
        PublishCards({});
        if (g_target == ProcessTarget::StartMenu) {
            EnsureStartMenuFlyoutHooks();
        }
    } else {
        g_tapInitialized = false;
    }
}

using RegOpenKeyExW_t = decltype(&RegOpenKeyExW);
static RegOpenKeyExW_t RegOpenKeyExW_Original = nullptr;

static LSTATUS WINAPI RegOpenKeyExW_Hook(
    HKEY hKey, LPCWSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult) {
    LSTATUS res = RegOpenKeyExW_Original(hKey, lpSubKey, ulOptions, samDesired, phkResult);
    if (res == ERROR_SUCCESS || !g_reportCompositionDiagAsDisabled ||
        hKey != HKEY_LOCAL_MACHINE || !lpSubKey ||
        _wcsicmp(lpSubKey, L"Software\\Microsoft\\XAML\\Debug") != 0) {
        return res;
    }
    return RegOpenKeyExW_Original(HKEY_LOCAL_MACHINE, L"Software\\Microsoft", ulOptions, samDesired, phkResult);
}

using RegQueryValueExW_t = decltype(&RegQueryValueExW);
static RegQueryValueExW_t RegQueryValueExW_Original = nullptr;

static LSTATUS WINAPI RegQueryValueExW_Hook(
    HKEY hKey, LPCWSTR lpValueName, LPDWORD lpReserved, LPDWORD lpType, LPBYTE lpData, LPDWORD lpcbData) {
    if (g_reportCompositionDiagAsDisabled && lpValueName &&
        _wcsicmp(lpValueName, L"DisableCompositionDiag") == 0) {
        if (lpType) *lpType = REG_DWORD;
        if (lpData && lpcbData && *lpcbData >= sizeof(DWORD)) *reinterpret_cast<DWORD*>(lpData) = 1;
        if (lpcbData) *lpcbData = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    return RegQueryValueExW_Original(hKey, lpValueName, lpReserved, lpType, lpData, lpcbData);
}

using RunFromWindowThreadProc_t = void(WINAPI*)(PVOID);

static bool RunFromWindowThreadViaPostMessage(HWND hWnd, RunFromWindowThreadProc_t proc, PVOID procParam) {
    static const UINT msgId = RegisterWindowMessageW(L"Windhawk_RunFromThread_LGPB3");
    struct Param { RunFromWindowThreadProc_t proc; PVOID param; HHOOK hook; };
    DWORD tid = GetWindowThreadProcessId(hWnd, nullptr);
    if (!tid) return false;

    HHOOK hook = SetWindowsHookExW(
        WH_GETMESSAGE,
        [](int nCode, WPARAM wParam, LPARAM lParam) -> LRESULT {
            if (nCode == HC_ACTION && wParam == PM_REMOVE) {
                MSG* msg = reinterpret_cast<MSG*>(lParam);
                if (msg->message == msgId) {
                    auto* p = reinterpret_cast<Param*>(msg->lParam);
                    if (p) {
                        p->proc(p->param);
                        UnhookWindowsHookEx(p->hook);
                        delete p;
                        msg->lParam = 0;
                    }
                }
            }
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        },
        nullptr, tid);
    if (!hook) return false;

    auto* p = new Param{proc, procParam, hook};
    if (!PostMessageW(hWnd, msgId, 0, reinterpret_cast<LPARAM>(p))) {
        UnhookWindowsHookEx(hook);
        delete p;
        return false;
    }
    return true;
}

static void OnPotentialHostWindowCreated(HWND hWnd, LPCWSTR lpClassName) {
    if (!hWnd || !lpClassName) return;
    if ((reinterpret_cast<ULONG_PTR>(lpClassName) & ~static_cast<ULONG_PTR>(0xFFFF)) == 0) return;

    bool match = false;
    if (g_target == ProcessTarget::Explorer) {
        match = (_wcsicmp(lpClassName, L"Windows.UI.Composition.DesktopWindowContentBridge") == 0 ||
                 _wcsicmp(lpClassName, L"Shell_TrayWnd") == 0 ||
                 _wcsicmp(lpClassName, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
                 _wcsicmp(lpClassName, L"Shell_InputSwitchTopLevelWindow") == 0 ||
                 _wcsicmp(lpClassName, L"XamlExplorerHostIslandWindow") == 0);
    } else if (g_target == ProcessTarget::ShellHost) {
        match = (_wcsicmp(lpClassName, L"ControlCenterWindow") == 0);
    } else {
        match = (_wcsicmp(lpClassName, L"Windows.UI.Core.CoreWindow") == 0);
    }
    if (!match) return;

    RunFromWindowThreadViaPostMessage(
        hWnd,
        [](PVOID) { InitializeTapOnce(); },
        nullptr);
}

using CreateWindowExW_t = decltype(&CreateWindowExW);
static CreateWindowExW_t CreateWindowExW_Original = nullptr;

static HWND WINAPI CreateWindowExW_Hook(
    DWORD dwExStyle, LPCWSTR lpClassName, LPCWSTR lpWindowName, DWORD dwStyle,
    int X, int Y, int nWidth, int nHeight, HWND hWndParent, HMENU hMenu,
    HINSTANCE hInstance, LPVOID lpParam) {
    HWND hWnd = CreateWindowExW_Original(
        dwExStyle, lpClassName, lpWindowName, dwStyle, X, Y, nWidth, nHeight,
        hWndParent, hMenu, hInstance, lpParam);
    if (hWnd) OnPotentialHostWindowCreated(hWnd, lpClassName);
    return hWnd;
}

using CreateWindowInBand_t = HWND(WINAPI*)(
    DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID, DWORD);
static CreateWindowInBand_t CreateWindowInBand_Original = nullptr;

static HWND WINAPI CreateWindowInBand_Hook(
    DWORD dwExStyle, LPCWSTR lpClassName, LPCWSTR lpWindowName, DWORD dwStyle,
    int X, int Y, int nWidth, int nHeight, HWND hWndParent, HMENU hMenu,
    HINSTANCE hInstance, LPVOID lpParam, DWORD dwBand) {
    HWND hWnd = CreateWindowInBand_Original(
        dwExStyle, lpClassName, lpWindowName, dwStyle, X, Y, nWidth, nHeight,
        hWndParent, hMenu, hInstance, lpParam, dwBand);
    if (hWnd) OnPotentialHostWindowCreated(hWnd, lpClassName);
    return hWnd;
}

using CreateWindowInBandEx_t = HWND(WINAPI*)(
    DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID, DWORD, DWORD);
static CreateWindowInBandEx_t CreateWindowInBandEx_Original = nullptr;

static HWND WINAPI CreateWindowInBandEx_Hook(
    DWORD dwExStyle, LPCWSTR lpClassName, LPCWSTR lpWindowName, DWORD dwStyle,
    int X, int Y, int nWidth, int nHeight, HWND hWndParent, HMENU hMenu,
    HINSTANCE hInstance, LPVOID lpParam, DWORD dwBand, DWORD dwInternalFlag) {
    HWND hWnd = CreateWindowInBandEx_Original(
        dwExStyle, lpClassName, lpWindowName, dwStyle, X, Y, nWidth, nHeight,
        hWndParent, hMenu, hInstance, lpParam, dwBand, dwInternalFlag);
    if (hWnd) OnPotentialHostWindowCreated(hWnd, lpClassName);
    return hWnd;
}

static std::vector<HWND> FindExistingHostWindows() {
    std::vector<HWND> result;
    if (g_target == ProcessTarget::Explorer) {
        if (HWND tb = FindProcessWindowByClass(L"Shell_TrayWnd")) {
            HWND child = FindIslandChildOrigin(tb);
            BridgeLog(L"Explorer FindExistingHostWindows tb=%p child=%p", tb, child);
            result.push_back(child ? child : tb);
        }
        return result;
    }
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* out = reinterpret_cast<std::vector<HWND>*>(lp);
            DWORD pid = 0;
            if (!GetWindowThreadProcessId(h, &pid) || pid != GetCurrentProcessId()) return TRUE;
            wchar_t cls[64]{};
            if (!GetClassNameW(h, cls, ARRAYSIZE(cls))) return TRUE;
            if (g_target == ProcessTarget::ShellHost) {
                if (_wcsicmp(cls, L"ControlCenterWindow") == 0) out->push_back(h);
            } else {
                if (_wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0) out->push_back(h);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&result));
    return result;
}

static DWORD WINAPI HeartbeatThreadProc(LPVOID) {
    int pollTick = 0;
    while (WaitForSingleObject(g_stopEvent, 80) == WAIT_TIMEOUT) {
        bool snapMode = false;
        bool rendererAlive = IsRendererAliveAndSnap(snapMode);
        if (!rendererAlive || snapMode) {
            RestoreAllAffinities();
        }
        TouchTimestampAndPruneHidden(rendererAlive, snapMode);

        // Retry attaching TAP if mod loaded before host window finished creating XAML bridge
        if (!g_tapInitialized.load() && (++pollTick % 3 == 0)) {
            if (g_target == ProcessTarget::Explorer) {
                if (HWND tb = FindProcessWindowByClass(L"Shell_TrayWnd")) {
                    HWND child = FindIslandChildOrigin(tb);
                    if (child && child != tb) {
                        RunFromWindowThreadViaPostMessage(child, [](PVOID) { InitializeTapOnce(); }, nullptr);
                    }
                }
            } else {
                auto hwnds = FindExistingHostWindows();
                for (HWND h : hwnds) {
                    RunFromWindowThreadViaPostMessage(h, [](PVOID) { InitializeTapOnce(); }, nullptr);
                }
            }
        }
    }
    return 0;
}

static void LoadSettings() {
    g_excludeFromCapture = (Wh_GetIntSetting(L"excludePanelFromCapture") != 0);
    g_disableControlCenterExclude = (Wh_GetIntSetting(L"disableControlCenterExclude") != 0);
    g_enableDiagLog = (Wh_GetIntSetting(L"enableDiagLog") != 0);
    if (!g_excludeFromCapture.load() ||
        (g_target == ProcessTarget::ShellHost && g_disableControlCenterExclude.load())) {
        RestoreAllAffinities();
    }
}

BOOL Wh_ModInit() {
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, path, ARRAYSIZE(path))) return FALSE;
    const wchar_t* name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;

    if (_wcsicmp(name, L"explorer.exe") == 0) g_target = ProcessTarget::Explorer;
    else if (_wcsicmp(name, L"StartMenuExperienceHost.exe") == 0) g_target = ProcessTarget::StartMenu;
    else if (_wcsicmp(name, L"ShellHost.exe") == 0) g_target = ProcessTarget::ShellHost;
    else if (_wcsicmp(name, L"ShellExperienceHost.exe") == 0) g_target = ProcessTarget::ShellExperienceHost;
    else return FALSE;

    LoadSettings();
    BridgeLog(L"Wh_ModInit target=%d version=3.1.15", static_cast<int>(g_target));
    if (InitSharedMemory()) {
        NotifyRendererWake();
    }

    HMODULE kernelBase = GetModuleHandleW(L"kernelbase.dll");
    if (kernelBase) {
        void* pRegOpen = reinterpret_cast<void*>(GetProcAddress(kernelBase, "RegOpenKeyExW"));
        if (pRegOpen) {
            Wh_SetFunctionHook(pRegOpen, reinterpret_cast<void*>(RegOpenKeyExW_Hook),
                               reinterpret_cast<void**>(&RegOpenKeyExW_Original));
        }
        void* pRegQuery = reinterpret_cast<void*>(GetProcAddress(kernelBase, "RegQueryValueExW"));
        if (pRegQuery) {
            Wh_SetFunctionHook(pRegQuery, reinterpret_cast<void*>(RegQueryValueExW_Hook),
                               reinterpret_cast<void**>(&RegQueryValueExW_Original));
        }
    }

    Wh_SetFunctionHook(reinterpret_cast<void*>(CreateWindowExW),
                       reinterpret_cast<void*>(CreateWindowExW_Hook),
                       reinterpret_cast<void**>(&CreateWindowExW_Original));

    HMODULE user32 = LoadLibraryExW(L"user32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (user32) {
        void* p1 = reinterpret_cast<void*>(GetProcAddress(user32, "CreateWindowInBand"));
        if (p1) {
            Wh_SetFunctionHook(p1, reinterpret_cast<void*>(CreateWindowInBand_Hook),
                               reinterpret_cast<void**>(&CreateWindowInBand_Original));
        }
        void* p2 = reinterpret_cast<void*>(GetProcAddress(user32, "CreateWindowInBandEx"));
        if (p2) {
            Wh_SetFunctionHook(p2, reinterpret_cast<void*>(CreateWindowInBandEx_Hook),
                               reinterpret_cast<void**>(&CreateWindowInBandEx_Original));
        }
    }

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_heartbeatThread = CreateThread(nullptr, 0, HeartbeatThreadProc, nullptr, 0, nullptr);
    return TRUE;
}

void Wh_ModAfterInit() {
    auto hwnds = FindExistingHostWindows();
    for (HWND h : hwnds) {
        RunFromWindowThreadViaPostMessage(
            h,
            [](PVOID) { InitializeTapOnce(); },
            nullptr);
    }
}

void Wh_ModSettingsChanged() {
    LoadSettings();
}

void Wh_ModBeforeUninit() {
    g_unloading = true;
}

void Wh_ModUninit() {
    g_unloading = true;
    if (g_stopEvent) SetEvent(g_stopEvent);
    if (g_heartbeatThread) {
        WaitForSingleObject(g_heartbeatThread, 1000);
        CloseHandle(g_heartbeatThread);
        g_heartbeatThread = nullptr;
    }
    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }
    if (auto watcher = ExchangeVisualTreeWatcher(nullptr)) {
        watcher->UnadviseVisualTreeChange();
    }
    // Restore taskbar background visibility/fill cleanly
    RefreshTaskbarBackgroundBrushes(false);
    RestoreAllAffinities();
    CloseSharedMemory();
}
