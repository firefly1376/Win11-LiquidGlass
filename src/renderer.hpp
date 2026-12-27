#pragma once

#include <windows.h>
#include <dwmapi.h>
#include <d3d10.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <inspectable.h>
#include <windows.graphics.capture.interop.h>
#include <roapi.h>
#include <winstring.h>

extern "C" HRESULT __stdcall CreateDirect3D11DeviceFromDXGIDevice(
    IDXGIDevice* dxgiDevice,
    IInspectable** graphicsDevice);

static constexpr GUID kIID_DxgiInterfaceAccessLocal{
    0xA9B3D012, 0x3DF2, 0x4EE3, {0xB8, 0xD1, 0x86, 0x95, 0xF4, 0x57, 0xD3, 0xC1}};
static constexpr GUID kIID_GraphicsCaptureItemLocal{
    0x79C3F95B, 0x31F7, 0x4EC2, {0xA4, 0x64, 0x63, 0x2E, 0xF5, 0xD3, 0x07, 0x60}};
static constexpr GUID kIID_GraphicsCaptureSession5Local{
    0x67C0EA62, 0x1F85, 0x5061, {0x92, 0x5A, 0x23, 0x9B, 0xE0, 0xAC, 0x09, 0xCB}};

struct IGraphicsCaptureSession5Local : ::IInspectable {
    virtual HRESULT __stdcall get_MinUpdateInterval(int64_t* value) = 0;
    virtual HRESULT __stdcall put_MinUpdateInterval(int64_t value) = 0;
};

struct IDirect3DDxgiInterfaceAccessLocal : ::IUnknown {
    virtual HRESULT __stdcall GetInterface(REFIID iid, void** p) = 0;
};

struct ICaptureItemInteropLocal : ::IUnknown {
    virtual HRESULT __stdcall CreateForWindow(HWND window, REFIID riid, void** result) = 0;
    virtual HRESULT __stdcall CreateForMonitor(HMONITOR monitor, REFIID riid, void** result) = 0;
};

#undef GetCurrentTime
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "config.hpp"
#include "panel_ipc.hpp"
#include "shader_hlsl.hpp"

namespace lgp {

#ifndef WDA_NONE
#define WDA_NONE 0x00000000
#endif
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

static constexpr UINT WM_LGP_FREEZE_SNAP = WM_APP + 200;
static constexpr UINT WM_LGP_UNFREEZE_SNAP = WM_APP + 201;
static constexpr UINT WM_LGP_WAKE = WM_APP + 202;

static inline void LogLine(bool enabled, const wchar_t* fmt, ...) {
    if (!enabled) return;
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, fmt, ap);
    va_end(ap);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t line[1200];
    swprintf_s(line, L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] %s\r\n",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);

    HANDLE hf = CreateFileW(
        GlassConfig::DefaultLogPath().c_str(),
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
        if (n > 1) {
            std::string u8(n - 1, '\0');
            WideCharToMultiByte(CP_UTF8, 0, line, -1, u8.data(), n - 1, nullptr, nullptr);
            DWORD written = 0;
            WriteFile(hf, u8.data(), static_cast<DWORD>(u8.size()), &written, nullptr);
        }
        CloseHandle(hf);
    }
    wprintf(L"%s", line);
    fflush(stdout);
}

struct CardGPU {
    float rect[4];   // left, top, right, bottom (monitor-local px)
    float params[4]; // cornerRadiusPx, opacity, kind, unused
};

struct alignas(16) GlassCB {
    float resolution[2];
    float invResolution[2];
    float viewportOrigin[2];
    float viewportSize[2];
    float dpiScale;
    float blurPx;
    float bezelPx;
    float refractionPx;
    float dispersion;
    float saturation;
    float baseTintAlpha;
    float maxTintAlpha;
    float specularStrength;
    float shadowAlpha;
    float shadowRadiusPx;
    uint32_t cardCount;
    float blurDir[2];
    float useInlineBlur;
    float tbCapTop;
    float diffRect[4];
    float invTbCapH;
    float invBlurRes[2];
    float pad2;
    CardGPU cards[8];
};

static_assert(sizeof(GlassCB) % 16 == 0, "GlassCB must be 16-byte aligned");

using GetWindowBand_t = BOOL(WINAPI*)(HWND, PDWORD);

struct SmoothedPill {
    bool valid = false;
    float l = 0, t = 0, r = 0, b = 0, rad = 0;
    uint64_t lastMs = 0;
    uint64_t hostHwnd = 0;
};

struct SwapClearState {
    int fullClearsLeft = 3;
    bool hasSessionRect = false;
    RECT sessionRect{0, 0, 0, 0};

    void Reset() {
        fullClearsLeft = 3;
        hasSessionRect = false;
        sessionRect = RECT{0, 0, 0, 0};
    }

    void Expand(const RECT& r) {
        if (r.right <= r.left || r.bottom <= r.top) return;
        if (!hasSessionRect) {
            sessionRect = r;
            hasSessionRect = true;
        } else {
            sessionRect.left = (std::min)(sessionRect.left, r.left);
            sessionRect.top = (std::min)(sessionRect.top, r.top);
            sessionRect.right = (std::max)(sessionRect.right, r.right);
            sessionRect.bottom = (std::max)(sessionRect.bottom, r.bottom);
        }
    }
};

class LiquidGlassRenderer {
public:
    ~LiquidGlassRenderer() {
        Shutdown();
    }

