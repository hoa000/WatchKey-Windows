#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <sddl.h>
#include <wtsapi32.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>

#include "WatchKeyVaultOps.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::Devices::Bluetooth::Advertisement;

namespace {

constexpr winrt::guid kBleServiceWinrtUuid{
    0x7d2a0001, 0x8f3b, 0x4c91, {0xa2, 0xd0, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc}
};

constexpr uint64_t kMaxLogBytes = 2ULL * 1024ULL * 1024ULL;
constexpr DWORD kPipeIoTimeoutMs = 3000;

struct ServiceConfig {
    uint64_t watchBtAddr = 0;
    int nearRssi = -62;
    int preconnectRssi = -72;
    int farRssi = -80;
    int nearSamples = 2;
    int farSamples = 4;
    int farTimeoutSec = 10;
    int lockGraceSec = 3;
    int autoLockIdleSec = 15;
    int postLockCooldownSec = 5;
    int retryCooldownSec = 3;
    int grantTtlSec = 15;
    int maxRttMs = 2000;
    bool autoLock = false;
    bool autoSubmit = true;
    std::wstring idPubPath = WATCHKEY_ID_PUB_PATH;
    std::wstring vaultPath = WATCHKEY_VAULT_PATH;
    std::wstring logPath = WATCHKEY_SERVICE_LOG;
};

struct ActiveGrant {
    bool valid = false;
    uint32_t sessionId = 0;
    uint32_t autoSubmit = 1;
    uint64_t grantId = 0;
    uint64_t expiresTickMs = 0;
    WatchKeyCredentialPayload cred{};
};

std::mutex g_cfgMutex;
ServiceConfig g_cfg{};
FILETIME g_lastConfigWriteTime{};
bool g_hasConfigWriteTime = false;

bool g_consoleMode = false;
bool g_dryRunUnwrap = false;
std::wstring g_configPath = WATCHKEY_CONFIG_PATH;

SERVICE_STATUS g_serviceStatus{};
SERVICE_STATUS_HANDLE g_serviceStatusHandle = nullptr;
HANDLE g_stopEvent = nullptr;
HANDLE g_grantReadyEvent = nullptr;

std::mutex g_logMutex;
CRITICAL_SECTION g_grantLock;
ActiveGrant g_grant{};
uint64_t g_nextGrantId = 1;
bool g_grantPageLocked = false;

std::atomic<bool> g_stopping{false};
std::atomic<int> g_bgTaskCount{0};
std::atomic<bool> g_sessionLocked{false};
std::atomic<uint32_t> g_activeSessionId{0xFFFFFFFF};
std::atomic<bool> g_unwrapInFlight{false};
std::atomic<bool> g_preconnectInFlight{false};
std::atomic<bool> g_configReloadRequested{false};
std::atomic<bool> g_bleRestartRequested{false};
uint64_t g_serviceStartTickMs = 0;

std::mutex g_bleMutex;
std::deque<int> g_rssiWindow;
int g_nearCount = 0;
int g_farCount = 0;
uint64_t g_lastSeenTickMs = 0;
uint64_t g_lastUnwrapAttemptTickMs = 0;
uint64_t g_lastPreconnectTickMs = 0;
uint64_t g_lockedSinceTickMs = 0;
uint64_t g_farPendingSinceTickMs = 0;
uint64_t g_lastAutoLockTickMs = 0;
bool g_hasEverSeenWatch = false;
int g_lastRawRssi = -127;
int g_lastSmoothedRssi = -127;
int g_bleWatcherStatus = -1;
int64_t g_lastUnwrapRttMs = -1;
std::string g_lastEventText = "service_started";
uint64_t g_lastStatusWriteTickMs = 0;

std::mutex g_cryptoMutex;
std::vector<uint8_t> g_identityPubDer;
std::shared_ptr<watchkey::rfcomm::RfcommClient> g_rfcommClient;

ServiceConfig GetConfigSnapshot() {
    std::lock_guard<std::mutex> lk(g_cfgMutex);
    return g_cfg;
}

bool CreateRestrictedSecurityAttributes(const wchar_t* sddl, SECURITY_ATTRIBUTES& sa, PSECURITY_DESCRIPTOR& sd) {
    sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)) {
        return false;
    }
    sa.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;
    return true;
}

void EnsureSecureDataDir() {
    SECURITY_ATTRIBUTES sa{};
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (CreateRestrictedSecurityAttributes(WATCHKEY_DIR_SDDL, sa, sd)) {
        CreateDirectoryW(WATCHKEY_DATA_DIR, &sa);
        LocalFree(sd);
    } else {
        CreateDirectoryW(WATCHKEY_DATA_DIR, nullptr);
    }
}

void RotateLogIfNeededLocked(const std::wstring& logPath) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(logPath.c_str(), GetFileExInfoStandard, &fad)) {
        return;
    }
    ULARGE_INTEGER sz{};
    sz.LowPart = fad.nFileSizeLow;
    sz.HighPart = fad.nFileSizeHigh;
    if (sz.QuadPart >= kMaxLogBytes) {
        std::wstring backupPath = logPath + L".1";
        MoveFileExW(logPath.c_str(), backupPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
}

void LogMsg(const wchar_t* fmt, ...) {
    std::wstring logPath = WATCHKEY_SERVICE_LOG;
    {
        std::lock_guard<std::mutex> clk(g_cfgMutex);
        if (!g_cfg.logPath.empty()) {
            logPath = g_cfg.logPath;
        }
    }

    std::lock_guard<std::mutex> lock(g_logMutex);
    EnsureSecureDataDir();
    RotateLogIfNeededLocked(logPath);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    wchar_t body[1024]{};
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(body, _TRUNCATE, fmt, args);
    va_end(args);

    wchar_t line[1200]{};
    _snwprintf_s(line, _TRUNCATE, L"%04u-%02u-%02u %02u:%02u:%02u.%03u [WKSVC] %ls\n",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, body);

    if (g_consoleMode) {
        fputws(line, stdout);
        fflush(stdout);
    }

    FILE* fp = nullptr;
    if (_wfopen_s(&fp, logPath.c_str(), L"a+, ccs=UTF-8") == 0 && fp != nullptr) {
        fputws(line, fp);
        fclose(fp);
    }
}

void WipeGrantLocked() {
    SecureZeroMemory(&g_grant, sizeof(g_grant));
    if (g_grantReadyEvent) {
        ResetEvent(g_grantReadyEvent);
    }
}

bool HasActiveValidGrant() {
    EnterCriticalSection(&g_grantLock);
    bool ok = g_grant.valid && GetTickCount64() <= g_grant.expiresTickMs;
    if (g_grant.valid && !ok) {
        WipeGrantLocked();
    }
    LeaveCriticalSection(&g_grantLock);
    return ok;
}

void ClearActiveGrant(const wchar_t* reason) {
    EnterCriticalSection(&g_grantLock);
    bool had = g_grant.valid;
    WipeGrantLocked();
    LeaveCriticalSection(&g_grantLock);
    if (had) {
        LogMsg(L"Active grant cleared (%ls)", reason);
    }
}

std::string EscapeJsonString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\' || c == '"') { out.push_back('\\'); out.push_back(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (static_cast<unsigned char>(c) >= 0x20) out.push_back(c);
    }
    return out;
}

