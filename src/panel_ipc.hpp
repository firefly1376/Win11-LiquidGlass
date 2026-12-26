#pragma once

#include <windows.h>
#include <tlhelp32.h>
#include <sddl.h>
#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>
#include <unordered_map>

namespace lgp {

static constexpr uint32_t kPanelBridgeMagic = 0x4C475042; // 'LGPB'
static constexpr uint32_t kPanelBridgeVersion = 1;
static constexpr uint32_t kMaxPanelCards = 8;
static constexpr wchar_t kRendererWndClass[] = L"LiquidGlassPanelsGlassWnd";
static constexpr wchar_t kTaskbarWndClass[] = L"LiquidGlassTaskbarWnd";
static constexpr wchar_t kBridgeNamePrefix[] = L"LiquidGlassPanelBridge_";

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

inline bool IsTaskbarKind(uint32_t kind) {
    return kind == PANEL_TASKBAR_DOCK || kind == PANEL_TASKBAR_TRAY;
}

struct PanelCard {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
    float cornerRadiusPx;
    float opacity;
    uint32_t kind;
    uint32_t flags; // bit 0: active
    uint64_t hostHwnd;
};

struct PanelBridgeShared {
    uint32_t magic;
    uint32_t version;
    volatile LONG sequence; // Odd while writing (seqlock)
    uint32_t pid;
    uint64_t timestampMs;   // GetTickCount64()
    uint32_t cardCount;
    uint32_t reserved;      // Diagnostics bitfield: low 16 bits flags, high 16 bits tracked count
    PanelCard cards[kMaxPanelCards];
};

static_assert(sizeof(PanelCard) == 40, "PanelCard layout mismatch");
static_assert(sizeof(PanelBridgeShared) == 32 + 40 * kMaxPanelCards, "PanelBridgeShared layout mismatch");

struct ActiveCard {
    PanelCard card;
    uint32_t pid;
    std::wstring processName;
};

struct ProcessMapping {
    uint32_t pid = 0;
    std::wstring processName;
    std::wstring objectName;
    HANDLE hMap = nullptr;
    HANDLE hProc = nullptr;
    const PanelBridgeShared* view = nullptr;
    uint32_t lastDiagFlags = 0;
    PanelBridgeShared lastSnap{};
    bool hasLastSnap = false;

    void Close() {
        if (view) {
            UnmapViewOfFile(view);
            view = nullptr;
        }
        if (hMap) {
            CloseHandle(hMap);
            hMap = nullptr;
        }
        if (hProc) {
            CloseHandle(hProc);
            hProc = nullptr;
        }
        hasLastSnap = false;
    }
};

class PanelBridgeReader {
public:
    ~PanelBridgeReader() {
        Clear();
    }

    void Clear() {
        for (auto& kv : mappings_) {
            kv.second.Close();
        }
        mappings_.clear();
    }

    size_t ConnectedCount() const {
        size_t n = 0;
        for (const auto& kv : mappings_) {
            if (kv.second.view) ++n;
        }
        return n;
    }

    uint64_t TotalSequence() const {
        uint64_t sum = 0;
        for (const auto& kv : mappings_) {
            if (kv.second.view) {
                sum += static_cast<uint64_t>(static_cast<uint32_t>(
                    *reinterpret_cast<const volatile LONG*>(&kv.second.view->sequence)));
            }
        }
        return sum;
    }

    std::vector<std::wstring> ConnectedSummary() const {
        std::vector<std::wstring> out;
        for (const auto& kv : mappings_) {
            if (kv.second.view) {
                wchar_t buf[256];
                swprintf_s(buf, L"%s (PID %u) -> %s",
                    kv.second.processName.c_str(),
                    kv.second.pid,
                    kv.second.objectName.c_str());
                out.emplace_back(buf);
            }
        }
        return out;
    }

    std::vector<std::wstring> DiagChanges() {
        std::vector<std::wstring> out;
        for (auto& kv : mappings_) {
            if (!kv.second.view) continue;
            uint32_t cur = *reinterpret_cast<const volatile uint32_t*>(&kv.second.view->reserved);
            if (cur != kv.second.lastDiagFlags) {
                kv.second.lastDiagFlags = cur;
                wchar_t buf[256];
                swprintf_s(buf, L"diag %s (PID %u): flags=0x%04X tracked=%u",
                    kv.second.processName.c_str(),
                    kv.second.pid,
                    cur & 0xFFFFu,
                    cur >> 16);
                out.emplace_back(buf);
            }
        }
        return out;
    }

