#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <sddl.h>
#include <wtsapi32.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Storage.Streams.h>

#include "WatchKeyDeviceRegistry.h"
#include "WatchKeyRfcommClient.h"
#include "WatchKeyVaultOps.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::Devices::Bluetooth::Advertisement;
using namespace winrt::Windows::Storage::Streams;

namespace {

constexpr winrt::guid kBleServiceWinrtUuid{
    0x7d2a0001, 0x8f3b, 0x4c91, {0xa2, 0xd0, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc}
};

// Modern Standby (S0 Low Power Idle) transition notification GUID (GUID_LOW_POWER_EPOCH)
constexpr GUID kGuidLowPowerEpoch{
    0x857a6132, 0xb99f, 0x4c0e, {0x99, 0xd2, 0x3e, 0x49, 0x68, 0x9c, 0x68, 0x2f}
};

constexpr uint64_t kMaxLogBytes = 2ULL * 1024ULL * 1024ULL;
constexpr DWORD kPipeIoTimeoutMs = 3000;

struct ActiveGrant {
    bool valid = false;
    uint32_t sessionId = 0;
    uint32_t autoSubmit = 1;
    uint64_t grantId = 0;
    uint64_t expiresTickMs = 0;
    WatchKeyCredentialPayload cred{};
};

struct DeviceRuntime {
    watchkey::registry::DeviceEntry cfg;
    std::vector<uint8_t> idPubDer;
    std::shared_ptr<watchkey::transport::ITransport> transport;