void WriteStatusJson(bool force = false) {
    uint64_t now = GetTickCount64();
    if (!force && (now - g_lastStatusWriteTickMs) < 500) {
        return;
    }
    g_lastStatusWriteTickMs = now;

    int rawRssi = -127;
    int smoothedRssi = -127;
    int64_t seenAgeMs = -1;
    int bleStatus = -1;
    int64_t lastRtt = -1;
    std::string lastEv;
    {
        std::lock_guard<std::mutex> lock(g_bleMutex);
        rawRssi = g_lastRawRssi;
        smoothedRssi = g_lastSmoothedRssi;
        if (g_hasEverSeenWatch && g_lastSeenTickMs > 0 && now >= g_lastSeenTickMs) {
            seenAgeMs = static_cast<int64_t>(now - g_lastSeenTickMs);
        }
        bleStatus = g_bleWatcherStatus;
        lastRtt = g_lastUnwrapRttMs;
        lastEv = g_lastEventText;
    }

    bool hasGrant = HasActiveValidGrant();
    bool locked = g_sessionLocked.load();
    uint32_t sid = g_activeSessionId.load();

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char ts[64];
    std::snprintf(ts, sizeof(ts), "%04u-%02u-%02u %02u:%02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    char json[1024];
    std::snprintf(
        json, sizeof(json),
        "{\"updated_at\":\"%s\",\"pid\":%lu,\"session_id\":%u,\"session_locked\":%s,"
        "\"ble_status\":%d,\"raw_rssi\":%d,\"smoothed_rssi\":%d,\"last_seen_age_ms\":%lld,"
        "\"has_active_grant\":%s,\"last_unwrap_rtt_ms\":%lld,\"last_event\":\"%s\"}\n",
        ts,
        static_cast<unsigned long>(GetCurrentProcessId()),
        sid,
        locked ? "true" : "false",
        bleStatus,
        rawRssi,
        smoothedRssi,
        static_cast<long long>(seenAgeMs),
        hasGrant ? "true" : "false",
        static_cast<long long>(lastRtt),
        EscapeJsonString(lastEv).c_str()
    );

    EnsureSecureDataDir();
    std::wstring tmpPath = std::wstring(WATCHKEY_STATUS_PATH) + L".tmp";
    FILE* fp = nullptr;
    if (_wfopen_s(&fp, tmpPath.c_str(), L"wb") == 0 && fp != nullptr) {
        std::fwrite(json, 1, std::strlen(json), fp);
        fclose(fp);
        MoveFileExW(tmpPath.c_str(), WATCHKEY_STATUS_PATH, MOVEFILE_REPLACE_EXISTING);
    }
}

bool QueryConsoleSessionLockState(uint32_t& outSessionId, bool& outLocked) {
    DWORD sid = WTSGetActiveConsoleSessionId();
    outSessionId = sid;
    if (sid == 0xFFFFFFFF) {
        outLocked = true;
        return false;
    }

    // Check if the active console session has no logged-on user (cold-boot LogonUI screen).
    LPWSTR userBuf = nullptr;
    DWORD userBytes = 0;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sid, WTSUserName, &userBuf, &userBytes) && userBuf) {
        bool hasUser = (userBuf[0] != L'\0');
        WTSFreeMemory(userBuf);
        if (!hasUser) {
            outLocked = true;
            return true;
        }
    }

    LPWSTR stateBuf = nullptr;
    DWORD stateBytes = 0;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sid, WTSConnectState, &stateBuf, &stateBytes) &&
        stateBuf && stateBytes >= sizeof(WTS_CONNECTSTATE_CLASS)) {
        auto state = *reinterpret_cast<WTS_CONNECTSTATE_CLASS*>(stateBuf);
        WTSFreeMemory(stateBuf);
        if (state == WTSConnected) {
            outLocked = true;
            return true;
        }
    } else if (stateBuf) {
        WTSFreeMemory(stateBuf);
    }

    LPWSTR buf = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sid, WTSSessionInfoEx, &buf, &bytes) || !buf) {
        return false;
    }

    bool ok = false;
    if (bytes >= sizeof(WTSINFOEXW)) {
        auto* info = reinterpret_cast<WTSINFOEXW*>(buf);
        if (info->Level == 1) {
            LONG flags = info->Data.WTSInfoExLevel1.SessionFlags;
            if (flags == WTS_SESSIONSTATE_LOCK) {
                outLocked = true;
                ok = true;
            } else if (flags == WTS_SESSIONSTATE_UNLOCK) {
                outLocked = false;
                ok = true;
            }
        }
    }
    WTSFreeMemory(buf);
    return ok;
}

bool QueryConsoleSessionIdleMs(uint32_t sid, uint64_t& outIdleMs) {
    outIdleMs = 0;
    if (sid == 0xFFFFFFFF) {
        return false;
    }
    LPWSTR buf = nullptr;
    DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sid, WTSSessionInfo, &buf, &bytes) || !buf) {
        return false;
    }
    bool ok = false;
    if (bytes >= sizeof(WTSINFOW)) {
        auto* info = reinterpret_cast<WTSINFOW*>(buf);
        LONGLONG cur = info->CurrentTime.QuadPart;
        LONGLONG last = info->LastInputTime.QuadPart;
        if (last > 0 && cur >= last) {
            outIdleMs = static_cast<uint64_t>((cur - last) / 10000LL);
            ok = true;
        }
    }
    WTSFreeMemory(buf);
    return ok;
}

void TriggerActiveSessionLock() {
    ServiceConfig cfg = GetConfigSnapshot();
    uint64_t now = GetTickCount64();
    if (now - g_lastAutoLockTickMs < 15000) {
        return;
    }

    DWORD sid = WTSGetActiveConsoleSessionId();
    if (sid == 0xFFFFFFFF) {
        LogMsg(L"Auto-lock skipped: no active console session");
        return;
    }

    // Idle guard: do not auto-lock while the user is actively using keyboard/mouse
    // (e.g. watch removed on desk for charging or ADB debugging).
    if (cfg.autoLockIdleSec > 0) {
        uint64_t idleMs = 0;
        if (QueryConsoleSessionIdleMs(sid, idleMs) &&
            idleMs < static_cast<uint64_t>(cfg.autoLockIdleSec) * 1000ULL) {
            return;
        }
    }

    g_lastAutoLockTickMs = now;

    if (g_consoleMode) {
        LogMsg(L"Auto-lock triggered (console mode)");
        LockWorkStation();
        return;
    }

    HANDLE hUserToken = nullptr;
    if (!WTSQueryUserToken(sid, &hUserToken)) {
        LogMsg(L"Auto-lock failed: WTSQueryUserToken(sid=%lu) gle=%lu", sid, GetLastError());
        return;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");
    PROCESS_INFORMATION pi{};
    wchar_t cmdLine[] = L"rundll32.exe user32.dll,LockWorkStation";

    BOOL ok = CreateProcessAsUserW(
        hUserToken,
        L"C:\\Windows\\System32\\rundll32.exe",
        cmdLine,
        nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW,
        nullptr, nullptr, &si, &pi
    );
    DWORD gle = GetLastError();
    CloseHandle(hUserToken);

    if (ok) {
        LogMsg(L"Auto-lock triggered in session %lu (pid=%lu)", sid, pi.dwProcessId);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        LogMsg(L"Auto-lock CreateProcessAsUserW failed gle=%lu", gle);
    }
}

bool GetFileLastWriteTime(const std::wstring& path, FILETIME& outFt) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    outFt = fad.ftLastWriteTime;
    return true;
}

