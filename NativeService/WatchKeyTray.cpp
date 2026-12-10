#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <objidl.h>
#include <shellapi.h>
#include <gdiplus.h>

#include "WatchKeyProtocol.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

namespace {

constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT_PTR kPollTimerId = 1;
constexpr UINT kPollIntervalMs = 2000;

constexpr UINT kCmdOpenManager = 1001;
constexpr UINT kCmdRestartService = 1002;
constexpr UINT kCmdExit = 1003;

const wchar_t* kWindowClassName = L"WatchKeyTrayHostWindow";
const wchar_t* kSingleInstanceMutexName = L"Global\\WatchKeyTray_SingleInstance_v1";

HWND g_hwnd = nullptr;
NOTIFYICONDATAW g_nid{};
bool g_iconAdded = false;
UINT g_taskbarCreatedMsg = 0;

HICON g_iconLightConnected = nullptr;
HICON g_iconLightOffline = nullptr;
HICON g_iconDarkConnected = nullptr;
HICON g_iconDarkOffline = nullptr;

bool g_lastLightTaskbar = true;
bool g_lastConnected = false;
uint64_t g_lastLaunchTickMs = 0;

bool IsSystemTaskbarLight() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD val = 1;
        DWORD cb = sizeof(val);
        DWORD type = 0;
        LONG rc = RegQueryValueExW(hKey, L"SystemUsesLightTheme", nullptr, &type,
                                   reinterpret_cast<LPBYTE>(&val), &cb);
        RegCloseKey(hKey);
        if (rc == ERROR_SUCCESS && type == REG_DWORD) {
            return val == 1;
        }
    }
    return true;
}

HICON BuildWatchTrayIcon(bool lightTaskbar, bool connected) {
    Gdiplus::Color stroke = lightTaskbar
        ? (connected ? Gdiplus::Color(255, 20, 20, 24) : Gdiplus::Color(150, 20, 20, 24))
        : (connected ? Gdiplus::Color(255, 255, 255, 255) : Gdiplus::Color(155, 255, 255, 255));

    Gdiplus::Bitmap bmp(32, 32, PixelFormat32bppARGB);
    {
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));

        Gdiplus::Pen pen(stroke, 2.6f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        pen.SetLineJoin(Gdiplus::LineJoinRound);

        Gdiplus::Pen thinPen(stroke, 2.2f);
        thinPen.SetStartCap(Gdiplus::LineCapRound);
        thinPen.SetEndCap(Gdiplus::LineCapRound);
        thinPen.SetLineJoin(Gdiplus::LineJoinRound);

        // Top & bottom strap caps
        g.DrawLine(&pen, 11.5f, 2.0f, 20.5f, 2.0f);
        g.DrawLine(&pen, 11.5f, 2.5f, 11.5f, 6.2f);
        g.DrawLine(&pen, 20.5f, 2.5f, 20.5f, 6.2f);

        g.DrawLine(&pen, 11.5f, 30.0f, 20.5f, 30.0f);
        g.DrawLine(&pen, 11.5f, 25.8f, 11.5f, 29.5f);
        g.DrawLine(&pen, 20.5f, 25.8f, 20.5f, 29.5f);

        // Round watch dial
        g.DrawEllipse(&pen, 6.0f, 6.0f, 20.0f, 20.0f);

        // Unlocked padlock silhouette
        g.DrawArc(&thinPen, 13.0f, 10.6f, 6.0f, 5.2f, 180.0f, 155.0f);
        g.DrawRectangle(&thinPen, 12.0f, 15.5f, 8.0f, 5.8f);

        // Left & right wireless arcs
        g.DrawArc(&thinPen, 1.2f, 7.5f, 12.0f, 17.0f, 142.0f, 76.0f);
        g.DrawArc(&thinPen, 18.8f, 7.5f, 12.0f, 17.0f, -38.0f, 76.0f);
    }

    HICON hIcon = nullptr;
    bmp.GetHICON(&hIcon);
    return hIcon;
}

HICON GetTrayIcon(bool lightTaskbar, bool connected) {
    if (lightTaskbar) return connected ? g_iconLightConnected : g_iconLightOffline;
    return connected ? g_iconDarkConnected : g_iconDarkOffline;
}