    std::deque<int> rssiWindow;
    int nearCount = 0;
    int farCount = 0;
    uint64_t lastSeenTickMs = 0;
    uint64_t lastUnwrapAttemptTickMs = 0;
    uint64_t lastPreconnectTickMs = 0;
    uint64_t farPendingSinceTickMs = 0;
    bool hasEverSeen = false;
    bool isCharging = false;
    int lastRawRssi = -127;
    int lastSmoothedRssi = -127;
    int64_t lastUnwrapRttMs = -1;
    std::string lastEventText = "idle";
};

std::mutex g_stateMutex;
watchkey::registry::GlobalSettings g_global{};
std::vector<std::shared_ptr<DeviceRuntime>> g_devices;
FILETIME g_lastRegistryWriteTime{};
bool g_hasRegistryWriteTime = false;
FILETIME g_lastIniWriteTime{};
bool g_hasIniWriteTime = false;

bool g_consoleMode = false;
bool g_dryRunUnwrap = false;
std::wstring g_registryPath = WATCHKEY_DEVICES_JSON_PATH;
std::wstring g_configPath = WATCHKEY_CONFIG_PATH;

SERVICE_STATUS g_serviceStatus{};
SERVICE_STATUS_HANDLE g_serviceStatusHandle = nullptr;
HANDLE g_stopEvent = nullptr;
HANDLE g_ctrlEvent = nullptr;
HANDLE g_grantReadyEvent = nullptr;

std::mutex g_logMutex;
CRITICAL_SECTION g_grantLock;
ActiveGrant g_grant{};
uint64_t g_nextGrantId = 1;
bool g_grantPageLocked = false;

std::atomic<bool> g_stopping{false};
std::atomic<int> g_bgTaskCount{0};
std::atomic<bool> g_sessionLocked{false};
std::atomic<bool> g_displayOn{true};
std::atomic<bool> g_monitorOn{true};
std::atomic<bool> g_lidClosed{false};
std::atomic<bool> g_lowPowerEpoch{false};
std::atomic<bool> g_systemSuspended{false};
std::atomic<uint32_t> g_activeSessionId{0xFFFFFFFF};
std::atomic<bool> g_unwrapInFlight{false};
std::atomic<bool> g_preconnectInFlight{false};
std::atomic<bool> g_emergencyCheckInFlight{false};
std::atomic<bool> g_configReloadRequested{false};
std::atomic<bool> g_bleRestartRequested{false};
std::atomic<bool> g_powerStateDirty{false};
std::atomic<bool> g_cancelTransportRequested{false};
std::atomic<bool> g_sessionLockEventPending{false};
std::atomic<bool> g_sessionUnlockEventPending{false};
std::atomic<bool> g_consoleConnectEventPending{false};
std::atomic<bool> g_resumeEventPending{false};
std::atomic<uint32_t> g_lastResumeEventType{0};
uint64_t g_serviceStartTickMs = 0;
std::atomic<uint64_t> g_lockedSinceTickMs{0};
uint64_t g_lastAutoLockTickMs = 0;
uint64_t g_lastEmergencyCheckTickMs = 0;
int g_bleWatcherStatus = -1;
std::string g_lastGlobalEvent = "service_started";
uint64_t g_lastStatusWriteTickMs = 0;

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
        CreateDirectoryW(WATCHKEY_DEVICES_DIR, &sa);
        LocalFree(sd);
    } else {
        CreateDirectoryW(WATCHKEY_DATA_DIR, nullptr);
        CreateDirectoryW(WATCHKEY_DEVICES_DIR, nullptr);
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
        std::lock_guard<std::mutex> slk(g_stateMutex);
        if (!g_global.logPath.empty()) {
            logPath = g_global.logPath;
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
    for (unsigned char c : s) {
        if (c == '\\' || c == '"') { out.push_back('\\'); out.push_back(static_cast<char>(c)); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c >= 0x20) out.push_back(static_cast<char>(c));
    }
    return out;
}

void WriteStatusJson(bool force = false) {
    uint64_t now = GetTickCount64();
    if (!force && (now - g_lastStatusWriteTickMs) < 500) {
        return;
    }
    g_lastStatusWriteTickMs = now;

    int primaryRaw = -127;
    int primarySmoothed = -127;
    int64_t primarySeenAge = -1;
    int64_t primaryRtt = -1;
    int bleStatus = -1;
    std::string lastEv;
    std::ostringstream devsJson;

    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        bleStatus = g_bleWatcherStatus;
        lastEv = g_lastGlobalEvent;

        devsJson << "[";
        bool pickedPrimary = false;
        for (size_t i = 0; i < g_devices.size(); ++i) {
            const auto& d = g_devices[i];
            int64_t age = (d->hasEverSeen && d->lastSeenTickMs > 0 && now >= d->lastSeenTickMs)
                ? static_cast<int64_t>(now - d->lastSeenTickMs) : -1;

            if (!pickedPrimary || (age >= 0 && age < 15000 && (primarySeenAge < 0 || primarySeenAge >= 15000))) {
                primaryRaw = d->lastRawRssi;
                primarySmoothed = d->lastSmoothedRssi;
                primarySeenAge = age;
                primaryRtt = d->lastUnwrapRttMs;
                pickedPrimary = true;
            }

            if (i > 0) devsJson << ",";
            devsJson << "{\"device_id\":\"" << EscapeJsonString(d->cfg.deviceId)
                     << "\",\"name\":\"" << EscapeJsonString(d->cfg.name)
                     << "\",\"device_type\":\"" << EscapeJsonString(d->cfg.deviceType)
                     << "\",\"enabled\":" << (d->cfg.enabled ? "true" : "false")
                     << ",\"priority\":" << d->cfg.priority
                     << ",\"raw_rssi\":" << d->lastRawRssi
                     << ",\"smoothed_rssi\":" << d->lastSmoothedRssi
                     << ",\"last_seen_age_ms\":" << age
                     << ",\"charging\":" << (d->isCharging ? "true" : "false")
                     << ",\"last_unwrap_rtt_ms\":" << d->lastUnwrapRttMs
                     << ",\"last_event\":\"" << EscapeJsonString(d->lastEventText) << "\"}";
        }
        devsJson << "]";
    }

    bool hasGrant = HasActiveValidGrant();
    bool locked = g_sessionLocked.load();
    uint32_t sid = g_activeSessionId.load();

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char ts[64];
    std::snprintf(ts, sizeof(ts), "%04u-%02u-%02u %02u:%02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    std::ostringstream os;
    os << "{\"updated_at\":\"" << ts
       << "\",\"pid\":" << static_cast<unsigned long>(GetCurrentProcessId())
       << ",\"session_id\":" << sid
       << ",\"session_locked\":" << (locked ? "true" : "false")
       << ",\"display_on\":" << (g_displayOn.load() ? "true" : "false")
       << ",\"monitor_on\":" << (g_monitorOn.load() ? "true" : "false")
       << ",\"lid_closed\":" << (g_lidClosed.load() ? "true" : "false")
       << ",\"low_power_epoch\":" << (g_lowPowerEpoch.load() ? "true" : "false")
       << ",\"system_suspended\":" << (g_systemSuspended.load() ? "true" : "false")
       << ",\"emergency_disabled\":" << (GetFileAttributesW(WATCHKEY_EMERGENCY_FLAG_PATH) != INVALID_FILE_ATTRIBUTES ? "true" : "false")
       << ",\"ble_status\":" << bleStatus
       << ",\"raw_rssi\":" << primaryRaw
       << ",\"smoothed_rssi\":" << primarySmoothed
       << ",\"last_seen_age_ms\":" << primarySeenAge
       << ",\"has_active_grant\":" << (hasGrant ? "true" : "false")
       << ",\"last_unwrap_rtt_ms\":" << primaryRtt
       << ",\"last_event\":\"" << EscapeJsonString(lastEv)
       << "\",\"devices\":" << devsJson.str() << "}\n";

    std::string payload = os.str();
    EnsureSecureDataDir();
    std::wstring tmpPath = std::wstring(WATCHKEY_STATUS_PATH) + L".tmp";
    FILE* fp = nullptr;
    if (_wfopen_s(&fp, tmpPath.c_str(), L"wb") == 0 && fp != nullptr) {
        std::fwrite(payload.data(), 1, payload.size(), fp);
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
    if (sid == 0xFFFFFFFF) return false;

    // 1. Prefer accurate interactive desktop GetLastInputInfo telemetry written by WatchKeyManager tray.
    try {
        auto bytes = watchkey::crypto::ReadFileBytes(WATCHKEY_USER_INPUT_PATH);
        std::string txt(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        auto extractU64 = [&](const char* key, uint64_t& val) -> bool {
            std::string needle = std::string("\"") + key + "\":";
            size_t pos = txt.find(needle);
            if (pos == std::string::npos) return false;
            pos += needle.size();
            while (pos < txt.size() && (txt[pos] == ' ' || txt[pos] == '\t')) ++pos;
            size_t end = pos;
            while (end < txt.size() && txt[end] >= '0' && txt[end] <= '9') ++end;
            if (end == pos) return false;
            val = std::stoull(txt.substr(pos, end - pos));
            return true;
        };
        uint64_t fileSid = 0, fileIdleMs = 0, fileTickMs = 0;
        if (extractU64("session_id", fileSid) &&
            extractU64("idle_ms", fileIdleMs) &&
            extractU64("tick_ms", fileTickMs) &&
            fileSid == sid) {
            uint64_t now = GetTickCount64();
            if (now >= fileTickMs && (now - fileTickMs) <= 15000ULL) {
                outIdleMs = fileIdleMs + (now - fileTickMs);
                return true;
            }
        }
    } catch (...) {
    }

    // 2. Fallback to WTSSessionInfo if tray process is not running.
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
    int idleSec = 15;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        idleSec = g_global.autoLockIdleSec;
    }
    uint64_t now = GetTickCount64();
    if (now - g_lastAutoLockTickMs < 15000) return;

    DWORD sid = WTSGetActiveConsoleSessionId();
    if (sid == 0xFFFFFFFF) {
        LogMsg(L"Auto-lock skipped: no active console session");
        return;
    }

    if (idleSec > 0) {
        uint64_t idleMs = 0;
        if (QueryConsoleSessionIdleMs(sid, idleMs) && idleMs < static_cast<uint64_t>(idleSec) * 1000ULL) {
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

std::shared_ptr<watchkey::transport::ITransport> CreateDeviceTransport(const watchkey::registry::DeviceEntry& d) {
    if (d.transport == "rfcomm" && !d.address.empty()) {
        try {
            uint64_t btAddr = watchkey::vault::ParseBtAddr(watchkey::crypto::Utf8ToWide(d.address));
            return std::make_shared<watchkey::rfcomm::RfcommClient>(btAddr);
        } catch (...) {
            return nullptr;
        }
    }
    // Future: "ble_gatt" (iOS / Apple Watch) and "lan_tls"
    return nullptr;
}

void LoadOrReloadRegistry(bool isReload) {
    EnsureSecureDataDir();
    watchkey::registry::DeviceRegistry reg;
    try {
        reg = watchkey::registry::LoadOrMigrateRegistry(g_registryPath, g_configPath);
    } catch (std::exception const& ex) {
        std::string m = ex.what();
        std::wstring wm(m.begin(), m.end());
        LogMsg(L"ERROR: failed to load device registry: %ls", wm.c_str());
        return;
    }

    FILETIME ftReg{}, ftIni{};
    if (GetFileLastWriteTime(g_registryPath, ftReg)) {
        g_lastRegistryWriteTime = ftReg;
        g_hasRegistryWriteTime = true;
    }
    if (GetFileLastWriteTime(g_configPath, ftIni)) {
        g_lastIniWriteTime = ftIni;
        g_hasIniWriteTime = true;
    }

    std::vector<std::shared_ptr<DeviceRuntime>> nextList;
    nextList.reserve(reg.devices.size());

    std::vector<std::shared_ptr<watchkey::transport::ITransport>> transportsToClose;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        for (const auto& entry : reg.devices) {
            std::shared_ptr<DeviceRuntime> existing;
            for (const auto& old : g_devices) {
                if (old->cfg.deviceId == entry.deviceId) {
                    existing = old;
                    break;
                }
            }

            auto rt = existing ? existing : std::make_shared<DeviceRuntime>();
            bool transportChanged = (!existing) ||
                (existing->cfg.transport != entry.transport) ||
                (existing->cfg.address != entry.address);
            bool pubChanged = (!existing) || (existing->cfg.idPubFile != entry.idPubFile) || rt->idPubDer.empty();

            rt->cfg = entry;
            if (pubChanged && !entry.idPubFile.empty()) {
                try {
                    auto pubPath = watchkey::registry::ResolveDataFilePath(entry.idPubFile);
                    rt->idPubDer = watchkey::crypto::ReadFileBytes(pubPath);
                } catch (std::exception const& ex) {
                    std::string m = ex.what();
                    std::wstring wm(m.begin(), m.end());
                    LogMsg(L"WARN: device %ls failed to load id_pub: %ls",
                           watchkey::crypto::Utf8ToWide(entry.deviceId).c_str(), wm.c_str());
                }
            }
            if (transportChanged) {
                if (rt->transport) transportsToClose.push_back(rt->transport);
                rt->transport = CreateDeviceTransport(entry);
            }
            nextList.push_back(std::move(rt));
        }

        // Close transports for removed devices
        for (const auto& old : g_devices) {
            bool stillExists = false;
            for (const auto& n : nextList) {
                if (n->cfg.deviceId == old->cfg.deviceId) { stillExists = true; break; }
            }
            if (!stillExists && old->transport) {
                transportsToClose.push_back(old->transport);
            }
        }

        g_global = reg.global;
        g_devices = std::move(nextList);
    }

    for (auto& t : transportsToClose) {
        if (t) t->CloseAll();
    }

    LogMsg(L"Registry %ls: %zu device(s), autoLock=%d idleSec=%d autoSubmit=%d",
           isReload ? L"hot-reloaded" : L"loaded",
           reg.devices.size(),
           reg.global.autoLock ? 1 : 0,
           reg.global.autoLockIdleSec,
           reg.global.autoSubmit ? 1 : 0);
}

bool VerifyPipeClientIsSystemLogonUI(HANDLE pipe, ULONG& outClientSessionId) {
    outClientSessionId = 0xFFFFFFFF;
    ULONG clientPid = 0;
    if (!GetNamedPipeClientProcessId(pipe, &clientPid) || clientPid == 0) return false;

    DWORD clientSid = 0;
    if (!ProcessIdToSessionId(clientPid, &clientSid)) return false;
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
        if (_wcsicmp(imagePath, expectedPath) == 0) isLogonUI = true;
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
            if (GetLastError() != ERROR_IO_PENDING) { CloseHandle(hEvent); return false; }
            HANDLE waits[2] = {g_stopEvent, hEvent};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
            if (w != WAIT_OBJECT_0 + 1) {
                CancelIoEx(h, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(h, &ov, &dummy, TRUE);
                CloseHandle(hEvent);
                return false;
            }
            if (!GetOverlappedResult(h, &ov, &n, FALSE)) { CloseHandle(hEvent); return false; }
        }
        if (n == 0) { CloseHandle(hEvent); return false; }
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
            if (GetLastError() != ERROR_IO_PENDING) { CloseHandle(hEvent); return false; }
            HANDLE waits[2] = {g_stopEvent, hEvent};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
            if (w != WAIT_OBJECT_0 + 1) {
                CancelIoEx(h, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(h, &ov, &dummy, TRUE);
                CloseHandle(hEvent);
                return false;
            }
            if (!GetOverlappedResult(h, &ov, &n, FALSE)) { CloseHandle(hEvent); return false; }
        }
        if (n == 0) { CloseHandle(hEvent); return false; }
        total += n;
    }
    FlushFileBuffers(h);
    CloseHandle(hEvent);
    return true;
}

void TriggerPreconnectAsync(const std::shared_ptr<DeviceRuntime>& dev);
void TriggerUnwrapAsync(const std::shared_ptr<DeviceRuntime>& dev, int triggerRssi);
void TriggerEmergencyDisableCheckAsync(const std::shared_ptr<DeviceRuntime>& dev);

bool IsEmergencyDisabled() {
    DWORD attrs = GetFileAttributesW(WATCHKEY_EMERGENCY_FLAG_PATH);
    return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

void UnregisterCredentialProviderKeys() {
    std::wstring cpSubKey = std::wstring(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Authentication\\Credential Providers\\") + WATCHKEY_PROVIDER_CLSID_STRING;
    std::wstring clsidSubKey = std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + WATCHKEY_PROVIDER_CLSID_STRING;
    LSTATUS s1 = RegDeleteTreeW(HKEY_LOCAL_MACHINE, cpSubKey.c_str());
    LSTATUS s2 = RegDeleteTreeW(HKEY_LOCAL_MACHINE, clsidSubKey.c_str());
    LogMsg(L"Emergency unregister CP registry keys: cpStatus=%ld clsidStatus=%ld", s1, s2);
}

void ExecuteEmergencyDisable(const std::string& deviceId, const std::string& deviceName) {
    ClearActiveGrant(L"emergency disable from watch");
    EnsureSecureDataDir();

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[256];
    std::snprintf(buf, sizeof(buf),
        "emergency_disabled_at=%04u-%02u-%02u %02u:%02u:%02u\r\ndevice_id=%s\r\ndevice_name=%s\r\n",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
        deviceId.c_str(), deviceName.c_str());

    FILE* fp = nullptr;
    if (_wfopen_s(&fp, WATCHKEY_EMERGENCY_FLAG_PATH, L"wb") == 0 && fp != nullptr) {
        std::fwrite(buf, 1, std::strlen(buf), fp);
        fclose(fp);
    }

    UnregisterCredentialProviderKeys();

    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_lastGlobalEvent = "emergency_disabled_by_watch";
        for (auto& d : g_devices) {
            d->nearCount = 0;
            d->farCount = 0;
            d->farPendingSinceTickMs = 0;
            if (d->cfg.deviceId == deviceId) {
                d->lastEventText = "emergency_disabled";
            }
        }
    }
    LogMsg(L"EMERGENCY DISABLE executed by verified device [%ls/%ls]",
           watchkey::crypto::Utf8ToWide(deviceId).c_str(),
           watchkey::crypto::Utf8ToWide(deviceName).c_str());
    WriteStatusJson(true);
}

bool CanTriggerUnlockOrPreconnect() {
    if (IsEmergencyDisabled()) return false;
    if (g_dryRunUnwrap) return true;
    return g_displayOn.load() &&
           g_monitorOn.load() &&
           !g_lidClosed.load() &&
           !g_lowPowerEpoch.load() &&
           !g_systemSuspended.load();
}

void ResetNearStateAndCancelTransport(const wchar_t* reason) {
    ClearActiveGrant(reason);
    std::vector<std::shared_ptr<watchkey::transport::ITransport>> ts;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        for (auto& d : g_devices) {
            d->nearCount = 0;
            if (d->transport) ts.push_back(d->transport);
        }
    }
    for (auto& t : ts) t->CancelInFlight();
}

void NotifyLogonUiActive(uint32_t sessionId) {
    g_activeSessionId.store(sessionId);
    bool wasLocked = g_sessionLocked.exchange(true);
    if (!wasLocked) {
        LogMsg(L"LogonUI pipe query detected active lock/logon screen (session=%lu)", sessionId);
    }

    if (!CanTriggerUnlockOrPreconnect() || HasActiveValidGrant() || g_unwrapInFlight.load()) return;

    uint64_t now = GetTickCount64();
    bool inColdBootWindow = (g_serviceStartTickMs > 0) && ((now - g_serviceStartTickMs) <= 45000ULL);
    std::shared_ptr<DeviceRuntime> unwrapDev;
    std::shared_ptr<DeviceRuntime> preDev;
    int rssiForLog = -127;

    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        for (const auto& d : g_devices) {
            if (!d->cfg.enabled || !d->transport || d->idPubDer.empty()) continue;
            bool cooldownPassed = (now - d->lastUnwrapAttemptTickMs) >= static_cast<uint64_t>(g_global.retryCooldownSec) * 1000ULL;
            bool seenRecently = d->hasEverSeen && (now >= d->lastSeenTickMs) && ((now - d->lastSeenTickMs) <= 5000ULL);
            if (seenRecently && d->lastSmoothedRssi >= d->cfg.nearRssi && cooldownPassed) {
                uint64_t postLockMs = static_cast<uint64_t>(g_global.postLockCooldownSec) * 1000ULL;
                uint64_t lockedSince = g_lockedSinceTickMs.load();
                uint64_t lockedAgeMs = (lockedSince > 0 && now >= lockedSince) ? (now - lockedSince) : postLockMs;
                if (inColdBootWindow || lockedAgeMs >= postLockMs) {
                    d->lastUnwrapAttemptTickMs = now;
                    rssiForLog = d->lastSmoothedRssi;
                    unwrapDev = d;
                    break;
                }
            } else if (!preDev && inColdBootWindow && (now - d->lastPreconnectTickMs) >= 4000ULL) {
                d->lastPreconnectTickMs = now;
                preDev = d;
            }
        }
    }

    if (unwrapDev) {
        TriggerUnwrapAsync(unwrapDev, rssiForLog);
    } else if (preDev) {
        TriggerPreconnectAsync(preDev);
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

void TriggerPreconnectAsync(const std::shared_ptr<DeviceRuntime>& dev) {
    if (g_stopping.load() || !CanTriggerUnlockOrPreconnect() || !dev || !dev->transport) return;
    bool expected = false;
    if (!g_preconnectInFlight.compare_exchange_strong(expected, true)) return;

    auto transport = dev->transport;
    std::string devId = dev->cfg.deviceId;
    ++g_bgTaskCount;
    std::thread([transport = std::move(transport), devId = std::move(devId)]() {
        struct ReleaseCount {
            ~ReleaseCount() {
                g_preconnectInFlight.store(false);
                --g_bgTaskCount;
            }
        } guard;

        if (g_stopping.load()) return;
        try {
            init_apartment(apartment_type::multi_threaded);
            bool ok = transport->Preconnect();
            LogMsg(L"Transport Preconnect [%ls] %ls",
                   watchkey::crypto::Utf8ToWide(devId).c_str(), ok ? L"OK" : L"failed");
            uninit_apartment();
        } catch (...) {
        }
    }).detach();
}

void TriggerUnwrapAsync(const std::shared_ptr<DeviceRuntime>& dev, int triggerRssi) {
    if (g_stopping.load() || !CanTriggerUnlockOrPreconnect() || !dev || !dev->transport || dev->idPubDer.empty()) return;
    bool expected = false;
    if (!g_unwrapInFlight.compare_exchange_strong(expected, true)) return;

    watchkey::registry::GlobalSettings globalSnap;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        globalSnap = g_global;
    }

    auto transport = dev->transport;
    auto idPubCopy = dev->idPubDer;
    auto devCfg = dev->cfg;

    ++g_bgTaskCount;
    std::thread([dev, triggerRssi, globalSnap = std::move(globalSnap), devCfg = std::move(devCfg),
                 transport = std::move(transport), idPub = std::move(idPubCopy)]() {
        struct ReleaseCount {
            ~ReleaseCount() {
                g_unwrapInFlight.store(false);
                --g_bgTaskCount;
            }
        } guard;

        if (g_stopping.load()) return;
        try {
            init_apartment(apartment_type::multi_threaded);
            LogMsg(L"Starting UNWRAP via [%ls/%ls] (smoothedRssi=%d dBm, policy=%ls)...",
                   watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str(),
                   watchkey::crypto::Utf8ToWide(devCfg.name).c_str(),
                   triggerRssi,
                   watchkey::crypto::Utf8ToWide(devCfg.unlockPolicy).c_str());

            watchkey::vault::UnwrapPolicyLimits policy;
            policy.unlockPolicy = devCfg.unlockPolicy;
            policy.maxRttMsSilent = globalSnap.maxRttMsSilent;
            policy.maxRttMsConfirmed = globalSnap.maxRttMsConfirmed;
            policy.maxRttMsBiometric = globalSnap.maxRttMsBiometric;
            policy.watchConfirmTimeoutMs = std::clamp(globalSnap.watchConfirmTimeoutSec, 5, 60) * 1000;

            watchkey::vault::UnwrapResult res;
            watchkey::vault::UnwrapCredentialWithDevice(
                *transport,
                idPub,
                globalSnap.vaultPath,
                policy,
                res,
                globalSnap.pcKeyPath
            );

            if (g_stopping.load()) {
                uninit_apartment();
                return;
            }

            uint32_t sid = g_activeSessionId.load();
            if (!g_sessionLocked.load() && !g_dryRunUnwrap) {
                LogMsg(L"UNWRAP succeeded [%ls] (connect=%lldms rtt=%lldms pre=%d) but session already unlocked; discarding",
                       watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str(),
                       res.connectMs, res.rttMs, res.reusedPreconnect ? 1 : 0);
            } else if (!CanTriggerUnlockOrPreconnect()) {
                LogMsg(L"UNWRAP succeeded [%ls] (connect=%lldms rtt=%lldms pre=%d) but lid/display/power state suppressed unlock; discarding",
                       watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str(),
                       res.connectMs, res.rttMs, res.reusedPreconnect ? 1 : 0);
            } else {
                EnterCriticalSection(&g_grantLock);
                WipeGrantLocked();
                g_grant.valid = true;
                g_grant.sessionId = sid;
                g_grant.autoSubmit = globalSnap.autoSubmit ? 1u : 0u;
                g_grant.grantId = g_nextGrantId++;
                g_grant.expiresTickMs = GetTickCount64() + static_cast<uint64_t>(globalSnap.grantTtlSec) * 1000ULL;
                std::memcpy(&g_grant.cred, &res.cred, sizeof(WatchKeyCredentialPayload));
                uint64_t gid = g_grant.grantId;
                if (g_grantReadyEvent) SetEvent(g_grantReadyEvent);
                LeaveCriticalSection(&g_grantLock);

                LogMsg(L"GRANT ISSUED via [%ls]! grantId=%llu session=%lu user=%ls\\%ls connect=%lldms rtt=%lldms pre=%d conf=%d bio=%d",
                       watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str(),
                       static_cast<unsigned long long>(gid),
                       sid,
                       res.cred.domain,
                       res.cred.username,
                       res.connectMs,
                       res.rttMs,
                       res.reusedPreconnect ? 1 : 0,
                       res.userConfirmed ? 1 : 0,
                       res.biometricConfirmed ? 1 : 0);
                {
                    std::lock_guard<std::mutex> lk(g_stateMutex);
                    dev->lastUnwrapRttMs = res.rttMs;
                    dev->lastEventText = "grant_issued";
                    g_lastGlobalEvent = "grant_issued:" + devCfg.deviceId;
                }
                WriteStatusJson(true);
            }
            uninit_apartment();
        } catch (std::exception const& ex) {
            std::string msg = ex.what();
            {
                std::lock_guard<std::mutex> lk(g_stateMutex);
                dev->lastEventText = "unwrap_failed: " + msg;
                g_lastGlobalEvent = "unwrap_failed:" + devCfg.deviceId + ":" + msg;
            }
            WriteStatusJson(true);
            std::wstring wmsg(msg.begin(), msg.end());
            LogMsg(L"UNWRAP failed [%ls]: %ls (retry cooldown %ds)",
                   watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str(),
                   wmsg.c_str(), globalSnap.retryCooldownSec);
        } catch (...) {
            LogMsg(L"UNWRAP failed [%ls]: unknown exception",
                   watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str());
        }
    }).detach();
}

void TriggerEmergencyDisableCheckAsync(const std::shared_ptr<DeviceRuntime>& dev) {
    if (g_stopping.load() || !dev || !dev->transport || dev->idPubDer.empty()) return;
    uint64_t now = GetTickCount64();
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        if (g_lastEmergencyCheckTickMs > 0 && (now - g_lastEmergencyCheckTickMs) < 2500ULL) {
            return;
        }
        g_lastEmergencyCheckTickMs = now;
    }

    bool expected = false;
    if (!g_emergencyCheckInFlight.compare_exchange_strong(expected, true)) return;

    auto transport = dev->transport;
    auto idPubCopy = dev->idPubDer;
    auto devCfg = dev->cfg;

    ++g_bgTaskCount;
    std::thread([devCfg = std::move(devCfg), transport = std::move(transport), idPub = std::move(idPubCopy)]() {
        struct ReleaseCount {
            ~ReleaseCount() {
                g_emergencyCheckInFlight.store(false);
                --g_bgTaskCount;
            }
        } guard;

        if (g_stopping.load()) return;
        try {
            init_apartment(apartment_type::multi_threaded);
            LogMsg(L"Emergency disable BLE flag detected from [%ls/%ls]; verifying via RFCOMM...",
                   watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str(),
                   watchkey::crypto::Utf8ToWide(devCfg.name).c_str());

            // Interrupt any stale/hung unwrap or preconnect socket so emergency disable never stalls on mu_.
            transport->CancelInFlight();
            std::vector<uint8_t> nonce = watchkey::crypto::RandomBytes(16);
            auto res = transport->Exchange(kWatchKeyOpEmergencyDisable, nonce, 10000);
            if (!res.ok || res.data.empty()) {
                LogMsg(L"Emergency disable verification rejected/failed [%ls]: status=%u err=%hs",
                       watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str(),
                       static_cast<unsigned>(res.status),
                       res.error.c_str());
                uninit_apartment();
                return;
            }

            static constexpr char kDomain[] = "WatchKey emergency disable v1";
            std::vector<uint8_t> signingMsg;
            signingMsg.reserve(sizeof(kDomain) + nonce.size());
            signingMsg.insert(signingMsg.end(), kDomain, kDomain + sizeof(kDomain)); // includes trailing '\0'
            signingMsg.insert(signingMsg.end(), nonce.begin(), nonce.end());

            if (!watchkey::crypto::VerifyEcdsaP256Der(
                    idPub, res.data.data(), res.data.size(), signingMsg.data(), signingMsg.size())) {
                LogMsg(L"Emergency disable signature verification FAILED for [%ls]",
                       watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str());
                uninit_apartment();
                return;
            }

            ExecuteEmergencyDisable(devCfg.deviceId, devCfg.name);
            uninit_apartment();
        } catch (const std::exception& ex) {
            LogMsg(L"Emergency disable check exception [%ls]: %hs",
                   watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str(), ex.what());
        } catch (...) {
            LogMsg(L"Emergency disable check unknown exception [%ls]",
                   watchkey::crypto::Utf8ToWide(devCfg.deviceId).c_str());
        }
    }).detach();
}

void HandleBleAdvertisement(int rssi, const std::string& advertisedDeviceId, uint8_t bleFlags) {
    if (g_stopping.load()) return;

    uint64_t now = GetTickCount64();
    bool inColdBootWindow = (g_serviceStartTickMs > 0) && ((now - g_serviceStartTickMs) <= 45000ULL);
    bool isOnDemand = (bleFlags & kWatchKeyBleFlagOnDemand) != 0;
    bool isCharging = (bleFlags & kWatchKeyBleFlagCharging) != 0;
    bool isEmergencyDisable = (bleFlags & kWatchKeyBleFlagEmergencyDisable) != 0;

    std::shared_ptr<DeviceRuntime> target;
    bool shouldPreconnect = false;
    bool shouldUnwrap = false;
    bool shouldLock = false;
    bool shouldCheckEmergency = false;
    int smoothed = rssi;

    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        if (!advertisedDeviceId.empty()) {
            for (const auto& d : g_devices) {
                if (d->cfg.enabled && d->cfg.deviceId == advertisedDeviceId) {
                    target = d;
                    break;
                }
            }
        } else {
            // Backward compatibility: legacy watch firmware without 0x7D2A ManufacturerData -> primary watch
            for (const auto& d : g_devices) {
                if (d->cfg.enabled && d->cfg.deviceType == "watch") {
                    target = d;
                    break;
                }
            }
            if (!target && !g_devices.empty() && g_devices[0]->cfg.enabled) {
                target = g_devices[0];
            }
        }

        if (!target) return;

        target->hasEverSeen = true;
        target->lastSeenTickMs = now;
        target->lastRawRssi = rssi;
        target->isCharging = isCharging;
        target->rssiWindow.push_back(rssi);
        if (target->rssiWindow.size() > 5) target->rssiWindow.pop_front();

        std::vector<int> sorted(target->rssiWindow.begin(), target->rssiWindow.end());
        std::sort(sorted.begin(), sorted.end());
        smoothed = sorted[sorted.size() / 2];
        target->lastSmoothedRssi = smoothed;

        if (isEmergencyDisable) {
            shouldCheckEmergency = true;
        }

        if (IsEmergencyDisabled()) {
            target->nearCount = 0;
            target->farCount = 0;
            target->farPendingSinceTickMs = 0;
        } else {
        bool locked = g_sessionLocked.load() || g_dryRunUnwrap;
        if (locked) {
            target->farCount = 0;
            target->farPendingSinceTickMs = 0;

            if (!CanTriggerUnlockOrPreconnect()) {
                target->nearCount = 0;
            } else if (!HasActiveValidGrant() && !g_unwrapInFlight.load() && !isCharging) {
                // Respect device priority: if a higher-priority device was seen near within 3s and isn't cooling down, defer.
                bool higherPriorityReady = false;
                if (!isOnDemand) {
                    for (const auto& other : g_devices) {
                        if (other == target || !other->cfg.enabled || other->cfg.priority >= target->cfg.priority) continue;
                        bool otherRecent = other->hasEverSeen && (now >= other->lastSeenTickMs) && ((now - other->lastSeenTickMs) <= 3000ULL);
                        bool otherReady = otherRecent && !other->isCharging && other->lastSmoothedRssi >= other->cfg.nearRssi;
                        bool otherCooldownPassed = (now - other->lastUnwrapAttemptTickMs) >= static_cast<uint64_t>(g_global.retryCooldownSec) * 1000ULL;
                        if (otherReady && otherCooldownPassed) {
                            higherPriorityReady = true;
                            break;
                        }
                    }
                }

                if (!higherPriorityReady) {
                    bool cooldownPassed = (now - target->lastUnwrapAttemptTickMs) >= static_cast<uint64_t>(g_global.retryCooldownSec) * 1000ULL;
                    uint64_t postLockMs = static_cast<uint64_t>(g_global.postLockCooldownSec) * 1000ULL;
                    uint64_t lockedSince = g_lockedSinceTickMs.load();
                    uint64_t lockedAgeMs = (lockedSince > 0 && now >= lockedSince) ? (now - lockedSince) : postLockMs;
                    bool postLockPassed = g_dryRunUnwrap || inColdBootWindow || isOnDemand || (lockedAgeMs >= postLockMs);
                    bool preconnectWindow = g_dryRunUnwrap || inColdBootWindow || isOnDemand || (lockedAgeMs + 2000ULL >= postLockMs);
                    int requiredNearSamples = (inColdBootWindow || isOnDemand) ? 1 : target->cfg.nearSamples;

                    if (smoothed >= target->cfg.PreconnectRssi() && cooldownPassed && preconnectWindow &&
                        (now - target->lastPreconnectTickMs) >= 4000ULL) {
                        target->lastPreconnectTickMs = now;
                        shouldPreconnect = true;
                    }
                    if (smoothed >= target->cfg.nearRssi) {
                        if (postLockPassed) {
                            ++target->nearCount;
                            if (target->nearCount >= requiredNearSamples && cooldownPassed) {
                                target->nearCount = 0;
                                target->lastUnwrapAttemptTickMs = now;
                                shouldUnwrap = true;
                            }
                        }
                    } else {
                        target->nearCount = 0;
                    }
                }
            }
        } else {
            target->nearCount = 0;
            if (g_global.autoLock && target->cfg.participatesAutoLock && !isCharging) {
                if (smoothed <= target->cfg.farRssi) {
                    ++target->farCount;
                    if (target->farCount >= target->cfg.farSamples) {
                        if (target->farPendingSinceTickMs == 0) target->farPendingSinceTickMs = now;
                        if (now - target->farPendingSinceTickMs >= static_cast<uint64_t>(target->cfg.lockGraceSec) * 1000ULL) {
                            // Only auto-lock if no other auto-lock-participating device is still nearby
                            bool anyOtherNear = false;
                            for (const auto& other : g_devices) {
                                if (other == target || !other->cfg.enabled || !other->cfg.participatesAutoLock) continue;
                                bool otherRecent = other->hasEverSeen && (now >= other->lastSeenTickMs) &&
                                    ((now - other->lastSeenTickMs) < static_cast<uint64_t>(other->cfg.farTimeoutSec) * 1000ULL);
                                if (otherRecent && other->lastSmoothedRssi > other->cfg.farRssi) {
                                    anyOtherNear = true;
                                    break;
                                }
                            }
                            if (!anyOtherNear) {
                                shouldLock = true;
                                target->farCount = 0;
                                target->farPendingSinceTickMs = 0;
                            }
                        }
                    }
                } else {
                    target->farCount = 0;
                    target->farPendingSinceTickMs = 0;
                }
            }
        }
        }
    }

    if (shouldCheckEmergency) {
        TriggerEmergencyDisableCheckAsync(target);
        return;
    }

    if (shouldUnwrap) {
        TriggerUnwrapAsync(target, smoothed);
    } else if (shouldPreconnect) {
        TriggerPreconnectAsync(target);
    } else if (shouldLock) {
        TriggerActiveSessionLock();
    }
}

void RunServiceCore() {
    g_stopping.store(false);
    g_serviceStartTickMs = GetTickCount64();
    LoadOrReloadRegistry(false);

    uint32_t initSid = 0xFFFFFFFF;
    bool initLocked = false;
    QueryConsoleSessionLockState(initSid, initLocked);
    g_activeSessionId.store(initSid);
    g_sessionLocked.store(initLocked);
    LogMsg(L"Initial console session=%lu locked=%d", initSid, initLocked ? 1 : 0);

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
        LogMsg(L"Console mode: SYSTEM-only CP pipe disabled; multi-device BLE + Transport active");
    }

    init_apartment(apartment_type::multi_threaded);
    BluetoothLEAdvertisementWatcher watcher;
    watcher.ScanningMode(BluetoothLEScanningMode::Active);

    auto recvRevoker = watcher.Received(auto_revoke, [](auto const&, BluetoothLEAdvertisementReceivedEventArgs const& args) {
        auto adv = args.Advertisement();
        bool hasWatchKeyUuid = false;
        for (auto const& u : adv.ServiceUuids()) {
            if (u == kBleServiceWinrtUuid) {
                hasWatchKeyUuid = true;
                break;
            }
        }
        if (!hasWatchKeyUuid) return;

        std::string devId;
        uint8_t flags = 0;
        for (auto const& mfg : adv.ManufacturerData()) {
            if (mfg.CompanyId() == kWatchKeyBleCompanyId) {
                auto buf = mfg.Data();
                if (buf && buf.Length() >= 8) {
                    auto reader = DataReader::FromBuffer(buf);
                    std::vector<uint8_t> bytes(buf.Length());
                    reader.ReadBytes(bytes);
                    if (bytes[0] == kWatchKeyBleMfgVersion) {
                        flags = bytes[1];
                        devId = watchkey::crypto::BytesToHexLower(bytes.data() + 2, 6);
                    }
                }
                break;
            }
        }
        HandleBleAdvertisement(args.RawSignalStrengthInDBm(), devId, flags);
    });

    auto stopRevoker = watcher.Stopped(auto_revoke, [](auto const&, BluetoothLEAdvertisementWatcherStoppedEventArgs const& args) {
        {
            std::lock_guard<std::mutex> lk(g_stateMutex);
            g_bleWatcherStatus = static_cast<int>(BluetoothLEAdvertisementWatcherStatus::Stopped);
        }
        LogMsg(L"BLE watcher stopped (error=%d); will auto-restart", static_cast<int>(args.Error()));
        g_bleRestartRequested.store(true);
    });

    auto tryStartWatcher = [&](const wchar_t* reason) -> bool {
        try {
            auto st = watcher.Status();
            if (st == BluetoothLEAdvertisementWatcherStatus::Started) {
                std::lock_guard<std::mutex> lk(g_stateMutex);
                g_bleWatcherStatus = static_cast<int>(st);
                return true;
            }
            watcher.Start();
            auto newSt = watcher.Status();
            {
                std::lock_guard<std::mutex> lk(g_stateMutex);
                g_bleWatcherStatus = static_cast<int>(newSt);
            }
            LogMsg(L"BLE watcher started (%ls, status=%d)", reason, static_cast<int>(newSt));
            WriteStatusJson(true);
            return newSt == BluetoothLEAdvertisementWatcherStatus::Started;
        } catch (hresult_error const& ex) {
            {
                std::lock_guard<std::mutex> lk(g_stateMutex);
                g_bleWatcherStatus = static_cast<int>(watcher.Status());
            }
            LogMsg(L"BLE watcher Start() failed (%ls) hr=0x%08X", reason, static_cast<uint32_t>(ex.code()));
            return false;
        } catch (...) {
            return false;
        }
    };

    tryStartWatcher(L"startup");
    if (initLocked && CanTriggerUnlockOrPreconnect()) {
        std::shared_ptr<DeviceRuntime> primary;
        {
            std::lock_guard<std::mutex> lk(g_stateMutex);
            for (const auto& d : g_devices) {
                if (d->cfg.enabled && d->transport) { primary = d; break; }
            }
        }
        if (primary) TriggerPreconnectAsync(primary);
    }

    uint64_t nextBleRetryTickMs = 0;
    uint64_t bleBackoffMs = 1000;
    bool lastLoggedDisplayOn = g_displayOn.load();
    bool lastLoggedMonitorOn = g_monitorOn.load();
    bool lastLoggedLidClosed = g_lidClosed.load();
    bool lastLoggedLowPower = g_lowPowerEpoch.load();
    bool lastLoggedSuspended = g_systemSuspended.load();

    auto waitNextLoop = [&]() -> bool {
        if (g_ctrlEvent) {
            HANDLE waits[2] = {g_stopEvent, g_ctrlEvent};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, 1000);
            return w != WAIT_OBJECT_0;
        }
        return WaitForSingleObject(g_stopEvent, 1000) == WAIT_TIMEOUT;
    };

    while (waitNextLoop()) {
        uint64_t now = GetTickCount64();

        if (g_resumeEventPending.exchange(false)) {
            LogMsg(L"Event: PBT_APMRESUME (type=%lu), requesting BLE watcher recovery",
                   static_cast<unsigned long>(g_lastResumeEventType.load()));
        }

        if (g_sessionLockEventPending.exchange(false)) {
            int postLock = 5;
            {
                std::lock_guard<std::mutex> lk(g_stateMutex);
                postLock = g_global.postLockCooldownSec;
                for (auto& d : g_devices) d->nearCount = 0;
            }
            ClearActiveGrant(L"WTS_SESSION_LOCK");
            LogMsg(L"Event: WTS_SESSION_LOCK (session=%lu, postLockCooldown=%ds)",
                   static_cast<unsigned long>(g_activeSessionId.load()), postLock);
        }

        if (g_sessionUnlockEventPending.exchange(false)) {
            ClearActiveGrant(L"WTS_SESSION_UNLOCK");
            LogMsg(L"Event: WTS_SESSION_UNLOCK (session=%lu)",
                   static_cast<unsigned long>(g_activeSessionId.load()));
        }

        if (g_consoleConnectEventPending.exchange(false)) {
            uint32_t curSid = g_activeSessionId.load();
            bool curLocked = false;
            QueryConsoleSessionLockState(curSid, curLocked);
            g_activeSessionId.store(curSid);
            g_sessionLocked.store(curLocked);
            LogMsg(L"Event: WTS_CONSOLE_CONNECT (session=%lu, locked=%d)", curSid, curLocked ? 1 : 0);
        }

        if (g_cancelTransportRequested.exchange(false)) {
            ResetNearStateAndCancelTransport(L"power/session transition");
        }

        if (g_powerStateDirty.exchange(false)) {
            bool disp = g_displayOn.load();
            bool mon = g_monitorOn.load();
            bool lid = g_lidClosed.load();
            bool lpe = g_lowPowerEpoch.load();
            bool susp = g_systemSuspended.load();
            if (disp != lastLoggedDisplayOn || mon != lastLoggedMonitorOn ||
                lid != lastLoggedLidClosed || lpe != lastLoggedLowPower || susp != lastLoggedSuspended) {
                lastLoggedDisplayOn = disp;
                lastLoggedMonitorOn = mon;
                lastLoggedLidClosed = lid;
                lastLoggedLowPower = lpe;
                lastLoggedSuspended = susp;
                LogMsg(L"Event: power state (display=%d monitor=%d lidClosed=%d lowPower=%d suspended=%d canUnlock=%d)",
                       disp ? 1 : 0, mon ? 1 : 0, lid ? 1 : 0, lpe ? 1 : 0, susp ? 1 : 0,
                       CanTriggerUnlockOrPreconnect() ? 1 : 0);
            }
            WriteStatusJson(true);
        }

        bool reloadNow = g_configReloadRequested.exchange(false);
        if (!reloadNow) {
            FILETIME ftReg{};
            if (GetFileLastWriteTime(g_registryPath, ftReg)) {
                if (!g_hasRegistryWriteTime ||
                    ftReg.dwLowDateTime != g_lastRegistryWriteTime.dwLowDateTime ||
                    ftReg.dwHighDateTime != g_lastRegistryWriteTime.dwHighDateTime) {
                    reloadNow = true;
                }
            }
        }
        if (reloadNow) {
            LoadOrReloadRegistry(true);
        }

        auto watcherStatus = watcher.Status();
        {
            std::lock_guard<std::mutex> lk(g_stateMutex);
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
                    if (!inFastWindow) bleBackoffMs = std::min<uint64_t>(bleBackoffMs * 2ULL, 16000ULL);
                }
            }
        } else {
            bleBackoffMs = 1000;
        }

        HasActiveValidGrant();
        WriteStatusJson(false);

        if (g_consoleMode || (now - g_serviceStartTickMs) <= 60000ULL) {
            uint32_t sid = 0xFFFFFFFF;
            bool locked = false;
            if (QueryConsoleSessionLockState(sid, locked)) {
                g_activeSessionId.store(sid);
                bool prev = g_sessionLocked.exchange(locked);
                if (prev != locked) {
                    if (locked) {
                        g_lockedSinceTickMs.store(GetTickCount64());
                        std::lock_guard<std::mutex> lk(g_stateMutex);
                        for (auto& d : g_devices) d->nearCount = 0;
                    }
                    LogMsg(L"Session state changed (polled): locked=%d session=%lu", locked ? 1 : 0, sid);
                    ClearActiveGrant(L"session state changed");
                }
            }
        }

        // Multi-device far-timeout auto-lock check
        if (!g_sessionLocked.load() && !IsEmergencyDisabled()) {
            bool timeoutLock = false;
            int idleSec = 15;
            {
                std::lock_guard<std::mutex> lk(g_stateMutex);
                idleSec = g_global.autoLockIdleSec;
                if (g_global.autoLock) {
                    bool anyAutoLockSeen = false;
                    bool allTimedOut = true;
                    for (const auto& d : g_devices) {
                        if (!d->cfg.enabled || !d->cfg.participatesAutoLock) continue;
                        if (d->hasEverSeen && d->lastSeenTickMs > 0) {
                            anyAutoLockSeen = true;
                            uint64_t age = now - d->lastSeenTickMs;
                            if (age < static_cast<uint64_t>(d->cfg.farTimeoutSec) * 1000ULL || d->isCharging) {
                                allTimedOut = false;
                                break;
                            }
                        }
                    }
                    if (anyAutoLockSeen && allTimedOut) {
                        timeoutLock = true;
                    }
                }
            }
            if (timeoutLock) {
                uint32_t sid = WTSGetActiveConsoleSessionId();
                uint64_t idleMs = 0;
                bool userActive = (idleSec > 0) &&
                    QueryConsoleSessionIdleMs(sid, idleMs) &&
                    idleMs < static_cast<uint64_t>(idleSec) * 1000ULL;
                if (!userActive) {
                    {
                        std::lock_guard<std::mutex> lk(g_stateMutex);
                        for (auto& d : g_devices) {
                            if (d->cfg.participatesAutoLock) d->hasEverSeen = false;
                        }
                    }
                    LogMsg(L"All auto-lock devices BLE timed out (measuredIdle=%llums, threshold=%ds)",
                           static_cast<unsigned long long>(idleMs), idleSec);
                    TriggerActiveSessionLock();
                }
            }
        }
    }

    g_stopping.store(true);
    try { watcher.Stop(); } catch (...) {}

    std::vector<std::shared_ptr<watchkey::transport::ITransport>> toClose;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        for (auto& d : g_devices) {
            if (d->transport) toClose.push_back(d->transport);
        }
    }
    for (auto& t : toClose) t->CloseAll();

    for (int i = 0; i < 100 && g_bgTaskCount.load() > 0; ++i) {
        Sleep(50);
    }

    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_devices.clear();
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
    // STRICTLY NON-BLOCKING: SCM control handler must return immediately without acquiring
    // mutexes, performing file I/O, or closing blocking transports.
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        SetSvcStatus(SERVICE_STOP_PENDING);
        g_stopping.store(true);
        if (g_stopEvent) SetEvent(g_stopEvent);
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_PARAMCHANGE) {
        g_configReloadRequested.store(true);
        if (g_ctrlEvent) SetEvent(g_ctrlEvent);
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_POWEREVENT) {
        if (eventType == PBT_APMSUSPEND) {
            g_systemSuspended.store(true);
            g_cancelTransportRequested.store(true);
            g_powerStateDirty.store(true);
            if (g_ctrlEvent) SetEvent(g_ctrlEvent);
        } else if (eventType == PBT_APMRESUMEAUTOMATIC || eventType == PBT_APMRESUMESUSPEND) {
            g_systemSuspended.store(false);
            g_lastResumeEventType.store(eventType);
            g_resumeEventPending.store(true);
            g_bleRestartRequested.store(true);
            g_powerStateDirty.store(true);
            if (g_ctrlEvent) SetEvent(g_ctrlEvent);
        } else if (eventType == PBT_POWERSETTINGCHANGE && eventData != nullptr) {
            auto* ps = reinterpret_cast<const POWERBROADCAST_SETTING*>(eventData);
            if (IsEqualGUID(ps->PowerSetting, GUID_CONSOLE_DISPLAY_STATE) && ps->DataLength >= sizeof(DWORD)) {
                DWORD displayState = *reinterpret_cast<const DWORD*>(ps->Data);
                bool isOn = (displayState != 0);
                g_displayOn.store(isOn);
                if (!isOn) g_cancelTransportRequested.store(true);
                g_powerStateDirty.store(true);
                if (g_ctrlEvent) SetEvent(g_ctrlEvent);
            } else if (IsEqualGUID(ps->PowerSetting, GUID_MONITOR_POWER_ON) && ps->DataLength >= sizeof(DWORD)) {
                DWORD monitorState = *reinterpret_cast<const DWORD*>(ps->Data);
                bool isOn = (monitorState != 0);
                g_monitorOn.store(isOn);
                if (!isOn) g_cancelTransportRequested.store(true);
                g_powerStateDirty.store(true);
                if (g_ctrlEvent) SetEvent(g_ctrlEvent);
            } else if (IsEqualGUID(ps->PowerSetting, GUID_LIDSWITCH_STATE_CHANGE) && ps->DataLength >= sizeof(DWORD)) {
                DWORD lidState = *reinterpret_cast<const DWORD*>(ps->Data);
                bool isClosed = (lidState == 0);
                g_lidClosed.store(isClosed);
                if (isClosed) g_cancelTransportRequested.store(true);
                g_powerStateDirty.store(true);
                if (g_ctrlEvent) SetEvent(g_ctrlEvent);
            } else if (IsEqualGUID(ps->PowerSetting, kGuidLowPowerEpoch) && ps->DataLength >= sizeof(DWORD)) {
                DWORD lowPowerState = *reinterpret_cast<const DWORD*>(ps->Data);
                bool inLowPower = (lowPowerState != 0);
                g_lowPowerEpoch.store(inLowPower);
                if (inLowPower) g_cancelTransportRequested.store(true);
                g_powerStateDirty.store(true);
                if (g_ctrlEvent) SetEvent(g_ctrlEvent);
            }
        }
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_SESSIONCHANGE) {
        auto* notif = reinterpret_cast<WTSSESSION_NOTIFICATION*>(eventData);
        DWORD sid = notif ? notif->dwSessionId : WTSGetActiveConsoleSessionId();
        if (eventType == WTS_SESSION_LOCK) {
            g_activeSessionId.store(sid);
            g_sessionLocked.store(true);
            g_lockedSinceTickMs.store(GetTickCount64());
            g_sessionLockEventPending.store(true);
            if (g_ctrlEvent) SetEvent(g_ctrlEvent);
        } else if (eventType == WTS_SESSION_UNLOCK) {
            g_activeSessionId.store(sid);
            g_sessionLocked.store(false);
            g_sessionUnlockEventPending.store(true);
            g_cancelTransportRequested.store(true);
            if (g_ctrlEvent) SetEvent(g_ctrlEvent);
        } else if (eventType == WTS_CONSOLE_CONNECT) {
            g_activeSessionId.store(sid);
            g_consoleConnectEventPending.store(true);
            if (g_ctrlEvent) SetEvent(g_ctrlEvent);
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
    g_ctrlEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    SetSvcStatus(SERVICE_RUNNING);

    HPOWERNOTIFY displayPowerNotify = RegisterPowerSettingNotification(
        g_serviceStatusHandle,
        &GUID_CONSOLE_DISPLAY_STATE,
        DEVICE_NOTIFY_SERVICE_HANDLE
    );
    if (!displayPowerNotify) {
        LogMsg(L"RegisterPowerSettingNotification(GUID_CONSOLE_DISPLAY_STATE) failed gle=%lu", GetLastError());
    }

    HPOWERNOTIFY monitorPowerNotify = RegisterPowerSettingNotification(
        g_serviceStatusHandle,
        &GUID_MONITOR_POWER_ON,
        DEVICE_NOTIFY_SERVICE_HANDLE
    );
    if (!monitorPowerNotify) {
        LogMsg(L"RegisterPowerSettingNotification(GUID_MONITOR_POWER_ON) failed gle=%lu", GetLastError());
    }

    HPOWERNOTIFY lidPowerNotify = RegisterPowerSettingNotification(
        g_serviceStatusHandle,
        &GUID_LIDSWITCH_STATE_CHANGE,
        DEVICE_NOTIFY_SERVICE_HANDLE
    );
    if (!lidPowerNotify) {
        LogMsg(L"RegisterPowerSettingNotification(GUID_LIDSWITCH_STATE_CHANGE) failed gle=%lu", GetLastError());
    }

    HPOWERNOTIFY lowPowerNotify = RegisterPowerSettingNotification(
        g_serviceStatusHandle,
        &kGuidLowPowerEpoch,
        DEVICE_NOTIFY_SERVICE_HANDLE
    );
    if (!lowPowerNotify) {
        LogMsg(L"RegisterPowerSettingNotification(GUID_LOW_POWER_EPOCH) failed gle=%lu", GetLastError());
    }

    HPOWERNOTIFY suspendResumeNotify = RegisterSuspendResumeNotification(
        g_serviceStatusHandle,
        DEVICE_NOTIFY_SERVICE_HANDLE
    );
    if (!suspendResumeNotify) {
        LogMsg(L"RegisterSuspendResumeNotification failed gle=%lu", GetLastError());
    }

    LogMsg(L"WatchKeyService started (Session 0 LocalSystem, multi-device, grantPageLocked=%d)", g_grantPageLocked ? 1 : 0);
    RunServiceCore();

    if (suspendResumeNotify) {
        UnregisterSuspendResumeNotification(suspendResumeNotify);
        suspendResumeNotify = nullptr;
    }
    if (lowPowerNotify) {
        UnregisterPowerSettingNotification(lowPowerNotify);
        lowPowerNotify = nullptr;
    }
    if (lidPowerNotify) {
        UnregisterPowerSettingNotification(lidPowerNotify);
        lidPowerNotify = nullptr;
    }
    if (monitorPowerNotify) {
        UnregisterPowerSettingNotification(monitorPowerNotify);
        monitorPowerNotify = nullptr;
    }
    if (displayPowerNotify) {
        UnregisterPowerSettingNotification(displayPowerNotify);
        displayPowerNotify = nullptr;
    }
    CloseHandle(g_stopEvent);
    g_stopEvent = nullptr;
    if (g_ctrlEvent) {
        CloseHandle(g_ctrlEvent);
        g_ctrlEvent = nullptr;
    }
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
        else if (a == L"--registry" && i + 1 < argc) g_registryPath = argv[++i];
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