bool LoadConfig(const std::wstring& path, bool isReload) {
    auto readStr = [&](const wchar_t* key, const std::wstring& defVal) -> std::wstring {
        wchar_t buf[512]{};
        GetPrivateProfileStringW(L"WatchKey", key, defVal.c_str(), buf, static_cast<DWORD>(std::size(buf)), path.c_str());
        return buf;
    };
    auto readInt = [&](const wchar_t* key, int defVal) -> int {
        return static_cast<int>(GetPrivateProfileIntW(L"WatchKey", key, defVal, path.c_str()));
    };

    ServiceConfig next{};
    std::wstring addrStr = readStr(L"watch_bt_addr", L"");
    if (!addrStr.empty()) {
        try {
            next.watchBtAddr = watchkey::vault::ParseBtAddr(addrStr);
        } catch (...) {
            next.watchBtAddr = 0;
        }
    }

    next.nearRssi = readInt(L"near_rssi", -62);
    next.preconnectRssi = next.nearRssi - 10;
    next.farRssi = readInt(L"far_rssi", -80);
    next.nearSamples = std::max(1, readInt(L"near_samples", 2));
    next.farSamples = std::max(1, readInt(L"far_samples", 4));
    next.farTimeoutSec = std::max(3, readInt(L"far_timeout_sec", 10));
    next.lockGraceSec = std::max(0, readInt(L"lock_grace_sec", 3));
    next.autoLockIdleSec = std::max(0, readInt(L"auto_lock_idle_sec", 15));
    next.postLockCooldownSec = std::max(0, readInt(L"post_lock_cooldown_sec", 5));
    next.retryCooldownSec = std::max(1, readInt(L"retry_cooldown_sec", 3));
    next.grantTtlSec = std::max(5, readInt(L"grant_ttl_sec", 15));
    next.maxRttMs = std::max(500, readInt(L"max_rtt_ms", 2000));
    next.autoLock = readInt(L"auto_lock", 0) != 0;
    next.autoSubmit = readInt(L"auto_submit", 1) != 0;
    next.idPubPath = readStr(L"id_pub_path", WATCHKEY_ID_PUB_PATH);
    next.vaultPath = readStr(L"vault_path", WATCHKEY_VAULT_PATH);

    uint64_t prevAddr = 0;
    std::wstring prevIdPubPath;
    {
        std::lock_guard<std::mutex> lk(g_cfgMutex);
        prevAddr = g_cfg.watchBtAddr;
        prevIdPubPath = g_cfg.idPubPath;
        g_cfg = next;
    }

    FILETIME ft{};
    if (GetFileLastWriteTime(path, ft)) {
        g_lastConfigWriteTime = ft;
        g_hasConfigWriteTime = true;
    }

    if (isReload) {
        if (next.watchBtAddr != prevAddr) {
            std::shared_ptr<watchkey::rfcomm::RfcommClient> oldClient;
            {
                std::lock_guard<std::mutex> clk(g_cryptoMutex);
                oldClient = g_rfcommClient;
                g_rfcommClient = (next.watchBtAddr != 0)
                    ? std::make_shared<watchkey::rfcomm::RfcommClient>(next.watchBtAddr)
                    : nullptr;
            }
            if (oldClient) {
                oldClient->CloseAll();
            }
        }
        if (next.idPubPath != prevIdPubPath) {
            try {
                auto idPub = watchkey::crypto::ReadFileBytes(next.idPubPath);
                std::lock_guard<std::mutex> clk(g_cryptoMutex);
                g_identityPubDer = std::move(idPub);
            } catch (std::exception const& ex) {
                std::string m = ex.what();
                std::wstring wm(m.begin(), m.end());
                LogMsg(L"Config reload: failed to reload identity pubkey %ls: %ls", next.idPubPath.c_str(), wm.c_str());
            }
        }
        LogMsg(L"Config hot-reloaded: near=%d pre=%d far=%d autoLock=%d idleSec=%d autoSubmit=%d postLock=%ds maxRtt=%dms",
               next.nearRssi, next.preconnectRssi, next.farRssi,
               next.autoLock ? 1 : 0, next.autoLockIdleSec, next.autoSubmit ? 1 : 0,
               next.postLockCooldownSec, next.maxRttMs);
    }
    return true;
}

bool VerifyPipeClientIsSystemLogonUI(HANDLE pipe, ULONG& outClientSessionId) {
    outClientSessionId = 0xFFFFFFFF;
    ULONG clientPid = 0;
    if (!GetNamedPipeClientProcessId(pipe, &clientPid) || clientPid == 0) {
        return false;
    }

    DWORD clientSid = 0;
    if (!ProcessIdToSessionId(clientPid, &clientSid)) {
        return false;
    }
    outClientSessionId = clientSid;

    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, clientPid);
    if (!hProc) return false;

    bool isSystem = false;
    bool isLogonUI = false;

    wchar_t sysDir[MAX_PATH]{};
    wchar_t expectedPath[MAX_PATH]{};
    DWORD sysLen = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (sysLen > 0 && sysLen < MAX_PATH - 16) {
        _snwprintf_s(expectedPath, _TRUNCATE, L"%ls\\LogonUI.exe", sysDir);
    }

    wchar_t imagePath[MAX_PATH]{};
    DWORD pathLen = MAX_PATH;
    if (expectedPath[0] != L'\0' && QueryFullProcessImageNameW(hProc, 0, imagePath, &pathLen)) {
        if (_wcsicmp(imagePath, expectedPath) == 0) {
            isLogonUI = true;
        }
    }

    HANDLE hToken = nullptr;
    if (OpenProcessToken(hProc, TOKEN_QUERY, &hToken)) {
        BYTE tokenUserBuf[256]{};
        DWORD retLen = 0;
        if (GetTokenInformation(hToken, TokenUser, tokenUserBuf, sizeof(tokenUserBuf), &retLen)) {
            auto* tu = reinterpret_cast<TOKEN_USER*>(tokenUserBuf);
            BYTE sysSidBuf[SECURITY_MAX_SID_SIZE]{};
            DWORD sysSidLen = sizeof(sysSidBuf);
            if (CreateWellKnownSid(WinLocalSystemSid, nullptr, sysSidBuf, &sysSidLen)) {
                isSystem = EqualSid(tu->User.Sid, sysSidBuf) != FALSE;
            }
        }
        CloseHandle(hToken);
    }

    CloseHandle(hProc);
    if (!(isSystem && isLogonUI)) {
        LogMsg(L"VerifyPipeClient REJECTED pid=%lu sid=%lu isSystem=%d isLogonUI=%d path=%ls",
               clientPid, clientSid, isSystem ? 1 : 0, isLogonUI ? 1 : 0, imagePath);
    }
    return isSystem && isLogonUI;
}

