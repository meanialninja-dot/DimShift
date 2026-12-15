#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <lowlevelmonitorconfigurationapi.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// Modern Dark Palette
static const COLORREF COL_BG          = RGB(13, 17, 23);
static const COLORREF COL_CARD        = RGB(22, 27, 36);
static const COLORREF COL_CARD_BORDER = RGB(42, 51, 68);
static const COLORREF COL_TRACK       = RGB(36, 44, 58);
static const COLORREF COL_ACCENT      = RGB(56, 189, 248);  // Sky blue (DDC / brightening)
static const COLORREF COL_ACCENT_DIM  = RGB(14, 116, 144);
static const COLORREF COL_AMBER       = RGB(245, 158, 11);  // Deep dim / warmth accent
static const COLORREF COL_DDC_BG      = RGB(16, 52, 42);
static const COLORREF COL_DDC_FG      = RGB(52, 211, 153);  // Emerald green (HW DDC active)
static const COLORREF COL_SW_BG       = RGB(54, 41, 20);
static const COLORREF COL_SW_FG       = RGB(251, 191, 36);  // Amber (Software fallback)
static const COLORREF COL_BTN         = RGB(32, 40, 54);
static const COLORREF COL_BTN_HOVER   = RGB(45, 56, 75);
static const COLORREF COL_BTN_PRIMARY = RGB(2, 132, 199);
static const COLORREF COL_BTN_PRI_HOV = RGB(14, 165, 233);
static const COLORREF COL_TEXT        = RGB(241, 245, 249);
static const COLORREF COL_TEXT_MUTED  = RGB(148, 163, 184);
static const COLORREF COL_CENTER_TICK = RGB(100, 116, 139);

// Window classes & custom messages
static constexpr wchar_t WINDOW_CLASS_NAME[]  = L"DimShiftV1DarkWinClass";
static constexpr wchar_t OVERLAY_CLASS_NAME[] = L"DimShiftV1DimOverlayClass";
static constexpr wchar_t MUTEX_NAME[]         = L"Local\\DimShift_SingleInstance_v1";

static constexpr UINT WM_TRAYICON        = WM_APP + 1;
static constexpr UINT WM_SHOW_EXISTING   = WM_APP + 2;
static constexpr UINT WM_DDC_STATUS      = WM_APP + 3;
static constexpr UINT WM_REASSERT_STATE  = WM_APP + 4;

static constexpr UINT IDM_TRAY_SHOW       = 1001;
static constexpr UINT IDM_TRAY_RESET      = 1002;
static constexpr UINT IDM_TRAY_AUTOSTART  = 1003;
static constexpr UINT IDM_TRAY_CLOSE_MODE = 1004;
static constexpr UINT IDM_TRAY_EXIT       = 1005;

static constexpr UINT_PTR IDT_DISPLAY_CHANGE = 2001;
static constexpr UINT_PTR IDT_POWER_RESUME   = 2002;
static constexpr UINT_PTR IDT_KEEPALIVE      = 2003;

static constexpr BYTE  VCP_CODE_LUMINANCE  = 0x10;
static constexpr DWORD kUnknownBrightness  = 0xFFFFFFFFu;

// Registry persistence keys
static constexpr wchar_t REG_RUN_SUBKEY[]           = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static constexpr wchar_t REG_RUN_VALUE[]            = L"DimShift";
static constexpr wchar_t REG_APP_SUBKEY[]           = L"Software\\DimShift";
static constexpr wchar_t REG_MONITORS_SUBKEY[]      = L"Software\\DimShift\\Monitors";
static constexpr wchar_t REG_BASELINES_SUBKEY[]     = L"Software\\DimShift\\Baselines";
static constexpr wchar_t REG_VAL_MINIMIZE_TO_TRAY[] = L"MinimizeToTray";
static constexpr wchar_t REG_VAL_LINK_ALL[]         = L"LinkAll";
static constexpr wchar_t REG_VAL_WARMTH[]           = L"Warmth";

struct GammaRamp {
    WORD red[256];
    WORD green[256];
    WORD blue[256];
};

struct PhysicalMonitorInfo {
    HANDLE hPhysical = nullptr;
    DWORD minB = 0;
    DWORD curB = 50;      // Restored baseline brightness (offset 0)
    DWORD liveB = 50;     // Actual hardware reading when enumerated
    DWORD maxB = 100;
    bool useLowLevelVcp = false;
    int workerSlot = -1;
};

struct MonitorEntry {
    HMONITOR hMon = nullptr;
    RECT monitorRect{};
    std::wstring deviceName;
    std::wstring friendlyName;
    bool isPrimary = false;

    bool hasDdc = false;
    bool ddcRangeLocked = false;
    std::vector<PhysicalMonitorInfo> physicals;

    bool hasOriginalGamma = false;
    bool gammaFailed = false;
    GammaRamp originalGamma{};
    GammaRamp activeGamma{};
    bool hasActiveGamma = false;

    // Click-through layered dimming overlay (Stage 3 ultra-deep dim + HDR fallback)
    HWND hwndOverlay = nullptr;
    BYTE overlayAlpha = 0;

    int offset = 0; // -100 (ultra dark) .. 0 (default) .. +100 (brighter)

    RECT cardRect{};
    RECT trackRect{};
    RECT resetBtnRect{};
};

static bool WriteMonitorBrightnessRaw(HANDLE hPhys, DWORD targetB, bool& useLowLevelVcp) {
    if (!hPhys) return false;
    if (!useLowLevelVcp) {
        if (SetMonitorBrightness(hPhys, targetB)) {
            return true;
        }
        // Fallback to low-level VCP 0x10 (Luminance) for monitors that reject high-level API
        if (SetVCPFeature(hPhys, VCP_CODE_LUMINANCE, targetB)) {
            useLowLevelVcp = true;
            return true;
        }
        return false;
    }
    if (SetVCPFeature(hPhys, VCP_CODE_LUMINANCE, targetB)) {
        return true;
    }
    return SetMonitorBrightness(hPhys, targetB) != FALSE;
}

static bool ReadMonitorBrightnessWithRetry(HANDLE hPhys, DWORD& minB, DWORD& curB, DWORD& maxB, bool& useLowLevelVcp) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        DWORD tMin = 0, tCur = 0, tMax = 0;
        if (GetMonitorBrightness(hPhys, &tMin, &tCur, &tMax)) {
            minB = tMin;
            curB = tCur;
            maxB = tMax;
            useLowLevelVcp = false;
            return true;
        }
        DWORD vcpCur = 0, vcpMax = 0;
        if (GetVCPFeatureAndVCPFeatureReply(hPhys, VCP_CODE_LUMINANCE, nullptr, &vcpCur, &vcpMax) && vcpMax > 0) {
            minB = 0;
            curB = std::min(vcpCur, vcpMax);
            maxB = vcpMax;
            useLowLevelVcp = true;
            return true;
        }
        if (attempt < 2) {
            Sleep(25);
        }
    }
    return false;
}

// Background throttled DDC/CI worker with retry + VCP fallback so sliders stay smooth & sticky
class DdcWorker {
public:
    static constexpr auto kMinInterval = std::chrono::milliseconds(65);

    void Start(HWND hwndNotify) {
        hwndNotify_ = hwndNotify;
        stop_ = false;
        worker_ = std::thread(&DdcWorker::Loop, this);
    }

    void Stop() {
        {
            std::lock_guard<std::mutex> lock(queueMtx_);
            stop_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
        ResetTargets();
    }

    void ResetTargets() {
        uint64_t nextGen = 0;
        {
            std::lock_guard<std::mutex> qlock(queueMtx_);
            nextGen = ++generation_;
            pending_.clear();
        }
        {
            std::lock_guard<std::mutex> ilock(ioMtx_);
            activeGeneration_ = nextGen;
            handles_.clear();
        }
    }

    int RegisterHandle(HANDLE hPhys, DWORD actualLiveB, bool useLowLevelVcp, size_t displayIndex1Based) {
        std::lock_guard<std::mutex> ilock(ioMtx_);
        std::lock_guard<std::mutex> qlock(queueMtx_);
        int slot = static_cast<int>(handles_.size());
        handles_.push_back({ hPhys, actualLiveB, displayIndex1Based, useLowLevelVcp, false });
        pending_.push_back({ actualLiveB, false, false, Clock::time_point::min() });
        return slot;
    }

    void Enqueue(int slot, DWORD targetB, bool force = false) {
        if (slot < 0) return;
        {
            std::lock_guard<std::mutex> lock(queueMtx_);
            if (static_cast<size_t>(slot) >= pending_.size()) return;
            auto& p = pending_[static_cast<size_t>(slot)];
            if (p.dirty && p.targetB == targetB && (!force || p.force)) return;
            p.targetB = targetB;
            p.dirty = true;
            if (force) p.force = true;
        }
        cv_.notify_one();
    }

private:
    using Clock = std::chrono::steady_clock;

    struct HandleSlot {
        HANDLE hPhysical = nullptr;
        DWORD lastSent = kUnknownBrightness;
        size_t displayIndex = 0;
        bool useLowLevelVcp = false;
        bool errorNotified = false;
    };

    struct PendingSlot {
        DWORD targetB = 0;
        bool dirty = false;
        bool force = false;
        Clock::time_point nextAllowed = Clock::time_point::min();
    };

    void Loop() {
        while (true) {
            int chosenSlot = -1;
            DWORD targetB = 0;
            bool forceWrite = false;
            uint64_t snapGen = 0;

            {
                std::unique_lock<std::mutex> lock(queueMtx_);
                while (!stop_) {
                    auto now = Clock::now();
                    auto earliest = Clock::time_point::max();
                    chosenSlot = -1;

                    for (size_t i = 0; i < pending_.size(); ++i) {
                        if (!pending_[i].dirty) continue;
                        if (now >= pending_[i].nextAllowed) {
                            chosenSlot = static_cast<int>(i);
                            break;
                        }
                        if (pending_[i].nextAllowed < earliest) {
                            earliest = pending_[i].nextAllowed;
                        }
                    }

                    if (chosenSlot >= 0) {
                        auto& p = pending_[static_cast<size_t>(chosenSlot)];
                        targetB = p.targetB;
                        forceWrite = p.force;
                        p.dirty = false;
                        p.force = false;
                        p.nextAllowed = now + kMinInterval;
                        snapGen = generation_;
                        break;
                    }

                    if (earliest != Clock::time_point::max()) {
                        cv_.wait_until(lock, earliest);
                    } else {
                        cv_.wait(lock);
                    }
                }
                if (stop_) return;
            }

            std::lock_guard<std::mutex> ilock(ioMtx_);
            if (snapGen != activeGeneration_ || static_cast<size_t>(chosenSlot) >= handles_.size()) {
                continue;
            }

            auto& h = handles_[static_cast<size_t>(chosenSlot)];
            if (!forceWrite && targetB == h.lastSent) continue;

            bool ok = false;
            for (int attempt = 0; attempt < 3; ++attempt) {
                if (WriteMonitorBrightnessRaw(h.hPhysical, targetB, h.useLowLevelVcp)) {
                    ok = true;
                    break;
                }
                if (attempt < 2) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    std::lock_guard<std::mutex> qlock(queueMtx_);
                    if (stop_ || snapGen != generation_) break;
                    // If a newer slider target arrived while retrying, abort stale retry
                    if (static_cast<size_t>(chosenSlot) < pending_.size() &&
                        pending_[static_cast<size_t>(chosenSlot)].dirty) {
                        break;
                    }
                }
            }

            if (ok) {
                h.lastSent = targetB;
                h.errorNotified = false;
            } else {
                h.lastSent = kUnknownBrightness;
                if (!h.errorNotified && hwndNotify_) {
                    h.errorNotified = true;
                    PostMessageW(hwndNotify_, WM_DDC_STATUS, static_cast<WPARAM>(h.displayIndex), 1);
                }
            }
        }
    }