    bool TryConnectPid(uint32_t pid) {
        if (pid == 0) return false;
        auto it = mappings_.find(pid);
        if (it != mappings_.end() && it->second.view) return true;

        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!hProc) return false;

        wchar_t fullPath[MAX_PATH]{};
        DWORD sz = ARRAYSIZE(fullPath);
        BOOL ok = QueryFullProcessImageNameW(hProc, 0, fullPath, &sz);
        CloseHandle(hProc);
        if (!ok || sz == 0) return false;

        const wchar_t* base = wcsrchr(fullPath, L'\\');
        base = base ? (base + 1) : fullPath;
        if (_wcsicmp(base, L"explorer.exe") != 0 &&
            _wcsicmp(base, L"StartMenuExperienceHost.exe") != 0 &&
            _wcsicmp(base, L"ShellHost.exe") != 0 &&
            _wcsicmp(base, L"ShellExperienceHost.exe") != 0) {
            return false;
        }

        TryOpenMapping(pid, base);
        auto itAfter = mappings_.find(pid);
        return itAfter != mappings_.end() && itAfter->second.view != nullptr;
    }

    void RefreshProcesses() {
        uint64_t now = GetTickCount64();
        bool hasExplorer = false;
        bool hasStart = false;
        bool hasShellHost = false;
        bool hasShellExp = false;
        bool allAlive = true;
        for (const auto& kv : mappings_) {
            if (!kv.second.view) continue;
            if (!kv.second.hProc || WaitForSingleObject(kv.second.hProc, 0) != WAIT_TIMEOUT) {
                allAlive = false;
                continue;
            }
            const auto& pn = kv.second.processName;
            if (_wcsicmp(pn.c_str(), L"explorer.exe") == 0) hasExplorer = true;
            else if (_wcsicmp(pn.c_str(), L"StartMenuExperienceHost.exe") == 0) hasStart = true;
            else if (_wcsicmp(pn.c_str(), L"ShellHost.exe") == 0) hasShellHost = true;
            else if (_wcsicmp(pn.c_str(), L"ShellExperienceHost.exe") == 0) hasShellExp = true;
        }
        bool allFourTypesConnected = hasExplorer && hasStart && hasShellHost && hasShellExp;
        if (allFourTypesConnected && allAlive && (now - lastScanMs_) < 2000) {
            return;
        } else if (!allFourTypesConnected && !mappings_.empty() && (now - lastScanMs_) < 500) {
            return;
        }
        lastScanMs_ = now;

        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return;

        std::unordered_map<uint32_t, std::wstring> live;
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (_wcsicmp(pe.szExeFile, L"explorer.exe") == 0 ||
                    _wcsicmp(pe.szExeFile, L"StartMenuExperienceHost.exe") == 0 ||
                    _wcsicmp(pe.szExeFile, L"ShellHost.exe") == 0 ||
                    _wcsicmp(pe.szExeFile, L"ShellExperienceHost.exe") == 0) {
                    live[pe.th32ProcessID] = pe.szExeFile;
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);

        for (auto it = mappings_.begin(); it != mappings_.end();) {
            if (live.find(it->first) == live.end()) {
                it->second.Close();
                it = mappings_.erase(it);
            } else {
                ++it;
            }
        }

        for (const auto& [pid, name] : live) {
            auto it = mappings_.find(pid);
            if (it != mappings_.end() && it->second.view) continue;
            TryOpenMapping(pid, name);
        }
    }