bool ReadExactOverlapped(HANDLE h, void* buf, DWORD len, DWORD timeoutMs = kPipeIoTimeoutMs) {
    auto* p = static_cast<BYTE*>(buf);
    DWORD total = 0;
    HANDLE hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hEvent) return false;

    while (total < len) {
        ResetEvent(hEvent);
        OVERLAPPED ov{};
        ov.hEvent = hEvent;
        DWORD n = 0;
        BOOL ok = ReadFile(h, p + total, len - total, &n, &ov);
        if (!ok) {
            DWORD gle = GetLastError();
            if (gle != ERROR_IO_PENDING) {
                CloseHandle(hEvent);
                return false;
            }
            HANDLE waits[2] = {g_stopEvent, hEvent};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
            if (w != WAIT_OBJECT_0 + 1) {
                CancelIoEx(h, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(h, &ov, &dummy, TRUE);
                CloseHandle(hEvent);
                return false;
            }
            if (!GetOverlappedResult(h, &ov, &n, FALSE)) {
                CloseHandle(hEvent);
                return false;
            }
        }
        if (n == 0) {
            CloseHandle(hEvent);
            return false;
        }
        total += n;
    }
    CloseHandle(hEvent);
    return true;
}

bool WriteExactOverlapped(HANDLE h, const void* buf, DWORD len, DWORD timeoutMs = kPipeIoTimeoutMs) {
    const auto* p = static_cast<const BYTE*>(buf);
    DWORD total = 0;
    HANDLE hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!hEvent) return false;

    while (total < len) {
        ResetEvent(hEvent);
        OVERLAPPED ov{};
        ov.hEvent = hEvent;
        DWORD n = 0;
        BOOL ok = WriteFile(h, p + total, len - total, &n, &ov);
        if (!ok) {
            DWORD gle = GetLastError();
            if (gle != ERROR_IO_PENDING) {
                CloseHandle(hEvent);
                return false;
            }
            HANDLE waits[2] = {g_stopEvent, hEvent};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
            if (w != WAIT_OBJECT_0 + 1) {
                CancelIoEx(h, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(h, &ov, &dummy, TRUE);
                CloseHandle(hEvent);
                return false;
            }
            if (!GetOverlappedResult(h, &ov, &n, FALSE)) {
                CloseHandle(hEvent);
                return false;
            }
        }
        if (n == 0) {
            CloseHandle(hEvent);
            return false;
        }
        total += n;
    }
    FlushFileBuffers(h);
    CloseHandle(hEvent);
    return true;
}

void TriggerPreconnectAsync();
void TriggerUnwrapAsync(int triggerRssi);

void NotifyLogonUiActive(uint32_t sessionId) {
    g_activeSessionId.store(sessionId);
    bool wasLocked = g_sessionLocked.exchange(true);
    if (!wasLocked) {
        LogMsg(L"LogonUI pipe query detected active lock/logon screen (session=%lu)", sessionId);
    }

    if (HasActiveValidGrant() || g_unwrapInFlight.load()) {
        return;
    }

    ServiceConfig cfg = GetConfigSnapshot();
    if (cfg.watchBtAddr == 0) {
        return;
    }

    uint64_t now = GetTickCount64();
    bool inColdBootWindow = (g_serviceStartTickMs > 0) && ((now - g_serviceStartTickMs) <= 45000ULL);
    bool shouldPreconnect = false;
    bool shouldUnwrap = false;
    int rssiForLog = -127;

    {
        std::lock_guard<std::mutex> lk(g_bleMutex);
        bool cooldownPassed = (now - g_lastUnwrapAttemptTickMs) >= static_cast<uint64_t>(cfg.retryCooldownSec) * 1000ULL;
        bool seenRecently = g_hasEverSeenWatch && (now >= g_lastSeenTickMs) && ((now - g_lastSeenTickMs) <= 5000ULL);

        if (seenRecently && g_lastSmoothedRssi >= cfg.nearRssi && cooldownPassed) {
            uint64_t postLockMs = static_cast<uint64_t>(cfg.postLockCooldownSec) * 1000ULL;
            uint64_t lockedAgeMs = (g_lockedSinceTickMs > 0 && now >= g_lockedSinceTickMs) ? (now - g_lockedSinceTickMs) : postLockMs;
            if (inColdBootWindow || lockedAgeMs >= postLockMs) {
                g_lastUnwrapAttemptTickMs = now;
                rssiForLog = g_lastSmoothedRssi;
                shouldUnwrap = true;
            }
        } else if (inColdBootWindow && (now - g_lastPreconnectTickMs) >= 4000ULL) {
            g_lastPreconnectTickMs = now;
            shouldPreconnect = true;
        }
    }

    if (shouldUnwrap) {
        TriggerUnwrapAsync(rssiForLog);
    } else if (shouldPreconnect) {
        TriggerPreconnectAsync();
    }
}