    HWND hwndNotify_ = nullptr;
    std::mutex queueMtx_;
    std::mutex ioMtx_;
    std::condition_variable cv_;
    std::thread worker_;
    bool stop_ = false;
    uint64_t generation_ = 0;
    uint64_t activeGeneration_ = 0;
    std::vector<PendingSlot> pending_;
    std::vector<HandleSlot> handles_;
};

// Globals
static HINSTANCE g_hInstance = nullptr;
static DdcWorker g_ddcWorker;
static std::vector<MonitorEntry> g_monitors;
static std::unordered_map<std::wstring, int> g_savedOffsets;
static std::unordered_map<std::wstring, DWORD> g_savedBaselines;
static HWND g_hwndMain = nullptr;
static HWINEVENTHOOK g_fgHook = nullptr;
static NOTIFYICONDATAW g_nid{};
static bool g_trayActive = false;
static UINT g_msgTaskbarCreated = 0;

static HICON g_iconBig = nullptr;
static HICON g_iconSmall = nullptr;
static HCURSOR g_curArrow = nullptr;
static HCURSOR g_curHand = nullptr;

static HFONT g_fontTitle = nullptr;
static HFONT g_fontSub = nullptr;
static HFONT g_fontBold = nullptr;
static HFONT g_fontNormal = nullptr;
static HFONT g_fontMono = nullptr;
static HFONT g_fontBadge = nullptr;

static bool g_linkAll = false;
static bool g_minimizeToTray = true;
static bool g_startWithWin = false;
static int g_warmth = 0;

static int g_draggingIndex = -1;
static bool g_draggingWarmth = false;
static int g_hoverSliderIndex = -1;
static int g_hoverResetIndex = -1;
static bool g_hoverWarmth = false;
static bool g_hoverResetAll = false;
static bool g_hoverRefresh = false;
static bool g_hoverLink = false;
static bool g_hoverStartWithWin = false;
static bool g_hoverCloseMode = false;
static bool g_trackingMouse = false;

static RECT g_rcListViewport{};
static int g_scrollY = 0;
static int g_maxScrollY = 0;

static RECT g_rcWarmthCard{};
static RECT g_rcWarmthTrack{};
static RECT g_rcResetAll{};
static RECT g_rcLinkBtn{};
static RECT g_rcRefresh{};
static RECT g_rcStartWithWin{};
static RECT g_rcCloseMode{};
static std::wstring g_statusText = L"Double-click any slider to reset.";

static float g_dpiScale = 1.0f;

static int S(int px) {
    return static_cast<int>(std::lround(px * g_dpiScale));
}

static void CALLBACK ForegroundEventProc(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
    if (g_hwndMain) {
        PostMessageW(g_hwndMain, WM_REASSERT_STATE, 0, 0);
    }
}

// DPI & Dark Title Bar Helpers
static void EnablePerMonitorDpi() {
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef BOOL(WINAPI* SetDpiCtxFn)(DPI_AWARENESS_CONTEXT);
        FARPROC p = GetProcAddress(hUser, "SetProcessDpiAwarenessContext");
        SetDpiCtxFn fn = nullptr;
        std::memcpy(&fn, &p, sizeof(fn));
        if (fn && fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
    }
    SetProcessDPIAware();
}

static UINT GetWindowDpiSafe(HWND hwnd) {
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef UINT(WINAPI* GetDpiForWinFn)(HWND);
        FARPROC p = GetProcAddress(hUser, "GetDpiForWindow");
        GetDpiForWinFn fn = nullptr;
        std::memcpy(&fn, &p, sizeof(fn));
        if (fn) {
            UINT dpi = fn(hwnd);
            if (dpi > 0) return dpi;
        }
    }
    int dpi = 96;
    if (HDC hdc = GetDC(hwnd)) {
        dpi = GetDeviceCaps(hdc, LOGPIXELSX);
        ReleaseDC(hwnd, hdc);
    }
    return (dpi > 0) ? static_cast<UINT>(dpi) : 96u;
}

static void AdjustRectForDpiSafe(RECT* rc, DWORD style, DWORD exStyle, UINT dpi) {
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef BOOL(WINAPI* AdjFn)(LPRECT, DWORD, BOOL, DWORD, UINT);
        FARPROC p = GetProcAddress(hUser, "AdjustWindowRectExForDpi");
        AdjFn fn = nullptr;
        std::memcpy(&fn, &p, sizeof(fn));
        if (fn && fn(rc, style, FALSE, exStyle, dpi)) return;
    }
    AdjustWindowRectEx(rc, style, FALSE, exStyle);
}

static void EnableDarkTitleBar(HWND hwnd) {
    HMODULE hDwm = LoadLibraryW(L"dwmapi.dll");
    if (!hDwm) return;
    typedef HRESULT(WINAPI* DwmSetWindowAttributeFn)(HWND, DWORD, LPCVOID, DWORD);
    FARPROC proc = GetProcAddress(hDwm, "DwmSetWindowAttribute");
    DwmSetWindowAttributeFn fn = nullptr;
    std::memcpy(&fn, &proc, sizeof(fn));
    if (fn) {
        BOOL dark = TRUE;
        if (FAILED(fn(hwnd, 20, &dark, sizeof(dark)))) {
            fn(hwnd, 19, &dark, sizeof(dark));
        }
    }
    FreeLibrary(hDwm);
}

// Click-Through Per-Monitor Dimming Overlay Window
static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            return 1;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void KeepMainWindowAboveOverlays() {
    if (g_hwndMain && IsWindowVisible(g_hwndMain)) {
        SetWindowPos(g_hwndMain, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

static void UpdateMonitorOverlay(MonitorEntry& mon, BYTE alpha) {
    mon.overlayAlpha = alpha;
    if (alpha == 0) {
        if (mon.hwndOverlay) {
            ShowWindow(mon.hwndOverlay, SW_HIDE);
        }
        return;
    }

    int x = mon.monitorRect.left;
    int y = mon.monitorRect.top;
    int w = mon.monitorRect.right - mon.monitorRect.left;
    int h = mon.monitorRect.bottom - mon.monitorRect.top;
    if (w <= 0 || h <= 0) return;

    if (!mon.hwndOverlay) {
        mon.hwndOverlay = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            OVERLAY_CLASS_NAME,
            L"",
            WS_POPUP,
            x, y, w, h,
            nullptr, nullptr, g_hInstance, nullptr
        );
    }

    if (mon.hwndOverlay) {
        SetLayeredWindowAttributes(mon.hwndOverlay, 0, alpha, LWA_ALPHA);
        SetWindowPos(mon.hwndOverlay, HWND_TOPMOST, x, y, w, h,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        KeepMainWindowAboveOverlays();
    }
}

static void DestroyMonitorOverlays() {
    for (auto& m : g_monitors) {
        if (m.hwndOverlay) {
            DestroyWindow(m.hwndOverlay);
            m.hwndOverlay = nullptr;
        }
        m.overlayAlpha = 0;
    }
}

// Startup & Settings Registry Helpers
static std::wstring GetExecutablePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (len == 0) return {};
        if (len < path.size()) {
            path.resize(len);
            return path;
        }
        if (path.size() >= 32768) return {};
        path.resize(path.size() * 2);
    }
}

static bool IsStartWithWindowsEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_RUN_SUBKEY, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD cbData = 0;
    LSTATUS st = RegQueryValueExW(hKey, REG_RUN_VALUE, nullptr, &type, nullptr, &cbData);
    RegCloseKey(hKey);
    return (st == ERROR_SUCCESS && type == REG_SZ && cbData > sizeof(wchar_t));
}

static bool SetStartWithWindows(bool enable) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_RUN_SUBKEY, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    LSTATUS st = ERROR_SUCCESS;
    if (enable) {
        std::wstring exe = GetExecutablePath();
        if (exe.empty()) {
            RegCloseKey(hKey);
            return false;
        }
        std::wstring cmd = L"\"" + exe + L"\" --minimized";
        DWORD cb = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        st = RegSetValueExW(hKey, REG_RUN_VALUE, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(cmd.c_str()), cb);
    } else {
        st = RegDeleteValueW(hKey, REG_RUN_VALUE);
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }

    RegCloseKey(hKey);
    return (st == ERROR_SUCCESS);
}

static DWORD ReadRegDword(HKEY hKey, const wchar_t* valueName, DWORD defaultVal) {
    DWORD val = defaultVal;
    DWORD type = 0;
    DWORD cb = sizeof(val);
    if (RegQueryValueExW(hKey, valueName, nullptr, &type,
                         reinterpret_cast<LPBYTE>(&val), &cb) == ERROR_SUCCESS &&
        type == REG_DWORD && cb == sizeof(val)) {
        return val;
    }
    return defaultVal;
}

