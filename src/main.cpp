#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <cstring>
#include <string>
#include <vector>

#include "config.hpp"
#include "panel_ipc.hpp"
#include "renderer.hpp"

#ifndef WM_TRAYICON
#define WM_TRAYICON (WM_APP + 100)
#endif

static constexpr UINT kAppIconId = 101;

enum TrayMenuCmd {
    ID_TRAY_TOGGLE = 1001,
    ID_TRAY_RELOAD = 1002,
    ID_TRAY_OPEN_CONFIG = 1003,
    ID_TRAY_RESET_DEFAULTS = 1004,
    ID_TRAY_OPEN_LOG = 1005,
    ID_TRAY_EXIT = 1006,
};

static bool CardsEqual(const std::vector<lgp::PanelCard>& a, const std::vector<lgp::ActiveCard>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const auto& x = a[i];
        const auto& y = b[i].card;
        if (x.kind != y.kind || x.left != y.left || x.top != y.top ||
            x.right != y.right || x.bottom != y.bottom) {
            return false;
        }
    }
    return true;
}

struct AppState {
    lgp::GlassConfig cfg;
    FILETIME cfgMtime{};
    lgp::LiquidGlassRenderer renderer;
    lgp::PanelBridgeReader bridge;
    bool paused = false;
    bool quit = false;
    uint64_t lastAnyCardMs = 0;
    bool lastTbAnimating = false;
    bool forceTbRedraw = false;
    bool forcePopupRedraw = false;
    std::vector<lgp::PanelCard> lastTbCards;
    size_t lastConnCount = static_cast<size_t>(-1);
    NOTIFYICONDATAW nid{};
    bool trayAdded = false;
    HWND lastShellTrayHwnd = nullptr;
};

static AppState* g_app = nullptr;
static UINT g_wmTaskbarCreated = 0;