DWORD WINAPI CpPipeThread(LPVOID) {
    SECURITY_ATTRIBUTES sa{};
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!CreateRestrictedSecurityAttributes(WATCHKEY_CP_PIPE_SDDL, sa, sd)) {
        LogMsg(L"CpPipeThread: failed to build SDDL security descriptor gle=%lu", GetLastError());
        return 1;
    }

    while (WaitForSingleObject(g_stopEvent, 0) == WAIT_TIMEOUT) {
        HANDLE pipe = CreateNamedPipeW(
            WATCHKEY_CP_PIPE_NAME,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            4,
            sizeof(WatchKeyCpResponse),
            sizeof(WatchKeyCpRequest),
            5000,
            &sa
        );
        if (pipe == INVALID_HANDLE_VALUE) {
            LogMsg(L"CpPipeThread: CreateNamedPipeW failed gle=%lu", GetLastError());
            Sleep(500);
            continue;
        }

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        BOOL connected = ConnectNamedPipe(pipe, &ov);
        if (!connected && GetLastError() == ERROR_IO_PENDING) {
            HANDLE waits[2] = {g_stopEvent, ov.hEvent};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w == WAIT_OBJECT_0) {
                CancelIoEx(pipe, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                CloseHandle(ov.hEvent);
                CloseHandle(pipe);
                break;
            }
            DWORD dummy = 0;
            connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
        } else if (!connected && GetLastError() == ERROR_PIPE_CONNECTED) {
            connected = TRUE;
        }
        CloseHandle(ov.hEvent);

        if (connected) {
            ULONG clientSessionId = 0xFFFFFFFF;
            if (VerifyPipeClientIsSystemLogonUI(pipe, clientSessionId)) {
                WatchKeyCpRequest req{};
                if (ReadExactOverlapped(pipe, &req, sizeof(req)) && req.version == WATCHKEY_STAGE2_VERSION) {
                    WatchKeyCpResponse resp{};
                    resp.version = WATCHKEY_STAGE2_VERSION;
                    std::memcpy(resp.echoNonce, req.nonce, sizeof(resp.echoNonce));

                    if (clientSessionId != req.sessionId) {
                        resp.status = WATCHKEY_CP_STATUS_SESSION_MISMATCH;
                        LogMsg(L"CpPipeThread: session mismatch (clientSid=%lu reqSid=%lu)",
                               clientSessionId, req.sessionId);
                    } else {
                        if (req.command == WATCHKEY_CP_CMD_QUERY_STATUS) {
                            NotifyLogonUiActive(req.sessionId);
                        }

                        EnterCriticalSection(&g_grantLock);
                        uint64_t now = GetTickCount64();
                        if (!g_grant.valid) {
                            resp.status = WATCHKEY_CP_STATUS_DENIED;
                        } else if (now > g_grant.expiresTickMs) {
                            WipeGrantLocked();
                            resp.status = WATCHKEY_CP_STATUS_EXPIRED;
                        } else if (g_grant.sessionId != 0xFFFFFFFF && req.sessionId != g_grant.sessionId) {
                            resp.status = WATCHKEY_CP_STATUS_SESSION_MISMATCH;
                        } else {
                            resp.status = WATCHKEY_CP_STATUS_AUTHORIZED;
                            resp.sessionId = g_grant.sessionId;
                            resp.autoSubmit = g_grant.autoSubmit;
                            resp.grantId = g_grant.grantId;
                            wcsncpy_s(resp.userSid, g_grant.cred.userSid, _TRUNCATE);
                            wcsncpy_s(resp.domain, g_grant.cred.domain, _TRUNCATE);
                            wcsncpy_s(resp.username, g_grant.cred.username, _TRUNCATE);
                            if (req.command == WATCHKEY_CP_CMD_CONSUME_GRANT) {
                                wcsncpy_s(resp.password, g_grant.cred.password, _TRUNCATE);
                                WipeGrantLocked();
                                LogMsg(L"Grant CONSUMED by LogonUI (grantId=%llu, session=%lu) and wiped",
                                       static_cast<unsigned long long>(resp.grantId), req.sessionId);
                            }
                        }
                        LeaveCriticalSection(&g_grantLock);
                    }

                    WriteExactOverlapped(pipe, &resp, sizeof(resp));
                    SecureZeroMemory(&resp, sizeof(resp));
                }
            } else {
                LogMsg(L"CpPipeThread: rejected unauthorized pipe client");
            }
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
    }

    LocalFree(sd);
    return 0;
}

struct BgTaskGuard {
    BgTaskGuard() { ++g_bgTaskCount; }
    ~BgTaskGuard() { --g_bgTaskCount; }
};

void TriggerPreconnectAsync() {
    if (g_stopping.load()) return;

    std::shared_ptr<watchkey::rfcomm::RfcommClient> client;
    {
        std::lock_guard<std::mutex> lk(g_cryptoMutex);
        client = g_rfcommClient;
    }
    if (!client) return;

    bool expected = false;
    if (!g_preconnectInFlight.compare_exchange_strong(expected, true)) return;

    ++g_bgTaskCount;
    std::thread([client = std::move(client)]() {
        struct ReleaseCount {
            ~ReleaseCount() {
                g_preconnectInFlight.store(false);
                --g_bgTaskCount;
            }
        } guard;

        if (g_stopping.load()) return;
        try {
            init_apartment(apartment_type::multi_threaded);
            bool ok = client->Preconnect();
            LogMsg(L"RFCOMM Preconnect %ls", ok ? L"OK" : L"failed");
            uninit_apartment();
        } catch (...) {
        }
    }).detach();
}

void TriggerUnwrapAsync(int triggerRssi) {
    if (g_stopping.load()) return;

    std::shared_ptr<watchkey::rfcomm::RfcommClient> client;
    std::vector<uint8_t> idPubCopy;
    {
        std::lock_guard<std::mutex> lk(g_cryptoMutex);
        client = g_rfcommClient;
        idPubCopy = g_identityPubDer;
    }
    if (!client || idPubCopy.empty()) return;

    bool expected = false;
    if (!g_unwrapInFlight.compare_exchange_strong(expected, true)) return;

    ServiceConfig cfg = GetConfigSnapshot();
    ++g_bgTaskCount;
    std::thread([triggerRssi, cfg = std::move(cfg), client = std::move(client), idPub = std::move(idPubCopy)]() {
        struct ReleaseCount {
            ~ReleaseCount() {
                g_unwrapInFlight.store(false);
                --g_bgTaskCount;
            }
        } guard;

        if (g_stopping.load()) return;
        try {
            init_apartment(apartment_type::multi_threaded);
            LogMsg(L"Starting watch RFCOMM UNWRAP (smoothedRssi=%d dBm, locked=%d)...",
                   triggerRssi, g_sessionLocked.load() ? 1 : 0);

            watchkey::vault::UnwrapResult res;
            watchkey::vault::UnwrapCredentialWithWatch(
                *client,
                idPub,
                cfg.vaultPath,
                cfg.maxRttMs,
                res
            );

            if (g_stopping.load()) {
                uninit_apartment();
                return;
            }

            uint32_t sid = g_activeSessionId.load();
            if (!g_sessionLocked.load() && !g_dryRunUnwrap) {
                LogMsg(L"UNWRAP succeeded (connect=%lldms rtt=%lldms pre=%d) but session already unlocked; discarding",
                       res.connectMs, res.rttMs, res.reusedPreconnect ? 1 : 0);
            } else {
                EnterCriticalSection(&g_grantLock);
                WipeGrantLocked();
                g_grant.valid = true;
                g_grant.sessionId = sid;
                g_grant.autoSubmit = cfg.autoSubmit ? 1u : 0u;
                g_grant.grantId = g_nextGrantId++;
                g_grant.expiresTickMs = GetTickCount64() + static_cast<uint64_t>(cfg.grantTtlSec) * 1000ULL;
                std::memcpy(&g_grant.cred, &res.cred, sizeof(WatchKeyCredentialPayload));
                uint64_t gid = g_grant.grantId;
                if (g_grantReadyEvent) {
                    SetEvent(g_grantReadyEvent);
                }
                LeaveCriticalSection(&g_grantLock);

                LogMsg(L"GRANT ISSUED! grantId=%llu session=%lu user=%ls\\%ls connect=%lldms rtt=%lldms pre=%d ttl=%ds",
                       static_cast<unsigned long long>(gid),
                       sid,
                       res.cred.domain,
                       res.cred.username,
                       res.connectMs,
                       res.rttMs,
                       res.reusedPreconnect ? 1 : 0,
                       cfg.grantTtlSec);
                {
                    std::lock_guard<std::mutex> lk(g_bleMutex);
                    g_lastUnwrapRttMs = res.rttMs;
                    g_lastEventText = "grant_issued";
                }
                WriteStatusJson(true);
            }
            uninit_apartment();
        } catch (std::exception const& ex) {
            std::string msg = ex.what();
            {
                std::lock_guard<std::mutex> lk(g_bleMutex);
                g_lastEventText = "unwrap_failed: " + msg;
            }
            WriteStatusJson(true);
            std::wstring wmsg(msg.begin(), msg.end());
            LogMsg(L"UNWRAP failed: %ls (retry cooldown %ds)", wmsg.c_str(), cfg.retryCooldownSec);
        } catch (...) {
            LogMsg(L"UNWRAP failed: unknown exception");
        }
    }).detach();
}