static std::wstring MakeMonitorRegKey(const std::wstring& deviceName) {
    std::wstring key;
    key.reserve(deviceName.size());
    for (wchar_t ch : deviceName) {
        if ((ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z') ||
            (ch >= L'0' && ch <= L'9') || ch == L'_' || ch == L'-') {
            key.push_back(ch);
        }
    }
    return key.empty() ? L"DISPLAY_DEFAULT" : key;
}

static void LoadSettings() {
    g_minimizeToTray = true;
    g_linkAll = false;
    g_warmth = 0;
    g_savedOffsets.clear();
    g_savedBaselines.clear();
    g_startWithWin = IsStartWithWindowsEnabled();

    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_APP_SUBKEY, 0, KEY_QUERY_VALUE, &hKey) == ERROR_SUCCESS) {
        g_minimizeToTray = (ReadRegDword(hKey, REG_VAL_MINIMIZE_TO_TRAY, 1) != 0);
        g_linkAll        = (ReadRegDword(hKey, REG_VAL_LINK_ALL, 0) != 0);
        int w            = static_cast<int>(ReadRegDword(hKey, REG_VAL_WARMTH, 0));
        g_warmth         = std::clamp(w, 0, 100);
        RegCloseKey(hKey);
    }

    HKEY hMonKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_MONITORS_SUBKEY, 0, KEY_READ, &hMonKey) == ERROR_SUCCESS) {
        DWORD idx = 0;
        wchar_t valName[256]{};
        for (;;) {
            DWORD nameLen = ARRAYSIZE(valName);
            DWORD type = 0;
            DWORD data = 0;
            DWORD cbData = sizeof(data);
            LSTATUS st = RegEnumValueW(hMonKey, idx++, valName, &nameLen, nullptr,
                                       &type, reinterpret_cast<LPBYTE>(&data), &cbData);
            if (st == ERROR_NO_MORE_ITEMS) break;
            if (st == ERROR_SUCCESS && type == REG_DWORD && cbData == sizeof(data)) {
                int off = std::clamp(static_cast<int>(static_cast<int32_t>(data)), -100, 100);
                g_savedOffsets[std::wstring(valName, nameLen)] = off;
            }
        }
        RegCloseKey(hMonKey);
    }

    HKEY hBaseKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_BASELINES_SUBKEY, 0, KEY_READ, &hBaseKey) == ERROR_SUCCESS) {
        DWORD idx = 0;
        wchar_t valName[256]{};
        for (;;) {
            DWORD nameLen = ARRAYSIZE(valName);
            DWORD type = 0;
            DWORD data = 0;
            DWORD cbData = sizeof(data);
            LSTATUS st = RegEnumValueW(hBaseKey, idx++, valName, &nameLen, nullptr,
                                       &type, reinterpret_cast<LPBYTE>(&data), &cbData);
            if (st == ERROR_NO_MORE_ITEMS) break;
            if (st == ERROR_SUCCESS && type == REG_DWORD && cbData == sizeof(data)) {
                g_savedBaselines[std::wstring(valName, nameLen)] = data;
            }
        }
        RegCloseKey(hBaseKey);
    }
}

static void SaveSettings() {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_APP_SUBKEY, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        DWORD minToTray = g_minimizeToTray ? 1u : 0u;
        DWORD linkAll   = g_linkAll ? 1u : 0u;
        DWORD warmth    = static_cast<DWORD>(std::clamp(g_warmth, 0, 100));
        RegSetValueExW(hKey, REG_VAL_MINIMIZE_TO_TRAY, 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&minToTray), sizeof(minToTray));
        RegSetValueExW(hKey, REG_VAL_LINK_ALL, 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&linkAll), sizeof(linkAll));
        RegSetValueExW(hKey, REG_VAL_WARMTH, 0, REG_DWORD,
                       reinterpret_cast<const BYTE*>(&warmth), sizeof(warmth));
        RegCloseKey(hKey);
    }

    for (const auto& m : g_monitors) {
        std::wstring regKey = MakeMonitorRegKey(m.deviceName);
        g_savedOffsets[regKey] = std::clamp(m.offset, -100, 100);
        if (m.hasDdc && !m.physicals.empty()) {
            g_savedBaselines[regKey] = m.physicals[0].curB;
        }
    }

    HKEY hMonKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_MONITORS_SUBKEY, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &hMonKey, nullptr) == ERROR_SUCCESS) {
        for (const auto& kv : g_savedOffsets) {
            DWORD val = static_cast<DWORD>(static_cast<int32_t>(std::clamp(kv.second, -100, 100)));
            RegSetValueExW(hMonKey, kv.first.c_str(), 0, REG_DWORD,
                           reinterpret_cast<const BYTE*>(&val), sizeof(val));
        }
        RegCloseKey(hMonKey);
    }

    HKEY hBaseKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_BASELINES_SUBKEY, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &hBaseKey, nullptr) == ERROR_SUCCESS) {
        for (const auto& kv : g_savedBaselines) {
            DWORD val = kv.second;
            RegSetValueExW(hBaseKey, kv.first.c_str(), 0, REG_DWORD,
                           reinterpret_cast<const BYTE*>(&val), sizeof(val));
        }
        RegCloseKey(hBaseKey);
    }
}

static bool HasMinimizedArg() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    bool found = false;
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--minimized") == 0) {
            found = true;
            break;
        }
    }
    LocalFree(argv);
    return found;
}

// Driver-Safe GPU Gamma LUT (Night Warmth, Stage 2 LUT Dimming, & Software Brightening)
static void MakeIdentityGamma(GammaRamp& ramp) {
    for (int i = 0; i < 256; ++i) {
        WORD v = static_cast<WORD>(i * 257);
        ramp.red[i] = v;
        ramp.green[i] = v;
        ramp.blue[i] = v;
    }
}

static bool ApplyGammaRamp(const MonitorEntry& mon, const GammaRamp& ramp) {
    HDC hdc = CreateDCW(L"DISPLAY", mon.deviceName.c_str(), nullptr, nullptr);
    if (!hdc) return false;
    BOOL ok = SetDeviceGammaRamp(hdc, const_cast<GammaRamp*>(&ramp));
    DeleteDC(hdc);
    return ok != FALSE;
}

static bool ReadCurrentGammaRamp(const MonitorEntry& mon, GammaRamp& out) {
    HDC hdc = CreateDCW(L"DISPLAY", mon.deviceName.c_str(), nullptr, nullptr);
    if (!hdc) return false;
    BOOL ok = GetDeviceGammaRamp(hdc, &out);
    DeleteDC(hdc);
    return ok != FALSE;
}

static void BuildAdjustedGamma(const GammaRamp& base, double gammaExp,
                               double dimScale, int warmthPct, GammaRamp& out) {
    constexpr int kMaxGdiDelta = 32512;
    constexpr double kInv65535 = 1.0 / 65535.0;

    double baseGamma = std::clamp(gammaExp, 0.48, 3.0);
    double w = std::clamp(warmthPct, 0, 100) / 100.0;
    // Keep headroom for warmth tint so white stays warm even at deep gamma dimming
    double minDimFloor = 0.54 + 0.08 * w;
    double safeDim = std::clamp(dimScale, minDimFloor, 1.0);

    const double chGain[3]  = { 1.0, 1.0 - 0.16 * w, 1.0 - 0.42 * w };
    const double chGamma[3] = { 1.0, 1.0 + 0.25 * w, 1.0 + 0.85 * w };

    auto buildChannel = [&](const WORD (&src)[256], WORD (&dst)[256], int ch) {
        double effGain = std::max(0.505, safeDim * chGain[ch]);
        double effGamma = baseGamma * chGamma[ch];

        WORD prev = 0;
        for (int i = 0; i < 256; ++i) {
            int id = i * 257;
            int minSafe = std::max(0, id - kMaxGdiDelta);
            int maxSafe = std::min(65535, id + kMaxGdiDelta);

            double norm = static_cast<double>(src[i]) * kInv65535;
            double curved = (norm > 0.0) ? std::pow(norm, effGamma) : 0.0;
            double target = std::clamp(curved * effGain, 0.0, 1.0);

            int val = static_cast<int>(std::lround(target * 65535.0));
            val = std::clamp(val, minSafe, maxSafe);
            if (val < static_cast<int>(prev)) {
                val = static_cast<int>(prev);
            }

            dst[i] = static_cast<WORD>(val);
            prev = dst[i];
        }
    };

    buildChannel(base.red,   out.red,   0);
    buildChannel(base.green, out.green, 1);
    buildChannel(base.blue,  out.blue,  2);
}

static bool CommitGamma(MonitorEntry& mon, size_t displayIdx1Based, double gammaExp, double dimScale) {
    bool ok = false;
    bool neutral = (std::fabs(gammaExp - 1.0) < 1e-6 && std::fabs(dimScale - 1.0) < 1e-6 && g_warmth == 0);
    if (neutral) {
        mon.hasActiveGamma = false;
        ok = ApplyGammaRamp(mon, mon.originalGamma);
    } else {
        GammaRamp adjusted{};
        BuildAdjustedGamma(mon.originalGamma, gammaExp, dimScale, g_warmth, adjusted);
        mon.activeGamma = adjusted;
        mon.hasActiveGamma = true;
        ok = ApplyGammaRamp(mon, adjusted);
    }

    if (!ok) {
        if (!mon.gammaFailed) {
            mon.gammaFailed = true;
            wchar_t buf[160]{};
            _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE,
                L"Display %zu: Gamma limited (HDR active). Using DDC + overlay.",
                displayIdx1Based);
            g_statusText = buf;
        }
    } else if (mon.gammaFailed) {
        mon.gammaFailed = false;
    }
    return ok;
}