void WriteUserInputTelemetry() {
    LASTINPUTINFO lii{};
    lii.cbSize = sizeof(lii);
    if (!GetLastInputInfo(&lii)) return;

    DWORD nowTick32 = GetTickCount();
    DWORD idleMs = nowTick32 - lii.dwTime;
    uint64_t nowTick64 = GetTickCount64();

    DWORD sessionId = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sessionId);

    char json[160]{};
    std::snprintf(json, sizeof(json),
                  "{\"session_id\":%lu,\"idle_ms\":%lu,\"tick_ms\":%llu}\n",
                  static_cast<unsigned long>(sessionId),
                  static_cast<unsigned long>(idleMs),
                  static_cast<unsigned long long>(nowTick64));

    std::wstring tmp = std::wstring(WATCHKEY_USER_INPUT_PATH) + L".tmp";
    FILE* fp = nullptr;
    if (_wfopen_s(&fp, tmp.c_str(), L"wb") == 0 && fp != nullptr) {
        std::fwrite(json, 1, std::strlen(json), fp);
        fclose(fp);
        MoveFileExW(tmp.c_str(), WATCHKEY_USER_INPUT_PATH, MOVEFILE_REPLACE_EXISTING);
    }
}

bool IsWatchKeyServiceRunning() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, WATCHKEY_SERVICE_NAME, SERVICE_QUERY_STATUS);
    bool running = false;
    if (svc) {
        SERVICE_STATUS st{};
        if (QueryServiceStatus(svc, &st)) {
            running = (st.dwCurrentState == SERVICE_RUNNING);
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return running;
}

void RestartWatchKeyService() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return;
    SC_HANDLE svc = OpenServiceW(scm, WATCHKEY_SERVICE_NAME, SERVICE_QUERY_STATUS | SERVICE_STOP | SERVICE_START);
    if (svc) {
        SERVICE_STATUS st{};
        if (QueryServiceStatus(svc, &st) && st.dwCurrentState != SERVICE_STOPPED) {
            ControlService(svc, SERVICE_CONTROL_STOP, &st);
            for (int i = 0; i < 30; ++i) {
                Sleep(150);
                if (QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_STOPPED) break;
            }
        }
        StartServiceW(svc, 0, nullptr);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

bool ExtractJsonInt64(const std::string& txt, const char* key, int64_t& outVal) {
    std::string needle = std::string("\"") + key + "\":";
    size_t pos = txt.find(needle);
    if (pos == std::string::npos) return false;
    pos += needle.size();
    while (pos < txt.size() && (txt[pos] == ' ' || txt[pos] == '\t')) ++pos;
    size_t end = pos;
    if (end < txt.size() && (txt[end] == '-' || txt[end] == '+')) ++end;
    while (end < txt.size() && txt[end] >= '0' && txt[end] <= '9') ++end;
    if (end == pos) return false;
    try {
        outVal = std::stoll(txt.substr(pos, end - pos));
        return true;
    } catch (...) {
        return false;
    }
}

void LaunchManagerUi() {
    uint64_t now = GetTickCount64();
    if (now - g_lastLaunchTickMs < 600) return;
    g_lastLaunchTickMs = now;

    // Only skip launching if WatchKeyManager.exe itself is genuinely running.
    HANDLE hExisting = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\WatchKeyManager_SingleInstance_v1");
    if (hExisting) {
        CloseHandle(hExisting);
        return;
    }

    wchar_t exePath[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;

    std::wstring path(exePath);
    size_t slash = path.find_last_of(L"\\/");
    std::wstring mgrPath = (slash != std::wstring::npos)
        ? (path.substr(0, slash + 1) + L"WatchKeyManager.exe")
        : L"C:\\Program Files\\WatchKey\\WatchKeyManager.exe";

    ShellExecuteW(nullptr, L"open", mgrPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void UpdateTrayState() {
    WriteUserInputTelemetry();

    bool svcRunning = IsWatchKeyServiceRunning();
    bool watchSeen = false;
    int64_t smoothedRssi = -127;

    if (svcRunning) {
        std::ifstream ifs(WATCHKEY_STATUS_PATH, std::ios::binary);
        if (ifs) {
            std::string txt((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            int64_t ageMs = -1;
            if (ExtractJsonInt64(txt, "last_seen_age_ms", ageMs) &&
                ExtractJsonInt64(txt, "smoothed_rssi", smoothedRssi) &&
                ageMs >= 0 && ageMs < 15000 && smoothedRssi > -120) {
                watchSeen = true;
            }
        }
    }

    bool lightTaskbar = IsSystemTaskbarLight();
    wchar_t tip[128]{};
    if (!svcRunning) {
        wcsncpy_s(tip, L"WatchKey \u00B7 \u540E\u53F0\u670D\u52A1\u5DF2\u6682\u505C", _TRUNCATE);
    } else if (watchSeen) {
        _snwprintf_s(tip, _TRUNCATE, L"WatchKey \u00B7 \u5DF2\u68C0\u6D4B\u5230\u624B\u8868 (%lld dBm)",
                     static_cast<long long>(smoothedRssi));
    } else {
        wcsncpy_s(tip, L"WatchKey \u00B7 \u672A\u68C0\u6D4B\u5230\u624B\u8868", _TRUNCATE);
    }

    g_nid.hIcon = GetTrayIcon(lightTaskbar, watchSeen);
    wcsncpy_s(g_nid.szTip, tip, _TRUNCATE);
    if (!g_iconAdded) {
        if (Shell_NotifyIconW(NIM_ADD, &g_nid)) {
            g_iconAdded = true;
        }
    } else if (!Shell_NotifyIconW(NIM_MODIFY, &g_nid)) {
        g_iconAdded = false;
        if (Shell_NotifyIconW(NIM_ADD, &g_nid)) {
            g_iconAdded = true;
        }
    }
    g_lastLightTaskbar = lightTaskbar;
    g_lastConnected = watchSeen;
}

void ShowContextMenu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kCmdOpenManager, L"\u6253\u5F00 WatchKey \u8BBE\u7F6E");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdRestartService, L"\u91CD\u542F\u540E\u53F0\u670D\u52A1");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdExit, L"\u9000\u51FA\u6258\u76D8");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

LRESULT CALLBACK TrayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == g_taskbarCreatedMsg && g_taskbarCreatedMsg != 0) {
        g_iconAdded = (Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE);
        UpdateTrayState();
        return 0;
    }

    switch (msg) {
    case WM_TIMER:
        if (wParam == kPollTimerId) {
            UpdateTrayState();
        }
        return 0;

    case WM_TRAYICON:
        if (lParam == WM_LBUTTONDBLCLK) {
            LaunchManagerUi();
        } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            ShowContextMenu(hwnd);
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case kCmdOpenManager:
            LaunchManagerUi();
            break;
        case kCmdRestartService:
            RestartWatchKeyService();
            UpdateTrayState();
            break;
        case kCmdExit:
            DestroyWindow(hwnd);
            break;
        default:
            break;
        }
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, kPollTimerId);
        if (g_iconAdded) {
            Shell_NotifyIconW(NIM_DELETE, &g_nid);
            g_iconAdded = false;
        }
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutexName);
    if (!hMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    Gdiplus::GdiplusStartupInput gdipIn;
    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartup(&gdipToken, &gdipIn, nullptr);

    g_iconLightConnected = BuildWatchTrayIcon(true, true);
    g_iconLightOffline = BuildWatchTrayIcon(true, false);
    g_iconDarkConnected = BuildWatchTrayIcon(false, true);
    g_iconDarkOffline = BuildWatchTrayIcon(false, false);

    g_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = TrayWndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kWindowClassName;
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(0, kWindowClassName, L"WatchKeyTray", 0,
                             0, 0, 0, 0, nullptr, nullptr, hInstance, nullptr);
    if (g_hwnd && g_taskbarCreatedMsg != 0) {
        ChangeWindowMessageFilterEx(g_hwnd, g_taskbarCreatedMsg, MSGFLT_ALLOW, nullptr);
    }

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = GetTrayIcon(IsSystemTaskbarLight(), false);
    wcsncpy_s(g_nid.szTip, L"WatchKey", _TRUNCATE);
    if (Shell_NotifyIconW(NIM_ADD, &g_nid)) {
        g_iconAdded = true;
    }

    UpdateTrayState();
    SetTimer(g_hwnd, kPollTimerId, kPollIntervalMs, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_iconLightConnected) DestroyIcon(g_iconLightConnected);
    if (g_iconLightOffline) DestroyIcon(g_iconLightOffline);
    if (g_iconDarkConnected) DestroyIcon(g_iconDarkConnected);
    if (g_iconDarkOffline) DestroyIcon(g_iconDarkOffline);

    Gdiplus::GdiplusShutdown(gdipToken);
    ReleaseMutex(hMutex);
    CloseHandle(hMutex);
    return 0;
}