    static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCHITTEST) {
            return HTTRANSPARENT;
        }
        if (msg == WM_MOUSEACTIVATE) {
            return MA_NOACTIVATE;
        }
        if (msg == WM_LGP_WAKE) {
            if (wp != 0 && s_instance_) {
                std::lock_guard<std::mutex> lock(s_instance_->wakePidMutex_);
                uint32_t pid = static_cast<uint32_t>(wp);
                if (s_instance_->wakePids_.size() < 32) {
                    s_instance_->wakePids_.push_back(pid);
                }
            }
            return 0;
        }
        auto* self = s_instance_;
        if (self) {
            if (msg == WM_LGP_FREEZE_SNAP) {
                self->EnterSnapshotMode();
                return 1;
            }
            if (msg == WM_LGP_UNFREEZE_SNAP) {
                self->ExitSnapshotMode();
                return 1;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void EnterSnapshotMode() {
        if (!overlayHwnd_) return;
        captureFrozen_.store(true);
        snapStartMs_ = GetTickCount64();
        SetWindowLongPtrW(overlayHwnd_, GWLP_USERDATA, 1);
        SetWindowDisplayAffinity(overlayHwnd_, WDA_NONE);
        if (tbHwnd_) SetWindowDisplayAffinity(tbHwnd_, WDA_NONE);
        LogLine(logEnabled_, L"Snapshot mode ENTERED (capture frozen, overlays & hosts WDA_NONE)");
    }

    void ExitSnapshotMode() {
        if (!overlayHwnd_) return;
        SetWindowDisplayAffinity(overlayHwnd_, WDA_EXCLUDEFROMCAPTURE);
        ChangeWindowMessageFilterEx(overlayHwnd_, WM_LGP_WAKE, MSGFLT_ALLOW, nullptr);
        if (tbHwnd_) SetWindowDisplayAffinity(tbHwnd_, WDA_EXCLUDEFROMCAPTURE);
        SetWindowLongPtrW(overlayHwnd_, GWLP_USERDATA, 0);
        captureFrozen_.store(false);
        snapStartMs_ = 0;
        needCaptureResync_.store(true);
        LogLine(logEnabled_, L"Snapshot mode EXITED (WDA_EXCLUDEFROMCAPTURE restored, resync queued)");
    }

    void ConsumeResyncIfNeeded() {
        if (!needCaptureResync_.exchange(false)) return;
        HMONITOR hMon = activeMonitor_;
        if (hMon && capturing_) {
            LogLine(logEnabled_, L"Resyncing WGC accumulation buffer after snapshot mode");
            StopCapture();
            EnsureCaptureStarted(hMon);
        }
    }

    void UpdateConfig(const GlassConfig& cfg) {
        std::lock_guard<std::mutex> lock(d3dMutex_);
        cachedCfg_ = cfg;
    }

    void TickSnapshotSafety() {
        if (captureFrozen_.load() && snapStartMs_ != 0 && (GetTickCount64() - snapStartMs_) > 2500) {
            LogLine(logEnabled_, L"Snapshot mode auto-timeout (2.5s), restoring normal capture");
            ExitSnapshotMode();
        }
    }

    bool Init(HINSTANCE hInstance, const GlassConfig& cfg) {
        s_instance_ = this;
        logEnabled_ = cfg.logDiagnostics;
        cachedCfg_ = cfg;
        pGetWindowBand_ = reinterpret_cast<GetWindowBand_t>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetWindowBand"));

        // Register popup overlay & taskbar overlay classes
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = OverlayWndProc;
        wc.hInstance = hInstance;
        wc.lpszClassName = kRendererWndClass;
        RegisterClassExW(&wc);

        WNDCLASSEXW tbc{};
        tbc.cbSize = sizeof(tbc);
        tbc.lpfnWndProc = OverlayWndProc;
        tbc.hInstance = hInstance;
        tbc.lpszClassName = kTaskbarWndClass;
        RegisterClassExW(&tbc);

        HMONITOR hMon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        if (!UpdateMonitorMetrics(hMon)) {
            LogLine(logEnabled_, L"ERROR: UpdateMonitorMetrics failed");
            return false;
        }

        // CRITICAL: WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP + HTTRANSPARENT
        // ensures clicks ALWAYS pass straight through to underlying windows/icons (Fixes Issues #5 & #6!)
        constexpr DWORD kOverlayExStyle =
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
            WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP;

        overlayHwnd_ = CreateWindowExW(
            kOverlayExStyle, kRendererWndClass, L"LiquidGlassPanelsOverlay",
            WS_POPUP, monRect_.left, monRect_.top, monW_, popupH_,
            nullptr, nullptr, hInstance, nullptr);
        if (!overlayHwnd_) {
            LogLine(logEnabled_, L"ERROR: CreateWindowExW(overlay) failed: %lu", GetLastError());
            return false;
        }
        SetWindowDisplayAffinity(overlayHwnd_, WDA_EXCLUDEFROMCAPTURE);
        ChangeWindowMessageFilterEx(overlayHwnd_, WM_LGP_WAKE, MSGFLT_ALLOW, nullptr);

        tbHwnd_ = CreateWindowExW(
            kOverlayExStyle, kTaskbarWndClass, L"LiquidGlassTaskbarOverlay",
            WS_POPUP, monRect_.left, tbTop_, monW_, tbH_,
            nullptr, nullptr, hInstance, nullptr);
        if (!tbHwnd_) {
            LogLine(logEnabled_, L"ERROR: CreateWindowExW(taskbar) failed: %lu", GetLastError());
            return false;
        }
        SetWindowDisplayAffinity(tbHwnd_, WDA_EXCLUDEFROMCAPTURE);

        LogLine(logEnabled_, L"Overlays created (popup=%p %dx%d, taskbar=%p %dx%d @ y=%d) with WS_EX_LAYERED|TRANSPARENT|WDA_EXCLUDEFROMCAPTURE",
                overlayHwnd_, monW_, popupH_, tbHwnd_, monW_, tbH_, tbTop_);

        frameEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        if (!InitD3D11()) return false;
        if (!CompileShaders()) return false;
        if (!InitCompositionAndSwapChains()) return false;

        try {
            auto accessOp = winrt::Windows::Graphics::Capture::GraphicsCaptureAccess::RequestAccessAsync(
                winrt::Windows::Graphics::Capture::GraphicsCaptureAccessKind::Borderless);
            auto status = accessOp.get();
            LogLine(logEnabled_, L"GraphicsCaptureAccess::RequestAccessAsync(Borderless) -> %d", static_cast<int>(status));
        } catch (const winrt::hresult_error& e) {
            LogLine(logEnabled_, L"WARN: Borderless access request threw 0x%08X: %s",
                    static_cast<uint32_t>(e.code()), e.message().c_str());
        } catch (...) {}

        LogLine(logEnabled_, L"Renderer v3 initialized: %dx%d @ dpiScale=%.2f", monW_, monH_, dpiScale_);
        return true;
    }

    void Shutdown() {
        StopCapture();
        {
            std::lock_guard<std::mutex> lock(d3dMutex_);
            ReleaseTargetsLocked();
            dcompVisualPopup_ = nullptr;
            dcompTargetPopup_ = nullptr;
            swapChainPopup_ = nullptr;
            dcompVisualTb_ = nullptr;
            dcompTargetTb_ = nullptr;
            swapChainTb_ = nullptr;
            dcompDevice_ = nullptr;
            cb_ = nullptr;
            sampler_ = nullptr;
            blendNone_ = nullptr;
            rsScissor_ = nullptr;
            vs_ = nullptr;
            psBlur_ = nullptr;
            psComposite_ = nullptr;
            psDiff_ = nullptr;
            winrtD3DDevice_ = nullptr;
            d3dCtx1_ = nullptr;
            d3dCtx_ = nullptr;
            d3dDevice_ = nullptr;
        }
        if (frameEvent_) { CloseHandle(frameEvent_); frameEvent_ = nullptr; }
        if (overlayHwnd_) { DestroyWindow(overlayHwnd_); overlayHwnd_ = nullptr; }
        if (tbHwnd_) { DestroyWindow(tbHwnd_); tbHwnd_ = nullptr; }
    }

    HWND OverlayHwnd() const { return overlayHwnd_; }
    HWND TaskbarHwnd() const { return tbHwnd_; }
    HANDLE FrameEvent() const { return frameEvent_; }
    std::vector<uint32_t> ConsumeWakePids() {
        std::vector<uint32_t> out;
        std::lock_guard<std::mutex> lock(wakePidMutex_);
        out.swap(wakePids_);
        return out;
    }
    void InvalidateBlur() {
        std::lock_guard<std::mutex> lock(d3dMutex_);
        blurDirtyPopup_ = true;
        blurredRegionPopup_ = RECT{0, 0, 0, 0};
        blurDirtyTb_ = true;
        blurredRegionTb_ = RECT{0, 0, 0, 0};
    }
    bool IsCapturing() const { return capturing_; }
    bool IsTaskbarShown() const { return tbShown_.load(); }
    bool IsPopupUiAnimating() const { return popupUiAnimating_.load(); }
    bool BorderlessConfirmed() const { return borderlessOk_; }
    bool HasFrame() const { return hasFrame_.load(); }
    uint64_t FrameSeq() const { return frameSeq_.load(); }
    bool IsIdleDiffInFlight() const { return idleDiffInFlight_.load(); }
    bool IsPopupIdleDiffInFlight() const { return popupIdleDiffInFlight_.load(); }

    void LogPeriodicPerf(uint64_t nowMs) {
        if (!logEnabled_) return;
        if (perfStartMs_ == 0) {
            perfStartMs_ = nowMs;
            perfNextLogMs_ = nowMs + 5000;
            return;
        }
        if (nowMs < perfNextLogMs_) return;
        perfNextLogMs_ = nowMs + 30000;
        uint64_t wgcCount = wgcArrivedCount_.exchange(0);
        uint64_t tbRend = tbRenderedCount_.exchange(0);
        uint64_t tbSkipDirty = tbSkippedDirtyCount_.exchange(0);
        uint64_t tbSkipIdle = tbSkippedIdleCount_.exchange(0);
        uint64_t popRend = popupRenderedCount_.exchange(0);
        uint64_t popSkipIdle = popupSkippedIdleCount_.exchange(0);
        uint64_t presBusy = perfPresentBusy_.exchange(0);
        if (wgcCount == 0 && tbRend == 0 && tbSkipDirty == 0 && tbSkipIdle == 0 && popRend == 0 && popSkipIdle == 0) return;

        double avgCapAge = 0.0;
        double avgRenderCpu = 0.0;
        bool active = false;
        int dirtyMode = -1;
        bool inlineBlur = true;
        {
            std::lock_guard<std::mutex> lock(d3dMutex_);
            avgCapAge = (perfCapAgeSamples_ > 0) ? (perfCapAgeSumMs_ / perfCapAgeSamples_) : 0.0;
            avgRenderCpu = (perfRenderSamples_ > 0) ? (perfRenderCpuSumMs_ / perfRenderSamples_) : 0.0;
            active = (nowMs < tbActiveUntilMs_) || (nowMs < popupActiveUntilMs_);
            dirtyMode = configuredDirtyMode_;
            inlineBlur = lastInlineBlurUsed_;
            perfCapAgeSumMs_ = 0.0;
            perfCapAgeSamples_ = 0;
            perfRenderCpuSumMs_ = 0.0;
            perfRenderSamples_ = 0;
        }
        LogLine(logEnabled_,
                L"Perf: wgcFrames=%llu tbRendered=%llu tbSkippedDirty=%llu tbSkippedIdle=%llu popupRendered=%llu popupSkippedIdle=%llu presentBusy=%llu avgCaptureAgeMs=%.2f avgRenderCpuMs=%.2f dirtyMode=%d inlineBlur=%d active=%d",
                static_cast<unsigned long long>(wgcCount),
                static_cast<unsigned long long>(tbRend),
                static_cast<unsigned long long>(tbSkipDirty),
                static_cast<unsigned long long>(tbSkipIdle),
                static_cast<unsigned long long>(popRend),
                static_cast<unsigned long long>(popSkipIdle),
                static_cast<unsigned long long>(presBusy),
                avgCapAge, avgRenderCpu,
                dirtyMode,
                inlineBlur ? 1 : 0,
                active ? 1 : 0);
    }

    bool VerifyTaskbarZOrderRecovery() {
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (!tray || !IsWindowVisible(tray) ||
            ((GetWindowLongPtrW(tray, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0)) {
            LogLine(true, L"Taskbar Z-order recovery verification: SKIP (tray unavailable or not topmost)");
            return true;
        }
        HWND insertAfter = ResolveTaskbarInsertAfter(tray);
        if (!insertAfter) {
            LogLine(true, L"Taskbar Z-order recovery verification: SKIP (no insertAfter)");
            return true;
        }

        auto demote = [&]() -> bool {
            SetWindowPos(tbHwnd_, HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            SetWindowPos(tbHwnd_, HWND_BOTTOM, monRect_.left, tbTop_, monW_, tbH_,
                         SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
            Sleep(10);
            return (GetWindowLongPtrW(tbHwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0;
        };

        auto checkRestored = [&]() -> bool {
            bool isTop = (GetWindowLongPtrW(tbHwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
            bool behindOk = (insertAfter == HWND_TOPMOST) || IsProperlyBehind(tbHwnd_, tray, overlayHwnd_);
            return isTop && behindOk;
        };

        // Phase 1: re-promotion on initial show
        bool demoted1 = demote();
        bool tbShownLocal = false;
        lastTbInsertAfter_ = nullptr;
        EnsureOverlayPos(tbHwnd_, insertAfter, monRect_.left, tbTop_, monW_, tbH_, tbShownLocal, lastTbInsertAfter_);
        tbShown_.store(tbShownLocal);
        bool phase1Ok = demoted1 && checkRestored();

        // Phase 2: stationary drift self-healing (tbShown_ == true, lastTbInsertAfter_ == insertAfter)
        bool demoted2 = demote();
        EnsureTaskbarZOrder(tray);
        bool phase2Ok = demoted2 && checkRestored();

        HideTaskbarOverlay();
        bool ok = phase1Ok && phase2Ok;
        LogLine(true, L"Taskbar Z-order recovery verification: %s (demoted1=%d phase1=%d demoted2=%d phase2=%d)",
                ok ? L"PASS" : L"FAIL", demoted1 ? 1 : 0, phase1Ok ? 1 : 0, demoted2 ? 1 : 0, phase2Ok ? 1 : 0);
        return ok;
    }

    void EnsureTaskbarZOrder(HWND trayHwnd) {
        if (!tbShown_.load() || !tbHwnd_) return;
        HWND insertAfter = ResolveTaskbarInsertAfter(trayHwnd);
        if (!insertAfter) return;
        bool tbShownLocal = tbShown_.load();
        bool zUpdated = EnsureOverlayPos(tbHwnd_, insertAfter, monRect_.left, tbTop_, monW_, tbH_, tbShownLocal, lastTbInsertAfter_);
        tbShown_.store(tbShownLocal);
        if (zUpdated) {
            uint64_t nowMs = GetTickCount64();
            if (nowMs - lastTbZLogMs_ >= 1000) {
                lastTbZLogMs_ = nowMs;
                int targetTop = (insertAfter == HWND_TOPMOST)
                    ? 1
                    : ((GetWindowLongPtrW(insertAfter, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0 ? 1 : 0);
                int selfTop = (GetWindowLongPtrW(tbHwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0 ? 1 : 0;
                LogLine(logEnabled_, L"Taskbar Z-order synced: tray=0x%p targetTop=%d selfTop=%d prevOfTb=0x%p",
                        trayHwnd, targetTop, selfTop, GetWindow(tbHwnd_, GW_HWNDPREV));
            }
        }
    }

    bool VerifyClickThrough() {
        // Programmatic hit-test verification WITHOUT moving user cursor
        SetWindowPos(overlayHwnd_, HWND_TOPMOST, monRect_.left, monRect_.top, monW_, popupH_,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetWindowPos(tbHwnd_, HWND_TOPMOST, monRect_.left, tbTop_, monW_, tbH_,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        Sleep(40);
        POINT pts[] = {
            { monRect_.left + monW_ / 2, monRect_.top + popupH_ / 2 },
            { monRect_.left + monW_ - 300, monRect_.top + popupH_ - 200 },
            { monRect_.left + monW_ / 2, monRect_.bottom - 20 }
        };
        bool ok = true;
        for (const auto& pt : pts) {
            HWND hit = WindowFromPoint(pt);
            if (hit == overlayHwnd_ || hit == tbHwnd_) {
                LogLine(true, L"FAIL: WindowFromPoint(%ld,%ld) returned our overlay %p!", pt.x, pt.y, hit);
                ok = false;
            }
        }
        HidePopupOverlay();
        HideTaskbarOverlay();
        LogLine(true, L"Click-through verification: %s", ok ? L"PASS" : L"FAIL");
        return ok;
    }

    bool EnsureCaptureStarted(HMONITOR hMon) {
        if (capturing_ && activeMonitor_ == hMon) {
            if (popupH_ == monH_) {
                int oldPopupH = popupH_, oldTbH = tbH_;
                UpdateMonitorMetrics(hMon);
                if (popupH_ != oldPopupH || tbH_ != oldTbH) {
                    std::lock_guard<std::mutex> lock(d3dMutex_);
                    ResizeSwapChainsAndTargetsLocked();
                    lastPopupInsertAfter_ = nullptr;
                    lastTbInsertAfter_ = nullptr;
                }
            }
            return true;
        }
        StopCapture();
        if (!UpdateMonitorMetrics(hMon)) return false;
        {
            std::lock_guard<std::mutex> lock(d3dMutex_);
            if (!ResizeSwapChainsAndTargetsLocked()) return false;
            accumInitialized_ = false;
            frame0Logged_ = false;
            frame0Full_ = false;
            hasLastTbSnap_ = false;
            idleSnapFresh_ = false;
            tbActiveUntilMs_ = 0;
            activeDiffPending_ = false;
            lastActiveDiffCheckMs_ = 0;
        }
        idleDiffInFlight_.store(false);
        stoppingCapture_.store(false);

        try {
            winrt::com_ptr<ICaptureItemInteropLocal> interop;
            HSTRING classId = nullptr;
            const wchar_t* name = L"Windows.Graphics.Capture.GraphicsCaptureItem";
            HSTRING_HEADER hdr{};
            winrt::check_hresult(WindowsCreateStringReference(name, static_cast<UINT32>(wcslen(name)), &hdr, &classId));
            winrt::check_hresult(RoGetActivationFactory(classId, __uuidof(IGraphicsCaptureItemInterop), interop.put_void()));
            winrt::Windows::Graphics::Capture::GraphicsCaptureItem item{nullptr};
            winrt::check_hresult(interop->CreateForMonitor(hMon, kIID_GraphicsCaptureItemLocal, winrt::put_abi(item)));
            if (!item) return false;

            captureItem_ = item;
            auto sz = item.Size();
            framePool_ = winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
                winrtD3DDevice_,
                winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                4, sz);

            frameArrivedToken_ = framePool_.FrameArrived(
                [this](auto const& pool, auto const&) {
                    HandleFrameArrived(pool);
                });

            captureSession_ = framePool_.CreateCaptureSession(captureItem_);
            captureSession_.IsCursorCaptureEnabled(false);

            borderlessOk_ = false;
            try {
                captureSession_.IsBorderRequired(false);
                borderlessOk_ = true;
                LogLine(logEnabled_, L"WGC IsBorderRequired(false) succeeded!");
            } catch (const winrt::hresult_error& e) {
                LogLine(logEnabled_, L"ERROR: IsBorderRequired(false) failed 0x%08X", static_cast<uint32_t>(e.code()));
                borderlessOk_ = false;
            }

            configuredDirtyMode_ = -1;
            try {
                if (winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
                        L"Windows.Graphics.Capture.GraphicsCaptureSession", L"DirtyRegionMode")) {
                    auto wantMode = forceReportOnly_
                        ? winrt::Windows::Graphics::Capture::GraphicsCaptureDirtyRegionMode::ReportOnly
                        : winrt::Windows::Graphics::Capture::GraphicsCaptureDirtyRegionMode::ReportAndRender;
                    try {
                        captureSession_.DirtyRegionMode(wantMode);
                        configuredDirtyMode_ = static_cast<int>(captureSession_.DirtyRegionMode());
                        LogLine(logEnabled_, L"WGC DirtyRegionMode requested=%d readback=%d",
                                static_cast<int>(wantMode), configuredDirtyMode_);
                    } catch (const winrt::hresult_error& e) {
                        LogLine(logEnabled_, L"WARN: WGC DirtyRegionMode(%d) failed 0x%08X, falling back to ReportOnly",
                                static_cast<int>(wantMode), static_cast<uint32_t>(e.code()));
                        if (!forceReportOnly_) {
                            captureSession_.DirtyRegionMode(
                                winrt::Windows::Graphics::Capture::GraphicsCaptureDirtyRegionMode::ReportOnly);
                            configuredDirtyMode_ = static_cast<int>(captureSession_.DirtyRegionMode());
                            LogLine(logEnabled_, L"WGC DirtyRegionMode fallback readback=%d", configuredDirtyMode_);
                        }
                    }
                } else {
                    LogLine(logEnabled_, L"WGC DirtyRegionMode property unavailable");
                }
            } catch (...) {
                LogLine(logEnabled_, L"WARN: WGC DirtyRegionMode query threw exception");
            }

            // Unlock native high-refresh (up to 240Hz) capture on Win11 24H2/26H2 (avoid 0 which may clamp to 60Hz)
            try {
                winrt::com_ptr<IGraphicsCaptureSession5Local> sess5;
                HRESULT qiHr = reinterpret_cast<::IUnknown*>(winrt::get_abi(captureSession_))
                                   ->QueryInterface(kIID_GraphicsCaptureSession5Local, sess5.put_void());
                if (SUCCEEDED(qiHr) && sess5) {
                    HRESULT putHr = sess5->put_MinUpdateInterval(10000); // 1 ms in 100ns ticks
                    int64_t readBack = -1;
                    sess5->get_MinUpdateInterval(&readBack);
                    LogLine(logEnabled_, L"WGC MinUpdateInterval(1ms) hr=0x%08X readback=%lld ticks",
                            static_cast<uint32_t>(putHr), static_cast<long long>(readBack));
                } else {
                    LogLine(logEnabled_, L"WGC IGraphicsCaptureSession5 unavailable (qiHr=0x%08X)",
                            static_cast<uint32_t>(qiHr));
                }
            } catch (...) {
                LogLine(logEnabled_, L"WARN: WGC MinUpdateInterval threw exception");
            }

            captureSession_.StartCapture();
            capturing_ = true;
            activeMonitor_ = hMon;
            LogLine(logEnabled_, L"Warm WGC capture started for monitor %p (%dx%d, pool=4, dirtyMode=%d)",
                    hMon, sz.Width, sz.Height, configuredDirtyMode_);
            return true;
        } catch (const winrt::hresult_error& e) {
            LogLine(logEnabled_, L"ERROR: StartCapture failed 0x%08X", static_cast<uint32_t>(e.code()));
            StopCapture();
            return false;
        }
    }

    void StopCapture() {
        stoppingCapture_.store(true);
        if (capturing_ || captureSession_ || framePool_) {
            try {
                if (framePool_ && frameArrivedToken_.value != 0) {
                    framePool_.FrameArrived(frameArrivedToken_);
                    frameArrivedToken_.value = 0;
                }
                if (captureSession_) { captureSession_.Close(); captureSession_ = nullptr; }
                if (framePool_) { framePool_.Close(); framePool_ = nullptr; }
                captureItem_ = nullptr;
            } catch (...) {}
            capturing_ = false;
            LogLine(logEnabled_, L"WGC capture stopped (idle)");
        }
        DWORD waitStart = GetTickCount();
        while (callbacksInFlight_.load() > 0 && (GetTickCount() - waitStart) < 500) {
            Sleep(1);
        }
        {
            std::lock_guard<std::mutex> lock(d3dMutex_);
            accumInitialized_ = false;
            hasLastTbSnap_ = false;
            idleSnapFresh_ = false;
            tbActiveUntilMs_ = 0;
            activeDiffPending_ = false;
            lastActiveDiffCheckMs_ = 0;
        }
        hasFrame_.store(false);
        idleDiffInFlight_.store(false);
        HidePopupOverlay();
        HideTaskbarOverlay();
    }

    void HidePopupOverlay() {
        if (popupShown_.load() && overlayHwnd_) {
            ShowWindow(overlayHwnd_, SW_HIDE);
            popupShown_.store(false);
            lastPopupInsertAfter_ = nullptr;
            popupIdleDiffInFlight_.store(false);
            popupUiAnimating_.store(false);
            std::lock_guard<std::mutex> lock(d3dMutex_);
            // Flush a fully transparent frame so DWM never flashes a stale panel when reopened
            if (d3dCtx_ && popupBackRtv_ && swapChainPopup_) {
                const float clearCol[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                ID3D11RenderTargetView* rtv = popupBackRtv_.get();
                d3dCtx_->OMSetRenderTargets(1, &rtv, nullptr);
                d3dCtx_->RSSetState(nullptr);
                d3dCtx_->ClearRenderTargetView(rtv, clearCol);
                swapChainPopup_->Present(0, 0);
                d3dCtx_->Flush();
            }
            hasPopupDirtyBounds_ = false;
            cachedPopupDirtyBounds_ = RECT{0, 0, 0, 0};
            lastPopupOutCards_.clear();
            hasLastPopupSnap_ = false;
            popupIdleSnapFresh_ = false;
            popupActiveDiffPending_ = false;
            popupActiveUntilMs_ = 0;
            popupAnimUntilMs_ = 0;
            lastPopupActiveDiffCheckMs_ = 0;
            lastPopupRenderMs_ = 0;
            popupClearState_.Reset();
        }
    }

    void HideTaskbarOverlay() {
        if (tbShown_.load() && tbHwnd_) {
            ShowWindow(tbHwnd_, SW_HIDE);
            tbShown_.store(false);
            tbUiAnimating_.store(false);
            lastTbInsertAfter_ = nullptr;
            dockSmooth_.valid = false;
            traySmooth_.valid = false;
            std::lock_guard<std::mutex> lock(d3dMutex_);
            // Flush a fully transparent frame so returning from fullscreen never flashes stale glass
            if (d3dCtx_ && tbBackRtv_ && swapChainTb_) {
                const float clearCol[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                ID3D11RenderTargetView* rtv = tbBackRtv_.get();
                d3dCtx_->OMSetRenderTargets(1, &rtv, nullptr);
                d3dCtx_->RSSetState(nullptr);
                d3dCtx_->ClearRenderTargetView(rtv, clearCol);
                swapChainTb_->Present(0, 0);
                d3dCtx_->Flush();
            }
            cachedTbCards_.clear();
            tbClearState_.Reset();
        }
    }

    static bool IsShellOverlayProcess(HWND h, LONG_PTR ex) {
        DWORD pid = 0;
        if (!GetWindowThreadProcessId(h, &pid) || pid == 0) return false;
        HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!proc) return false;
        wchar_t path[MAX_PATH]{};
        DWORD len = ARRAYSIZE(path);
        bool ok = QueryFullProcessImageNameW(proc, 0, path, &len) != FALSE;
        CloseHandle(proc);
        if (!ok || len == 0) return false;
        const wchar_t* name = wcsrchr(path, L'\\');
        name = name ? (name + 1) : path;
        if (_wcsicmp(name, L"ShellHost.exe") == 0 ||
            _wcsicmp(name, L"StartMenuExperienceHost.exe") == 0 ||
            _wcsicmp(name, L"ShellExperienceHost.exe") == 0 ||
            _wcsicmp(name, L"SearchHost.exe") == 0 ||
            _wcsicmp(name, L"SearchApp.exe") == 0 ||
            _wcsicmp(name, L"TextInputHost.exe") == 0) {
            return true;
        }
        if (_wcsicmp(name, L"explorer.exe") == 0 && (ex & WS_EX_NOREDIRECTIONBITMAP) != 0) {
            return true;
        }
        return false;
    }

    bool IsTaskbarOccludedOrHidden(HWND trayHwnd, std::wstring* outBlockerCls = nullptr) const {
        if (!trayHwnd || !IsWindow(trayHwnd) || !IsWindowVisible(trayHwnd)) {
            if (outBlockerCls) *outBlockerCls = L"<tray-hidden>";
            return true;
        }
        DWORD tbCloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(trayHwnd, DWMWA_CLOAKED, &tbCloaked, sizeof(tbCloaked))) && tbCloaked != 0) {
            if (outBlockerCls) *outBlockerCls = L"<tray-cloaked>";
            return true;
        }
        RECT trayRect{};
        if (!GetWindowRect(trayHwnd, &trayRect)) {
            if (outBlockerCls) *outBlockerCls = L"<tray-norect>";
            return true;
        }
        HMONITOR hMon = MonitorFromWindow(trayHwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(hMon, &mi)) return false;
        const RECT& mr = mi.rcMonitor;

        LONG visL = (std::max)(trayRect.left, mr.left);
        LONG visT = (std::max)(trayRect.top, mr.top);
        LONG visR = (std::min)(trayRect.right, mr.right);
        LONG visB = (std::min)(trayRect.bottom, mr.bottom);
        if ((visR - visL) < 64 || (visB - visT) < 16) {
            if (outBlockerCls) *outBlockerCls = L"<auto-hide>";
            return true; // Auto-hidden or off-screen taskbar
        }
        LONG monH = mr.bottom - mr.top;

        HWND cur = GetWindow(trayHwnd, GW_HWNDPREV);
        for (int i = 0; i < 256 && cur; ++i, cur = GetWindow(cur, GW_HWNDPREV)) {
            if (cur == tbHwnd_ || cur == overlayHwnd_) continue;
            if (!IsWindowVisible(cur) || IsIconic(cur)) continue;
            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(cur, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
                continue;
            }
            LONG_PTR ex = GetWindowLongPtrW(cur, GWL_EXSTYLE);
            if ((ex & WS_EX_LAYERED) && (ex & WS_EX_TRANSPARENT)) {
                continue; // Click-through OSD/overlay
            }
            if (ex & WS_EX_LAYERED) {
                COLORREF crKey = 0;
                BYTE alpha = 255;
                DWORD lwaFlags = 0;
                if (GetLayeredWindowAttributes(cur, &crKey, &alpha, &lwaFlags) &&
                    (lwaFlags & LWA_ALPHA) && alpha == 0) {
                    continue;
                }
            }
            wchar_t cls[128]{};
            if (GetClassNameW(cur, cls, ARRAYSIZE(cls))) {
                if (_wcsicmp(cls, L"Progman") == 0 ||
                    _wcsicmp(cls, L"WorkerW") == 0 ||
                    _wcsicmp(cls, L"Shell_TrayWnd") == 0 ||
                    _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
                    _wcsicmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
                    _wcsicmp(cls, L"ShellUXFrameWindowClass") == 0 ||
                    _wcsicmp(cls, L"Shell_InputSwitchTopLevelWindow") == 0 ||
                    _wcsicmp(cls, L"Shell_InputSwitchDismissOverlay") == 0 ||
                    _wcsicmp(cls, L"XamlExplorerHostIslandWindow") == 0 ||
                    _wcsicmp(cls, L"Xaml_WindowedPopupClass") == 0 ||
                    _wcsicmp(cls, L"EdgeUiInputTopWndClass") == 0 ||
                    _wcsicmp(cls, L"EdgeUiInputWndClass") == 0 ||
                    _wcsicmp(cls, L"tooltips_class32") == 0 ||
                    _wcsicmp(cls, L"IME") == 0 ||
                    _wcsicmp(cls, L"MSCTFIME UI") == 0 ||
                    _wcsicmp(cls, kRendererWndClass) == 0 ||
                    _wcsicmp(cls, kTaskbarWndClass) == 0 ||
                    _wcsicmp(cls, L"LiquidGlassPanelsTrayWnd") == 0) {
                    continue;
                }
            }
            RECT wr{};
            if (FAILED(DwmGetWindowAttribute(cur, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
                if (!GetWindowRect(cur, &wr)) continue;
            }
            if (wr.left <= visL + 12 && wr.right >= visR - 12 &&
                wr.top <= visT + 6 && wr.bottom >= visB - 6 &&
                (wr.bottom - wr.top) >= (monH / 2)) {
                if (IsShellOverlayProcess(cur, ex)) continue;
                if (outBlockerCls) *outBlockerCls = cls;
                return true;
            }
        }
        return false;
    }

    void CommitIfNeeded() {
        if (dcompDirty_ && dcompDevice_) {
            dcompDevice_->Commit();
            dcompDirty_ = false;
        }
    }

    bool WaitForFirstFrame(DWORD timeoutMs) {
        DWORD start = GetTickCount();
        while (!hasFrame_.load() && (GetTickCount() - start) < timeoutMs) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(10);
        }
        return hasFrame_.load();
    }

    bool RunSelfTestBench(const GlassConfig& cfg) {
        DWORD waitStartInit = GetTickCount();
        while (!hasFrame_.load() && (GetTickCount() - waitStartInit) < 200) {
            Sleep(5);
        }

        PanelCard tbCard{};
        tbCard.left = 809;
        tbCard.top = 1533;
        tbCard.right = 1751;
        tbCard.bottom = 1597;
        tbCard.cornerRadiusPx = 32.0f;
        tbCard.opacity = 1.0f;
        tbCard.kind = PANEL_TASKBAR_DOCK;
        tbCard.flags = 1u;
        std::vector<PanelCard> tbList{tbCard};

        auto waitOcc = [&](int slot) -> uint64_t {
            UINT64 val = 0;
            d3dCtx_->Flush();
            DWORD st = GetTickCount();
            while (d3dCtx_->GetData(diffQueries_[slot].get(), &val, sizeof(val), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE &&
                   (GetTickCount() - st) < 1000) {
                Sleep(1);
            }
            return static_cast<uint64_t>(val);
        };

        bool nonBlackOk = false;
        uint64_t nonBlack = 0;
        double cpuAvgMs = 0.0;
        double gpuAvgMs = -1.0;
        uint64_t diffSame = 0;
        uint64_t diffChanged = 0;
        int dirtyMode = -1;
        bool frame0Full = false;

        {
            std::lock_guard<std::mutex> lock(d3dMutex_);
            if (!accumInitialized_ || !accumCaptureSrv_ || !accumCaptureTex_) {
                LogLine(true, L"SELF-TEST PERF: no initialized accumulation frame");
                return false;
            }
            dirtyMode = configuredDirtyMode_;
            frame0Full = frame0Full_;
            double capAgeMs = (activeFrameTime100ns_ > 0)
                ? static_cast<double>(NowQpc100ns() - activeFrameTime100ns_) / 10000.0
                : -1.0;
            LogLine(true, L"SELF-TEST WGC: captureAgeMs=%.2f dirtyMode=%d", capAgeMs, dirtyMode);

            // Cache test card so FrameArrived dirty checks use taskbar bounds
            cachedTbCards_ = tbList;
            cachedCfg_ = cfg;

            LARGE_INTEGER freq{}, t0{}, t1{};
            QueryPerformanceFrequency(&freq);
            bool haveGpuTs = (tsDisjoint_ && tsStart_ && tsEnd_);
            if (haveGpuTs) d3dCtx_->Begin(tsDisjoint_.get());
            if (haveGpuTs) d3dCtx_->End(tsStart_.get());
            QueryPerformanceCounter(&t0);
            for (int i = 0; i < 10; ++i) {
                blurDirtyTb_ = true;
                blurredRegionTb_ = RECT{0, 0, 0, 0};
                RenderToTargetLocked(tbList, cfg, tbBackRtv_.get(), swapChainTb_.get(),
                                     0.0f, static_cast<float>(tbTop_ - monRect_.top),
                                     static_cast<float>(monW_), static_cast<float>(tbH_), &tbClearState_, false);
            }
            QueryPerformanceCounter(&t1);
            if (haveGpuTs) d3dCtx_->End(tsEnd_.get());
            if (haveGpuTs) d3dCtx_->End(tsDisjoint_.get());

            cpuAvgMs = (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0) /
                       (static_cast<double>(freq.QuadPart) * 10.0);
            if (haveGpuTs) {
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
                UINT64 s = 0, e = 0;
                d3dCtx_->Flush();
                DWORD waitStart = GetTickCount();
                while (d3dCtx_->GetData(tsDisjoint_.get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE &&
                       (GetTickCount() - waitStart) < 1000) {
                    Sleep(1);
                }
                if (!dj.Disjoint && dj.Frequency > 0 &&
                    d3dCtx_->GetData(tsStart_.get(), &s, sizeof(s), 0) == S_OK &&
                    d3dCtx_->GetData(tsEnd_.get(), &e, sizeof(e), 0) == S_OK && e >= s) {
                    gpuAvgMs = (static_cast<double>(e - s) * 1000.0) / (static_cast<double>(dj.Frequency) * 10.0);
                }
            }
            LogLine(true, L"SELF-TEST PERF: 10 taskbar renders cpuAvg=%.2f ms gpuAvg=%.2f ms dirtyMode=%d inlineBlur=%d",
                    cpuAvgMs, gpuAvgMs, dirtyMode, lastInlineBlurUsed_ ? 1 : 0);

            // PSDiff sanity checks: same==0, magenta changed>0, and black nonBlack>0 (proves Frame 0 captured real pixels)
            CopyAccumToTbSnapLocked();
            SubmitTbDiffQueryLocked(0, tbList, cfg, lastTbSnapSrv_.get());
            diffSame = waitOcc(0);

            D3D11_TEXTURE2D_DESC td{};
            td.Width = static_cast<UINT>(monW_);
            td.Height = static_cast<UINT>(tbCapH_);
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            winrt::com_ptr<ID3D11Texture2D> testTex;
            winrt::com_ptr<ID3D11RenderTargetView> testRtv;
            winrt::com_ptr<ID3D11ShaderResourceView> testSrv;
            if (SUCCEEDED(d3dDevice_->CreateTexture2D(&td, nullptr, testTex.put())) &&
                SUCCEEDED(d3dDevice_->CreateRenderTargetView(testTex.get(), nullptr, testRtv.put())) &&
                SUCCEEDED(d3dDevice_->CreateShaderResourceView(testTex.get(), nullptr, testSrv.put()))) {
                const float magenta[4] = {1.0f, 0.0f, 1.0f, 1.0f};
                d3dCtx_->ClearRenderTargetView(testRtv.get(), magenta);
                SubmitTbDiffQueryLocked(1, tbList, cfg, testSrv.get());
                diffChanged = waitOcc(1);

                const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                d3dCtx_->ClearRenderTargetView(testRtv.get(), black);
                PanelCard fullBand{};
                fullBand.left = monRect_.left;
                fullBand.top = monRect_.top + tbCapTop_;
                fullBand.right = monRect_.right;
                fullBand.bottom = monRect_.bottom;
                std::vector<PanelCard> fullList{fullBand};
                SubmitTbDiffQueryLocked(0, fullList, cfg, testSrv.get());
                nonBlack = waitOcc(0);
            }
            nonBlackOk = (nonBlack > 0);
        }

        // Check whether Present(0, 0) on taskbar overlay creates a self-dirty rect in WGC DirtyRegions()
        selfTestSawTbDirty_.store(false);
        selfTestWatchDirty_.store(true);
        {
            std::lock_guard<std::mutex> lock(d3dMutex_);
            if (swapChainTb_) swapChainTb_->Present(0, 0);
        }
        DWORD dirtyWaitStart = GetTickCount();
        while (!selfTestSawTbDirty_.load() && (GetTickCount() - dirtyWaitStart) < 150) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(5);
        }
        bool selfPresentDirty = selfTestSawTbDirty_.load();
        selfTestWatchDirty_.store(false);

        LogLine(true, L"SELF-TEST DIRTY: mode=%d frame0Full=%d nonBlack=%llu selfPresentDirty=%d",
                dirtyMode, frame0Full ? 1 : 0, static_cast<unsigned long long>(nonBlack), selfPresentDirty ? 1 : 0);

        bool diffOk = (diffSame == 0 && diffChanged > 0 && nonBlackOk);
        LogLine(true, L"SELF-TEST DIFF: same=%llu changed=%llu nonBlack=%llu %s",
                static_cast<unsigned long long>(diffSame),
                static_cast<unsigned long long>(diffChanged),
                static_cast<unsigned long long>(nonBlack),
                diffOk ? L"PASS" : L"FAIL");

        // 30-frame popup stress test (Control Center + Media cards)
        bool popupOk = false;
        uint64_t popSame = 0, popChanged = 0, popBusy = 0;
        double popCpuAvgMs = 0.0;
        bool hasClearView = false;
        {
            std::lock_guard<std::mutex> lock(d3dMutex_);
            hasClearView = (d3dCtx1_ != nullptr);
            perfPresentBusy_.store(0);
            popupClearState_.Reset();
            if (EnsurePopupDiffTargetsLocked() && swapChainPopup_ && popupBackRtv_) {
                PanelCard ccCard{};
                ccCard.left = 2002; ccCard.top = 932; ccCard.right = 2542; ccCard.bottom = 1510;
                ccCard.cornerRadiusPx = 36.0f; ccCard.opacity = 1.0f; ccCard.kind = PANEL_CONTROL_CENTER; ccCard.flags = 1u;
                PanelCard mediaCard{};
                mediaCard.left = 2002; mediaCard.top = 650; mediaCard.right = 2542; mediaCard.bottom = 917;
                mediaCard.cornerRadiusPx = 36.0f; mediaCard.opacity = 1.0f; mediaCard.kind = PANEL_MEDIA_CONTROLS; mediaCard.flags = 1u;
                std::vector<PanelCard> popList{ccCard, mediaCard};

                blurDirtyPopup_ = true;
                blurredRegionPopup_ = RECT{0, 0, 0, 0};
                LARGE_INTEGER freq{}, pt0{}, pt1{};
                QueryPerformanceFrequency(&freq);
                QueryPerformanceCounter(&pt0);
                for (int i = 0; i < 30; ++i) {
                    RenderToTargetLocked(popList, cfg, popupBackRtv_.get(), swapChainPopup_.get(),
                                         0.0f, 0.0f, static_cast<float>(monW_), static_cast<float>(popupH_), &popupClearState_, true);
                }
                QueryPerformanceCounter(&pt1);
                popCpuAvgMs = (static_cast<double>(pt1.QuadPart - pt0.QuadPart) * 1000.0) /
                              (static_cast<double>(freq.QuadPart) * 30.0);
                popBusy = perfPresentBusy_.load();

                auto waitPopOcc = [&](int slot) -> uint64_t {
                    UINT64 val = 0;
                    d3dCtx_->Flush();
                    DWORD st = GetTickCount();
                    while (d3dCtx_->GetData(popupDiffQueries_[slot].get(), &val, sizeof(val), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE &&
                           (GetTickCount() - st) < 1000) {
                        Sleep(1);
                    }
                    return static_cast<uint64_t>(val);
                };

                RECT popBounds = ComputeCardBounds(popList, cfg, 0, popupH_);
                CopyAccumToPopupSnapLocked(popBounds);
                SubmitPopupDiffQueryLocked(0, popList, cfg, popupSnapSrv_.get());
                popSame = waitPopOcc(0);

                D3D11_TEXTURE2D_DESC td{};
                td.Width = static_cast<UINT>(monW_);
                td.Height = static_cast<UINT>(popupH_);
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_DEFAULT;
                td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                winrt::com_ptr<ID3D11Texture2D> pTestTex;
                winrt::com_ptr<ID3D11RenderTargetView> pTestRtv;
                winrt::com_ptr<ID3D11ShaderResourceView> pTestSrv;
                if (SUCCEEDED(d3dDevice_->CreateTexture2D(&td, nullptr, pTestTex.put())) &&
                    SUCCEEDED(d3dDevice_->CreateRenderTargetView(pTestTex.get(), nullptr, pTestRtv.put())) &&
                    SUCCEEDED(d3dDevice_->CreateShaderResourceView(pTestTex.get(), nullptr, pTestSrv.put()))) {
                    const float magenta[4] = {1.0f, 0.0f, 1.0f, 1.0f};
                    d3dCtx_->ClearRenderTargetView(pTestRtv.get(), magenta);
                    SubmitPopupDiffQueryLocked(1, popList, cfg, pTestSrv.get());
                    popChanged = waitPopOcc(1);
                }
                popupOk = (popBusy == 0 && popSame == 0 && popChanged > 0);
            }
        }
        LogLine(true, L"SELF-TEST POPUP: 30 renders cpuAvg=%.2f ms clearView=%d presentBusy=%llu same=%llu changed=%llu %s",
                popCpuAvgMs, hasClearView ? 1 : 0,
                static_cast<unsigned long long>(popBusy),
                static_cast<unsigned long long>(popSame),
                static_cast<unsigned long long>(popChanged),
                popupOk ? L"PASS" : L"FAIL");

        HidePopupOverlay();
        HideTaskbarOverlay();
        return diffOk && popupOk;
    }

    bool SyncTaskbarFromUi(const std::vector<ActiveCard>& cards, const GlassConfig& cfg, bool forceRedraw = false) {
        if (cards.empty()) {
            HideTaskbarOverlay();
            return false;
        }

        const auto& fc = cards[0].card;
        POINT center{(fc.left + fc.right) / 2, (fc.top + fc.bottom) / 2};
        HMONITOR hMon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
        if (!EnsureCaptureStarted(hMon)) return false;

        // Exponential spring smoothing so pills fluidly expand/contract as apps/tray icons change
        uint64_t nowMs = GetTickCount64();
        bool animating = false;
        auto smoothCard = [&](SmoothedPill& st, const PanelCard& target) -> PanelCard {
            if (!st.valid) {
                st.valid = true;
                st.l = static_cast<float>(target.left);
                st.t = static_cast<float>(target.top);
                st.r = static_cast<float>(target.right);
                st.b = static_cast<float>(target.bottom);
                st.rad = target.cornerRadiusPx;
                st.lastMs = nowMs;
                st.hostHwnd = target.hostHwnd;
                return target;
            }
            float dt = (std::clamp)(static_cast<float>(nowMs - st.lastMs) / 1000.0f, 0.001f, 0.08f);
            st.lastMs = nowMs;
            float a = 1.0f - std::exp(-dt * 24.0f);
            auto step = [&](float& cur, float tgt) {
                float diff = tgt - cur;
                if (std::fabs(diff) > 0.35f) {
                    cur += diff * a;
                    animating = true;
                } else {
                    cur = tgt;
                }
            };
            step(st.l, static_cast<float>(target.left));
            step(st.t, static_cast<float>(target.top));
            step(st.r, static_cast<float>(target.right));
            step(st.b, static_cast<float>(target.bottom));
            step(st.rad, target.cornerRadiusPx);
            st.hostHwnd = target.hostHwnd;

            PanelCard out = target;
            out.left = static_cast<int32_t>(std::lround(st.l));
            out.top = static_cast<int32_t>(std::lround(st.t));
            out.right = static_cast<int32_t>(std::lround(st.r));
            out.bottom = static_cast<int32_t>(std::lround(st.b));
            out.cornerRadiusPx = st.rad;
            return out;
        };

        std::vector<PanelCard> smoothed;
        smoothed.reserve(cards.size());
        HWND trayHwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(fc.hostHwnd));
        for (const auto& ac : cards) {
            if (ac.card.kind == PANEL_TASKBAR_DOCK) {
                smoothed.push_back(smoothCard(dockSmooth_, ac.card));
            } else if (ac.card.kind == PANEL_TASKBAR_TRAY) {
                smoothed.push_back(smoothCard(traySmooth_, ac.card));
            }
        }

        bool wasTbShown = tbShown_.load();
        HWND insertAfter = ResolveTaskbarInsertAfter(trayHwnd);
        if (!insertAfter) {
            HideTaskbarOverlay();
            return false;
        }
        // Never hold d3dMutex_ across Win32 SetWindowPos calls
        bool tbShownLocal = wasTbShown;
        EnsureOverlayPos(tbHwnd_, insertAfter, monRect_.left, tbTop_, monW_, tbH_, tbShownLocal, lastTbInsertAfter_);
        tbShown_.store(tbShownLocal);
        tbUiAnimating_.store(animating);

        {
            std::lock_guard<std::mutex> lock(d3dMutex_);
            cachedTbCards_ = smoothed;
            cachedCfg_ = cfg;

            bool needUiRender = forceRedraw || animating || !wasTbShown;
            if (needUiRender && accumInitialized_ && accumCaptureSrv_) {
                LARGE_INTEGER freq{}, t0{}, t1{};
                QueryPerformanceFrequency(&freq);
                QueryPerformanceCounter(&t0);
                if (activeFrameTime100ns_ > 0) {
                    double age = static_cast<double>(NowQpc100ns() - activeFrameTime100ns_) / 10000.0;
                    if (age >= 0.0 && age < 2000.0) {
                        perfCapAgeSumMs_ += age;
                        perfCapAgeSamples_++;
                    }
                }
                RenderToTargetLocked(cachedTbCards_, cachedCfg_, tbBackRtv_.get(), swapChainTb_.get(),
                                     0.0f, static_cast<float>(tbTop_ - monRect_.top),
                                     static_cast<float>(monW_), static_cast<float>(tbH_), &tbClearState_, false);
                CopyAccumToTbSnapLocked();
                QueryPerformanceCounter(&t1);
                perfRenderCpuSumMs_ += (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0) / static_cast<double>(freq.QuadPart);
                perfRenderSamples_++;
                tbActiveUntilMs_ = nowMs + 350;
                idleSnapFresh_ = false;
                tbRenderedCount_.fetch_add(1);
            }
        }
        return animating;
    }

    bool RenderPopupCards(const std::vector<ActiveCard>& cards, const GlassConfig& cfg, bool forceRedraw, bool& outAnimating) {
        outAnimating = false;
        if (cards.empty()) {
            HidePopupOverlay();
            return false;
        }

        const auto& fc = cards[0].card;
        POINT center{(fc.left + fc.right) / 2, (fc.top + fc.bottom) / 2};
        HMONITOR hMon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
        if (!EnsureCaptureStarted(hMon)) return false;

        // Z-order: Band > 1 (Start/Control/Notification/Toast) -> HWND_TOPMOST (still strictly below Band >= 2!)
        // Band <= 1 (Overflow popup) -> scan ALL active cards so Overflow stays above overlay even with a Toast open.
        HWND hostHwnd = nullptr;
        DWORD chosenBand = 0;
        HWND insertAfter = HWND_TOPMOST;
        for (const auto& ac : cards) {
            HWND h = reinterpret_cast<HWND>(static_cast<uintptr_t>(ac.card.hostHwnd));
            if (!h || !IsWindow(h)) continue;
            DWORD b = 0;
            if (pGetWindowBand_) pGetWindowBand_(h, &b);
            if (b <= 1) {
                hostHwnd = h;
                chosenBand = b;
                insertAfter = h;
                break;
            }
        }
        bool wasPopupShown = popupShown_.load();
        bool popupShownLocal = wasPopupShown;
        if (wasPopupShown) {
            bool zUpdated = EnsureOverlayPos(overlayHwnd_, insertAfter, monRect_.left, monRect_.top, monW_, popupH_,
                                             popupShownLocal, lastPopupInsertAfter_);
            popupShown_.store(popupShownLocal);
            if (zUpdated && insertAfter != HWND_TOPMOST) {
                LogLine(logEnabled_, L"Popup Z-order updated: host=0x%p band=%lu prevOfOverlay=0x%p",
                        hostHwnd, chosenBand, GetWindow(overlayHwnd_, GW_HWNDPREV));
            }
        }

        uint64_t nowMs = GetTickCount64();
        std::vector<PanelCard> outCards;
        outCards.reserve(cards.size());
        for (const auto& ac : cards) {
            outCards.push_back(ac.card);
        }
        auto cardLayer = [](uint32_t kind) -> int {
            if (kind == PANEL_START || kind == PANEL_SEARCH) return 0;
            if (kind == PANEL_START_FLYOUT || kind == PANEL_TOAST) return 2;
            return 1;
        };
        std::stable_sort(outCards.begin(), outCards.end(), [&](const PanelCard& a, const PanelCard& b) {
            return cardLayer(a.kind) < cardLayer(b.kind);
        });

        auto popupCardsEqual = [](const std::vector<PanelCard>& a, const std::vector<PanelCard>& b) -> bool {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i) {
                const auto& x = a[i];
                const auto& y = b[i];
                if (x.kind != y.kind || x.left != y.left || x.top != y.top ||
                    x.right != y.right || x.bottom != y.bottom ||
                    x.hostHwnd != y.hostHwnd ||
                    std::fabs(x.cornerRadiusPx - y.cornerRadiusPx) > 0.25f ||
                    std::fabs(x.opacity - y.opacity) > 0.005f) {
                    return false;
                }
            }
            return true;
        };

        auto popupIdentityChanged = [](const std::vector<PanelCard>& a, const std::vector<PanelCard>& b) -> bool {
            if (a.size() != b.size()) return true;
            for (size_t i = 0; i < a.size(); ++i) {
                bool found = false;
                for (size_t j = 0; j < b.size(); ++j) {
                    if (a[i].kind == b[j].kind && a[i].hostHwnd == b[j].hostHwnd) {
                        found = true;
                        break;
                    }
                }
                if (!found) return true;
            }
            return false;
        };

        bool rendered = false;
        {
            std::lock_guard<std::mutex> lock(d3dMutex_);
            RECT popupBounds = ComputeCardBounds(outCards, cfg, 0, popupH_);
            cachedPopupDirtyBounds_ = popupBounds;
            hasPopupDirtyBounds_ = true;

            if (wasPopupShown && popupIdentityChanged(lastPopupOutCards_, outCards)) {
                popupClearState_.Reset();
            }

            bool geomChanged = !popupCardsEqual(lastPopupOutCards_, outCards);
            outAnimating = geomChanged || forceRedraw || !wasPopupShown;

            if (outAnimating) {
                popupAnimUntilMs_ = nowMs + 80;
                popupUiAnimating_.store(true);
            } else if (nowMs >= popupAnimUntilMs_) {
                popupUiAnimating_.store(false);
            }

            if (!accumInitialized_ || !accumCaptureSrv_) return false;
            if (!EnsurePopupDiffTargetsLocked()) return false;

            auto renderPopupNow = [&]() {
                LARGE_INTEGER freq{}, t0{}, t1{};
                QueryPerformanceFrequency(&freq);
                QueryPerformanceCounter(&t0);
                if (activeFrameTime100ns_ > 0) {
                    double age = static_cast<double>(NowQpc100ns() - activeFrameTime100ns_) / 10000.0;
                    if (age >= 0.0 && age < 2000.0) {
                        perfCapAgeSumMs_ += age;
                        perfCapAgeSamples_++;
                    }
                }
                RenderToTargetLocked(outCards, cfg, popupBackRtv_.get(), swapChainPopup_.get(),
                                     0.0f, 0.0f, static_cast<float>(monW_), static_cast<float>(popupH_), &popupClearState_, true);
                QueryPerformanceCounter(&t1);
                perfRenderCpuSumMs_ += (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0) / static_cast<double>(freq.QuadPart);
                perfRenderSamples_++;
                popupRenderedCount_.fetch_add(1);
            };

            // Case A: Animating (open/close/slide/fade/config change)
            if (outAnimating) {
                popupIdleDiffInFlight_.store(false);
                popupActiveDiffPending_ = false;
                popupIdleSnapFresh_ = false;
                hasLastPopupSnap_ = false;
                renderPopupNow();
                if (!wasPopupShown) {
                    d3dCtx_->Flush();
                }
                popupActiveUntilMs_ = nowMs + 350;
                lastPopupRenderedDirtySeq_ = popupDirtySeq_.load();
                lastPopupRenderMs_ = nowMs;
                lastPopupOutCards_ = outCards;
                rendered = true;
            } else {
                // Case B: Stationary popup — skip if nothing behind it changed
                uint64_t curDirtySeq = popupDirtySeq_.load();
                if (curDirtySeq == lastPopupRenderedDirtySeq_ && !popupIdleDiffInFlight_.load()) {
                    return false;
                }

                uint64_t minIntervalMs = static_cast<uint64_t>((std::max)(4, 1000 / (std::clamp)(cfg.maxFps, 30, 240)));
                if (!popupIdleDiffInFlight_.load() && (nowMs - lastPopupRenderMs_) < minIntervalMs) {
                    return false;
                }

                bool lbuttonDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
                if (lbuttonDown) {
                    popupActiveUntilMs_ = nowMs + 350;
                }

                if ((nowMs < popupActiveUntilMs_) || !hasLastPopupSnap_) {
                    popupIdleDiffInFlight_.store(false);
                    popupIdleSnapFresh_ = false;
                    if (popupActiveDiffPending_ && popupDiffQueries_[1]) {
                        UINT64 changedPixels = 0;
                        HRESULT qr = d3dCtx_->GetData(popupDiffQueries_[1].get(), &changedPixels, sizeof(changedPixels),
                                                      D3D11_ASYNC_GETDATA_DONOTFLUSH);
                        if (qr == S_OK) {
                            popupActiveDiffPending_ = false;
                            if (changedPixels > 0) {
                                popupActiveUntilMs_ = nowMs + 350;
                            }
                        }
                    }
                    if (!popupActiveDiffPending_ && (nowMs - lastPopupActiveDiffCheckMs_) >= 80) {
                        if (hasLastPopupSnap_ && popupDiffQueries_[1] && popupSnapSrv_) {
                            SubmitPopupDiffQueryLocked(1, outCards, cfg, popupSnapSrv_.get());
                            popupActiveDiffPending_ = true;
                        }
                        CopyAccumToPopupSnapLocked(popupBounds);
                        lastPopupActiveDiffCheckMs_ = nowMs;
                    }
                    renderPopupNow();
                    if (!hasLastPopupSnap_) {
                        CopyAccumToPopupSnapLocked(popupBounds);
                    }
                    lastPopupRenderedDirtySeq_ = curDirtySeq;
                    lastPopupRenderMs_ = nowMs;
                    rendered = true;
                } else {
                    // Stationary idle: verify real pixel diff to break selfPresentDirty=1 feedback loop
                    if (!popupIdleSnapFresh_) {
                        CopyAccumToPopupSnapLocked(popupBounds);
                        popupIdleSnapFresh_ = true;
                    }
                    if (!popupDiffQueries_[0] || !popupSnapSrv_) {
                        popupActiveUntilMs_ = nowMs + 350;
                        popupIdleSnapFresh_ = false;
                        renderPopupNow();
                        CopyAccumToPopupSnapLocked(popupBounds);
                        lastPopupRenderedDirtySeq_ = curDirtySeq;
                        lastPopupRenderMs_ = nowMs;
                        rendered = true;
                    } else if (popupIdleDiffInFlight_.load()) {
                        UINT64 changedPixels = 0;
                        HRESULT qr = d3dCtx_->GetData(popupDiffQueries_[0].get(), &changedPixels, sizeof(changedPixels),
                                                      D3D11_ASYNC_GETDATA_DONOTFLUSH);
                        if (qr == S_FALSE) return false;
                        popupIdleDiffInFlight_.store(false);
                        lastPopupRenderedDirtySeq_ = curDirtySeq;
                        if (qr == S_OK && changedPixels > 0) {
                            popupActiveUntilMs_ = nowMs + 350;
                            popupIdleSnapFresh_ = false;
                            renderPopupNow();
                            CopyAccumToPopupSnapLocked(popupBounds);
                            lastPopupRenderMs_ = nowMs;
                            rendered = true;
                        } else {
                            popupSkippedIdleCount_.fetch_add(1);
                            return false;
                        }
                    } else {
                        SubmitPopupDiffQueryLocked(0, outCards, cfg, popupSnapSrv_.get());
                        d3dCtx_->Flush();
                        UINT64 changedPixels = 0;
                        HRESULT qr = d3dCtx_->GetData(popupDiffQueries_[0].get(), &changedPixels, sizeof(changedPixels),
                                                      D3D11_ASYNC_GETDATA_DONOTFLUSH);
                        if (qr == S_OK) {
                            lastPopupRenderedDirtySeq_ = curDirtySeq;
                            if (changedPixels > 0) {
                                popupActiveUntilMs_ = nowMs + 350;
                                popupIdleSnapFresh_ = false;
                                renderPopupNow();
                                CopyAccumToPopupSnapLocked(popupBounds);
                                lastPopupRenderMs_ = nowMs;
                                rendered = true;
                            } else {
                                popupSkippedIdleCount_.fetch_add(1);
                                return false;
                            }
                        } else {
                            popupIdleDiffInFlight_.store(true);
                            return false;
                        }
                    }
                }
            }
        }

        // Reveal hidden popup overlay ONLY after its fresh first frame is already presented & flushed
        if (!wasPopupShown && rendered) {
            bool zUpdated = EnsureOverlayPos(overlayHwnd_, insertAfter, monRect_.left, monRect_.top, monW_, popupH_,
                                             popupShownLocal, lastPopupInsertAfter_);
            popupShown_.store(popupShownLocal);
            if (zUpdated && insertAfter != HWND_TOPMOST) {
                LogLine(logEnabled_, L"Popup Z-order updated: host=0x%p band=%lu prevOfOverlay=0x%p",
                        hostHwnd, chosenBand, GetWindow(overlayHwnd_, GW_HWNDPREV));
            }
        }
        return rendered;
    }

private:
    static bool IsProperlyBehind(HWND hwnd, HWND target, HWND otherOverlay) {
        if (!hwnd || !target || hwnd == target || !IsWindow(target)) return false;
        bool targetTopmost = (GetWindowLongPtrW(target, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        bool selfTopmost = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (selfTopmost != targetTopmost) return false;

        RECT hwndRect{};
        if (!GetWindowRect(hwnd, &hwndRect)) return false;

        HWND cur = GetWindow(hwnd, GW_HWNDPREV);
        for (int i = 0; i < 64 && cur; ++i, cur = GetWindow(cur, GW_HWNDPREV)) {
            if (cur == target) return true;
            if (cur == otherOverlay) continue;
            if (!IsWindowVisible(cur) || IsIconic(cur)) continue;
            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(cur, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
                continue;
            }
            LONG_PTR ex = GetWindowLongPtrW(cur, GWL_EXSTYLE);
            if ((ex & WS_EX_LAYERED) && (ex & WS_EX_TRANSPARENT)) continue;
            if (ex & WS_EX_LAYERED) {
                COLORREF crKey = 0;
                BYTE alpha = 255;
                DWORD lwaFlags = 0;
                if (GetLayeredWindowAttributes(cur, &crKey, &alpha, &lwaFlags) &&
                    (lwaFlags & LWA_ALPHA) && alpha == 0) {
                    continue;
                }
            }
            wchar_t cls[64]{};
            if (GetClassNameW(cur, cls, ARRAYSIZE(cls))) {
                if (_wcsicmp(cls, L"tooltips_class32") == 0 ||
                    _wcsicmp(cls, L"IME") == 0 ||
                    _wcsicmp(cls, L"MSCTFIME UI") == 0) {
                    continue;
                }
            }
            RECT wr{};
            if (FAILED(DwmGetWindowAttribute(cur, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
                if (!GetWindowRect(cur, &wr)) continue;
            }
            if ((wr.right - wr.left) <= 1 || (wr.bottom - wr.top) <= 1) continue;
            RECT hit{};
            if (!IntersectRect(&hit, &wr, &hwndRect)) continue;
            return false;
        }
        return false;
    }

    HWND ResolveTaskbarInsertAfter(HWND trayHwnd) const {
        if (!trayHwnd || !IsWindow(trayHwnd)) {
            trayHwnd = FindWindowW(L"Shell_TrayWnd", nullptr);
        }
        if (!trayHwnd || !IsWindow(trayHwnd)) {
            return nullptr;
        }
        DWORD band = 0;
        if (pGetWindowBand_ && pGetWindowBand_(trayHwnd, &band) && band > 1) {
            return HWND_TOPMOST;
        }
        return trayHwnd;
    }

    bool EnsureOverlayPos(HWND hwnd, HWND insertAfter, int x, int y, int w, int h, bool& shown, HWND& lastAfter) {
        if (!hwnd || !insertAfter) return false;
        bool vis = IsWindowVisible(hwnd) != FALSE;
        bool needZ = !shown || !vis || (lastAfter != insertAfter);
        if (!needZ) {
            if (insertAfter == HWND_TOPMOST) {
                if ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) {
                    needZ = true;
                }
            } else if (insertAfter != HWND_BOTTOM && IsWindow(insertAfter)) {
                HWND otherOverlay = (hwnd == tbHwnd_) ? overlayHwnd_ : tbHwnd_;
                if (!IsProperlyBehind(hwnd, insertAfter, otherOverlay)) {
                    needZ = true;
                }
            }
        }
        if (needZ) {
            if (insertAfter != HWND_TOPMOST && insertAfter != HWND_BOTTOM && IsWindow(insertAfter)) {
                bool targetTopmost = (GetWindowLongPtrW(insertAfter, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
                bool selfTopmost = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
                if (targetTopmost && !selfTopmost) {
                    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                } else if (!targetTopmost && selfTopmost) {
                    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                }
            }
            UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | (vis ? 0u : SWP_SHOWWINDOW);
            SetWindowPos(hwnd, insertAfter, x, y, w, h, flags);
            shown = true;
            lastAfter = insertAfter;
            return true;
        }
        return false;
    }
    static int64_t NowQpc100ns() {
        LARGE_INTEGER freq{}, now{};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&now);
        if (freq.QuadPart <= 0) return 0;
        int64_t sec = now.QuadPart / freq.QuadPart;
        int64_t rem = now.QuadPart % freq.QuadPart;
        return sec * 10000000LL + (rem * 10000000LL) / freq.QuadPart;
    }

    struct CallbackGuard {
        std::atomic<int>& count;
        explicit CallbackGuard(std::atomic<int>& c) : count(c) { count.fetch_add(1); }
        ~CallbackGuard() { count.fetch_sub(1); }
    };

    RECT ComputeCardBounds(const std::vector<PanelCard>& cards, const GlassConfig& cfg, int minYClamp, int maxYClamp) const {
        float pad = std::ceil((std::max)(8.0f, cfg.blurRadiusDip * dpiScale_ * 3.5f) + 8.0f);
        if (cards.empty()) {
            return RECT{0, minYClamp, monW_, maxYClamp};
        }
        float minX = static_cast<float>(monW_), minY = static_cast<float>(maxYClamp);
        float maxX = 0.0f, maxY = static_cast<float>(minYClamp);
        for (const auto& c : cards) {
            minX = (std::min)(minX, static_cast<float>(c.left - monRect_.left) - pad);
            minY = (std::min)(minY, static_cast<float>(c.top - monRect_.top) - pad);
            maxX = (std::max)(maxX, static_cast<float>(c.right - monRect_.left) + pad);
            maxY = (std::max)(maxY, static_cast<float>(c.bottom - monRect_.top) + pad);
        }
        RECT r{};
        r.left = static_cast<LONG>((std::clamp)(minX, 0.0f, static_cast<float>(monW_)));
        r.right = static_cast<LONG>((std::clamp)(maxX, 0.0f, static_cast<float>(monW_)));
        r.top = static_cast<LONG>((std::clamp)(minY, static_cast<float>(minYClamp), static_cast<float>(maxYClamp)));
        r.bottom = static_cast<LONG>((std::clamp)(maxY, static_cast<float>(minYClamp), static_cast<float>(maxYClamp)));
        if (r.right <= r.left || r.bottom <= r.top) {
            return RECT{0, minYClamp, monW_, maxYClamp};
        }
        return r;
    }

    RECT ComputeTbDirtyBoundsLocked() const {
        return ComputeCardBounds(cachedTbCards_, cachedCfg_, tbCapTop_, monH_);
    }

    void HandleFrameArrived(winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const& pool) {
        thread_local bool prioSet = false;
        if (!prioSet) {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
            prioSet = true;
        }
        CallbackGuard guard(callbacksInFlight_);
        if (stoppingCapture_.load()) return;

        bool gotAnyFrame = false;
        bool tbDirtyHit = false;
        bool popupDirtyHit = false;

        // CRITICAL: Drain ALL frames in order so ReportAndRender accumulates every dirty rect!
        while (auto f = pool.TryGetNextFrame()) {
            if (captureFrozen_.load() || stoppingCapture_.load()) {
                try { f.Close(); } catch (...) {}
                continue;
            }

            try {
                auto surface = f.Surface();
                winrt::com_ptr<IDirect3DDxgiInterfaceAccessLocal> access;
                winrt::check_hresult(reinterpret_cast<::IUnknown*>(winrt::get_abi(surface))
                                         ->QueryInterface(kIID_DxgiInterfaceAccessLocal, access.put_void()));
                winrt::com_ptr<ID3D11Texture2D> frameTex;
                winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(frameTex.put())));

                D3D11_TEXTURE2D_DESC td{};
                frameTex->GetDesc(&td);
                int64_t relTicks = f.SystemRelativeTime().count();

                bool hasDirtyInfo = false;
                int dirtyModeVal = -1;
                std::vector<RECT> dirtyRects;
                try {
                    if (auto f2 = f.try_as<winrt::Windows::Graphics::Capture::IDirect3D11CaptureFrame2>()) {
                        dirtyModeVal = static_cast<int>(f2.DirtyRegionMode());
                        auto regs = f2.DirtyRegions();
                        uint32_t sz = regs.Size();
                        dirtyRects.reserve(sz);
                        for (uint32_t i = 0; i < sz; ++i) {
                            auto dr = regs.GetAt(i);
                            dirtyRects.push_back(RECT{dr.X, dr.Y, dr.X + dr.Width, dr.Y + dr.Height});
                        }
                        hasDirtyInfo = true;
                    }
                } catch (...) {
                    hasDirtyInfo = false;
                }

                {
                    std::lock_guard<std::mutex> lock(d3dMutex_);
                    if (!stoppingCapture_.load() && accumCaptureTex_) {
                        uint32_t maxW = (std::min)(td.Width, static_cast<UINT>(monW_));
                        uint32_t maxH = (std::min)(td.Height, static_cast<UINT>(monH_));
                        RECT tbBounds = ComputeTbDirtyBoundsLocked();

                        if (!accumInitialized_) {
                            if (td.Width == static_cast<UINT>(monW_) && td.Height == static_cast<UINT>(monH_)) {
                                d3dCtx_->CopyResource(accumCaptureTex_.get(), frameTex.get());
                            } else {
                                D3D11_BOX fullBox{0, 0, 0, maxW, maxH, 1};
                                d3dCtx_->CopySubresourceRegion(accumCaptureTex_.get(), 0, 0, 0, 0, frameTex.get(), 0, &fullBox);
                            }
                            accumInitialized_ = true;
                            frame0Full_ = true;
                            tbDirtyHit = true;
                            if (hasPopupDirtyBounds_) popupDirtyHit = true;
                            blurDirtyPopup_ = true;
                            blurredRegionPopup_ = RECT{0, 0, 0, 0};
                            blurDirtyTb_ = true;
                            blurredRegionTb_ = RECT{0, 0, 0, 0};
                            if (!frame0Logged_) {
                                frame0Logged_ = true;
                                if (!dirtyRects.empty()) {
                                    const auto& d0 = dirtyRects[0];
                                    LogLine(logEnabled_, L"WGC frame0: dirtyMode=%d dirtyCount=%zu first=(%ld,%ld %ldx%ld)",
                                            dirtyModeVal, dirtyRects.size(), d0.left, d0.top, d0.right - d0.left, d0.bottom - d0.top);
                                } else {
                                    LogLine(logEnabled_, L"WGC frame0: dirtyMode=%d dirtyCount=0", dirtyModeVal);
                                }
                            }
                        } else if (hasDirtyInfo) {
                            int32_t bm = static_cast<int32_t>(std::ceil((std::max)(16.0f, cachedCfg_.blurRadiusDip * dpiScale_ * 3.5f)));
                            for (const auto& dr : dirtyRects) {
                                int32_t l = (std::clamp)(static_cast<int32_t>(dr.left), 0, static_cast<int32_t>(maxW));
                                int32_t t = (std::clamp)(static_cast<int32_t>(dr.top), 0, static_cast<int32_t>(maxH));
                                int32_t r = (std::clamp)(static_cast<int32_t>(dr.right), 0, static_cast<int32_t>(maxW));
                                int32_t b = (std::clamp)(static_cast<int32_t>(dr.bottom), 0, static_cast<int32_t>(maxH));
                                if (r <= l || b <= t) continue;
                                D3D11_BOX box{static_cast<UINT>(l), static_cast<UINT>(t), 0,
                                              static_cast<UINT>(r), static_cast<UINT>(b), 1};
                                d3dCtx_->CopySubresourceRegion(accumCaptureTex_.get(), 0,
                                                               static_cast<UINT>(l), static_cast<UINT>(t), 0,
                                                               frameTex.get(), 0, &box);
                                int32_t dl = l - bm, dt = t - bm, drx = r + bm, db = b + bm;
                                if (!blurDirtyPopup_ &&
                                    drx > blurredRegionPopup_.left && dl < blurredRegionPopup_.right &&
                                    db > blurredRegionPopup_.top && dt < blurredRegionPopup_.bottom) {
                                    blurDirtyPopup_ = true;
                                    blurredRegionPopup_ = RECT{0, 0, 0, 0};
                                }
                                if (!blurDirtyTb_ &&
                                    drx > blurredRegionTb_.left && dl < blurredRegionTb_.right &&
                                    db > blurredRegionTb_.top && dt < blurredRegionTb_.bottom) {
                                    blurDirtyTb_ = true;
                                    blurredRegionTb_ = RECT{0, 0, 0, 0};
                                }
                                if (r > tbBounds.left && l < tbBounds.right && b > tbBounds.top && t < tbBounds.bottom) {
                                    tbDirtyHit = true;
                                    if (selfTestWatchDirty_.load()) {
                                        selfTestSawTbDirty_.store(true);
                                    }
                                }
                                if (hasPopupDirtyBounds_ &&
                                    r > cachedPopupDirtyBounds_.left && l < cachedPopupDirtyBounds_.right &&
                                    b > cachedPopupDirtyBounds_.top && t < cachedPopupDirtyBounds_.bottom) {
                                    popupDirtyHit = true;
                                }
                            }
                        } else {
                            if (td.Width == static_cast<UINT>(monW_) && td.Height == static_cast<UINT>(monH_)) {
                                d3dCtx_->CopyResource(accumCaptureTex_.get(), frameTex.get());
                            } else {
                                D3D11_BOX fullBox{0, 0, 0, maxW, maxH, 1};
                                d3dCtx_->CopySubresourceRegion(accumCaptureTex_.get(), 0, 0, 0, 0, frameTex.get(), 0, &fullBox);
                            }
                            tbDirtyHit = true;
                            if (hasPopupDirtyBounds_) popupDirtyHit = true;
                            blurDirtyPopup_ = true;
                            blurredRegionPopup_ = RECT{0, 0, 0, 0};
                            blurDirtyTb_ = true;
                            blurredRegionTb_ = RECT{0, 0, 0, 0};
                        }

                        uint64_t seq = frameSeq_.fetch_add(1) + 1;
                        activeFrameSeq_ = seq;
                        activeFrameTime100ns_ = relTicks;
                        hasFrame_.store(true);
                        wgcArrivedCount_.fetch_add(1);
                        gotAnyFrame = true;
                    }
                }
            } catch (...) {}

            // Immediately release WGC pool buffer so DWM never starves
            try { f.Close(); } catch (...) {}
        }

        if (gotAnyFrame && !captureFrozen_.load() && !stoppingCapture_.load()) {
            if (popupDirtyHit) {
                popupDirtySeq_.fetch_add(1);
            }
            if (tbShown_.load() && !tbUiAnimating_.load() && !popupUiAnimating_.load()) {
                std::lock_guard<std::mutex> lock(d3dMutex_);
                if (!stoppingCapture_.load() && !cachedTbCards_.empty() && accumInitialized_ && accumCaptureSrv_) {
                    RenderTaskbarFromCallbackLocked(tbDirtyHit);
                }
            }
            if (!tbShown_.load() || popupDirtyHit ||
                (popupShown_.load() && popupIdleDiffInFlight_.load()) ||
                idleDiffInFlight_.load()) {
                if (frameEvent_) SetEvent(frameEvent_);
            }
        }
    }

    void RenderTaskbarFromCallbackLocked(bool tbDirtyHit) {
        uint64_t nowMs = GetTickCount64();
        if (!tbDirtyHit) {
            tbSkippedDirtyCount_.fetch_add(1);
            if (idleDiffInFlight_.load() && diffQueries_[0]) {
                UINT64 changedPixels = 0;
                HRESULT qr = d3dCtx_->GetData(diffQueries_[0].get(), &changedPixels, sizeof(changedPixels),
                                              D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if (qr == S_OK) {
                    idleDiffInFlight_.store(false);
                }
            }
            return;
        }

        auto renderNow = [&]() {
            LARGE_INTEGER freq{}, t0{}, t1{};
            QueryPerformanceFrequency(&freq);
            QueryPerformanceCounter(&t0);
            if (activeFrameTime100ns_ > 0) {
                double age = static_cast<double>(NowQpc100ns() - activeFrameTime100ns_) / 10000.0;
                if (age >= 0.0 && age < 2000.0) {
                    perfCapAgeSumMs_ += age;
                    perfCapAgeSamples_++;
                }
            }
            RenderToTargetLocked(cachedTbCards_, cachedCfg_, tbBackRtv_.get(), swapChainTb_.get(),
                                 0.0f, static_cast<float>(tbTop_ - monRect_.top),
                                 static_cast<float>(monW_), static_cast<float>(tbH_), &tbClearState_, false);
            QueryPerformanceCounter(&t1);
            perfRenderCpuSumMs_ += (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0) / static_cast<double>(freq.QuadPart);
            perfRenderSamples_++;
            tbRenderedCount_.fetch_add(1);
        };

        bool lbuttonDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (lbuttonDown) {
            tbActiveUntilMs_ = nowMs + 350;
        }
        bool inActiveWindow = (nowMs < tbActiveUntilMs_) || !hasLastTbSnap_;

        if (inActiveWindow) {
            idleDiffInFlight_.store(false);
            idleSnapFresh_ = false;
            // Probe actual pixel change every ~60ms on query slot 1 (separate from idle slot 0)
            if (activeDiffPending_ && diffQueries_[1]) {
                UINT64 changedPixels = 0;
                HRESULT qr = d3dCtx_->GetData(diffQueries_[1].get(), &changedPixels, sizeof(changedPixels),
                                              D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if (qr == S_OK) {
                    activeDiffPending_ = false;
                    if (changedPixels > 0) {
                        tbActiveUntilMs_ = nowMs + 350;
                    }
                }
            }
            if (!activeDiffPending_ && (nowMs - lastActiveDiffCheckMs_) >= 60) {
                if (hasLastTbSnap_ && diffQueries_[1] && lastTbSnapSrv_) {
                    SubmitTbDiffQueryLocked(1, cachedTbCards_, cachedCfg_, lastTbSnapSrv_.get());
                    activeDiffPending_ = true;
                }
                CopyAccumToTbSnapLocked();
                lastActiveDiffCheckMs_ = nowMs;
            }
            renderNow();
            if (!hasLastTbSnap_) {
                CopyAccumToTbSnapLocked();
            }
        } else {
            // Idle (>= 350ms since last real change and LBUTTON up): verify real pixel diff to break WDA feedback loop
            if (!idleSnapFresh_) {
                CopyAccumToTbSnapLocked();
                idleSnapFresh_ = true;
            }
            if (!diffQueries_[0] || !lastTbSnapSrv_) {
                tbActiveUntilMs_ = nowMs + 350;
                idleSnapFresh_ = false;
                renderNow();
                CopyAccumToTbSnapLocked();
                return;
            }
            if (idleDiffInFlight_.load()) {
                UINT64 changedPixels = 0;
                HRESULT qr = d3dCtx_->GetData(diffQueries_[0].get(), &changedPixels, sizeof(changedPixels),
                                              D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if (qr == S_FALSE) return;
                idleDiffInFlight_.store(false);
                if (qr == S_OK && changedPixels > 0) {
                    tbActiveUntilMs_ = nowMs + 350;
                    idleSnapFresh_ = false;
                    renderNow();
                    CopyAccumToTbSnapLocked();
                } else {
                    tbSkippedIdleCount_.fetch_add(1);
                }
            } else {
                SubmitTbDiffQueryLocked(0, cachedTbCards_, cachedCfg_, lastTbSnapSrv_.get());
                d3dCtx_->Flush();
                UINT64 changedPixels = 0;
                HRESULT qr = d3dCtx_->GetData(diffQueries_[0].get(), &changedPixels, sizeof(changedPixels),
                                              D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if (qr == S_OK) {
                    if (changedPixels > 0) {
                        tbActiveUntilMs_ = nowMs + 350;
                        idleSnapFresh_ = false;
                        renderNow();
                        CopyAccumToTbSnapLocked();
                    } else {
                        tbSkippedIdleCount_.fetch_add(1);
                    }
                } else {
                    idleDiffInFlight_.store(true);
                }
            }
        }
    }

    void CopyAccumToTbSnapLocked() {
        if (!lastTbSnapTex_ || !accumCaptureTex_ || tbCapH_ <= 0) return;
        D3D11_BOX box{};
        box.left = 0;
        box.top = static_cast<UINT>(tbCapTop_);
        box.front = 0;
        box.right = static_cast<UINT>(monW_);
        box.bottom = static_cast<UINT>(monH_);
        box.back = 1;
        d3dCtx_->CopySubresourceRegion(lastTbSnapTex_.get(), 0, 0, 0, 0, accumCaptureTex_.get(), 0, &box);
        hasLastTbSnap_ = true;
    }

    void SubmitTbDiffQueryLocked(int slot, const std::vector<PanelCard>& cards, const GlassConfig& cfg,
                                 ID3D11ShaderResourceView* snapSrv) {
        if (slot < 0 || slot >= 2 || !diffQueries_[slot] || !diffRtv_ || !accumCaptureSrv_ || !snapSrv || cards.empty()) return;

        float pad = std::ceil((std::max)(8.0f, cfg.blurRadiusDip * dpiScale_ * 3.5f) + 8.0f);
        float minX = static_cast<float>(monW_), minY = static_cast<float>(monH_);
        float maxX = 0.0f, maxY = static_cast<float>(tbCapTop_);
        for (const auto& c : cards) {
            minX = (std::min)(minX, static_cast<float>(c.left - monRect_.left) - pad);
            minY = (std::min)(minY, static_cast<float>(c.top - monRect_.top) - pad);
            maxX = (std::max)(maxX, static_cast<float>(c.right - monRect_.left) + pad);
            maxY = (std::max)(maxY, static_cast<float>(c.bottom - monRect_.top) + pad);
        }
        minX = (std::clamp)(minX, 0.0f, static_cast<float>(monW_));
        maxX = (std::clamp)(maxX, 0.0f, static_cast<float>(monW_));
        minY = (std::clamp)(minY, static_cast<float>(tbCapTop_), static_cast<float>(monH_));
        maxY = (std::clamp)(maxY, static_cast<float>(tbCapTop_), static_cast<float>(monH_));

        GlassCB cb{};
        cb.resolution[0] = static_cast<float>(monW_);
        cb.resolution[1] = static_cast<float>(monH_);
        cb.invResolution[0] = 1.0f / static_cast<float>(monW_);
        cb.invResolution[1] = 1.0f / static_cast<float>(monH_);
        cb.viewportOrigin[0] = 0.0f;
        cb.viewportOrigin[1] = static_cast<float>(tbCapTop_);
        cb.viewportSize[0] = static_cast<float>(monW_);
        cb.viewportSize[1] = static_cast<float>(tbCapH_);
        cb.tbCapTop = static_cast<float>(tbCapTop_);
        cb.diffRect[0] = minX;
        cb.diffRect[1] = minY;
        cb.diffRect[2] = maxX;
        cb.diffRect[3] = maxY;
        cb.invTbCapH = 1.0f / static_cast<float>(tbCapH_);
        UpdateCB(cb);

        d3dCtx_->IASetInputLayout(nullptr);
        d3dCtx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        d3dCtx_->VSSetShader(vs_.get(), nullptr, 0);
        d3dCtx_->PSSetShader(psDiff_.get(), nullptr, 0);
        ID3D11SamplerState* samps[1] = {sampler_.get()};
        d3dCtx_->PSSetSamplers(0, 1, samps);
        d3dCtx_->OMSetBlendState(blendNone_.get(), nullptr, 0xFFFFFFFF);
        ID3D11Buffer* cbs[1] = {cb_.get()};
        d3dCtx_->VSSetConstantBuffers(0, 1, cbs);
        d3dCtx_->PSSetConstantBuffers(0, 1, cbs);
        d3dCtx_->RSSetState(nullptr);

        D3D11_VIEWPORT vpDiff{0.0f, 0.0f, static_cast<float>(diffW_), static_cast<float>(diffH_), 0.0f, 1.0f};
        ID3D11RenderTargetView* rtvDiff = diffRtv_.get();
        d3dCtx_->OMSetRenderTargets(1, &rtvDiff, nullptr);
        d3dCtx_->RSSetViewports(1, &vpDiff);
        ID3D11ShaderResourceView* srvs[2] = {accumCaptureSrv_.get(), snapSrv};
        d3dCtx_->PSSetShaderResources(0, 2, srvs);

        d3dCtx_->Begin(diffQueries_[slot].get());
        d3dCtx_->Draw(3, 0);
        d3dCtx_->End(diffQueries_[slot].get());

        ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};
        d3dCtx_->PSSetShaderResources(0, 2, nullSrvs);
    }

    bool EnsurePopupDiffTargetsLocked() {
        if (popupSnapTex_ && popupSnapSrv_ && popupDiffRtTex_ && popupDiffRtv_ &&
            popupDiffQueries_[0] && popupDiffQueries_[1]) {
            return true;
        }
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = static_cast<UINT>(monW_);
        sd.Height = static_cast<UINT>(popupH_);
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_DEFAULT;
        sd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3dDevice_->CreateTexture2D(&sd, nullptr, popupSnapTex_.put()))) return false;
        if (FAILED(d3dDevice_->CreateShaderResourceView(popupSnapTex_.get(), nullptr, popupSnapSrv_.put()))) return false;

        D3D11_TEXTURE2D_DESC dd{};
        dd.Width = static_cast<UINT>(popupDiffW_);
        dd.Height = static_cast<UINT>(popupDiffH_);
        dd.MipLevels = 1;
        dd.ArraySize = 1;
        dd.Format = DXGI_FORMAT_R8_UNORM;
        dd.SampleDesc.Count = 1;
        dd.Usage = D3D11_USAGE_DEFAULT;
        dd.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(d3dDevice_->CreateTexture2D(&dd, nullptr, popupDiffRtTex_.put()))) return false;
        if (FAILED(d3dDevice_->CreateRenderTargetView(popupDiffRtTex_.get(), nullptr, popupDiffRtv_.put()))) return false;

        D3D11_QUERY_DESC qd{};
        qd.Query = D3D11_QUERY_OCCLUSION;
        if (FAILED(d3dDevice_->CreateQuery(&qd, popupDiffQueries_[0].put()))) return false;
        if (FAILED(d3dDevice_->CreateQuery(&qd, popupDiffQueries_[1].put()))) return false;
        hasLastPopupSnap_ = false;
        popupIdleSnapFresh_ = false;
        return true;
    }

    void CopyAccumToPopupSnapLocked(const RECT& bounds) {
        if (!popupSnapTex_ || !accumCaptureTex_ || popupH_ <= 0) return;
        // Include a 4px halo so PSDiff's (+/-1, +/-1) offsets + bilinear filter stay inside copied pixels
        LONG l = (std::clamp)(bounds.left - 4L, 0L, static_cast<LONG>(monW_));
        LONG t = (std::clamp)(bounds.top - 4L, 0L, static_cast<LONG>(popupH_));
        LONG r = (std::clamp)(bounds.right + 4L, 0L, static_cast<LONG>(monW_));
        LONG b = (std::clamp)(bounds.bottom + 4L, 0L, static_cast<LONG>(popupH_));
        if (r <= l || b <= t) return;
        D3D11_BOX box{static_cast<UINT>(l), static_cast<UINT>(t), 0,
                      static_cast<UINT>(r), static_cast<UINT>(b), 1};
        d3dCtx_->CopySubresourceRegion(popupSnapTex_.get(), 0, static_cast<UINT>(l), static_cast<UINT>(t), 0,
                                       accumCaptureTex_.get(), 0, &box);
        hasLastPopupSnap_ = true;
    }

    void SubmitPopupDiffQueryLocked(int slot, const std::vector<PanelCard>& cards, const GlassConfig& cfg,
                                    ID3D11ShaderResourceView* snapSrv) {
        if (slot < 0 || slot >= 2 || !popupDiffQueries_[slot] || !popupDiffRtv_ ||
            !accumCaptureSrv_ || !snapSrv || cards.empty() || popupH_ <= 0) return;

        RECT bounds = ComputeCardBounds(cards, cfg, 0, popupH_);
        GlassCB cb{};
        cb.resolution[0] = static_cast<float>(monW_);
        cb.resolution[1] = static_cast<float>(monH_);
        cb.invResolution[0] = 1.0f / static_cast<float>(monW_);
        cb.invResolution[1] = 1.0f / static_cast<float>(monH_);
        cb.viewportOrigin[0] = 0.0f;
        cb.viewportOrigin[1] = 0.0f;
        cb.viewportSize[0] = static_cast<float>(monW_);
        cb.viewportSize[1] = static_cast<float>(popupH_);
        cb.tbCapTop = 0.0f;
        cb.diffRect[0] = static_cast<float>(bounds.left);
        cb.diffRect[1] = static_cast<float>(bounds.top);
        cb.diffRect[2] = static_cast<float>(bounds.right);
        cb.diffRect[3] = static_cast<float>(bounds.bottom);
        cb.invTbCapH = 1.0f / static_cast<float>(popupH_);
        UpdateCB(cb);

        d3dCtx_->IASetInputLayout(nullptr);
        d3dCtx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        d3dCtx_->VSSetShader(vs_.get(), nullptr, 0);
        d3dCtx_->PSSetShader(psDiff_.get(), nullptr, 0);
        ID3D11SamplerState* samps[1] = {sampler_.get()};
        d3dCtx_->PSSetSamplers(0, 1, samps);
        d3dCtx_->OMSetBlendState(blendNone_.get(), nullptr, 0xFFFFFFFF);
        ID3D11Buffer* cbs[1] = {cb_.get()};
        d3dCtx_->VSSetConstantBuffers(0, 1, cbs);
        d3dCtx_->PSSetConstantBuffers(0, 1, cbs);
        d3dCtx_->RSSetState(nullptr);

        D3D11_VIEWPORT vpDiff{0.0f, 0.0f, static_cast<float>(popupDiffW_), static_cast<float>(popupDiffH_), 0.0f, 1.0f};
        ID3D11RenderTargetView* rtvDiff = popupDiffRtv_.get();
        d3dCtx_->OMSetRenderTargets(1, &rtvDiff, nullptr);
        d3dCtx_->RSSetViewports(1, &vpDiff);
        ID3D11ShaderResourceView* srvs[2] = {accumCaptureSrv_.get(), snapSrv};
        d3dCtx_->PSSetShaderResources(0, 2, srvs);

        d3dCtx_->Begin(popupDiffQueries_[slot].get());
        d3dCtx_->Draw(3, 0);
        d3dCtx_->End(popupDiffQueries_[slot].get());

        ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};
        d3dCtx_->PSSetShaderResources(0, 2, nullSrvs);
    }

    bool EnsureBlurTargets() {
        if (blurTmpTex_ && blurTmpRtv_ && blurTmpSrv_ && blurTex_ && blurRtv_ && blurSrv_) return true;
        auto makeRT = [&](int w, int h, winrt::com_ptr<ID3D11Texture2D>& tex,
                          winrt::com_ptr<ID3D11RenderTargetView>& rtv,
                          winrt::com_ptr<ID3D11ShaderResourceView>& srv) -> bool {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = static_cast<UINT>(w);
            td.Height = static_cast<UINT>(h);
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(d3dDevice_->CreateTexture2D(&td, nullptr, tex.put()))) return false;
            if (FAILED(d3dDevice_->CreateRenderTargetView(tex.get(), nullptr, rtv.put()))) return false;
            if (FAILED(d3dDevice_->CreateShaderResourceView(tex.get(), nullptr, srv.put()))) return false;
            return true;
        };
        if (!makeRT(blurW_, blurH_, blurTmpTex_, blurTmpRtv_, blurTmpSrv_)) return false;
        if (!makeRT(blurW_, blurH_, blurTex_, blurRtv_, blurSrv_)) return false;
        blurDirtyPopup_ = true;
        blurredRegionPopup_ = RECT{0, 0, 0, 0};
        blurDirtyTb_ = true;
        blurredRegionTb_ = RECT{0, 0, 0, 0};
        return true;
    }

    void RenderToTargetLocked(const std::vector<PanelCard>& cards, const GlassConfig& cfg,
                              ID3D11RenderTargetView* targetRtv, IDXGISwapChain1* swapChain,
                              float vpOriginX, float vpOriginY, float vpW, float vpH,
                              SwapClearState* clearState = nullptr, bool isPopupTarget = false) {
        if (!targetRtv || !swapChain || !accumCaptureSrv_) return;

        GlassCB cb{};
        cb.resolution[0] = static_cast<float>(monW_);
        cb.resolution[1] = static_cast<float>(monH_);
        cb.invResolution[0] = 1.0f / static_cast<float>(monW_);
        cb.invResolution[1] = 1.0f / static_cast<float>(monH_);
        cb.viewportOrigin[0] = vpOriginX;
        cb.viewportOrigin[1] = vpOriginY;
        cb.viewportSize[0] = vpW;
        cb.viewportSize[1] = vpH;
        cb.dpiScale = dpiScale_;
        cb.blurPx = cfg.blurRadiusDip * dpiScale_;
        cb.bezelPx = cfg.bezelWidthDip * dpiScale_;
        cb.refractionPx = cfg.refractionStrengthDip * dpiScale_;
        cb.dispersion = cfg.dispersion;
        cb.saturation = cfg.saturation;
        cb.baseTintAlpha = cfg.baseTintAlpha;
        cb.maxTintAlpha = cfg.maxTintAlpha;
        cb.specularStrength = cfg.specularStrength;
        cb.shadowAlpha = cfg.shadowAlpha;
        cb.shadowRadiusPx = cfg.shadowRadiusDip * dpiScale_;
        cb.invBlurRes[0] = 1.0f / static_cast<float>((std::max)(1, blurW_));
        cb.invBlurRes[1] = 1.0f / static_cast<float>((std::max)(1, blurH_));

        uint32_t count = static_cast<uint32_t>((std::min<size_t>)(cards.size(), 8));
        cb.cardCount = count;
        for (uint32_t i = 0; i < count; ++i) {
            const auto& c = cards[i];
            cb.cards[i].rect[0] = static_cast<float>(c.left - monRect_.left);
            cb.cards[i].rect[1] = static_cast<float>(c.top - monRect_.top);
            cb.cards[i].rect[2] = static_cast<float>(c.right - monRect_.left);
            cb.cards[i].rect[3] = static_cast<float>(c.bottom - monRect_.top);
            cb.cards[i].params[0] = c.cornerRadiusPx;
            cb.cards[i].params[1] = c.opacity;
            cb.cards[i].params[2] = static_cast<float>(c.kind);
            cb.cards[i].params[3] = 0.0f;
        }

        bool useInline = (cb.blurPx < 0.1f);
        if (!useInline && !EnsureBlurTargets()) {
            useInline = true;
        }
        cb.useInlineBlur = useInline ? 1.0f : 0.0f;
        lastInlineBlurUsed_ = useInline;

        d3dCtx_->IASetInputLayout(nullptr);
        d3dCtx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        d3dCtx_->VSSetShader(vs_.get(), nullptr, 0);
        ID3D11SamplerState* samps[1] = {sampler_.get()};
        d3dCtx_->PSSetSamplers(0, 1, samps);
        d3dCtx_->OMSetBlendState(blendNone_.get(), nullptr, 0xFFFFFFFF);
        ID3D11Buffer* cbs[1] = {cb_.get()};
        d3dCtx_->VSSetConstantBuffers(0, 1, cbs);
        d3dCtx_->PSSetConstantBuffers(0, 1, cbs);

        D3D11_VIEWPORT vpOut{0.0f, 0.0f, vpW, vpH, 0.0f, 1.0f};
        ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};

        bool& dirtyRef = isPopupTarget ? blurDirtyPopup_ : blurDirtyTb_;
        RECT& regionRef = isPopupTarget ? blurredRegionPopup_ : blurredRegionTb_;

        if (!useInline) {
            D3D11_VIEWPORT vpBlur{0.0f, 0.0f, static_cast<float>(blurW_), static_cast<float>(blurH_), 0.0f, 1.0f};
            float padPx = (std::max)(8.0f, cb.blurPx * 3.5f) + 12.0f;
            RECT needRect{blurW_, blurH_, 0, 0};
            for (uint32_t i = 0; i < count; ++i) {
                needRect.left   = (std::min)(needRect.left,   static_cast<LONG>(std::floor(cb.cards[i].rect[0] - padPx)));
                needRect.top    = (std::min)(needRect.top,    static_cast<LONG>(std::floor(cb.cards[i].rect[1] - padPx)));
                needRect.right  = (std::max)(needRect.right,  static_cast<LONG>(std::ceil(cb.cards[i].rect[2] + padPx)));
                needRect.bottom = (std::max)(needRect.bottom, static_cast<LONG>(std::ceil(cb.cards[i].rect[3] + padPx)));
            }
            needRect.left   = (std::clamp)(needRect.left,   0L, static_cast<LONG>(blurW_));
            needRect.top    = (std::clamp)(needRect.top,    0L, static_cast<LONG>(blurH_));
            needRect.right  = (std::clamp)(needRect.right,  0L, static_cast<LONG>(blurW_));
            needRect.bottom = (std::clamp)(needRect.bottom, 0L, static_cast<LONG>(blurH_));

            bool covered = !dirtyRef &&
                           (regionRef.left <= needRect.left &&
                            regionRef.top <= needRect.top &&
                            regionRef.right >= needRect.right &&
                            regionRef.bottom >= needRect.bottom);

            if (!covered && needRect.right > needRect.left && needRect.bottom > needRect.top) {
                int vPad = static_cast<int>(std::ceil((std::max)(12.0f, cb.blurPx * 3.5f) + 6.0f));
                RECT hScissor{
                    needRect.left,
                    (std::max)(0L, needRect.top - vPad),
                    needRect.right,
                    (std::min)(static_cast<LONG>(blurH_), needRect.bottom + vPad)
                };

                d3dCtx_->RSSetState(rsScissor_.get());
                d3dCtx_->RSSetViewports(1, &vpBlur);
                d3dCtx_->PSSetShader(psBlur_.get(), nullptr, 0);

                cb.blurDir[0] = 1.0f; cb.blurDir[1] = 0.0f;
                UpdateCB(cb);
                ID3D11RenderTargetView* rtvTmp = blurTmpRtv_.get();
                d3dCtx_->OMSetRenderTargets(1, &rtvTmp, nullptr);
                d3dCtx_->RSSetScissorRects(1, &hScissor);
                ID3D11ShaderResourceView* srvs1[2] = {accumCaptureSrv_.get(), nullptr};
                d3dCtx_->PSSetShaderResources(0, 2, srvs1);
                d3dCtx_->Draw(3, 0);
                d3dCtx_->PSSetShaderResources(0, 2, nullSrvs);

                cb.blurDir[0] = 0.0f; cb.blurDir[1] = 1.0f;
                UpdateCB(cb);
                ID3D11RenderTargetView* rtvBlur = blurRtv_.get();
                d3dCtx_->OMSetRenderTargets(1, &rtvBlur, nullptr);
                d3dCtx_->RSSetScissorRects(1, &needRect);
                ID3D11ShaderResourceView* srvs2[2] = {blurTmpSrv_.get(), nullptr};
                d3dCtx_->PSSetShaderResources(0, 2, srvs2);
                d3dCtx_->Draw(3, 0);
                d3dCtx_->PSSetShaderResources(0, 2, nullSrvs);

                d3dCtx_->RSSetState(nullptr);

                regionRef = needRect;
                dirtyRef = false;
            } else {
                UpdateCB(cb);
            }
        } else {
            UpdateCB(cb);
            dirtyRef = false;
        }

        // Tight scissored composite around active cards + shadows (computed BEFORE clear for ClearView)
        int shadowPad = static_cast<int>(std::ceil((std::max)(cb.shadowRadiusPx * 2.0f, 8.0f) + 6.0f * dpiScale_));
        RECT compScissor{static_cast<LONG>(vpW), static_cast<LONG>(vpH), 0, 0};
        for (uint32_t i = 0; i < count; ++i) {
            LONG l = static_cast<LONG>(std::floor(cb.cards[i].rect[0] - vpOriginX)) - shadowPad;
            LONG t = static_cast<LONG>(std::floor(cb.cards[i].rect[1] - vpOriginY)) - shadowPad;
            LONG r = static_cast<LONG>(std::ceil(cb.cards[i].rect[2] - vpOriginX)) + shadowPad;
            LONG b = static_cast<LONG>(std::ceil(cb.cards[i].rect[3] - vpOriginY)) + shadowPad;
            compScissor.left   = (std::min)(compScissor.left,   l);
            compScissor.top    = (std::min)(compScissor.top,    t);
            compScissor.right  = (std::max)(compScissor.right,  r);
            compScissor.bottom = (std::max)(compScissor.bottom, b);
        }
        compScissor.left   = (std::clamp)(compScissor.left,   0L, static_cast<LONG>(vpW));
        compScissor.top    = (std::clamp)(compScissor.top,    0L, static_cast<LONG>(vpH));
        compScissor.right  = (std::clamp)(compScissor.right,  0L, static_cast<LONG>(vpW));
        compScissor.bottom = (std::clamp)(compScissor.bottom, 0L, static_cast<LONG>(vpH));

        const float clearCol[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        d3dCtx_->OMSetRenderTargets(1, &targetRtv, nullptr);
        if (d3dCtx1_ && clearState && clearState->fullClearsLeft == 0) {
            clearState->Expand(compScissor);
            if (clearState->hasSessionRect &&
                clearState->sessionRect.right > clearState->sessionRect.left &&
                clearState->sessionRect.bottom > clearState->sessionRect.top) {
                d3dCtx1_->ClearView(targetRtv, clearCol, &clearState->sessionRect, 1);
            }
        } else {
            d3dCtx_->ClearRenderTargetView(targetRtv, clearCol);
            if (clearState) {
                if (clearState->fullClearsLeft > 0) clearState->fullClearsLeft--;
                clearState->Expand(compScissor);
            }
        }
        d3dCtx_->RSSetViewports(1, &vpOut);

        if (compScissor.right > compScissor.left && compScissor.bottom > compScissor.top) {
            d3dCtx_->RSSetState(rsScissor_.get());
            d3dCtx_->RSSetScissorRects(1, &compScissor);
            d3dCtx_->PSSetShader(psComposite_.get(), nullptr, 0);
            ID3D11ShaderResourceView* srvs3[2] = {accumCaptureSrv_.get(), useInline ? nullptr : blurSrv_.get()};
            d3dCtx_->PSSetShaderResources(0, 2, srvs3);
            d3dCtx_->Draw(3, 0);
            d3dCtx_->PSSetShaderResources(0, 2, nullSrvs);
            d3dCtx_->RSSetState(nullptr);
        }

        HRESULT phr = swapChain->Present(0, 0);
        if (FAILED(phr)) {
            perfPresentBusy_.fetch_add(1);
            if (!presentFailLogged_) {
                presentFailLogged_ = true;
                LogLine(true, L"WARN: Present(0,0) failed hr=0x%08X", static_cast<uint32_t>(phr));
            }
        }
    }

    bool UpdateMonitorMetrics(HMONITOR hMon) {
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(hMon, &mi)) return false;
        monRect_ = mi.rcMonitor;
        monW_ = monRect_.right - monRect_.left;
        monH_ = monRect_.bottom - monRect_.top;
        blurW_ = (std::max)(1, monW_);
        blurH_ = (std::max)(1, monH_);

        using GetDpiForMonitor_t = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static auto pGetDpi = reinterpret_cast<GetDpiForMonitor_t>(
            GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor"));
        UINT dx = 96, dy = 96;
        if (pGetDpi && SUCCEEDED(pGetDpi(hMon, 0, &dx, &dy)) && dx > 0) {
            dpiScale_ = static_cast<float>(dx) / 96.0f;
        } else {
            dpiScale_ = static_cast<float>(GetDpiForSystem()) / 96.0f;
        }

        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        RECT tr{};
        if (tray && GetWindowRect(tray, &tr) &&
            tr.top > monRect_.top + 200 && tr.top < monRect_.bottom &&
            tr.left < monRect_.right && tr.right > monRect_.left) {
            popupH_ = tr.top - monRect_.top;
            tbTop_ = (std::max)(static_cast<int>(monRect_.top),
                                static_cast<int>(tr.top) - static_cast<int>(std::lround(6.0f * dpiScale_)));
            tbH_ = monRect_.bottom - tbTop_;
        } else {
            popupH_ = monH_;
            tbH_ = static_cast<int>(std::lround(60.0f * dpiScale_));
            tbTop_ = monRect_.bottom - tbH_;
        }
        tbCapTop_ = (std::max)(0, (tbTop_ - static_cast<int>(monRect_.top)) - static_cast<int>(std::ceil(36.0f * dpiScale_)));
        tbCapH_ = (std::max)(1, monH_ - tbCapTop_);
        diffW_ = (std::max)(1, (monW_ + 3) / 4);
        diffH_ = (std::max)(1, (tbCapH_ + 3) / 4);
        popupDiffW_ = (std::max)(1, (monW_ + 3) / 4);
        popupDiffH_ = (std::max)(1, (popupH_ + 3) / 4);
        return monW_ > 0 && monH_ > 0;
    }

    bool InitD3D11() {
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        D3D_FEATURE_LEVEL fl{};
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            d3dDevice_.put(), &fl, d3dCtx_.put());
        if (FAILED(hr)) return false;

        d3dCtx1_ = d3dCtx_.try_as<ID3D11DeviceContext1>();
        LogLine(logEnabled_, L"D3D11.1 ClearView available=%d", d3dCtx1_ ? 1 : 0);

        auto dxgiDev = d3dDevice_.as<IDXGIDevice>();
        if (auto mt = d3dDevice_.try_as<ID3D10Multithread>()) {
            mt->SetMultithreadProtected(TRUE);
            LogLine(logEnabled_, L"D3D11 ID3D10Multithread protection enabled");
        }
        HRESULT gpuPrioHr = dxgiDev->SetGPUThreadPriority(5);
        LogLine(logEnabled_, L"GPUThreadPriority(5) hr=0x%08X", static_cast<uint32_t>(gpuPrioHr));
        if (auto dxgiDev1 = d3dDevice_.try_as<IDXGIDevice1>()) {
            HRESULT latHr = dxgiDev1->SetMaximumFrameLatency(2);
            LogLine(logEnabled_, L"DXGI SetMaximumFrameLatency(2) hr=0x%08X", static_cast<uint32_t>(latHr));
        }
        winrt::com_ptr<IDXGIAdapter> logAdapter;
        if (SUCCEEDED(dxgiDev->GetAdapter(logAdapter.put()))) {
            DXGI_ADAPTER_DESC ad{};
            if (SUCCEEDED(logAdapter->GetDesc(&ad))) {
                LogLine(logEnabled_, L"D3D11 GPU Adapter: %s", ad.Description);
            }
        }
        winrt::com_ptr<::IInspectable> inspectable;
        hr = CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.get(), inspectable.put());
        if (FAILED(hr)) return false;
        winrtD3DDevice_ = inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(GlassCB);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(d3dDevice_->CreateBuffer(&cbd, nullptr, cb_.put()))) return false;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(d3dDevice_->CreateSamplerState(&sd, sampler_.put()))) return false;

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = FALSE;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(d3dDevice_->CreateBlendState(&bd, blendNone_.put()))) return false;

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.ScissorEnable = TRUE;
        rd.DepthClipEnable = TRUE;
        if (FAILED(d3dDevice_->CreateRasterizerState(&rd, rsScissor_.put()))) return false;
        return true;
    }

    bool CompileShaders() {
        auto compile = [&](const char* entry, const char* target, winrt::com_ptr<ID3DBlob>& outBlob) -> bool {
            winrt::com_ptr<ID3DBlob> err;
            HRESULT hr = D3DCompile(
                kLiquidGlassHlsl, std::strlen(kLiquidGlassHlsl), "LiquidGlassV3.hlsl",
                nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                outBlob.put(), err.put());
            if (FAILED(hr)) {
                const char* msg = err ? static_cast<const char*>(err->GetBufferPointer()) : "unknown";
                LogLine(true, L"ERROR: HLSL(%S) failed: %S", entry, msg);
                return false;
            }
            return true;
        };
        winrt::com_ptr<ID3DBlob> vsBlob, blurBlob, compBlob, diffBlob;
        if (!compile("VSMain", "vs_5_0", vsBlob)) return false;
        if (!compile("PSBlur", "ps_5_0", blurBlob)) return false;
        if (!compile("PSComposite", "ps_5_0", compBlob)) return false;
        if (!compile("PSDiff", "ps_5_0", diffBlob)) return false;
        if (FAILED(d3dDevice_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, vs_.put()))) return false;
        if (FAILED(d3dDevice_->CreatePixelShader(blurBlob->GetBufferPointer(), blurBlob->GetBufferSize(), nullptr, psBlur_.put()))) return false;
        if (FAILED(d3dDevice_->CreatePixelShader(compBlob->GetBufferPointer(), compBlob->GetBufferSize(), nullptr, psComposite_.put()))) return false;
        if (FAILED(d3dDevice_->CreatePixelShader(diffBlob->GetBufferPointer(), diffBlob->GetBufferSize(), nullptr, psDiff_.put()))) return false;
        LogLine(logEnabled_, L"HLSL v3.18 shaders compiled cleanly");
        return true;
    }

    bool InitCompositionAndSwapChains() {
        auto dxgiDev = d3dDevice_.as<IDXGIDevice>();
        if (FAILED(DCompositionCreateDevice(dxgiDev.get(), IID_PPV_ARGS(dcompDevice_.put())))) return false;
        if (FAILED(dcompDevice_->CreateTargetForHwnd(overlayHwnd_, TRUE, dcompTargetPopup_.put()))) return false;
        if (FAILED(dcompDevice_->CreateVisual(dcompVisualPopup_.put()))) return false;
        if (FAILED(dcompDevice_->CreateTargetForHwnd(tbHwnd_, TRUE, dcompTargetTb_.put()))) return false;
        if (FAILED(dcompDevice_->CreateVisual(dcompVisualTb_.put()))) return false;

        if (!ResizeSwapChainsAndTargetsLocked()) return false;
        dcompTargetPopup_->SetRoot(dcompVisualPopup_.get());
        dcompTargetTb_->SetRoot(dcompVisualTb_.get());
        dcompDevice_->Commit();
        LogLine(logEnabled_, L"Dual DirectComposition triple-buffered swapchains ready (popup + taskbar strip)");
        return true;
    }

    void ReleaseTargetsLocked() {
        accumInitialized_ = false;
        hasLastTbSnap_ = false;
        idleSnapFresh_ = false;
        activeDiffPending_ = false;
        idleDiffInFlight_.store(false);
        hasLastPopupSnap_ = false;
        popupIdleSnapFresh_ = false;
        popupActiveDiffPending_ = false;
        popupIdleDiffInFlight_.store(false);
        popupClearState_.Reset();
        tbClearState_.Reset();
        popupBackRtv_ = nullptr;
        tbBackRtv_ = nullptr;
        accumCaptureTex_ = nullptr;
        accumCaptureSrv_ = nullptr;
        blurTmpTex_ = nullptr; blurTmpRtv_ = nullptr; blurTmpSrv_ = nullptr;
        blurTex_ = nullptr; blurRtv_ = nullptr; blurSrv_ = nullptr;
        lastTbSnapTex_ = nullptr; lastTbSnapSrv_ = nullptr;
        diffRtTex_ = nullptr; diffRtv_ = nullptr;
        diffQueries_[0] = nullptr; diffQueries_[1] = nullptr;
        popupSnapTex_ = nullptr; popupSnapSrv_ = nullptr;
        popupDiffRtTex_ = nullptr; popupDiffRtv_ = nullptr;
        popupDiffQueries_[0] = nullptr; popupDiffQueries_[1] = nullptr;
        tsDisjoint_ = nullptr; tsStart_ = nullptr; tsEnd_ = nullptr;
        blurDirtyPopup_ = true;
        blurredRegionPopup_ = RECT{0, 0, 0, 0};
        blurDirtyTb_ = true;
        blurredRegionTb_ = RECT{0, 0, 0, 0};
    }

    bool MakeSwapChainLocked(int w, int h, winrt::com_ptr<IDXGISwapChain1>& sc,
                             winrt::com_ptr<IDCompositionVisual>& vis,
                             winrt::com_ptr<ID3D11RenderTargetView>& rtv) {
        if (!sc) {
            auto dxgiDev = d3dDevice_.as<IDXGIDevice>();
            winrt::com_ptr<IDXGIAdapter> adapter;
            if (FAILED(dxgiDev->GetAdapter(adapter.put()))) return false;
            winrt::com_ptr<IDXGIFactory2> factory;
            if (FAILED(adapter->GetParent(IID_PPV_ARGS(factory.put())))) return false;

            DXGI_SWAP_CHAIN_DESC1 scd{};
            scd.Width = static_cast<UINT>(w);
            scd.Height = static_cast<UINT>(h);
            scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            scd.SampleDesc.Count = 1;
            scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scd.BufferCount = 3;
            scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            scd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
            scd.Flags = 0;

            HRESULT scHr = factory->CreateSwapChainForComposition(d3dDevice_.get(), &scd, nullptr, sc.put());
            if (FAILED(scHr)) {
                scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
                if (FAILED(factory->CreateSwapChainForComposition(d3dDevice_.get(), &scd, nullptr, sc.put()))) return false;
                LogLine(logEnabled_, L"SwapChain %dx%d buf=3 using FLIP_SEQUENTIAL fallback (discard hr=0x%08X)",
                        w, h, static_cast<uint32_t>(scHr));
            } else {
                LogLine(logEnabled_, L"SwapChain %dx%d buf=3 FLIP_DISCARD waitable=0 ready", w, h);
            }

            vis->SetContent(sc.get());
            dcompDirty_ = true;
        } else {
            if (FAILED(sc->ResizeBuffers(3, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_B8G8R8A8_UNORM, 0))) return false;
        }
        winrt::com_ptr<ID3D11Texture2D> backBuf;
        if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(backBuf.put())))) return false;
        if (FAILED(d3dDevice_->CreateRenderTargetView(backBuf.get(), nullptr, rtv.put()))) return false;
        return true;
    }

    bool ResizeSwapChainsAndTargetsLocked() {
        if (swapChainPopup_ && swapChainTb_ && accumCaptureTex_ && swapW_ == monW_ && swapH_ == monH_ &&
            swapPopupH_ == popupH_ && swapTbH_ == tbH_) return true;
        ReleaseTargetsLocked();
        if (!MakeSwapChainLocked(monW_, popupH_, swapChainPopup_, dcompVisualPopup_, popupBackRtv_)) return false;
        if (!MakeSwapChainLocked(monW_, tbH_, swapChainTb_, dcompVisualTb_, tbBackRtv_)) return false;

        // Persistent monitor-sized accumulation texture for ReportAndRender dirty-rect updates
        D3D11_TEXTURE2D_DESC ad{};
        ad.Width = static_cast<UINT>(monW_);
        ad.Height = static_cast<UINT>(monH_);
        ad.MipLevels = 1;
        ad.ArraySize = 1;
        ad.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        ad.SampleDesc.Count = 1;
        ad.Usage = D3D11_USAGE_DEFAULT;
        ad.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3dDevice_->CreateTexture2D(&ad, nullptr, accumCaptureTex_.put()))) return false;
        if (FAILED(d3dDevice_->CreateShaderResourceView(accumCaptureTex_.get(), nullptr, accumCaptureSrv_.put()))) return false;

        // Taskbar strip snapshot texture (B8G8R8A8, SRV only)
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = static_cast<UINT>(monW_);
        sd.Height = static_cast<UINT>(tbCapH_);
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_DEFAULT;
        sd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3dDevice_->CreateTexture2D(&sd, nullptr, lastTbSnapTex_.put()))) return false;
        if (FAILED(d3dDevice_->CreateShaderResourceView(lastTbSnapTex_.get(), nullptr, lastTbSnapSrv_.put()))) return false;

        // Quarter-res diff render target (R8_UNORM, RT only)
        D3D11_TEXTURE2D_DESC dd{};
        dd.Width = static_cast<UINT>(diffW_);
        dd.Height = static_cast<UINT>(diffH_);
        dd.MipLevels = 1;
        dd.ArraySize = 1;
        dd.Format = DXGI_FORMAT_R8_UNORM;
        dd.SampleDesc.Count = 1;
        dd.Usage = D3D11_USAGE_DEFAULT;
        dd.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(d3dDevice_->CreateTexture2D(&dd, nullptr, diffRtTex_.put()))) return false;
        if (FAILED(d3dDevice_->CreateRenderTargetView(diffRtTex_.get(), nullptr, diffRtv_.put()))) return false;

        D3D11_QUERY_DESC qd{};
        qd.Query = D3D11_QUERY_OCCLUSION;
        d3dDevice_->CreateQuery(&qd, diffQueries_[0].put());
        d3dDevice_->CreateQuery(&qd, diffQueries_[1].put());

        D3D11_QUERY_DESC djDesc{}; djDesc.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        D3D11_QUERY_DESC tsDesc{}; tsDesc.Query = D3D11_QUERY_TIMESTAMP;
        d3dDevice_->CreateQuery(&djDesc, tsDisjoint_.put());
        d3dDevice_->CreateQuery(&tsDesc, tsStart_.put());
        d3dDevice_->CreateQuery(&tsDesc, tsEnd_.put());

        swapW_ = monW_;
        swapH_ = monH_;
        swapPopupH_ = popupH_;
        swapTbH_ = tbH_;
        blurDirtyPopup_ = true;
        blurredRegionPopup_ = RECT{0, 0, 0, 0};
        blurDirtyTb_ = true;
        blurredRegionTb_ = RECT{0, 0, 0, 0};
        hasLastTbSnap_ = false;
        if (dcompDirty_ && dcompDevice_) {
            dcompDevice_->Commit();
            dcompDirty_ = false;
        }
        return true;
    }

    void UpdateCB(const GlassCB& cb) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(d3dCtx_->Map(cb_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            d3dCtx_->Unmap(cb_.get(), 0);
        }
    }

    bool logEnabled_ = true;
    static inline LiquidGlassRenderer* s_instance_ = nullptr;
    std::atomic<bool> captureFrozen_{false};
    std::atomic<bool> needCaptureResync_{false};
    std::atomic<bool> stoppingCapture_{false};
    std::atomic<int> callbacksInFlight_{0};
    std::atomic<bool> selfTestWatchDirty_{false};
    std::atomic<bool> selfTestSawTbDirty_{false};
    uint64_t snapStartMs_ = 0;
    GetWindowBand_t pGetWindowBand_ = nullptr;

    HWND overlayHwnd_ = nullptr;
    HWND tbHwnd_ = nullptr;
    HANDLE frameEvent_ = nullptr;
    HWND lastPopupInsertAfter_ = nullptr;
    HWND lastTbInsertAfter_ = nullptr;
    uint64_t lastTbZLogMs_ = 0;
    std::atomic<bool> popupShown_{false};
    std::atomic<bool> tbShown_{false};
    std::atomic<bool> tbUiAnimating_{false};
    std::atomic<bool> popupUiAnimating_{false};
    bool dcompDirty_ = false;
    bool forceReportOnly_ = false;
    int configuredDirtyMode_ = -1;

    RECT monRect_{};
    int monW_ = 0, monH_ = 0;
    int popupH_ = 0;
    int tbTop_ = 0, tbH_ = 90;
    int tbCapTop_ = 0, tbCapH_ = 126;
    int diffW_ = 1, diffH_ = 1;
    int popupDiffW_ = 1, popupDiffH_ = 1;
    int blurW_ = 0, blurH_ = 0;
    int swapW_ = 0, swapH_ = 0, swapPopupH_ = 0, swapTbH_ = 0;
    float dpiScale_ = 1.0f;

    SmoothedPill dockSmooth_{};
    SmoothedPill traySmooth_{};
    SwapClearState popupClearState_{};
    SwapClearState tbClearState_{};
    std::vector<PanelCard> cachedTbCards_;
    std::vector<PanelCard> lastPopupOutCards_;
    RECT cachedPopupDirtyBounds_{0, 0, 0, 0};
    bool hasPopupDirtyBounds_ = false;
    GlassConfig cachedCfg_{};

    HMONITOR activeMonitor_ = nullptr;
    bool capturing_ = false;
    bool borderlessOk_ = false;
    bool presentFailLogged_ = false;
    std::atomic<bool> hasFrame_{false};
    std::atomic<uint64_t> frameSeq_{0};
    std::atomic<uint64_t> popupDirtySeq_{0};
    std::atomic<uint64_t> wgcArrivedCount_{0};
    std::atomic<uint64_t> tbRenderedCount_{0};
    std::atomic<uint64_t> tbSkippedDirtyCount_{0};
    std::atomic<uint64_t> tbSkippedIdleCount_{0};
    std::atomic<uint64_t> popupRenderedCount_{0};
    std::atomic<uint64_t> popupSkippedIdleCount_{0};
    std::atomic<uint64_t> perfPresentBusy_{0};
    std::atomic<bool> idleDiffInFlight_{false};
    std::atomic<bool> popupIdleDiffInFlight_{false};

    uint64_t activeFrameSeq_ = static_cast<uint64_t>(-1);
    int64_t activeFrameTime100ns_ = 0;
    bool accumInitialized_ = false;
    bool frame0Logged_ = false;
    bool frame0Full_ = false;
    bool lastInlineBlurUsed_ = true;
    bool hasLastTbSnap_ = false;
    bool idleSnapFresh_ = false;
    uint64_t tbActiveUntilMs_ = 0;
    bool activeDiffPending_ = false;
    uint64_t lastActiveDiffCheckMs_ = 0;
    bool hasLastPopupSnap_ = false;
    bool popupIdleSnapFresh_ = false;
    uint64_t popupActiveUntilMs_ = 0;
    uint64_t popupAnimUntilMs_ = 0;
    bool popupActiveDiffPending_ = false;
    uint64_t lastPopupActiveDiffCheckMs_ = 0;
    uint64_t lastPopupRenderedDirtySeq_ = 0;
    uint64_t lastPopupRenderMs_ = 0;
    uint64_t perfStartMs_ = 0;
    uint64_t perfNextLogMs_ = 0;
    double perfCapAgeSumMs_ = 0.0;
    uint64_t perfCapAgeSamples_ = 0;
    double perfRenderCpuSumMs_ = 0.0;
    uint64_t perfRenderSamples_ = 0;

    bool blurDirtyPopup_ = true;
    RECT blurredRegionPopup_{0, 0, 0, 0};
    bool blurDirtyTb_ = true;
    RECT blurredRegionTb_{0, 0, 0, 0};
    std::mutex d3dMutex_;
    std::mutex wakePidMutex_;
    std::vector<uint32_t> wakePids_;

    winrt::com_ptr<ID3D11Device> d3dDevice_;
    winrt::com_ptr<ID3D11DeviceContext> d3dCtx_;
    winrt::com_ptr<ID3D11DeviceContext1> d3dCtx1_;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice winrtD3DDevice_{nullptr};
    winrt::com_ptr<IDCompositionDevice> dcompDevice_;

    winrt::com_ptr<IDXGISwapChain1> swapChainPopup_;
    winrt::com_ptr<IDCompositionTarget> dcompTargetPopup_;
    winrt::com_ptr<IDCompositionVisual> dcompVisualPopup_;
    winrt::com_ptr<ID3D11RenderTargetView> popupBackRtv_;

    winrt::com_ptr<IDXGISwapChain1> swapChainTb_;
    winrt::com_ptr<IDCompositionTarget> dcompTargetTb_;
    winrt::com_ptr<IDCompositionVisual> dcompVisualTb_;
    winrt::com_ptr<ID3D11RenderTargetView> tbBackRtv_;

    winrt::com_ptr<ID3D11Buffer> cb_;
    winrt::com_ptr<ID3D11SamplerState> sampler_;
    winrt::com_ptr<ID3D11BlendState> blendNone_;
    winrt::com_ptr<ID3D11RasterizerState> rsScissor_;
    winrt::com_ptr<ID3D11VertexShader> vs_;
    winrt::com_ptr<ID3D11PixelShader> psBlur_;
    winrt::com_ptr<ID3D11PixelShader> psComposite_;
    winrt::com_ptr<ID3D11PixelShader> psDiff_;

    winrt::com_ptr<ID3D11Texture2D> accumCaptureTex_;
    winrt::com_ptr<ID3D11ShaderResourceView> accumCaptureSrv_;
    winrt::com_ptr<ID3D11Texture2D> blurTmpTex_;
    winrt::com_ptr<ID3D11RenderTargetView> blurTmpRtv_;
    winrt::com_ptr<ID3D11ShaderResourceView> blurTmpSrv_;
    winrt::com_ptr<ID3D11Texture2D> blurTex_;
    winrt::com_ptr<ID3D11RenderTargetView> blurRtv_;
    winrt::com_ptr<ID3D11ShaderResourceView> blurSrv_;
    winrt::com_ptr<ID3D11Texture2D> lastTbSnapTex_;
    winrt::com_ptr<ID3D11ShaderResourceView> lastTbSnapSrv_;
    winrt::com_ptr<ID3D11Texture2D> diffRtTex_;
    winrt::com_ptr<ID3D11RenderTargetView> diffRtv_;
    winrt::com_ptr<ID3D11Query> diffQueries_[2];
    winrt::com_ptr<ID3D11Texture2D> popupSnapTex_;
    winrt::com_ptr<ID3D11ShaderResourceView> popupSnapSrv_;
    winrt::com_ptr<ID3D11Texture2D> popupDiffRtTex_;
    winrt::com_ptr<ID3D11RenderTargetView> popupDiffRtv_;
    winrt::com_ptr<ID3D11Query> popupDiffQueries_[2];
    winrt::com_ptr<ID3D11Query> tsDisjoint_;
    winrt::com_ptr<ID3D11Query> tsStart_;
    winrt::com_ptr<ID3D11Query> tsEnd_;

    winrt::Windows::Graphics::Capture::GraphicsCaptureItem captureItem_{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool framePool_{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession captureSession_{nullptr};
    winrt::event_token frameArrivedToken_{};
};

} // namespace lgp