static void ApplyMonitorOffset(MonitorEntry& mon, size_t displayIdx1Based, int offset,
                               bool updateDdc = true, bool forceDdc = false) {
    offset = std::clamp(offset, -100, 100);
    mon.offset = offset;

    if (offset == 0) {
        if (updateDdc && mon.hasDdc) {
            for (const auto& p : mon.physicals) {
                g_ddcWorker.Enqueue(p.workerSlot, p.curB, forceDdc);
            }
        }
        UpdateMonitorOverlay(mon, 0);
        CommitGamma(mon, displayIdx1Based, 1.0, 1.0);
        return;
    }

    if (offset < 0) {
        // 3-Stage Dimming Pipeline:
        //   With Hardware DDC:
        //     0 to -50  : Stage 1 - Pure hardware backlight (curB -> minB), zero overlay/gamma
        //    -50 to -75 : Stage 2 - Hardware at minB + GPU Gamma LUT dimming (1.0 -> 0.54)
        //    -75 to -100: Stage 3 - Hardware at minB + Gamma 0.54 + Overlay (0 -> 230) (~95% below 0% HW)
        //   Without Hardware DDC (or curB == minB):
        //     0 to -35  : Stage 2 - GPU Gamma LUT dimming (1.0 -> 0.54), zero overlay
        //    -35 to -100: Stage 3 - Gamma 0.54 + Overlay (0 -> 240) (~97% total dark)
        //   HDR Fallback (if Windows blocks GPU gamma):
        //     Overlay starts smoothly right after Stage 1 (or 0 without DDC) up to 242.
        bool anyDdcCanDim = false;
        for (const auto& p : mon.physicals) {
            if (p.maxB > p.minB && p.curB > p.minB) {
                anyDdcCanDim = true;
                break;
            }
        }

        if (mon.hasDdc && anyDdcCanDim) {
            if (offset >= -50) {
                double frac = static_cast<double>(offset + 50) / 50.0; // 1.0 at 0, 0.0 at -50
                if (updateDdc) {
                    for (const auto& p : mon.physicals) {
                        if (p.curB > p.minB) {
                            DWORD target = p.minB + static_cast<DWORD>(std::lround(frac * (p.curB - p.minB)));
                            g_ddcWorker.Enqueue(p.workerSlot, target, forceDdc);
                        }
                    }
                }
                UpdateMonitorOverlay(mon, 0);
                CommitGamma(mon, displayIdx1Based, 1.0, 1.0);
            } else {
                if (updateDdc) {
                    for (const auto& p : mon.physicals) {
                        g_ddcWorker.Enqueue(p.workerSlot, p.minB, forceDdc);
                    }
                }
                double lutFrac = std::clamp(static_cast<double>(-offset - 50) / 25.0, 0.0, 1.0);
                double dimScale = 1.0 - lutFrac * 0.46; // 1.0 down to 0.54
                double dimGamma = 1.0 + lutFrac * 0.35; // gentle shadow curve
                bool gammaOk = CommitGamma(mon, displayIdx1Based, dimGamma, dimScale);

                BYTE alpha = 0;
                if (gammaOk) {
                    if (offset < -75) {
                        double ovFrac = static_cast<double>(-offset - 75) / 25.0;
                        alpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(ovFrac * 230.0)), 0, 230));
                    }
                } else {
                    // HDR active: smooth overlay directly from -50 to -100
                    double ovFrac = static_cast<double>(-offset - 50) / 50.0;
                    alpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(ovFrac * 242.0)), 0, 242));
                }
                UpdateMonitorOverlay(mon, alpha);
            }
        } else {
            double lutFrac = std::clamp(static_cast<double>(-offset) / 35.0, 0.0, 1.0);
            double dimScale = 1.0 - lutFrac * 0.46;
            double dimGamma = 1.0 + lutFrac * 0.35;
            bool gammaOk = CommitGamma(mon, displayIdx1Based, dimGamma, dimScale);

            BYTE alpha = 0;
            if (gammaOk) {
                if (offset < -35) {
                    double ovFrac = static_cast<double>(-offset - 35) / 65.0;
                    alpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(ovFrac * 240.0)), 0, 240));
                }
            } else {
                double ovFrac = static_cast<double>(-offset) / 100.0;
                alpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(ovFrac * 242.0)), 0, 242));
            }
            UpdateMonitorOverlay(mon, alpha);
        }
    } else {
        // Brightening (0 to +100)
        UpdateMonitorOverlay(mon, 0);
        bool anyDdcCanBrighten = false;
        for (const auto& p : mon.physicals) {
            if (p.maxB > p.minB && p.maxB > p.curB) {
                anyDdcCanBrighten = true;
                break;
            }
        }

        if (mon.hasDdc && anyDdcCanBrighten) {
            double frac = static_cast<double>(offset) / 100.0;
            if (updateDdc) {
                for (const auto& p : mon.physicals) {
                    if (p.maxB > p.curB) {
                        DWORD target = p.curB + static_cast<DWORD>(std::lround(frac * (p.maxB - p.curB)));
                        g_ddcWorker.Enqueue(p.workerSlot, target, forceDdc);
                    }
                }
            }
            CommitGamma(mon, displayIdx1Based, 1.0, 1.0);
        } else {
            double liftFrac = static_cast<double>(offset) / 100.0;
            double gammaExp = 1.0 - liftFrac * 0.48;
            CommitGamma(mon, displayIdx1Based, gammaExp, 1.0);
        }
    }
}

// Keep-alive check: keeps overlays on top of borderless games and restores gamma if a game wipes it
static void EnforceActiveDisplayState() {
    bool anyOverlay = false;
    for (auto& m : g_monitors) {
        if (m.overlayAlpha > 0 && m.hwndOverlay) {
            anyOverlay = true;
            SetWindowPos(m.hwndOverlay, HWND_TOPMOST,
                         m.monitorRect.left, m.monitorRect.top,
                         m.monitorRect.right - m.monitorRect.left,
                         m.monitorRect.bottom - m.monitorRect.top,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        if (m.hasActiveGamma && !m.gammaFailed) {
            GammaRamp current{};
            if (ReadCurrentGammaRamp(m, current)) {
                if (std::memcmp(&current, &m.activeGamma, sizeof(GammaRamp)) != 0) {
                    ApplyGammaRamp(m, m.activeGamma);
                }
            }
        }
    }
    if (anyOverlay) {
        KeepMainWindowAboveOverlays();
    }
}

static void CloseMonitorHandles() {
    g_ddcWorker.ResetTargets();
    DestroyMonitorOverlays();
    for (auto& m : g_monitors) {
        for (auto& p : m.physicals) {
            if (p.hPhysical) {
                DestroyPhysicalMonitor(p.hPhysical);
                p.hPhysical = nullptr;
            }
        }
        m.physicals.clear();
        m.hasDdc = false;
    }
}

static BOOL CALLBACK MonitorEnumProc(HMONITOR hMon, HDC, LPRECT, LPARAM) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) return TRUE;

    MonitorEntry entry;
    entry.hMon = hMon;
    entry.monitorRect = mi.rcMonitor;
    entry.deviceName = mi.szDevice;
    entry.isPrimary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;

    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0) && dd.DeviceString[0] != L'\0') {
        entry.friendlyName = dd.DeviceString;
    } else {
        entry.friendlyName = mi.szDevice;
    }

    // Keep generic Windows names concise for the compact HUD
    if (entry.friendlyName == L"Generic PnP Monitor" || entry.friendlyName == L"Generic Monitor") {
        entry.friendlyName = L"Monitor";
    }
    if (entry.isPrimary) {
        entry.friendlyName += L" \u2022 Primary";
    }

    MakeIdentityGamma(entry.originalGamma);
    HDC hdc = CreateDCW(L"DISPLAY", mi.szDevice, nullptr, nullptr);
    if (hdc) {
        if (GetDeviceGammaRamp(hdc, &entry.originalGamma)) {
            entry.hasOriginalGamma = true;
        }
        DeleteDC(hdc);
    }

    DWORD numPhys = 0;
    const size_t displayIdx1Based = g_monitors.size() + 1;
    if (GetNumberOfPhysicalMonitorsFromHMONITOR(hMon, &numPhys) && numPhys > 0) {
        std::vector<PHYSICAL_MONITOR> phys(numPhys);
        if (GetPhysicalMonitorsFromHMONITOR(hMon, numPhys, phys.data())) {
            for (DWORD i = 0; i < numPhys; ++i) {
                DWORD minB = 0, curB = 0, maxB = 0;
                bool useVcp = false;
                if (ReadMonitorBrightnessWithRetry(phys[i].hPhysicalMonitor, minB, curB, maxB, useVcp)) {
                    if (maxB > minB) {
                        PhysicalMonitorInfo pm{};
                        pm.hPhysical = phys[i].hPhysicalMonitor;
                        pm.minB = minB;
                        pm.maxB = maxB;
                        pm.liveB = std::clamp(curB, minB, maxB);
                        pm.curB = pm.liveB;
                        pm.useLowLevelVcp = useVcp;
                        pm.workerSlot = g_ddcWorker.RegisterHandle(pm.hPhysical, pm.liveB, useVcp, displayIdx1Based);
                        entry.physicals.push_back(pm);
                        entry.hasDdc = true;
                    } else {
                        entry.ddcRangeLocked = true;
                        DestroyPhysicalMonitor(phys[i].hPhysicalMonitor);
                    }
                } else {
                    DestroyPhysicalMonitor(phys[i].hPhysicalMonitor);
                }
            }
        }
    }

    g_monitors.push_back(std::move(entry));
    return TRUE;
}