void HandleBleRssiSample(int rssi) {
    if (g_stopping.load()) return;

    ServiceConfig cfg = GetConfigSnapshot();
    uint64_t now = GetTickCount64();
    int smoothed = rssi;
    bool shouldPreconnect = false;
    bool shouldUnwrap = false;
    bool shouldLock = false;
    bool inColdBootWindow = (g_serviceStartTickMs > 0) && ((now - g_serviceStartTickMs) <= 45000ULL);

    {
        std::lock_guard<std::mutex> lock(g_bleMutex);
        g_hasEverSeenWatch = true;
        g_lastSeenTickMs = now;
        g_lastRawRssi = rssi;
        g_rssiWindow.push_back(rssi);
        if (g_rssiWindow.size() > 5) g_rssiWindow.pop_front();

        std::vector<int> sorted(g_rssiWindow.begin(), g_rssiWindow.end());
        std::sort(sorted.begin(), sorted.end());
        smoothed = sorted[sorted.size() / 2];
        g_lastSmoothedRssi = smoothed;

        bool locked = g_sessionLocked.load() || g_dryRunUnwrap;
        if (locked) {
            g_farCount = 0;
            g_farPendingSinceTickMs = 0;

            if (!HasActiveValidGrant() && !g_unwrapInFlight.load()) {
                bool cooldownPassed = (now - g_lastUnwrapAttemptTickMs) >= static_cast<uint64_t>(cfg.retryCooldownSec) * 1000ULL;
                uint64_t postLockMs = static_cast<uint64_t>(cfg.postLockCooldownSec) * 1000ULL;
                uint64_t lockedAgeMs = (g_lockedSinceTickMs > 0 && now >= g_lockedSinceTickMs) ? (now - g_lockedSinceTickMs) : postLockMs;
                bool postLockPassed = g_dryRunUnwrap || inColdBootWindow || (lockedAgeMs >= postLockMs);
                bool preconnectWindow = g_dryRunUnwrap || inColdBootWindow || (lockedAgeMs + 2000ULL >= postLockMs);
                int requiredNearSamples = inColdBootWindow ? 1 : cfg.nearSamples;

                if (smoothed >= cfg.preconnectRssi && cooldownPassed && preconnectWindow && (now - g_lastPreconnectTickMs) >= 4000) {
                    g_lastPreconnectTickMs = now;
                    shouldPreconnect = true;
                }
                if (smoothed >= cfg.nearRssi) {
                    if (postLockPassed) {
                        ++g_nearCount;
                        if (g_nearCount >= requiredNearSamples && cooldownPassed) {
                            g_nearCount = 0;
                            g_lastUnwrapAttemptTickMs = now;
                            shouldUnwrap = true;
                        }
                    }
                } else {
                    g_nearCount = 0;
                }
            }
        } else {
            g_nearCount = 0;
            if (cfg.autoLock) {
                if (smoothed <= cfg.farRssi) {
                    ++g_farCount;
                    if (g_farCount >= cfg.farSamples) {
                        if (g_farPendingSinceTickMs == 0) g_farPendingSinceTickMs = now;
                        if (now - g_farPendingSinceTickMs >= static_cast<uint64_t>(cfg.lockGraceSec) * 1000ULL) {
                            shouldLock = true;
                            g_farCount = 0;
                            g_farPendingSinceTickMs = 0;
                        }
                    }
                } else {
                    g_farCount = 0;
                    g_farPendingSinceTickMs = 0;
                }
            }
        }
    }

    if (shouldUnwrap) {
        TriggerUnwrapAsync(smoothed);
    } else if (shouldPreconnect) {
        TriggerPreconnectAsync();
    } else if (shouldLock) {
        TriggerActiveSessionLock();
    }
}