    std::vector<ActiveCard> ReadActiveCards(uint64_t staleThresholdMs = 350) {
        RefreshProcesses();
        std::vector<ActiveCard> result;
        uint64_t now = GetTickCount64();

        for (auto& [pid, m] : mappings_) {
            if (!m.view) continue;
            PanelBridgeShared snap{};
            bool ok = false;
            for (int attempt = 0; attempt < 32; ++attempt) {
                LONG seq1 = *reinterpret_cast<const volatile LONG*>(&m.view->sequence);
                if (seq1 & 1) {
                    YieldProcessor();
                    continue;
                }
                MemoryBarrier();
                snap.magic = m.view->magic;
                snap.version = m.view->version;
                snap.pid = m.view->pid;
                snap.timestampMs = m.view->timestampMs;
                snap.cardCount = m.view->cardCount;
                uint32_t count = snap.cardCount <= kMaxPanelCards ? snap.cardCount : kMaxPanelCards;
                for (uint32_t i = 0; i < count; ++i) {
                    snap.cards[i] = m.view->cards[i];
                }
                MemoryBarrier();
                LONG seq2 = *reinterpret_cast<const volatile LONG*>(&m.view->sequence);
                if (seq1 == seq2) {
                    ok = true;
                    break;
                }
                YieldProcessor();
            }
            if (ok) {
                m.lastSnap = snap;
                m.hasLastSnap = true;
            } else if (m.hasLastSnap && m.lastSnap.timestampMs != 0 &&
                       (now <= m.lastSnap.timestampMs || now - m.lastSnap.timestampMs <= staleThresholdMs)) {
                snap = m.lastSnap;
                ok = true;
            }
            if (!ok) continue;
            if (snap.magic != kPanelBridgeMagic || snap.version != kPanelBridgeVersion) continue;
            if (snap.timestampMs == 0 || (now > snap.timestampMs && now - snap.timestampMs > staleThresholdMs)) {
                continue;
            }
            uint32_t count = snap.cardCount <= kMaxPanelCards ? snap.cardCount : kMaxPanelCards;
            for (uint32_t i = 0; i < count; ++i) {
                const PanelCard& c = snap.cards[i];
                if ((c.flags & 1u) == 0) continue;
                if (c.right - c.left < 24 || c.bottom - c.top < 24) continue;
                if (c.opacity <= 0.01f) continue;
                result.push_back(ActiveCard{c, pid, m.processName});
            }
        }
        return result;
    }

private:
    static std::wstring GetAppContainerSidString(uint32_t pid) {
        std::wstring sidStr;
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!hProc) return sidStr;

        HANDLE hToken = nullptr;
        if (OpenProcessToken(hProc, TOKEN_QUERY, &hToken)) {
            DWORD isAppContainer = 0;
            DWORD retLen = 0;
            if (GetTokenInformation(hToken, TokenIsAppContainer, &isAppContainer, sizeof(isAppContainer), &retLen) && isAppContainer) {
                BYTE buf[256]{};
                if (GetTokenInformation(hToken, TokenAppContainerSid, buf, sizeof(buf), &retLen)) {
                    auto* info = reinterpret_cast<TOKEN_APPCONTAINER_INFORMATION*>(buf);
                    if (info->TokenAppContainer) {
                        LPWSTR s = nullptr;
                        if (ConvertSidToStringSidW(info->TokenAppContainer, &s) && s) {
                            sidStr = s;
                            LocalFree(s);
                        }
                    }
                }
            }
            CloseHandle(hToken);
        }
        CloseHandle(hProc);
        return sidStr;
    }

    static bool TryOpenNamed(const std::wstring& name, HANDLE& outMap, const PanelBridgeShared*& outView) {
        outMap = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
        if (!outMap) return false;
        void* p = MapViewOfFile(outMap, FILE_MAP_READ, 0, 0, sizeof(PanelBridgeShared));
        if (!p) {
            CloseHandle(outMap);
            outMap = nullptr;
            return false;
        }
        auto* view = static_cast<const PanelBridgeShared*>(p);
        if (view->magic != kPanelBridgeMagic || view->version != kPanelBridgeVersion) {
            UnmapViewOfFile(p);
            CloseHandle(outMap);
            outMap = nullptr;
            return false;
        }
        outView = view;
        return true;
    }

    void TryOpenMapping(uint32_t pid, const std::wstring& procName) {
        std::wstring sid = GetAppContainerSidString(pid);
        std::vector<std::wstring> candidates;
        if (!sid.empty()) {
            candidates.push_back(L"AppContainerNamedObjects\\" + sid + L"\\" + kBridgeNamePrefix + std::to_wstring(pid));
        }
        candidates.push_back(L"Local\\" + std::wstring(kBridgeNamePrefix) + std::to_wstring(pid));

        for (const auto& name : candidates) {
            HANDLE hMap = nullptr;
            const PanelBridgeShared* view = nullptr;
            if (TryOpenNamed(name, hMap, view)) {
                ProcessMapping m;
                m.pid = pid;
                m.processName = procName;
                m.objectName = name;
                m.hMap = hMap;
                m.hProc = OpenProcess(SYNCHRONIZE, FALSE, pid);
                m.view = view;
                mappings_[pid] = std::move(m);
                return;
            }
        }
    }

    uint64_t lastScanMs_ = 0;
    std::unordered_map<uint32_t, ProcessMapping> mappings_;
};

} // namespace lgp
