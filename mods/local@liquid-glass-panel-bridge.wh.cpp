// ==WindhawkMod==
// @id              local@liquid-glass-panel-bridge
// @name            Liquid Glass Panel Bridge
// @description     Unified sole XAML consumer for Taskbar Dock, System Tray, Overflow Icons, Start Menu, Control Center, Notification Center, and Toast banners -> LiquidGlassPanels.exe.
// @version         3.1.3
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
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#undef GetCurrentTime
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include <winrt/Windows.UI.Xaml.h>

namespace wf = winrt::Windows::Foundation;
namespace wui = winrt::Windows::UI;
namespace wuc = winrt::Windows::UI::Core;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxc = winrt::Windows::UI::Xaml::Controls;
namespace wuxh = winrt::Windows::UI::Xaml::Hosting;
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

struct TrackedEntry {
    winrt::weak_ref<wux::FrameworkElement> weakEl;
    uint32_t kind = PANEL_NONE;
    int priority = 0;
    DWORD threadId = 0;
    bool isOuterCanvas = true;
    bool isRectShape = false;
    bool isDockRepeater = false;
    bool isTrayFrame = false;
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

static bool IsRendererAliveAndSnap(bool& outSnapMode) {
    HWND r = FindWindowW(kRendererWndClass, nullptr);
    if (!r) {
        outSnapMode = false;
        return false;
    }
    LONG_PTR ud = GetWindowLongPtrW(r, GWLP_USERDATA);
    outSnapMode = (ud & 1) != 0;
    return true;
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
    for (HWND h : g_excludedHwnds) {
        if (IsWindow(h)) {
            BOOL ok = SetWindowDisplayAffinity(h, WDA_NONE);
            if (g_target == ProcessTarget::ShellHost) {
                BridgeLog(L"WDA hwnd=%p exclude=%d ok=%d", h, 0, ok ? 1 : 0);
            }
        }
    }
    g_excludedHwnds.clear();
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
    } catch (...) {}
}

static void ApplyCornerRadius(wux::FrameworkElement const& el, double r) {
    try {
        wux::CornerRadius cr{r, r, r, r};
        if (auto b = el.try_as<wuxc::Border>()) b.CornerRadius(cr);
        else if (auto g = el.try_as<wuxc::Grid>()) g.CornerRadius(cr);
        else if (auto cp = el.try_as<wuxc::ContentPresenter>()) cp.CornerRadius(cr);
    } catch (...) {}
}

static void ApplyBorderLine(wux::FrameworkElement const& el, double thickness, wuxm::Brush const& brush) {
    try {
        wux::Thickness t{thickness, thickness, thickness, thickness};
        if (auto b = el.try_as<wuxc::Border>()) {
            b.BorderThickness(t);
            if (thickness > 0.0 && brush) b.BorderBrush(brush);
        } else if (auto g = el.try_as<wuxc::Grid>()) {
            g.BorderThickness(t);
            if (thickness > 0.0 && brush) g.BorderBrush(brush);
        } else if (auto cp = el.try_as<wuxc::ContentPresenter>()) {
            cp.BorderThickness(t);
            if (thickness > 0.0 && brush) cp.BorderBrush(brush);
        }
    } catch (...) {}
}

static void ClearShadow(wux::UIElement const& el) {
    try { el.Shadow(nullptr); } catch (...) {}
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
            return 20.0;
        default:
            return 24.0;
    }
}

static void StyleCanvasForRendererState(wux::FrameworkElement const& el, uint32_t kind, bool rendererAlive) {
    // CRITICAL: TopLevelWindowForOverflowXamlIsland is WS_EX_NOREDIRECTIONBITMAP.
    // DWM/MIT hit-testing needs alpha >= 1 (#01000000) behind tray icons so clicks do
    // not pass straight through and dismiss the flyout.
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
    } else {
        ApplyBorderBackground(el, MakeBrush(0, 0, 0, 0));
    }
    ApplyCornerRadius(el, r);
    ApplyBorderLine(el, 0.0, nullptr);
    ClearShadow(el);
}

static bool StyleAndCheckTrack(wux::FrameworkElement const& el, TrackedEntry& outEntry) {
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
        return false;
    }

    if (g_target == ProcessTarget::StartMenu) {
        if (n == L"AcrylicOverlay" || n == L"StartDropShadow" || n == L"RootGridDropShadow" ||
            n == L"LayerBorder" || n == L"AccentLayerBorder") {
            try { el.Visibility(wux::Visibility::Collapsed); } catch (...) {}
            return false;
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
        if (tn == L"Windows.UI.Xaml.Controls.Border" && HasAncestorName(el, L"Root", 1)) {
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

static float ComputeEffectiveOpacity(wux::UIElement const& el) {
    float op = 1.0f;
    try {
        wux::DependencyObject cur = el;
        for (int depth = 0; depth < 16 && cur; ++depth) {
            if (auto u = cur.try_as<wux::UIElement>()) {
                if (u.Visibility() == wux::Visibility::Collapsed) return 0.0f;
                op *= static_cast<float>(u.Opacity());
                try {
                    if (auto vis = wuxh::ElementCompositionPreview::GetElementVisual(u)) {
                        op *= vis.Opacity();
                    }
                } catch (...) {}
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
    } catch (...) {}
    return static_cast<float>(DefaultRadiusForKind(kind));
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
}

static void EvaluateAndPublish() {
    if (g_unloading.load()) return;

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

                if (el.Visibility() == wux::Visibility::Collapsed) { localRej |= 0x0100; continue; }
                auto xr = el.XamlRoot();
                if (!xr) { localRej |= 0x0400; continue; }
                double scale = xr.RasterizationScale();
                if (scale <= 0.1 || scale > 8.0) scale = 1.0;

                HWND originHwnd = nullptr;
                HWND rootHwnd = ResolveHostHwndForEntry(entry, originHwnd);
                if (!rootHwnd || !IsWindow(rootHwnd) || !IsWindowVisible(rootHwnd)) { localRej |= 0x0800; continue; }

                DWORD cloaked = 0;
                DwmGetWindowAttribute(rootHwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
                if (cloaked != 0) { localRej |= 0x1000; continue; }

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

static void EnsureRenderingHookOnCurrentThread() {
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
                    if (StyleAndCheckTrack(el, entry)) {
                        if (auto weak = TryMakeWeak(el)) {
                            entry.weakEl = weak;
                            entry.threadId = GetCurrentThreadId();
                            {
                                std::lock_guard<std::mutex> lock(g_trackedMutex);
                                g_tracked[element.Handle] = std::move(entry);
                                g_trackedCount.store(static_cast<uint32_t>(g_tracked.size()));
                            }
                            try {
                                el.SizeChanged([](wf::IInspectable const&, wux::SizeChangedEventArgs const&) {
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
                 _wcsicmp(lpClassName, L"TopLevelWindowForOverflowXamlIsland") == 0);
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

        // Retry attaching TAP in Explorer if mod loaded before Shell_TrayWnd finished creating XAML bridge
        if (g_target == ProcessTarget::Explorer && !g_tapInitialized.load() && (++pollTick % 6 == 0)) {
            if (HWND tb = FindProcessWindowByClass(L"Shell_TrayWnd")) {
                HWND child = FindIslandChildOrigin(tb);
                if (child && child != tb) {
                    RunFromWindowThreadViaPostMessage(child, [](PVOID) { InitializeTapOnce(); }, nullptr);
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
    InitSharedMemory();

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