void RunServiceCore() {
    g_stopping.store(false);
    g_serviceStartTickMs = GetTickCount64();
    LoadConfig(g_configPath, false);
    ServiceConfig initCfg = GetConfigSnapshot();

    try {
        auto idPub = watchkey::crypto::ReadFileBytes(initCfg.idPubPath);
        std::string fp = watchkey::crypto::CalculateFingerprint(idPub);
        std::wstring wfp(fp.begin(), fp.end());
        {
            std::lock_guard<std::mutex> clk(g_cryptoMutex);
            g_identityPubDer = std::move(idPub);
        }
        LogMsg(L"Loaded identity pubkey (fp=%ls)", wfp.c_str());
    } catch (std::exception const& ex) {
        std::string m = ex.what();
        std::wstring wm(m.begin(), m.end());
        LogMsg(L"FATAL: cannot load identity pubkey %ls: %ls", initCfg.idPubPath.c_str(), wm.c_str());
        return;
    }

    if (initCfg.watchBtAddr != 0) {
        std::lock_guard<std::mutex> clk(g_cryptoMutex);
        g_rfcommClient = std::make_shared<watchkey::rfcomm::RfcommClient>(initCfg.watchBtAddr);
    } else {
        LogMsg(L"WARNING: watch_bt_addr not configured in config.ini; waiting for pairing/config reload");
    }

    uint32_t initSid = 0xFFFFFFFF;
    bool initLocked = false;
    QueryConsoleSessionLockState(initSid, initLocked);
    g_activeSessionId.store(initSid);
    g_sessionLocked.store(initLocked);
    LogMsg(L"Initial console session=%lu locked=%d autoLock=%d idleSec=%d nearRssi=%d preRssi=%d farRssi=%d",
           initSid, initLocked ? 1 : 0, initCfg.autoLock ? 1 : 0, initCfg.autoLockIdleSec,
           initCfg.nearRssi, initCfg.preconnectRssi, initCfg.farRssi);

    HANDLE pipeThread = nullptr;
    if (!g_consoleMode) {
        SECURITY_ATTRIBUTES evSa{};
        PSECURITY_DESCRIPTOR evSd = nullptr;
        if (CreateRestrictedSecurityAttributes(WATCHKEY_CP_PIPE_SDDL, evSa, evSd)) {
            g_grantReadyEvent = CreateEventW(&evSa, TRUE, FALSE, WATCHKEY_GRANT_EVENT_NAME);
            LocalFree(evSd);
        }
        pipeThread = CreateThread(nullptr, 0, CpPipeThread, nullptr, 0, nullptr);
    } else {
        LogMsg(L"Console mode: SYSTEM-only CP pipe disabled; BLE + RFCOMM state machine active");
    }

    init_apartment(apartment_type::multi_threaded);
    BluetoothLEAdvertisementWatcher watcher;
    watcher.ScanningMode(BluetoothLEScanningMode::Active);

    auto recvRevoker = watcher.Received(auto_revoke, [](auto const&, BluetoothLEAdvertisementReceivedEventArgs const& args) {
        auto uuids = args.Advertisement().ServiceUuids();
        for (auto const& u : uuids) {
            if (u == kBleServiceWinrtUuid) {
                HandleBleRssiSample(args.RawSignalStrengthInDBm());
                break;
            }
        }
    });

    auto stopRevoker = watcher.Stopped(auto_revoke, [](auto const&, BluetoothLEAdvertisementWatcherStoppedEventArgs const& args) {
        {
            std::lock_guard<std::mutex> lk(g_bleMutex);
            g_bleWatcherStatus = static_cast<int>(BluetoothLEAdvertisementWatcherStatus::Stopped);
        }
        LogMsg(L"BLE watcher stopped (error=%d); will auto-restart", static_cast<int>(args.Error()));
        g_bleRestartRequested.store(true);
    });

    auto tryStartWatcher = [&](const wchar_t* reason) -> bool {
        try {
            auto st = watcher.Status();
            if (st == BluetoothLEAdvertisementWatcherStatus::Started) {
                std::lock_guard<std::mutex> lk(g_bleMutex);
                g_bleWatcherStatus = static_cast<int>(st);
                return true;
            }
            watcher.Start();
            auto newSt = watcher.Status();
            {
                std::lock_guard<std::mutex> lk(g_bleMutex);
                g_bleWatcherStatus = static_cast<int>(newSt);
            }
            LogMsg(L"BLE watcher started (%ls, status=%d)", reason, static_cast<int>(newSt));
            WriteStatusJson(true);
            return newSt == BluetoothLEAdvertisementWatcherStatus::Started;
        } catch (hresult_error const& ex) {
            {
                std::lock_guard<std::mutex> lk(g_bleMutex);
                g_bleWatcherStatus = static_cast<int>(watcher.Status());
            }
            LogMsg(L"BLE watcher Start() failed (%ls) hr=0x%08X", reason, static_cast<uint32_t>(ex.code()));
            return false;
        } catch (...) {
            return false;
        }
    };

    tryStartWatcher(L"startup");
    if (initLocked && initCfg.watchBtAddr != 0) {
        TriggerPreconnectAsync();
    }

    uint64_t nextBleRetryTickMs = 0;
    uint64_t bleBackoffMs = 1000;

    while (WaitForSingleObject(g_stopEvent, 1000) == WAIT_TIMEOUT) {
        uint64_t now = GetTickCount64();

        // Hot-reload config.ini when modified or signaled via SERVICE_CONTROL_PARAMCHANGE
        bool reloadNow = g_configReloadRequested.exchange(false);
        if (!reloadNow) {
            FILETIME ft{};
            if (GetFileLastWriteTime(g_configPath, ft)) {
                if (!g_hasConfigWriteTime ||
                    ft.dwLowDateTime != g_lastConfigWriteTime.dwLowDateTime ||
                    ft.dwHighDateTime != g_lastConfigWriteTime.dwHighDateTime) {
                    reloadNow = true;
                }
            }
        }
        if (reloadNow) {
            LoadConfig(g_configPath, true);
        }

        // BLE watcher self-healing (cold-boot bluetooth readiness, sleep/resume, radio toggle)
        auto watcherStatus = watcher.Status();
        {
            std::lock_guard<std::mutex> lk(g_bleMutex);
            g_bleWatcherStatus = static_cast<int>(watcherStatus);
        }
        bool needBleRestart = g_bleRestartRequested.exchange(false) ||
            (watcherStatus != BluetoothLEAdvertisementWatcherStatus::Started);
        if (needBleRestart) {
            if (now >= nextBleRetryTickMs) {
                if (watcherStatus == BluetoothLEAdvertisementWatcherStatus::Started) {
                    try { watcher.Stop(); } catch (...) {}
                }
                if (tryStartWatcher(L"self-heal")) {
                    bleBackoffMs = 1000;
                    nextBleRetryTickMs = 0;
                } else {
                    bool inFastWindow = (now - g_serviceStartTickMs) <= 30000ULL;
                    nextBleRetryTickMs = now + (inFastWindow ? 1000ULL : bleBackoffMs);
                    if (!inFastWindow) {
                        bleBackoffMs = std::min<uint64_t>(bleBackoffMs * 2ULL, 16000ULL);
                    }
                }
            }
        } else {
            bleBackoffMs = 1000;
        }

        // Expire stale grant & update status.json
        HasActiveValidGrant();
        WriteStatusJson(false);

        // Session lock state sync (always poll in console mode; in service mode also sync while locked/cold-boot)
        if (g_consoleMode || (now - g_serviceStartTickMs) <= 60000ULL) {
            uint32_t sid = 0xFFFFFFFF;
            bool locked = false;
            if (QueryConsoleSessionLockState(sid, locked)) {
                g_activeSessionId.store(sid);
                bool prev = g_sessionLocked.exchange(locked);
                if (prev != locked) {
                    if (locked) {
                        std::lock_guard<std::mutex> lk(g_bleMutex);
                        g_lockedSinceTickMs = GetTickCount64();
                        g_nearCount = 0;
                    }
                    LogMsg(L"Session state changed (polled): locked=%d session=%lu", locked ? 1 : 0, sid);
                    ClearActiveGrant(L"session state changed");
                }
            }
        }

        // Far-timeout auto-lock check (when unlocked and watch advertisement disappeared)
        ServiceConfig cfg = GetConfigSnapshot();
        if (!g_sessionLocked.load() && cfg.autoLock) {
            bool timeoutLock = false;
            {
                std::lock_guard<std::mutex> lock(g_bleMutex);
                if (g_hasEverSeenWatch && g_lastSeenTickMs > 0) {
                    uint64_t age = GetTickCount64() - g_lastSeenTickMs;
                    if (age >= static_cast<uint64_t>(cfg.farTimeoutSec) * 1000ULL) {
                        timeoutLock = true;
                    }
                }
            }
            if (timeoutLock) {
                uint32_t sid = WTSGetActiveConsoleSessionId();
                uint64_t idleMs = 0;
                bool userActive = (cfg.autoLockIdleSec > 0) &&
                    QueryConsoleSessionIdleMs(sid, idleMs) &&
                    idleMs < static_cast<uint64_t>(cfg.autoLockIdleSec) * 1000ULL;
                if (!userActive) {
                    {
                        std::lock_guard<std::mutex> lock(g_bleMutex);
                        g_hasEverSeenWatch = false;
                    }
                    LogMsg(L"Watch BLE advertisement timed out (>=%ds, idle>=%ds)",
                           cfg.farTimeoutSec, cfg.autoLockIdleSec);
                    TriggerActiveSessionLock();
                }
            }
        }
    }

    g_stopping.store(true);
    try { watcher.Stop(); } catch (...) {}

    std::shared_ptr<watchkey::rfcomm::RfcommClient> clientToClose;
    {
        std::lock_guard<std::mutex> clk(g_cryptoMutex);
        clientToClose = g_rfcommClient;
    }
    if (clientToClose) {
        clientToClose->CloseAll();
    }

    // Wait for any in-flight background RFCOMM tasks before tearing down shared state
    for (int i = 0; i < 100 && g_bgTaskCount.load() > 0; ++i) {
        Sleep(50);
    }

    {
        std::lock_guard<std::mutex> clk(g_cryptoMutex);
        g_rfcommClient.reset();
    }
    ClearActiveGrant(L"service stopping");

    if (pipeThread) {
        WaitForSingleObject(pipeThread, 5000);
        CloseHandle(pipeThread);
    }
    if (g_grantReadyEvent) {
        CloseHandle(g_grantReadyEvent);
        g_grantReadyEvent = nullptr;
    }

    uninit_apartment();
    LogMsg(L"WatchKeyService stopped cleanly");
}