static void LayoutAndResizeWindow(HWND hwnd, bool centerWindow,
                                  const POINT* posOverride = nullptr, UINT dpiOverride = 0) {
    const int padX = S(12);
    const int winW = S(370);
    const int listTop = S(38);
    const bool compact = (g_monitors.size() >= 4);
    const int cardH = compact ? S(50) : S(56);
    const int gap = S(6);

    int contentY = 0;
    for (auto& m : g_monitors) {
        int rightMargin = compact ? (winW - padX - S(8)) : (winW - padX);
        m.cardRect = { padX, contentY, rightMargin, contentY + cardH };
        m.trackRect = {
            m.cardRect.left + S(10),
            m.cardRect.top + cardH - S(24),
            m.cardRect.right - S(62),
            m.cardRect.top + cardH - S(8)
        };
        m.resetBtnRect = {
            m.cardRect.right - S(54),
            m.cardRect.top + cardH - S(26),
            m.cardRect.right - S(8),
            m.cardRect.top + cardH - S(6)
        };
        contentY += cardH + gap;
    }

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    int maxListH = std::max(S(160), static_cast<int>((workArea.bottom - workArea.top) * 0.48));
    int listH = std::min(std::max(contentY, S(56)), maxListH);

    g_rcListViewport = { 0, listTop, winW, listTop + listH };
    g_maxScrollY = std::max(0, contentY - listH);
    g_scrollY = std::clamp(g_scrollY, 0, g_maxScrollY);

    int y = g_rcListViewport.bottom + S(2);

    // Night Warmth Card
    int warmthH = S(46);
    g_rcWarmthCard = { padX, y, winW - padX, y + warmthH };
    g_rcWarmthTrack = {
        g_rcWarmthCard.left + S(10),
        g_rcWarmthCard.top + S(24),
        g_rcWarmthCard.right - S(10),
        g_rcWarmthCard.top + S(40)
    };
    y += warmthH + S(6);

    // Action Buttons Row
    int btnH = S(26);
    int innerW = winW - padX * 2;
    int colGap = S(6);
    int resetW = (innerW - colGap * 2) * 42 / 100;
    int linkW  = (innerW - colGap * 2) * 32 / 100;
    g_rcResetAll = { padX, y, padX + resetW, y + btnH };
    g_rcLinkBtn  = { g_rcResetAll.right + colGap, y, g_rcResetAll.right + colGap + linkW, y + btnH };
    g_rcRefresh  = { g_rcLinkBtn.right + colGap, y, winW - padX, y + btnH };
    y += btnH + S(6);

    // Settings Row
    int setH = S(26);
    int halfW = (innerW - colGap) / 2;
    g_rcStartWithWin = { padX, y, padX + halfW, y + setH };
    g_rcCloseMode    = { g_rcStartWithWin.right + colGap, y, winW - padX, y + setH };
    y += setH + S(22);

    UINT dpi = dpiOverride ? dpiOverride : GetWindowDpiSafe(hwnd);
    RECT rc{ 0, 0, winW, y };
    AdjustRectForDpiSafe(&rc, static_cast<DWORD>(GetWindowLongW(hwnd, GWL_STYLE)),
                         static_cast<DWORD>(GetWindowLongW(hwnd, GWL_EXSTYLE)), dpi);
    int finalW = rc.right - rc.left;
    int finalH = rc.bottom - rc.top;

    if (posOverride) {
        SetWindowPos(hwnd, HWND_TOPMOST, posOverride->x, posOverride->y, finalW, finalH,
                     SWP_NOACTIVATE);
    } else if (centerWindow) {
        int sw = GetSystemMetrics(SM_CXSCREEN);
        int sh = GetSystemMetrics(SM_CYSCREEN);
        SetWindowPos(hwnd, HWND_TOPMOST, (sw - finalW) / 2, (sh - finalH) / 2, finalW, finalH,
                     SWP_NOACTIVATE);
    } else {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, finalW, finalH,
                     SWP_NOMOVE | SWP_NOACTIVATE);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

struct SavedMonitorState {
    int offset = 0;
    bool hasOriginalGamma = false;
    GammaRamp originalGamma{};
    bool hasDdc = false;
    DWORD baselineCurB = 50;
};

static void RefreshMonitors(HWND hwnd, bool centerWindow, bool preserveState = false) {
    if (g_draggingIndex >= 0 || g_draggingWarmth) {
        g_draggingIndex = -1;
        g_draggingWarmth = false;
        if (GetCapture() == hwnd) ReleaseCapture();
    }
    g_hoverSliderIndex = -1;
    g_hoverResetIndex = -1;

    std::unordered_map<std::wstring, SavedMonitorState> saved;
    if (preserveState) {
        for (const auto& m : g_monitors) {
            SavedMonitorState st;
            st.offset = m.offset;
            st.hasOriginalGamma = m.hasOriginalGamma;
            st.originalGamma = m.originalGamma;
            st.hasDdc = m.hasDdc;
            if (!m.physicals.empty()) st.baselineCurB = m.physicals[0].curB;
            saved[m.deviceName] = st;
        }
    }

    CloseMonitorHandles();
    g_monitors.clear();
    EnumDisplayMonitors(nullptr, nullptr, MonitorEnumProc, 0);

    bool restoredAny = false;
    size_t ddcCount = 0;
    if (preserveState) {
        for (size_t i = 0; i < g_monitors.size(); ++i) {
            auto& m = g_monitors[i];
            if (m.hasDdc) ++ddcCount;
            auto it = saved.find(m.deviceName);
            if (it != saved.end()) {
                if (it->second.hasOriginalGamma) {
                    m.originalGamma = it->second.originalGamma;
                    m.hasOriginalGamma = true;
                }
                if (m.hasDdc && it->second.hasDdc) {
                    for (auto& p : m.physicals) {
                        p.curB = std::clamp(it->second.baselineCurB, p.minB, p.maxB);
                    }
                }
                m.offset = it->second.offset;
            } else {
                std::wstring regKey = MakeMonitorRegKey(m.deviceName);
                auto sit = g_savedOffsets.find(regKey);
                if (sit != g_savedOffsets.end()) {
                    m.offset = std::clamp(sit->second, -100, 100);
                }
            }
            if (m.offset != 0 || g_warmth > 0) {
                ApplyMonitorOffset(m, i + 1, m.offset, true, true);
            }
        }
    } else {
        for (size_t i = 0; i < g_monitors.size(); ++i) {
            auto& m = g_monitors[i];
            if (m.hasDdc) ++ddcCount;
            std::wstring regKey = MakeMonitorRegKey(m.deviceName);
            auto sit = g_savedOffsets.find(regKey);
            if (sit != g_savedOffsets.end()) {
                m.offset = std::clamp(sit->second, -100, 100);
            }
            // Recover saved hardware baseline if a previous session closed abruptly while dimmed
            if (m.hasDdc && m.offset != 0) {
                auto bit = g_savedBaselines.find(regKey);
                if (bit != g_savedBaselines.end()) {
                    for (auto& p : m.physicals) {
                        DWORD savedBase = std::clamp(bit->second, p.minB, p.maxB);
                        if (savedBase > p.minB && p.liveB <= p.minB) {
                            p.curB = savedBase;
                        }
                    }
                }
            }
            if (m.offset != 0 || g_warmth > 0) {
                ApplyMonitorOffset(m, i + 1, m.offset, true, true);
                restoredAny = true;
            }
        }
    }

    wchar_t buf[180]{};
    if (ddcCount < g_monitors.size()) {
        _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE,
            L"%zu/%zu HW DDC. Enable DDC/CI in monitor menu for SW displays.",
            ddcCount, g_monitors.size());
    } else if (restoredAny) {
        _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE,
            L"%zu display(s) on HW DDC. Saved levels restored.",
            g_monitors.size());
    } else {
        _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE,
            L"%zu display(s) on HW DDC. Double-click slider to reset.",
            g_monitors.size());
    }
    g_statusText = buf;
    LayoutAndResizeWindow(hwnd, centerWindow);
}

// System Tray Helpers
static void InitTrayIcon(HWND hwnd) {
    g_nid = {};
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = g_iconSmall ? g_iconSmall : LoadIconW(nullptr, IDI_APPLICATION);
    wcsncpy(g_nid.szTip, L"DimShift (Click to toggle)", ARRAYSIZE(g_nid.szTip) - 1);
    g_nid.szTip[ARRAYSIZE(g_nid.szTip) - 1] = L'\0';
    g_trayActive = (Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE);
}

static void TogglePopupWindow(HWND hwnd) {
    if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, SW_RESTORE);
        KeepMainWindowAboveOverlays();
        SetForegroundWindow(hwnd);
    }
}

static void ShowTrayMenu(HWND hwnd) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_SHOW,
                IsWindowVisible(hwnd) ? L"Hide Sliders" : L"Show Sliders");
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_RESET, L"Reset All to Default");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING | (g_startWithWin ? MF_CHECKED : MF_UNCHECKED),
                IDM_TRAY_AUTOSTART, L"Start with Windows");
    AppendMenuW(hMenu, MF_STRING | (g_minimizeToTray ? MF_CHECKED : MF_UNCHECKED),
                IDM_TRAY_CLOSE_MODE, L"Close (X) Minimizes to Tray");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_TRAY_EXIT, L"Exit");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
}