static LRESULT CALLBACK TrayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_wmTaskbarCreated != 0 && msg == g_wmTaskbarCreated && g_app && g_app->nid.hWnd) {
        BOOL ok = Shell_NotifyIconW(NIM_ADD, &g_app->nid);
        if (!ok) ok = Shell_NotifyIconW(NIM_MODIFY, &g_app->nid);
        g_app->trayAdded = (ok != FALSE);
        g_app->lastShellTrayHwnd = FindWindowW(L"Shell_TrayWnd", nullptr);
        lgp::LogLine(g_app->cfg.logDiagnostics, L"Tray icon re-added on TaskbarCreated: ok=%d shellTray=0x%p",
                     ok ? 1 : 0, g_app->lastShellTrayHwnd);
        return 0;
    }
    if (msg == WM_TRAYICON && lp == WM_RBUTTONUP && g_app) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, ID_TRAY_TOGGLE,
                    (g_app->cfg.enabled && !g_app->paused) ? L"Pause Liquid Glass" : L"Resume Liquid Glass");
        AppendMenuW(menu, MF_STRING, ID_TRAY_RELOAD, L"Reload config.json");
        AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN_CONFIG, L"Open config.json");
        AppendMenuW(menu, MF_STRING, ID_TRAY_RESET_DEFAULTS, L"Reset to Defaults");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN_LOG, L"Open renderer.log");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"Exit");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);

        switch (cmd) {
            case ID_TRAY_TOGGLE:
                g_app->paused = !g_app->paused;
                if (g_app->paused) g_app->renderer.StopCapture();
                lgp::LogLine(g_app->cfg.logDiagnostics, L"Tray toggle: paused=%d", g_app->paused ? 1 : 0);
                break;
            case ID_TRAY_RELOAD:
                g_app->cfg.LoadOrCreate();
                g_app->cfgMtime = lgp::GlassConfig::GetFileMtime(lgp::GlassConfig::DefaultConfigPath());
                g_app->renderer.UpdateConfig(g_app->cfg);
                g_app->renderer.InvalidateBlur();
                g_app->forceTbRedraw = true;
                g_app->forcePopupRedraw = true;
                lgp::LogLine(g_app->cfg.logDiagnostics, L"Config reloaded (blur=%.1f, refr=%.1f, bezel=%.1f, disp=%.3f, sat=%.2f)",
                             g_app->cfg.blurRadiusDip, g_app->cfg.refractionStrengthDip,
                             g_app->cfg.bezelWidthDip, g_app->cfg.dispersion, g_app->cfg.saturation);
                break;
            case ID_TRAY_OPEN_CONFIG:
                ShellExecuteW(nullptr, L"open", lgp::GlassConfig::DefaultConfigPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                break;
            case ID_TRAY_RESET_DEFAULTS: {
                int ans = MessageBoxW(
                    nullptr,
                    L"Reset config.json to default values?\n\u662f\u5426\u5c06 config.json \u6062\u590d\u4e3a\u9ed8\u8ba4\u503c\uff1f",
                    L"Liquid Glass",
                    MB_YESNO | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND);
                if (ans == IDYES) {
                    g_app->cfg = lgp::GlassConfig{};
                    g_app->paused = false;
                    bool saved = g_app->cfg.Save();
                    g_app->cfgMtime = lgp::GlassConfig::GetFileMtime(lgp::GlassConfig::DefaultConfigPath());
                    g_app->renderer.UpdateConfig(g_app->cfg);
                    g_app->renderer.InvalidateBlur();
                    g_app->forceTbRedraw = true;
                    g_app->forcePopupRedraw = true;
                    lgp::LogLine(g_app->cfg.logDiagnostics,
                                 L"Config reset to defaults (saved=%d, blur=%.1f, refr=%.1f, bezel=%.1f, disp=%.3f, sat=%.2f)",
                                 saved ? 1 : 0, g_app->cfg.blurRadiusDip, g_app->cfg.refractionStrengthDip,
                                 g_app->cfg.bezelWidthDip, g_app->cfg.dispersion, g_app->cfg.saturation);
                }
                break;
            }
            case ID_TRAY_OPEN_LOG:
                ShellExecuteW(nullptr, L"open", lgp::GlassConfig::DefaultLogPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                break;
            case ID_TRAY_EXIT:
                g_app->quit = true;
                break;
        }
        return 0;
    }
    if (msg == WM_DESTROY) {
        if (g_app) g_app->quit = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool HasArg(LPWSTR cmdLine, const wchar_t* flag) {
    return cmdLine && wcsstr(cmdLine, flag) != nullptr;
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR lpCmdLine, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    timeBeginPeriod(1);
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    bool selfTest = HasArg(lpCmdLine, L"--self-test");
    if (selfTest) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE* f = nullptr;
            freopen_s(&f, "CONOUT$", "w", stdout);
            freopen_s(&f, "CONOUT$", "w", stderr);
        }
    }

    HANDLE hMutex = nullptr;
    if (!selfTest) {
        hMutex = CreateMutexW(nullptr, TRUE, L"Local\\LiquidGlassPanels_SingleInstance");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            if (hMutex) CloseHandle(hMutex);
            return 0;
        }
    }

    AppState app;
    g_app = &app;
    app.cfg.LoadOrCreate();
    app.cfgMtime = lgp::GlassConfig::GetFileMtime(lgp::GlassConfig::DefaultConfigPath());

    lgp::LogLine(app.cfg.logDiagnostics, L"=== LiquidGlassPanels v3.9 starting (selfTest=%d) ===", selfTest ? 1 : 0);

    if (!app.renderer.Init(hInstance, app.cfg)) {
        lgp::LogLine(true, L"FATAL: renderer.Init failed");
        timeEndPeriod(1);
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    if (selfTest) {
        bool clickOk = app.renderer.VerifyClickThrough();
        bool zOrderOk = app.renderer.VerifyTaskbarZOrderRecovery();
        HMONITOR hMon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        bool capOk = app.renderer.EnsureCaptureStarted(hMon);
        bool frameOk = capOk && app.renderer.WaitForFirstFrame(2500);
        bool borderlessOk = app.renderer.BorderlessConfirmed();
        bool diffOk = false;
        if (frameOk) {
            lgp::ActiveCard dummy{};
            dummy.card.left = 100;
            dummy.card.top = 100;
            dummy.card.right = 400;
            dummy.card.bottom = 300;
            dummy.card.cornerRadiusPx = 36.0f;
            dummy.card.opacity = 0.0f;
            dummy.card.kind = lgp::PANEL_START;
            dummy.card.flags = 1u;
            bool dummyAnim = false;
            app.renderer.RenderPopupCards({dummy}, app.cfg, true, dummyAnim);
            app.renderer.CommitIfNeeded();
            app.renderer.HidePopupOverlay();

            diffOk = app.renderer.RunSelfTestBench(app.cfg);
        }
        app.renderer.StopCapture();

        HICON hTestIcon = static_cast<HICON>(LoadImageW(
            hInstance, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
        bool iconOk = (hTestIcon != nullptr);
        if (hTestIcon) DestroyIcon(hTestIcon);

        bool cfgOk = lgp::GlassConfig::SelfTestCommentParser();
        lgp::LogLine(true, L"SELF-TEST v3 RESULT: capture=%d frame=%d borderless=%d clickThrough=%d zOrder=%d diff=%d icon=%d cfg=%d",
                     capOk ? 1 : 0, frameOk ? 1 : 0, borderlessOk ? 1 : 0, clickOk ? 1 : 0, zOrderOk ? 1 : 0, diffOk ? 1 : 0, iconOk ? 1 : 0, cfgOk ? 1 : 0);
        app.renderer.Shutdown();
        timeEndPeriod(1);
        if (!clickOk) return 3;
        if (!diffOk) return 4;
        if (!iconOk) return 5;
        if (!cfgOk) return 6;
        if (!zOrderOk) return 7;
        return (capOk && frameOk && borderlessOk) ? 0 : 2;
    }

    // Create hidden tray message window with embedded Liquid Glass icon
    int smCx = GetSystemMetrics(SM_CXSMICON);
    int smCy = GetSystemMetrics(SM_CYSMICON);
    int bigCx = GetSystemMetrics(SM_CXICON);
    int bigCy = GetSystemMetrics(SM_CYICON);

    HICON hTrayIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON, smCx, smCy, LR_DEFAULTCOLOR));
    bool ownsTrayIcon = (hTrayIcon != nullptr);
    HICON hBigIcon = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON, bigCx, bigCy, LR_DEFAULTCOLOR));
    bool ownsBigIcon = (hBigIcon != nullptr);

    if (!hTrayIcon) {
        hTrayIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(kAppIconId));
        if (!hTrayIcon) hTrayIcon = LoadIconW(nullptr, IDI_APPLICATION);
    }
    if (!hBigIcon) {
        hBigIcon = hTrayIcon;
    }

    lgp::LogLine(app.cfg.logDiagnostics, L"Tray icon loaded: embedded=%d (%dx%d)",
                 ownsTrayIcon ? 1 : 0, smCx, smCy);

    g_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW twc{};
    twc.cbSize = sizeof(twc);
    twc.lpfnWndProc = TrayWndProc;
    twc.hInstance = hInstance;
    twc.hIcon = hBigIcon;
    twc.hIconSm = hTrayIcon;
    twc.lpszClassName = L"LiquidGlassPanelsTrayWnd";
    RegisterClassExW(&twc);
    // Use a hidden top-level tool window (not HWND_MESSAGE) so we receive TaskbarCreated broadcasts
    HWND trayHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, twc.lpszClassName, L"LiquidGlassPanelsTray",
        WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hInstance, nullptr);
    if (trayHwnd) {
        ChangeWindowMessageFilterEx(trayHwnd, WM_TRAYICON, MSGFLT_ALLOW, nullptr);
        if (g_wmTaskbarCreated != 0) {
            ChangeWindowMessageFilterEx(trayHwnd, g_wmTaskbarCreated, MSGFLT_ALLOW, nullptr);
        }
        app.nid.cbSize = sizeof(app.nid);
        app.nid.hWnd = trayHwnd;
        app.nid.uID = 1;
        app.nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        app.nid.uCallbackMessage = WM_TRAYICON;
        app.nid.hIcon = hTrayIcon;
        wcscpy_s(app.nid.szTip, L"Liquid Glass v3.9 (Taskbar + Panels)");
        BOOL added = Shell_NotifyIconW(NIM_ADD, &app.nid);
        app.trayAdded = (added != FALSE);
        app.lastShellTrayHwnd = FindWindowW(L"Shell_TrayWnd", nullptr);
        lgp::LogLine(app.cfg.logDiagnostics, L"Tray icon registered: ok=%d shellTray=0x%p",
                     added ? 1 : 0, app.lastShellTrayHwnd);
    }

    uint64_t lastCfgCheckMs = 0;
    size_t lastPopupCount = 0;
    size_t lastTbCount = 0;
    bool lastTbOccluded = false;
    HWND lastFgHwnd = nullptr;
    uint64_t lastOccCheckMs = 0;
    while (!app.quit) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) app.quit = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (app.quit) break;

        app.renderer.TickSnapshotSafety();
        app.renderer.ConsumeResyncIfNeeded();

        for (uint32_t wakePid : app.renderer.ConsumeWakePids()) {
            app.bridge.TryConnectPid(wakePid);
        }

        uint64_t now = GetTickCount64();
        if (now - lastCfgCheckMs > 1000) {
            lastCfgCheckMs = now;
            HWND curShellTray = FindWindowW(L"Shell_TrayWnd", nullptr);
            if (trayHwnd && curShellTray && (!app.trayAdded || curShellTray != app.lastShellTrayHwnd)) {
                BOOL ok = Shell_NotifyIconW(NIM_ADD, &app.nid);
                if (!ok) ok = Shell_NotifyIconW(NIM_MODIFY, &app.nid);
                app.trayAdded = (ok != FALSE);
                if (ok) app.lastShellTrayHwnd = curShellTray;
                lgp::LogLine(app.cfg.logDiagnostics, L"Tray icon synced after taskbar change: ok=%d shellTray=0x%p",
                             ok ? 1 : 0, curShellTray);
            }
            if (app.cfg.ReloadIfChanged(lgp::GlassConfig::DefaultConfigPath(), app.cfgMtime)) {
                app.renderer.UpdateConfig(app.cfg);
                app.renderer.InvalidateBlur();
                app.forceTbRedraw = true;
                app.forcePopupRedraw = true;
                lgp::LogLine(app.cfg.logDiagnostics, L"Hot-reloaded config.json (blur=%.1f, refr=%.1f, disp=%.3f, sat=%.2f, tint=%.2f)",
                             app.cfg.blurRadiusDip, app.cfg.refractionStrengthDip,
                             app.cfg.dispersion, app.cfg.saturation, app.cfg.baseTintAlpha);
            }
        }

        if (!app.cfg.enabled || app.paused) {
            app.renderer.StopCapture();
            Sleep(120);
            continue;
        }

        uint64_t seqBeforeRender = app.bridge.TotalSequence();
        auto allCards = app.bridge.ReadActiveCards(350);
        size_t connCount = app.bridge.ConnectedCount();
        if (connCount != app.lastConnCount) {
            app.lastConnCount = connCount;
            lgp::LogLine(app.cfg.logDiagnostics, L"Bridge connections updated: %zu", connCount);
            for (const auto& s : app.bridge.ConnectedSummary()) {
                lgp::LogLine(app.cfg.logDiagnostics, L"  connected: %s", s.c_str());
            }
        }
        for (const auto& d : app.bridge.DiagChanges()) {
            lgp::LogLine(app.cfg.logDiagnostics, L"  %s", d.c_str());
        }

        std::vector<lgp::ActiveCard> tbCards;
        std::vector<lgp::ActiveCard> popupCards;
        tbCards.reserve(2);
        popupCards.reserve(6);
        for (const auto& c : allCards) {
            if (lgp::IsTaskbarKind(c.card.kind)) tbCards.push_back(c);
            else popupCards.push_back(c);
        }

        bool occChecked = false;
        if (!tbCards.empty()) {
            HWND trayHwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(tbCards[0].card.hostHwnd));
            HWND fg = GetForegroundWindow();
            if (fg != lastFgHwnd || (now - lastOccCheckMs) >= 50 || lastTbOccluded) {
                occChecked = true;
                lastFgHwnd = fg;
                lastOccCheckMs = now;
                std::wstring blockerCls;
                bool occ = app.renderer.IsTaskbarOccludedOrHidden(trayHwnd, &blockerCls);
                if (occ != lastTbOccluded) {
                    lastTbOccluded = occ;
                    if (occ) {
                        lgp::LogLine(app.cfg.logDiagnostics,
                                     L"Taskbar occluded (blocker=%s) -> hiding taskbar overlay",
                                     blockerCls.empty() ? L"unknown" : blockerCls.c_str());
                    } else {
                        lgp::LogLine(app.cfg.logDiagnostics,
                                     L"Taskbar unoccluded -> restoring taskbar overlay");
                        app.forceTbRedraw = true;
                    }
                }
            }
            if (lastTbOccluded) {
                tbCards.clear();
            }
        } else {
            lastTbOccluded = false;
        }

        if (tbCards.size() != lastTbCount) {
            lastTbCount = tbCards.size();
            if (!tbCards.empty()) {
                for (const auto& tc : tbCards) {
                    const auto& c = tc.card;
                    lgp::LogLine(app.cfg.logDiagnostics, L"Taskbar card kind=%u rect=(%d,%d)-(%d,%d) %dx%d r=%.1f",
                                 c.kind, c.left, c.top, c.right, c.bottom, c.right - c.left, c.bottom - c.top, c.cornerRadiusPx);
                }
            } else {
                lgp::LogLine(app.cfg.logDiagnostics, L"Taskbar cards=0");
            }
        }
        if (popupCards.size() != lastPopupCount) {
            lastPopupCount = popupCards.size();
            if (!popupCards.empty()) {
                const auto& c = popupCards[0].card;
                lgp::LogLine(app.cfg.logDiagnostics,
                             L"Popup cards=%zu first: %s kind=%u rect=(%d,%d)-(%d,%d) %dx%d r=%.1f hwnd=0x%llX",
                             popupCards.size(), popupCards[0].processName.c_str(), c.kind,
                             c.left, c.top, c.right, c.bottom, c.right - c.left, c.bottom - c.top,
                             c.cornerRadiusPx, static_cast<unsigned long long>(c.hostHwnd));
                if (popupCards.size() > 1) {
                    const auto& c2 = popupCards[1].card;
                    lgp::LogLine(app.cfg.logDiagnostics,
                                 L"Popup cards second: %s kind=%u rect=(%d,%d)-(%d,%d) %dx%d r=%.1f hwnd=0x%llX",
                                 popupCards[1].processName.c_str(), c2.kind,
                                 c2.left, c2.top, c2.right, c2.bottom, c2.right - c2.left, c2.bottom - c2.top,
                                 c2.cornerRadiusPx, static_cast<unsigned long long>(c2.hostHwnd));
                }
            } else {
                lgp::LogLine(app.cfg.logDiagnostics, L"Popup cards=0");
            }
        }

        if (!tbCards.empty() || !popupCards.empty()) {
            app.lastAnyCardMs = now;
        }

        bool tbAnimating = false;
        if (!tbCards.empty()) {
            bool tbCardsChanged = !CardsEqual(app.lastTbCards, tbCards);
            bool needForce = tbCardsChanged || app.lastTbAnimating || app.forceTbRedraw ||
                             !app.renderer.IsTaskbarShown() || !app.renderer.HasFrame();
            if (needForce) {
                tbAnimating = app.renderer.SyncTaskbarFromUi(tbCards, app.cfg, tbCardsChanged || app.forceTbRedraw);
                app.forceTbRedraw = false;
                app.lastTbAnimating = tbAnimating;
                app.lastTbCards.clear();
                app.lastTbCards.reserve(tbCards.size());
                for (const auto& tc : tbCards) app.lastTbCards.push_back(tc.card);
            } else if (occChecked) {
                HWND trayHwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(tbCards[0].card.hostHwnd));
                app.renderer.EnsureTaskbarZOrder(trayHwnd);
            }
        } else {
            app.renderer.HideTaskbarOverlay();
            app.lastTbAnimating = false;
            app.forceTbRedraw = false;
            app.lastTbCards.clear();
        }

        app.renderer.LogPeriodicPerf(now);

        auto guardedDwmFlush = []() {
            LARGE_INTEGER f{}, t0{}, t1{};
            QueryPerformanceFrequency(&f);
            QueryPerformanceCounter(&t0);
            HRESULT dfHr = DwmFlush();
            QueryPerformanceCounter(&t1);
            double elapsedMs = (f.QuadPart > 0)
                ? (static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart))
                : 0.0;
            if (FAILED(dfHr) || elapsedMs < 0.25) {
                Sleep(1); // Hard guard against DwmFlush early-return spin
            }
        };

        if (!popupCards.empty()) {
            bool popupAnimating = false;
            app.renderer.RenderPopupCards(popupCards, app.cfg, app.forcePopupRedraw, popupAnimating);
            app.forcePopupRedraw = false;
            app.renderer.CommitIfNeeded();
            if (popupAnimating || app.renderer.IsPopupUiAnimating()) {
                if (app.bridge.TotalSequence() == seqBeforeRender) {
                    HANDLE ev = app.renderer.FrameEvent();
                    if (ev) {
                        MsgWaitForMultipleObjects(1, &ev, FALSE, 2, QS_ALLINPUT);
                    } else {
                        Sleep(2);
                    }
                }
            } else if (tbAnimating) {
                guardedDwmFlush();
            } else {
                HANDLE ev = app.renderer.FrameEvent();
                DWORD waitMs = app.renderer.IsPopupIdleDiffInFlight() ? 2 : 4;
                if (ev) {
                    MsgWaitForMultipleObjects(1, &ev, FALSE, waitMs, QS_ALLINPUT);
                } else {
                    Sleep(waitMs);
                }
            }
        } else {
            app.renderer.CommitIfNeeded();
            app.renderer.HidePopupOverlay();
            if (tbCards.empty() && app.renderer.IsCapturing() && (now - app.lastAnyCardMs) > 600) {
                app.renderer.StopCapture();
                Sleep(20);
            } else if (tbAnimating) {
                guardedDwmFlush();
            } else if (app.renderer.IsIdleDiffInFlight()) {
                HANDLE ev = app.renderer.FrameEvent();
                if (ev) {
                    MsgWaitForMultipleObjects(1, &ev, FALSE, 2, QS_ALLINPUT);
                } else {
                    Sleep(2);
                }
            } else {
                HANDLE ev = app.renderer.FrameEvent();
                if (ev) {
                    MsgWaitForMultipleObjects(1, &ev, FALSE, 2, QS_ALLINPUT);
                } else {
                    Sleep(2);
                }
            }
        }
    }

    if (trayHwnd) {
        Shell_NotifyIconW(NIM_DELETE, &app.nid);
        DestroyWindow(trayHwnd);
    }
    if (ownsTrayIcon && hTrayIcon) DestroyIcon(hTrayIcon);
    if (ownsBigIcon && hBigIcon) DestroyIcon(hBigIcon);
    app.renderer.Shutdown();
    timeEndPeriod(1);
    lgp::LogLine(app.cfg.logDiagnostics, L"=== LiquidGlassPanels v3.9 exited cleanly ===");
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