void SetSvcStatus(DWORD state, DWORD win32ExitCode = NO_ERROR) {
    if (!g_serviceStatusHandle) return;
    g_serviceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_serviceStatus.dwCurrentState = state;
    g_serviceStatus.dwControlsAccepted = (state == SERVICE_RUNNING)
        ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE |
           SERVICE_ACCEPT_POWEREVENT | SERVICE_ACCEPT_PARAMCHANGE)
        : 0;
    g_serviceStatus.dwWin32ExitCode = win32ExitCode;
    g_serviceStatus.dwWaitHint = 3000;
    SetServiceStatus(g_serviceStatusHandle, &g_serviceStatus);
}

DWORD WINAPI ServiceCtrlHandler(DWORD control, DWORD eventType, LPVOID eventData, LPVOID) {
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        SetSvcStatus(SERVICE_STOP_PENDING);
        g_stopping.store(true);
        if (g_stopEvent) SetEvent(g_stopEvent);
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_PARAMCHANGE) {
        g_configReloadRequested.store(true);
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_POWEREVENT) {
        if (eventType == PBT_APMRESUMEAUTOMATIC || eventType == PBT_APMRESUMESUSPEND) {
            LogMsg(L"Event: PBT_APMRESUME (type=%lu), requesting BLE watcher recovery", eventType);
            g_bleRestartRequested.store(true);
        }
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_SESSIONCHANGE) {
        auto* notif = reinterpret_cast<WTSSESSION_NOTIFICATION*>(eventData);
        DWORD sid = notif ? notif->dwSessionId : WTSGetActiveConsoleSessionId();
        ServiceConfig cfg = GetConfigSnapshot();
        if (eventType == WTS_SESSION_LOCK) {
            g_activeSessionId.store(sid);
            g_sessionLocked.store(true);
            {
                std::lock_guard<std::mutex> lk(g_bleMutex);
                g_lockedSinceTickMs = GetTickCount64();
                g_nearCount = 0;
            }
            ClearActiveGrant(L"WTS_SESSION_LOCK");
            LogMsg(L"Event: WTS_SESSION_LOCK (session=%lu, postLockCooldown=%ds)", sid, cfg.postLockCooldownSec);
        } else if (eventType == WTS_SESSION_UNLOCK) {
            g_activeSessionId.store(sid);
            g_sessionLocked.store(false);
            ClearActiveGrant(L"WTS_SESSION_UNLOCK");
            std::shared_ptr<watchkey::rfcomm::RfcommClient> client;
            {
                std::lock_guard<std::mutex> clk(g_cryptoMutex);
                client = g_rfcommClient;
            }
            if (client) client->ClosePreconnected();
            LogMsg(L"Event: WTS_SESSION_UNLOCK (session=%lu)", sid);
        } else if (eventType == WTS_CONSOLE_CONNECT) {
            uint32_t curSid = sid;
            bool curLocked = false;
            QueryConsoleSessionLockState(curSid, curLocked);
            g_activeSessionId.store(curSid);
            g_sessionLocked.store(curLocked);
            LogMsg(L"Event: WTS_CONSOLE_CONNECT (session=%lu, locked=%d)", curSid, curLocked ? 1 : 0);
        }
        return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType) {
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT || ctrlType == CTRL_CLOSE_EVENT) {
        g_stopping.store(true);
        if (g_stopEvent) SetEvent(g_stopEvent);
        return TRUE;
    }
    return FALSE;
}

void WINAPI ServiceMain(DWORD, LPWSTR*) {
    g_serviceStatusHandle = RegisterServiceCtrlHandlerExW(WATCHKEY_SERVICE_NAME, ServiceCtrlHandler, nullptr);
    if (!g_serviceStatusHandle) return;

    InitializeCriticalSection(&g_grantLock);
    g_grantPageLocked = VirtualLock(&g_grant, sizeof(g_grant)) != FALSE;
    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetSvcStatus(SERVICE_RUNNING);

    LogMsg(L"WatchKeyService started (Session 0 LocalSystem, grantPageLocked=%d)", g_grantPageLocked ? 1 : 0);
    RunServiceCore();

    CloseHandle(g_stopEvent);
    g_stopEvent = nullptr;
    if (g_grantPageLocked) {
        VirtualUnlock(&g_grant, sizeof(g_grant));
        g_grantPageLocked = false;
    }
    DeleteCriticalSection(&g_grantLock);
    SetSvcStatus(SERVICE_STOPPED);
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    int consoleDurationSec = 0;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--console") g_consoleMode = true;
        else if (a == L"--dry-run-unwrap") g_dryRunUnwrap = true;
        else if (a == L"--config" && i + 1 < argc) g_configPath = argv[++i];
        else if (a == L"--duration" && i + 1 < argc) consoleDurationSec = std::stoi(argv[++i]);
    }

    if (g_consoleMode) {
        InitializeCriticalSection(&g_grantLock);
        g_grantPageLocked = VirtualLock(&g_grant, sizeof(g_grant)) != FALSE;
        g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

        std::thread timerThread;
        if (consoleDurationSec > 0) {
            timerThread = std::thread([consoleDurationSec]() {
                WaitForSingleObject(g_stopEvent, static_cast<DWORD>(consoleDurationSec) * 1000);
                g_stopping.store(true);
                SetEvent(g_stopEvent);
            });
        }

        RunServiceCore();

        if (timerThread.joinable()) timerThread.join();
        CloseHandle(g_stopEvent);
        if (g_grantPageLocked) {
            VirtualUnlock(&g_grant, sizeof(g_grant));
            g_grantPageLocked = false;
        }
        DeleteCriticalSection(&g_grantLock);
        return 0;
    }

    SERVICE_TABLE_ENTRYW table[] = {
        {const_cast<LPWSTR>(WATCHKEY_SERVICE_NAME), ServiceMain},
        {nullptr, nullptr}
    };
    if (!StartServiceCtrlDispatcherW(table)) {
        return 1;
    }
    return 0;
}