static void ToggleStartWithWindows(HWND hwnd) {
    bool next = !g_startWithWin;
    if (SetStartWithWindows(next)) {
        g_startWithWin = next;
        g_statusText = g_startWithWin
            ? L"Startup enabled (launches quietly in tray)."
            : L"Startup disabled.";
    } else {
        g_statusText = L"Could not update startup registry entry.";
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void ToggleCloseMode(HWND hwnd) {
    g_minimizeToTray = !g_minimizeToTray;
    SaveSettings();
    g_statusText = g_minimizeToTray
        ? L"Close (X) hides to system tray."
        : L"Close (X) exits DimShift completely.";
    InvalidateRect(hwnd, nullptr, FALSE);
}

// Drawing Helpers
static void DestroyFonts() {
    HFONT* fonts[] = { &g_fontTitle, &g_fontSub, &g_fontBold, &g_fontNormal, &g_fontMono, &g_fontBadge };
    for (HFONT* f : fonts) {
        if (*f) { DeleteObject(*f); *f = nullptr; }
    }
}

static void RebuildFonts() {
    DestroyFonts();
    g_fontTitle = CreateFontW(-S(15), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_fontBold = CreateFontW(-S(12), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_fontNormal = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_fontSub = CreateFontW(-S(10), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_fontMono = CreateFontW(-S(11), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        FIXED_PITCH | FF_MODERN, L"Consolas");
    g_fontBadge = CreateFontW(-S(9), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

static void FillRoundRect(HDC hdc, RECT rc, int radius, COLORREF fillCol, COLORREF borderCol, int borderWidth = 1) {
    HBRUSH hBrush = CreateSolidBrush(fillCol);
    HPEN hPen = (borderWidth > 0) ? CreatePen(PS_SOLID, borderWidth, borderCol) : static_cast<HPEN>(GetStockObject(NULL_PEN));
    HGDIOBJ oldB = SelectObject(hdc, hBrush);
    HGDIOBJ oldP = SelectObject(hdc, hPen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, oldB);
    SelectObject(hdc, oldP);
    DeleteObject(hBrush);
    if (borderWidth > 0) DeleteObject(hPen);
}

static void DrawPillToggle(HDC hdc, const RECT& rc, const wchar_t* label, bool isOn, bool hovered) {
    COLORREF bg   = hovered ? COL_BTN_HOVER : COL_CARD;
    COLORREF bord = isOn ? COL_ACCENT_DIM : COL_CARD_BORDER;
    FillRoundRect(hdc, rc, S(7), bg, bord, 1);

    int pillW = S(26);
    int pillH = S(14);
    int pillX = rc.right - S(8) - pillW;
    int pillY = (rc.top + rc.bottom - pillH) / 2;
    RECT rcPill{ pillX, pillY, pillX + pillW, pillY + pillH };
    FillRoundRect(hdc, rcPill, pillH, isOn ? COL_ACCENT : COL_TRACK,
                  isOn ? COL_ACCENT : COL_CARD_BORDER, 1);

    int knobD = S(10);
    int pad   = S(2);
    int knobX = isOn ? (rcPill.right - pad - knobD) : (rcPill.left + pad);
    int knobY = rcPill.top + pad;
    HBRUSH kBr = CreateSolidBrush(isOn ? RGB(255, 255, 255) : COL_TEXT_MUTED);
    HGDIOBJ oldB = SelectObject(hdc, kBr);
    HGDIOBJ oldP = SelectObject(hdc, GetStockObject(NULL_PEN));
    Ellipse(hdc, knobX, knobY, knobX + knobD, knobY + knobD);
    SelectObject(hdc, oldB);
    SelectObject(hdc, oldP);
    DeleteObject(kBr);

    SelectObject(hdc, g_fontNormal);
    SetTextColor(hdc, COL_TEXT);
    RECT rcText{ rc.left + S(8), rc.top, pillX - S(4), rc.bottom };
    DrawTextW(hdc, label, -1, &rcText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static int OffsetToX(const RECT& track, int offset) {
    int pad = S(7);
    int left = track.left + pad;
    int right = track.right - pad;
    double norm = static_cast<double>(offset + 100) / 200.0;
    return left + static_cast<int>(std::lround(norm * (right - left)));
}

static int XToOffset(const RECT& track, int x) {
    int pad = S(7);
    int left = track.left + pad;
    int right = track.right - pad;
    if (right <= left) return 0;
    double norm = std::clamp(static_cast<double>(x - left) / static_cast<double>(right - left), 0.0, 1.0);
    int val = static_cast<int>(std::lround(norm * 200.0 - 100.0));
    if (val >= -3 && val <= 3) val = 0;
    return val;
}

static int WarmthToX(const RECT& track, int pct) {
    int pad = S(7);
    int left = track.left + pad;
    int right = track.right - pad;
    double norm = std::clamp(pct, 0, 100) / 100.0;
    return left + static_cast<int>(std::lround(norm * (right - left)));
}

static int XToWarmth(const RECT& track, int x) {
    int pad = S(7);
    int left = track.left + pad;
    int right = track.right - pad;
    if (right <= left) return 0;
    double norm = std::clamp(static_cast<double>(x - left) / static_cast<double>(right - left), 0.0, 1.0);
    return static_cast<int>(std::lround(norm * 100.0));
}

static void DrawScene(HWND hwnd, HDC hdcOut) {
    RECT client{};
    GetClientRect(hwnd, &client);
    int w = client.right - client.left;
    int h = client.bottom - client.top;
    if (w <= 0 || h <= 0) return;

    HDC hdc = CreateCompatibleDC(hdcOut);
    if (!hdc) return;
    HBITMAP hbm = CreateCompatibleBitmap(hdcOut, w, h);
    if (!hbm) {
        DeleteDC(hdc);
        return;
    }
    HGDIOBJ oldBmp = SelectObject(hdc, hbm);

    HBRUSH bgBrush = CreateSolidBrush(COL_BG);
    FillRect(hdc, &client, bgBrush);
    DeleteObject(bgBrush);
    SetBkMode(hdc, TRANSPARENT);

    // Compact single-row header
    HGDIOBJ oldFont = SelectObject(hdc, g_fontTitle);
    SetTextColor(hdc, COL_TEXT);
    RECT rcTitle{ S(12), S(8), S(160), S(32) };
    DrawTextW(hdc, L"DimShift", -1, &rcTitle, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(hdc, g_fontSub);
    SetTextColor(hdc, COL_TEXT_MUTED);
    RECT rcHint{ S(160), S(9), w - S(12), S(32) };
    DrawTextW(hdc, L"-100%  |  0  |  +100%", -1, &rcHint, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    int savedDC = SaveDC(hdc);
    IntersectClipRect(hdc, g_rcListViewport.left, g_rcListViewport.top,
                      g_rcListViewport.right, g_rcListViewport.bottom);
    SetViewportOrgEx(hdc, 0, g_rcListViewport.top - g_scrollY, nullptr);

    for (size_t i = 0; i < g_monitors.size(); ++i) {
        const auto& m = g_monitors[i];
        FillRoundRect(hdc, m.cardRect, S(9), COL_CARD, COL_CARD_BORDER, 1);

        // Monitor label
        SelectObject(hdc, g_fontBold);
        SetTextColor(hdc, COL_TEXT);
        std::wstring nameText = L"Display " + std::to_wstring(i + 1) + L": " + m.friendlyName;
        RECT rcName{ m.cardRect.left + S(10), m.cardRect.top + S(5), m.cardRect.right - S(100), m.cardRect.top + S(23) };
        DrawTextW(hdc, nameText.c_str(), -1, &rcName, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // Mode badge (DDC vs SW)
        RECT rcBadge{ m.cardRect.right - S(94), m.cardRect.top + S(7), m.cardRect.right - S(62), m.cardRect.top + S(21) };
        FillRoundRect(hdc, rcBadge, S(4), m.hasDdc ? COL_DDC_BG : COL_SW_BG,
                      m.hasDdc ? COL_DDC_FG : COL_SW_FG, 1);
        SelectObject(hdc, g_fontBadge);
        SetTextColor(hdc, m.hasDdc ? COL_DDC_FG : COL_SW_FG);
        DrawTextW(hdc, m.hasDdc ? L"DDC" : L"SW", -1, &rcBadge, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // Value readout
        SelectObject(hdc, g_fontMono);
        bool deepRegion = m.hasDdc ? (m.offset < -50) : (m.offset < 0);
        COLORREF valCol = (m.offset == 0) ? COL_TEXT_MUTED : (deepRegion ? COL_AMBER : COL_ACCENT);
        SetTextColor(hdc, valCol);
        wchar_t valBuf[32]{};
        if (m.offset == 0) {
            _snwprintf_s(valBuf, ARRAYSIZE(valBuf), _TRUNCATE, L"0%%");
        } else if (m.offset > 0) {
            _snwprintf_s(valBuf, ARRAYSIZE(valBuf), _TRUNCATE, L"+%d%%", m.offset);
        } else {
            _snwprintf_s(valBuf, ARRAYSIZE(valBuf), _TRUNCATE, L"%d%%", m.offset);
        }
        RECT rcVal{ m.cardRect.right - S(58), m.cardRect.top + S(5), m.cardRect.right - S(10), m.cardRect.top + S(23) };
        DrawTextW(hdc, valBuf, -1, &rcVal, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

        // Slider track
        int midY = (m.trackRect.top + m.trackRect.bottom) / 2;
        int trackH = S(5);
        RECT rcTrackBar{ m.trackRect.left + S(4), midY - trackH / 2, m.trackRect.right - S(4), midY + trackH / 2 };
        FillRoundRect(hdc, rcTrackBar, trackH, COL_TRACK, COL_TRACK, 0);

        // Center tick (0%)
        int centerX = OffsetToX(m.trackRect, 0);
        HPEN tickPen = CreatePen(PS_SOLID, S(1), COL_CENTER_TICK);
        HGDIOBJ oldPen = SelectObject(hdc, tickPen);
        MoveToEx(hdc, centerX, midY - S(6), nullptr);
        LineTo(hdc, centerX, midY + S(7));
        // Subtle tick at -50% on DDC monitors marking hardware 0% -> deep dim transition
        if (m.hasDdc) {
            int hwZeroX = OffsetToX(m.trackRect, -50);
            MoveToEx(hdc, hwZeroX, midY - S(4), nullptr);
            LineTo(hdc, hwZeroX, midY + S(5));
        }
        SelectObject(hdc, oldPen);
        DeleteObject(tickPen);

        int thumbX = OffsetToX(m.trackRect, m.offset);
        if (thumbX != centerX) {
            RECT rcFill{
                std::min(centerX, thumbX),
                midY - trackH / 2,
                std::max(centerX, thumbX),
                midY + trackH / 2
            };
            COLORREF fillCol = deepRegion ? COL_AMBER : COL_ACCENT;
            FillRoundRect(hdc, rcFill, trackH, fillCol, fillCol, 0);
        }

        bool activeThumb = (static_cast<int>(i) == g_draggingIndex || static_cast<int>(i) == g_hoverSliderIndex);
        int r = activeThumb ? S(7) : S(6);
        COLORREF thumbCol = deepRegion ? COL_AMBER : COL_ACCENT;
        HBRUSH thumbBr = CreateSolidBrush(thumbCol);
        HPEN thumbPen = CreatePen(PS_SOLID, S(2), COL_BG);
        HGDIOBJ oldTB = SelectObject(hdc, thumbBr);
        HGDIOBJ oldTP = SelectObject(hdc, thumbPen);
        Ellipse(hdc, thumbX - r, midY - r, thumbX + r, midY + r);
        SelectObject(hdc, oldTB);
        SelectObject(hdc, oldTP);
        DeleteObject(thumbBr);
        DeleteObject(thumbPen);

        bool hovR = (static_cast<int>(i) == g_hoverResetIndex);
        FillRoundRect(hdc, m.resetBtnRect, S(6), hovR ? COL_BTN_HOVER : COL_BTN, COL_CARD_BORDER, 1);
        SelectObject(hdc, g_fontSub);
        SetTextColor(hdc, COL_TEXT);
        RECT rcBtn = m.resetBtnRect;
        DrawTextW(hdc, L"Reset", -1, &rcBtn, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    RestoreDC(hdc, savedDC);

    if (g_maxScrollY > 0) {
        int vpH = g_rcListViewport.bottom - g_rcListViewport.top;
        int totalH = vpH + g_maxScrollY;
        int thumbH = std::max(S(24), (vpH * vpH) / totalH);
        int thumbY = g_rcListViewport.top + (g_scrollY * (vpH - thumbH)) / g_maxScrollY;
        RECT rcBar{ w - S(9), thumbY, w - S(4), thumbY + thumbH };
        FillRoundRect(hdc, rcBar, S(3), COL_CENTER_TICK, COL_CENTER_TICK, 0);
    }

    // Night Warmth Card
    FillRoundRect(hdc, g_rcWarmthCard, S(9), COL_CARD, COL_CARD_BORDER, 1);
    SelectObject(hdc, g_fontBold);
    SetTextColor(hdc, COL_TEXT);
    RECT rcWarmLbl{ g_rcWarmthCard.left + S(10), g_rcWarmthCard.top + S(5), g_rcWarmthCard.right - S(70), g_rcWarmthCard.top + S(22) };
    DrawTextW(hdc, L"Night Warmth", -1, &rcWarmLbl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(hdc, g_fontMono);
    SetTextColor(hdc, g_warmth > 0 ? COL_AMBER : COL_TEXT_MUTED);
    wchar_t warmBuf[32]{};
    if (g_warmth == 0) {
        _snwprintf_s(warmBuf, ARRAYSIZE(warmBuf), _TRUNCATE, L"Off");
    } else {
        _snwprintf_s(warmBuf, ARRAYSIZE(warmBuf), _TRUNCATE, L"%d%%", g_warmth);
    }
    RECT rcWarmVal{ g_rcWarmthCard.right - S(64), g_rcWarmthCard.top + S(5), g_rcWarmthCard.right - S(10), g_rcWarmthCard.top + S(22) };
    DrawTextW(hdc, warmBuf, -1, &rcWarmVal, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    int wMidY = (g_rcWarmthTrack.top + g_rcWarmthTrack.bottom) / 2;
    int wTrackH = S(5);
    RECT rcWTrack{ g_rcWarmthTrack.left + S(4), wMidY - wTrackH / 2, g_rcWarmthTrack.right - S(4), wMidY + wTrackH / 2 };
    FillRoundRect(hdc, rcWTrack, wTrackH, COL_TRACK, COL_TRACK, 0);

    int wThumbX = WarmthToX(g_rcWarmthTrack, g_warmth);
    if (g_warmth > 0) {
        RECT rcWFill{ g_rcWarmthTrack.left + S(4), wMidY - wTrackH / 2, wThumbX, wMidY + wTrackH / 2 };
        FillRoundRect(hdc, rcWFill, wTrackH, COL_AMBER, COL_AMBER, 0);
    }
    int wr = (g_draggingWarmth || g_hoverWarmth) ? S(7) : S(6);
    HBRUSH wBr = CreateSolidBrush(g_warmth > 0 ? COL_AMBER : COL_CENTER_TICK);
    HPEN wPen = CreatePen(PS_SOLID, S(2), COL_BG);
    HGDIOBJ oldWB = SelectObject(hdc, wBr);
    HGDIOBJ oldWP = SelectObject(hdc, wPen);
    Ellipse(hdc, wThumbX - wr, wMidY - wr, wThumbX + wr, wMidY + wr);
    SelectObject(hdc, oldWB);
    SelectObject(hdc, oldWP);
    DeleteObject(wBr);
    DeleteObject(wPen);

    // Action Buttons
    FillRoundRect(hdc, g_rcResetAll, S(7), g_hoverResetAll ? COL_BTN_PRI_HOV : COL_BTN_PRIMARY, COL_BTN_PRI_HOV, 0);
    SelectObject(hdc, g_fontBold);
    SetTextColor(hdc, RGB(255, 255, 255));
    RECT rcRA = g_rcResetAll;
    DrawTextW(hdc, L"Reset All", -1, &rcRA, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    COLORREF linkFill = g_linkAll ? COL_ACCENT_DIM : (g_hoverLink ? COL_BTN_HOVER : COL_BTN);
    COLORREF linkBord = g_linkAll ? COL_ACCENT : COL_CARD_BORDER;
    FillRoundRect(hdc, g_rcLinkBtn, S(7), linkFill, linkBord, 1);
    SelectObject(hdc, g_fontNormal);
    SetTextColor(hdc, COL_TEXT);
    RECT rcLB = g_rcLinkBtn;
    DrawTextW(hdc, g_linkAll ? L"Link: ON" : L"Link: OFF", -1, &rcLB, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    FillRoundRect(hdc, g_rcRefresh, S(7), g_hoverRefresh ? COL_BTN_HOVER : COL_BTN, COL_CARD_BORDER, 1);
    SelectObject(hdc, g_fontNormal);
    SetTextColor(hdc, COL_TEXT);
    RECT rcRF = g_rcRefresh;
    DrawTextW(hdc, L"Refresh", -1, &rcRF, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Settings Row
    DrawPillToggle(hdc, g_rcStartWithWin, L"Startup", g_startWithWin, g_hoverStartWithWin);
    DrawPillToggle(hdc, g_rcCloseMode, g_minimizeToTray ? L"Close: Tray" : L"Close: Exit",
                   g_minimizeToTray, g_hoverCloseMode);

    // Status bar
    SelectObject(hdc, g_fontSub);
    SetTextColor(hdc, COL_TEXT_MUTED);
    RECT rcStatus{ S(12), h - S(18), w - S(12), h - S(3) };
    DrawTextW(hdc, g_statusText.c_str(), -1, &rcStatus, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(hdcOut, 0, 0, w, h, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, oldFont);
    SelectObject(hdc, oldBmp);
    DeleteObject(hbm);
    DeleteDC(hdc);
}

static void SetSliderValue(int idx, int newOffset) {
    if (idx < 0 || idx >= static_cast<int>(g_monitors.size())) return;
    if (g_linkAll) {
        for (size_t i = 0; i < g_monitors.size(); ++i) {
            ApplyMonitorOffset(g_monitors[i], i + 1, newOffset, true, false);
        }
    } else {
        ApplyMonitorOffset(g_monitors[static_cast<size_t>(idx)], static_cast<size_t>(idx) + 1, newOffset, true, false);
    }
    InvalidateRect(g_hwndMain, nullptr, FALSE);
}

static void SetWarmthValue(int pct) {
    g_warmth = std::clamp(pct, 0, 100);
    for (size_t i = 0; i < g_monitors.size(); ++i) {
        ApplyMonitorOffset(g_monitors[i], i + 1, g_monitors[i].offset, false, false);
    }
    InvalidateRect(g_hwndMain, nullptr, FALSE);
}

static void ResetAllMonitors() {
    g_warmth = 0;
    for (size_t i = 0; i < g_monitors.size(); ++i) {
        ApplyMonitorOffset(g_monitors[i], i + 1, 0, true, true);
    }
    SaveSettings();
    g_statusText = L"All monitors and warmth restored to defaults.";
    InvalidateRect(g_hwndMain, nullptr, FALSE);
}

static void ClearHoverState(HWND hwnd) {
    if (g_hoverSliderIndex != -1 || g_hoverResetIndex != -1 || g_hoverWarmth ||
        g_hoverResetAll || g_hoverRefresh || g_hoverLink ||
        g_hoverStartWithWin || g_hoverCloseMode) {
        g_hoverSliderIndex = -1;
        g_hoverResetIndex = -1;
        g_hoverWarmth = false;
        g_hoverResetAll = false;
        g_hoverRefresh = false;
        g_hoverLink = false;
        g_hoverStartWithWin = false;
        g_hoverCloseMode = false;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

static bool HitTestInteractive(POINT pt) {
    if (g_draggingIndex >= 0 || g_draggingWarmth) return true;
    if (PtInRect(&g_rcResetAll, pt) || PtInRect(&g_rcLinkBtn, pt) ||
        PtInRect(&g_rcRefresh, pt) || PtInRect(&g_rcStartWithWin, pt) ||
        PtInRect(&g_rcCloseMode, pt)) {
        return true;
    }
    RECT hitWarmth = g_rcWarmthTrack;
    InflateRect(&hitWarmth, S(6), S(7));
    if (PtInRect(&hitWarmth, pt)) return true;

    if (PtInRect(&g_rcListViewport, pt)) {
        POINT listPt{ pt.x, pt.y - g_rcListViewport.top + g_scrollY };
        for (const auto& m : g_monitors) {
            if (PtInRect(&m.resetBtnRect, listPt)) return true;
            RECT hitTrack = m.trackRect;
            InflateRect(&hitTrack, S(6), S(7));
            if (PtInRect(&hitTrack, listPt)) return true;
        }
    }
    return false;
}

static void RestoreHardwareOnShutdown() {
    for (auto& m : g_monitors) {
        if (m.hasActiveGamma) {
            ApplyGammaRamp(m, m.originalGamma);
        }
        if (m.hasDdc && m.offset != 0) {
            for (auto& p : m.physicals) {
                if (p.hPhysical) {
                    WriteMonitorBrightnessRaw(p.hPhysical, p.curB, p.useLowLevelVcp);
                }
            }
        }
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_msgTaskbarCreated != 0 && msg == g_msgTaskbarCreated) {
        InitTrayIcon(hwnd);
        return 0;
    }

    switch (msg) {
        case WM_CREATE: {
            g_curArrow = LoadCursorW(nullptr, IDC_ARROW);
            g_curHand  = LoadCursorW(nullptr, IDC_HAND);
            g_dpiScale = static_cast<float>(GetWindowDpiSafe(hwnd)) / 96.0f;

            EnableDarkTitleBar(hwnd);
            RebuildFonts();
            LoadSettings();

            g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
            InitTrayIcon(hwnd);

            g_ddcWorker.Start(hwnd);
            RefreshMonitors(hwnd, true, false);
            SetTimer(hwnd, IDT_KEEPALIVE, 750, nullptr);
            g_fgHook = SetWinEventHook(
                EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                nullptr, ForegroundEventProc, 0, 0,
                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS
            );
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            DrawScene(hwnd, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                SetCursor(HitTestInteractive(pt) ? g_curHand : g_curArrow);
                return TRUE;
            }
            break;
        }

        case WM_DPICHANGED: {
            UINT newDpi = HIWORD(wParam);
            g_dpiScale = (newDpi > 0) ? (static_cast<float>(newDpi) / 96.0f) : 1.0f;
            RebuildFonts();
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            POINT origin{ suggested->left, suggested->top };
            LayoutAndResizeWindow(hwnd, false, &origin, newDpi);
            return 0;
        }

        case WM_DISPLAYCHANGE: {
            SetTimer(hwnd, IDT_DISPLAY_CHANGE, 500, nullptr);
            return 0;
        }

        case WM_POWERBROADCAST: {
            if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
                KillTimer(hwnd, IDT_DISPLAY_CHANGE);
                SetTimer(hwnd, IDT_POWER_RESUME, 1000, nullptr);
            }
            return TRUE;
        }

        case WM_REASSERT_STATE: {
            EnforceActiveDisplayState();
            return 0;
        }

        case WM_TIMER: {
            if (wParam == IDT_KEEPALIVE) {
                EnforceActiveDisplayState();
                return 0;
            }
            if (wParam == IDT_DISPLAY_CHANGE) {
                KillTimer(hwnd, IDT_DISPLAY_CHANGE);
                RefreshMonitors(hwnd, false, true);
                g_statusText = L"Display change detected. Levels re-applied.";
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wParam == IDT_POWER_RESUME) {
                KillTimer(hwnd, IDT_POWER_RESUME);
                RefreshMonitors(hwnd, false, true);
                g_statusText = L"Monitors re-acquired after wake.";
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }

        case WM_DDC_STATUS: {
            wchar_t buf[160]{};
            _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE,
                L"Display %zu: DDC write failed (click Refresh or check monitor OSD).",
                static_cast<size_t>(wParam));
            g_statusText = buf;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_SHOW_EXISTING: {
            if (IsIconic(hwnd)) {
                ShowWindow(hwnd, SW_RESTORE);
            } else {
                ShowWindow(hwnd, SW_SHOW);
            }
            KeepMainWindowAboveOverlays();
            SetForegroundWindow(hwnd);
            return 0;
        }

        case WM_TRAYICON: {
            if (lParam == WM_LBUTTONUP) {
                TogglePopupWindow(hwnd);
            } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                ShowTrayMenu(hwnd);
            }
            return 0;
        }

        case WM_COMMAND: {
            switch (LOWORD(wParam)) {
                case IDM_TRAY_SHOW:       TogglePopupWindow(hwnd); return 0;
                case IDM_TRAY_RESET:      ResetAllMonitors(); return 0;
                case IDM_TRAY_AUTOSTART:  ToggleStartWithWindows(hwnd); return 0;
                case IDM_TRAY_CLOSE_MODE: ToggleCloseMode(hwnd); return 0;
                case IDM_TRAY_EXIT:       DestroyWindow(hwnd); return 0;
            }
            break;
        }

        case WM_CLOSE: {
            if (g_minimizeToTray && g_trayActive) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            POINT pt{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
            RECT hitWarmth = g_rcWarmthTrack;
            InflateRect(&hitWarmth, S(6), S(7));
            if (PtInRect(&hitWarmth, pt)) {
                SetWarmthValue(0);
                SaveSettings();
                g_statusText = L"Night Warmth reset to Off.";
                return 0;
            }
            if (PtInRect(&g_rcListViewport, pt)) {
                POINT listPt{ pt.x, pt.y - g_rcListViewport.top + g_scrollY };
                for (size_t i = 0; i < g_monitors.size(); ++i) {
                    RECT hitTrack = g_monitors[i].trackRect;
                    InflateRect(&hitTrack, S(6), S(7));
                    if (PtInRect(&hitTrack, listPt)) {
                        ApplyMonitorOffset(g_monitors[i], i + 1, 0, true, true);
                        SaveSettings();
                        wchar_t buf[96]{};
                        _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, L"Display %zu reset to default.", i + 1);
                        g_statusText = buf;
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                }
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            POINT pt{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };

            if (PtInRect(&g_rcResetAll, pt)) {
                ResetAllMonitors();
                return 0;
            }
            if (PtInRect(&g_rcLinkBtn, pt)) {
                g_linkAll = !g_linkAll;
                SaveSettings();
                g_statusText = g_linkAll
                    ? L"Link ON: dragging any slider moves all displays."
                    : L"Link OFF: adjust each display independently.";
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (PtInRect(&g_rcRefresh, pt)) {
                RefreshMonitors(hwnd, false, true);
                return 0;
            }
            if (PtInRect(&g_rcStartWithWin, pt)) {
                ToggleStartWithWindows(hwnd);
                return 0;
            }
            if (PtInRect(&g_rcCloseMode, pt)) {
                ToggleCloseMode(hwnd);
                return 0;
            }

            RECT hitWarmth = g_rcWarmthTrack;
            InflateRect(&hitWarmth, S(6), S(7));
            if (PtInRect(&hitWarmth, pt)) {
                g_draggingWarmth = true;
                SetCapture(hwnd);
                SetWarmthValue(XToWarmth(g_rcWarmthTrack, pt.x));
                return 0;
            }

            if (PtInRect(&g_rcListViewport, pt)) {
                POINT listPt{ pt.x, pt.y - g_rcListViewport.top + g_scrollY };
                for (size_t i = 0; i < g_monitors.size(); ++i) {
                    if (PtInRect(&g_monitors[i].resetBtnRect, listPt)) {
                        ApplyMonitorOffset(g_monitors[i], i + 1, 0, true, true);
                        SaveSettings();
                        wchar_t buf[96]{};
                        _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, L"Display %zu reset to default.", i + 1);
                        g_statusText = buf;
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                    RECT hitTrack = g_monitors[i].trackRect;
                    InflateRect(&hitTrack, S(6), S(7));
                    if (PtInRect(&hitTrack, listPt)) {
                        g_draggingIndex = static_cast<int>(i);
                        SetCapture(hwnd);
                        int val = XToOffset(g_monitors[i].trackRect, listPt.x);
                        SetSliderValue(g_draggingIndex, val);
                        return 0;
                    }
                }
            }
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (!g_trackingMouse) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                if (TrackMouseEvent(&tme)) g_trackingMouse = true;
            }

            POINT pt{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };

            if (g_draggingWarmth) {
                int wv = XToWarmth(g_rcWarmthTrack, pt.x);
                if (wv != g_warmth) SetWarmthValue(wv);
                return 0;
            }

            if (g_draggingIndex >= 0 && g_draggingIndex < static_cast<int>(g_monitors.size())) {
                int val = XToOffset(g_monitors[static_cast<size_t>(g_draggingIndex)].trackRect, pt.x);
                if (val != g_monitors[static_cast<size_t>(g_draggingIndex)].offset) {
                    SetSliderValue(g_draggingIndex, val);
                }
                return 0;
            }

            int prevSlider = g_hoverSliderIndex;
            int prevReset = g_hoverResetIndex;
            bool prevWarmth = g_hoverWarmth;
            bool prevRA = g_hoverResetAll;
            bool prevRef = g_hoverRefresh;
            bool prevLink = g_hoverLink;
            bool prevStart = g_hoverStartWithWin;
            bool prevClose = g_hoverCloseMode;

            g_hoverSliderIndex = -1;
            g_hoverResetIndex = -1;
            RECT hitWarmth = g_rcWarmthTrack;
            InflateRect(&hitWarmth, S(6), S(7));
            g_hoverWarmth = PtInRect(&hitWarmth, pt) != FALSE;
            g_hoverResetAll = PtInRect(&g_rcResetAll, pt) != FALSE;
            g_hoverRefresh = PtInRect(&g_rcRefresh, pt) != FALSE;
            g_hoverLink = PtInRect(&g_rcLinkBtn, pt) != FALSE;
            g_hoverStartWithWin = PtInRect(&g_rcStartWithWin, pt) != FALSE;
            g_hoverCloseMode = PtInRect(&g_rcCloseMode, pt) != FALSE;

            if (PtInRect(&g_rcListViewport, pt)) {
                POINT listPt{ pt.x, pt.y - g_rcListViewport.top + g_scrollY };
                for (size_t i = 0; i < g_monitors.size(); ++i) {
                    RECT hitTrack = g_monitors[i].trackRect;
                    InflateRect(&hitTrack, S(6), S(7));
                    if (PtInRect(&hitTrack, listPt)) g_hoverSliderIndex = static_cast<int>(i);
                    if (PtInRect(&g_monitors[i].resetBtnRect, listPt)) g_hoverResetIndex = static_cast<int>(i);
                }
            }

            if (prevSlider != g_hoverSliderIndex || prevReset != g_hoverResetIndex ||
                prevWarmth != g_hoverWarmth || prevRA != g_hoverResetAll ||
                prevRef != g_hoverRefresh || prevLink != g_hoverLink ||
                prevStart != g_hoverStartWithWin || prevClose != g_hoverCloseMode) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_MOUSELEAVE: {
            g_trackingMouse = false;
            ClearHoverState(hwnd);
            return 0;
        }

        case WM_LBUTTONUP: {
            if (g_draggingIndex >= 0 || g_draggingWarmth) {
                int releasedIdx = g_draggingIndex;
                g_draggingIndex = -1;
                g_draggingWarmth = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                // Force-commit final DDC brightness on slider release so it always sticks
                if (releasedIdx >= 0 && releasedIdx < static_cast<int>(g_monitors.size())) {
                    if (g_linkAll) {
                        for (size_t i = 0; i < g_monitors.size(); ++i) {
                            ApplyMonitorOffset(g_monitors[i], i + 1, g_monitors[i].offset, true, true);
                        }
                    } else {
                        ApplyMonitorOffset(g_monitors[static_cast<size_t>(releasedIdx)],
                                           static_cast<size_t>(releasedIdx) + 1,
                                           g_monitors[static_cast<size_t>(releasedIdx)].offset, true, true);
                    }
                }
                SaveSettings();
                POINT pt{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
                RECT client{};
                GetClientRect(hwnd, &client);
                if (!PtInRect(&client, pt)) ClearHoverState(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_CAPTURECHANGED: {
            if (g_draggingIndex >= 0 || g_draggingWarmth) {
                g_draggingIndex = -1;
                g_draggingWarmth = false;
                SaveSettings();
                ClearHoverState(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_MOUSEWHEEL: {
            POINT pt{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
            ScreenToClient(hwnd, &pt);
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            int step = (delta > 0) ? 5 : -5;

            if (PtInRect(&g_rcWarmthCard, pt)) {
                SetWarmthValue(g_warmth + step);
                SaveSettings();
                return 0;
            }

            if (PtInRect(&g_rcListViewport, pt)) {
                POINT listPt{ pt.x, pt.y - g_rcListViewport.top + g_scrollY };
                for (size_t i = 0; i < g_monitors.size(); ++i) {
                    RECT hitTrack = g_monitors[i].trackRect;
                    InflateRect(&hitTrack, S(6), S(8));
                    if (PtInRect(&hitTrack, listPt)) {
                        SetSliderValue(static_cast<int>(i), g_monitors[i].offset + step);
                        SaveSettings();
                        return 0;
                    }
                }
                if (g_maxScrollY > 0) {
                    g_scrollY = std::clamp(g_scrollY - (delta > 0 ? S(30) : -S(30)), 0, g_maxScrollY);
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
            return 0;
        }

        case WM_ENDSESSION: {
            if (wParam) {
                SaveSettings();
                RestoreHardwareOnShutdown();
            }
            return 0;
        }

        case WM_DESTROY: {
            SaveSettings();
            if (g_fgHook) {
                UnhookWinEvent(g_fgHook);
                g_fgHook = nullptr;
            }
            KillTimer(hwnd, IDT_KEEPALIVE);
            KillTimer(hwnd, IDT_DISPLAY_CHANGE);
            KillTimer(hwnd, IDT_POWER_RESUME);
            g_ddcWorker.Stop();
            RestoreHardwareOnShutdown();
            CloseMonitorHandles();
            if (g_trayActive) {
                Shell_NotifyIconW(NIM_DELETE, &g_nid);
                g_trayActive = false;
            }
            DestroyFonts();
            if (g_iconBig)   { DestroyIcon(g_iconBig);   g_iconBig = nullptr; }
            if (g_iconSmall) { DestroyIcon(g_iconSmall); g_iconSmall = nullptr; }
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    g_hInstance = hInstance;
    EnablePerMonitorDpi();

    HANDLE hMutex = CreateMutexW(nullptr, TRUE, MUTEX_NAME);
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(WINDOW_CLASS_NAME, nullptr);
        if (existing) {
            DWORD existingPid = 0;
            GetWindowThreadProcessId(existing, &existingPid);
            if (existingPid != 0) AllowSetForegroundWindow(existingPid);
            PostMessageW(existing, WM_SHOW_EXISTING, 0, 0);
        }
        CloseHandle(hMutex);
        return 0;
    }

    // Load embedded multi-size sun icon resource (ID 1)
    g_iconBig   = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
    g_iconSmall = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));

    WNDCLASSEXW ovWc{};
    ovWc.cbSize = sizeof(ovWc);
    ovWc.lpfnWndProc = OverlayWndProc;
    ovWc.hInstance = hInstance;
    ovWc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    ovWc.lpszClassName = OVERLAY_CLASS_NAME;
    RegisterClassExW(&ovWc);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = g_iconBig;
    wc.hIconSm = g_iconSmall;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = WINDOW_CLASS_NAME;
    RegisterClassExW(&wc);

    g_hwndMain = CreateWindowExW(
        WS_EX_TOPMOST,
        WINDOW_CLASS_NAME,
        L"DimShift",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 370, 320,
        nullptr, nullptr, hInstance, nullptr
    );

    if (!g_hwndMain) {
        if (g_iconBig)   { DestroyIcon(g_iconBig);   g_iconBig = nullptr; }
        if (g_iconSmall) { DestroyIcon(g_iconSmall); g_iconSmall = nullptr; }
        if (hMutex) {
            ReleaseMutex(hMutex);
            CloseHandle(hMutex);
        }
        return 1;
    }

    bool startMinimized = HasMinimizedArg();
    if (!startMinimized || !g_trayActive) {
        ShowWindow(g_hwndMain, nCmdShow);
        UpdateWindow(g_hwndMain);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    return 0;
}
