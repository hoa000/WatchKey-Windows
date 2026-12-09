#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>

#include "WatchKeyStage2Protocol.h"

namespace
{
    constexpr wchar_t kServiceName[] = L"WatchKeyMockAuth";

    SERVICE_STATUS g_serviceStatus = {};
    SERVICE_STATUS_HANDLE g_serviceStatusHandle = nullptr;
    HANDLE g_stopEvent = nullptr;

    CRITICAL_SECTION g_grantLock;

    struct ActiveGrant
    {
        bool     valid;
        uint32_t sessionId;
        uint32_t autoSubmit;
        uint64_t grantId;
        uint64_t expiresTickMs;
        wchar_t  userSid[128];
        wchar_t  domain[128];
        wchar_t  username[128];
        wchar_t  password[128];
    };

    ActiveGrant g_grant = {};
    uint64_t g_nextGrantId = 1;

    void DiagLog(const wchar_t* fmt, ...)
    {
        CreateDirectoryW(L"C:\\ProgramData\\WatchKey", nullptr);
        FILE* fp = nullptr;
        if (_wfopen_s(&fp, L"C:\\ProgramData\\WatchKey\\stage2-service.log", L"a+, ccs=UTF-8") != 0 || fp == nullptr)
        {
            return;
        }
        SYSTEMTIME st = {};
        GetLocalTime(&st);
        fwprintf(fp, L"%04u-%02u-%02u %02u:%02u:%02u.%03u [SVC] ",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list args;
        va_start(args, fmt);
        vfwprintf(fp, fmt, args);
        va_end(args);
        fwprintf(fp, L"\n");
        fclose(fp);
    }

    void WipeGrantLocked()
    {
        SecureZeroMemory(&g_grant, sizeof(g_grant));
    }

    bool CreateRestrictedSecurityAttributes(
        const wchar_t* sddl,
        SECURITY_ATTRIBUTES& sa,
        PSECURITY_DESCRIPTOR& sd)
    {
        sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl, SDDL_REVISION_1, &sd, nullptr))
        {
            return false;
        }
        sa.nLength = sizeof(SECURITY_ATTRIBUTES);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
        return true;
    }

    bool VerifyPipeClientIsSystemLogonUI(HANDLE pipe)
    {
        ULONG clientPid = 0;
        if (!GetNamedPipeClientProcessId(pipe, &clientPid) || clientPid == 0)
        {
            return false;
        }

        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, clientPid);
        if (hProc == nullptr)
        {
            return false;
        }

        bool isSystem = false;
        bool isLogonUI = false;

        wchar_t imagePath[MAX_PATH] = {};
        DWORD pathLen = MAX_PATH;
        if (QueryFullProcessImageNameW(hProc, 0, imagePath, &pathLen))
        {
            const wchar_t* suffix = L"\\LogonUI.exe";
            size_t suffixLen = wcslen(suffix);
            if (pathLen >= suffixLen &&
                _wcsicmp(imagePath + (pathLen - suffixLen), suffix) == 0)
            {
                isLogonUI = true;
            }
        }

        HANDLE hToken = nullptr;
        if (OpenProcessToken(hProc, TOKEN_QUERY, &hToken))
        {
            BYTE tokenUserBuf[256] = {};
            DWORD retLen = 0;
            if (GetTokenInformation(hToken, TokenUser, tokenUserBuf, sizeof(tokenUserBuf), &retLen))
            {
                TOKEN_USER* tu = reinterpret_cast<TOKEN_USER*>(tokenUserBuf);
                BYTE sysSidBuf[SECURITY_MAX_SID_SIZE] = {};
                DWORD sysSidLen = sizeof(sysSidBuf);
                if (CreateWellKnownSid(WinLocalSystemSid, nullptr, sysSidBuf, &sysSidLen))
                {
                    if (EqualSid(tu->User.Sid, sysSidBuf))
                    {
                        isSystem = true;
                    }
                }
            }
            CloseHandle(hToken);
        }

        CloseHandle(hProc);
        DiagLog(L"VerifyClient pid=%lu isSystem=%d isLogonUI=%d path=%ls",
            clientPid, isSystem ? 1 : 0, isLogonUI ? 1 : 0, imagePath);
        return isSystem && isLogonUI;
    }

    bool ReadExact(HANDLE h, void* buf, DWORD len)
    {
        BYTE* p = static_cast<BYTE*>(buf);
        DWORD total = 0;
        while (total < len)
        {
            DWORD n = 0;
            if (!ReadFile(h, p + total, len - total, &n, nullptr) || n == 0)
            {
                return false;
            }
            total += n;
        }
        return true;
    }

    bool WriteExact(HANDLE h, const void* buf, DWORD len)
    {
        const BYTE* p = static_cast<const BYTE*>(buf);
        DWORD total = 0;
        while (total < len)
        {
            DWORD n = 0;
            if (!WriteFile(h, p + total, len - total, &n, nullptr) || n == 0)
            {
                return false;
            }
            total += n;
        }
        FlushFileBuffers(h);
        return true;
    }

    DWORD WINAPI AdminPipeThread(LPVOID)
    {
        SECURITY_ATTRIBUTES sa = {};
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!CreateRestrictedSecurityAttributes(WATCHKEY_ADMIN_PIPE_SDDL, sa, sd))
        {
            return 1;
        }

        while (WaitForSingleObject(g_stopEvent, 0) == WAIT_TIMEOUT)
        {
            HANDLE pipe = CreateNamedPipeW(
                WATCHKEY_ADMIN_PIPE_NAME,
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                1,
                sizeof(WatchKeyGrantIssueResponse),
                sizeof(WatchKeyGrantIssueRequest),
                5000,
                &sa);

            if (pipe == INVALID_HANDLE_VALUE)
            {
                Sleep(200);
                continue;
            }

            OVERLAPPED ov = {};
            ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            BOOL connected = ConnectNamedPipe(pipe, &ov);
            if (!connected && GetLastError() == ERROR_IO_PENDING)
            {
                HANDLE waits[2] = { g_stopEvent, ov.hEvent };
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0 + 1)
                {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
                }
                else
                {
                    CancelIo(pipe);
                }
            }
            else if (!connected && GetLastError() == ERROR_PIPE_CONNECTED)
            {
                connected = TRUE;
            }
            CloseHandle(ov.hEvent);

            if (connected)
            {
                WatchKeyGrantIssueRequest req = {};
                WatchKeyGrantIssueResponse resp = {};
                resp.version = WATCHKEY_STAGE2_VERSION;

                if (ReadExact(pipe, &req, sizeof(req)) &&
                    req.version == WATCHKEY_STAGE2_VERSION &&
                    req.userSid[0] != L'\0' &&
                    req.username[0] != L'\0')
                {
                    uint32_t ttl = req.ttlSeconds;
                    if (ttl < 5) ttl = 5;
                    if (ttl > 60) ttl = 60;

                    EnterCriticalSection(&g_grantLock);
                    WipeGrantLocked();
                    g_grant.valid = true;
                    g_grant.sessionId = req.sessionId;
                    g_grant.autoSubmit = (req.autoSubmit != 0) ? 1U : 0U;
                    g_grant.grantId = g_nextGrantId++;
                    g_grant.expiresTickMs = GetTickCount64() + static_cast<uint64_t>(ttl) * 1000ULL;
                    wcsncpy_s(g_grant.userSid, req.userSid, _TRUNCATE);
                    wcsncpy_s(g_grant.domain, req.domain, _TRUNCATE);
                    wcsncpy_s(g_grant.username, req.username, _TRUNCATE);
                    wcsncpy_s(g_grant.password, req.password, _TRUNCATE);
                    uint64_t issuedId = g_grant.grantId;
                    LeaveCriticalSection(&g_grantLock);

                    resp.ok = 1;
                    resp.ttlSeconds = ttl;
                    wcsncpy_s(resp.message, L"One-time mock unlock grant issued.", _TRUNCATE);
                    DiagLog(L"Grant issued: id=%llu session=%u ttl=%us auto=%u user=%ls sid=%ls",
                        static_cast<unsigned long long>(issuedId), req.sessionId, ttl,
                        req.autoSubmit ? 1U : 0U, req.username, req.userSid);
                }
                else
                {
                    resp.ok = 0;
                    wcsncpy_s(resp.message, L"Invalid grant request.", _TRUNCATE);
                }

                WriteExact(pipe, &resp, sizeof(resp));
                SecureZeroMemory(&req, sizeof(req));
                DisconnectNamedPipe(pipe);
            }

            CloseHandle(pipe);
        }

        LocalFree(sd);
        return 0;
    }

    DWORD WINAPI CpPipeThread(LPVOID)
    {
        SECURITY_ATTRIBUTES sa = {};
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!CreateRestrictedSecurityAttributes(WATCHKEY_CP_PIPE_SDDL, sa, sd))
        {
            return 1;
        }

        while (WaitForSingleObject(g_stopEvent, 0) == WAIT_TIMEOUT)
        {
            HANDLE pipe = CreateNamedPipeW(
                WATCHKEY_CP_PIPE_NAME,
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                4,
                sizeof(WatchKeyCpResponse),
                sizeof(WatchKeyCpRequest),
                5000,
                &sa);

            if (pipe == INVALID_HANDLE_VALUE)
            {
                Sleep(200);
                continue;
            }

            OVERLAPPED ov = {};
            ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            BOOL connected = ConnectNamedPipe(pipe, &ov);
            if (!connected && GetLastError() == ERROR_IO_PENDING)
            {
                HANDLE waits[2] = { g_stopEvent, ov.hEvent };
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0 + 1)
                {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
                }
                else
                {
                    CancelIo(pipe);
                }
            }
            else if (!connected && GetLastError() == ERROR_PIPE_CONNECTED)
            {
                connected = TRUE;
            }
            CloseHandle(ov.hEvent);

            if (connected)
            {
                WatchKeyCpRequest req = {};
                WatchKeyCpResponse resp = {};
                resp.version = WATCHKEY_STAGE2_VERSION;
                resp.status = WATCHKEY_CP_STATUS_DENIED;

                if (VerifyPipeClientIsSystemLogonUI(pipe) &&
                    ReadExact(pipe, &req, sizeof(req)) &&
                    req.version == WATCHKEY_STAGE2_VERSION)
                {
                    memcpy(resp.echoNonce, req.nonce, sizeof(resp.echoNonce));
                    resp.sessionId = req.sessionId;

                    EnterCriticalSection(&g_grantLock);
                    uint64_t now = GetTickCount64();
                    if (!g_grant.valid)
                    {
                        resp.status = WATCHKEY_CP_STATUS_DENIED;
                    }
                    else if (now > g_grant.expiresTickMs)
                    {
                        WipeGrantLocked();
                        resp.status = WATCHKEY_CP_STATUS_EXPIRED;
                    }
                    else if (g_grant.sessionId != 0 && req.sessionId != g_grant.sessionId)
                    {
                        resp.status = WATCHKEY_CP_STATUS_SESSION_MISMATCH;
                    }
                    else if (req.command == WATCHKEY_CP_CMD_QUERY_STATUS)
                    {
                        resp.status = WATCHKEY_CP_STATUS_AUTHORIZED;
                        resp.autoSubmit = g_grant.autoSubmit;
                        resp.grantId = g_grant.grantId;
                        wcsncpy_s(resp.userSid, g_grant.userSid, _TRUNCATE);
                        wcsncpy_s(resp.username, g_grant.username, _TRUNCATE);
                        // Never return password on QUERY_STATUS.
                    }
                    else if (req.command == WATCHKEY_CP_CMD_CONSUME_GRANT)
                    {
                        resp.status = WATCHKEY_CP_STATUS_AUTHORIZED;
                        resp.autoSubmit = g_grant.autoSubmit;
                        resp.grantId = g_grant.grantId;
                        wcsncpy_s(resp.userSid, g_grant.userSid, _TRUNCATE);
                        wcsncpy_s(resp.domain, g_grant.domain, _TRUNCATE);
                        wcsncpy_s(resp.username, g_grant.username, _TRUNCATE);
                        wcsncpy_s(resp.password, g_grant.password, _TRUNCATE);
                        // Strictly single-use: wipe immediately upon consume.
                        WipeGrantLocked();
                    }
                    else
                    {
                        resp.status = WATCHKEY_CP_STATUS_ERROR;
                    }
                    LeaveCriticalSection(&g_grantLock);
                    DiagLog(L"CP request: cmd=%u reqSession=%u grantSession=%u status=%u",
                        req.command, req.sessionId, g_grant.sessionId, resp.status);
                }

                WriteExact(pipe, &resp, sizeof(resp));
                SecureZeroMemory(&resp, sizeof(resp));
                DisconnectNamedPipe(pipe);
            }

            CloseHandle(pipe);
        }

        LocalFree(sd);
        return 0;
    }

    void WINAPI ServiceCtrlHandler(DWORD ctrlCode)
    {
        if (ctrlCode == SERVICE_CONTROL_STOP || ctrlCode == SERVICE_CONTROL_SHUTDOWN)
        {
            g_serviceStatus.dwCurrentState = SERVICE_STOP_PENDING;
            SetServiceStatus(g_serviceStatusHandle, &g_serviceStatus);
            if (g_stopEvent != nullptr)
            {
                SetEvent(g_stopEvent);
            }
        }
    }

    void RunWorkerLoop()
    {
        InitializeCriticalSection(&g_grantLock);
        g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        HANDLE threads[2] = {};
        threads[0] = CreateThread(nullptr, 0, AdminPipeThread, nullptr, 0, nullptr);
        threads[1] = CreateThread(nullptr, 0, CpPipeThread, nullptr, 0, nullptr);

        WaitForMultipleObjects(2, threads, TRUE, INFINITE);

        for (int i = 0; i < 2; i++)
        {
            if (threads[i] != nullptr)
            {
                CloseHandle(threads[i]);
            }
        }

        EnterCriticalSection(&g_grantLock);
        WipeGrantLocked();
        LeaveCriticalSection(&g_grantLock);

        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
        DeleteCriticalSection(&g_grantLock);
    }

    void WINAPI ServiceMain(DWORD, LPWSTR*)
    {
        g_serviceStatusHandle = RegisterServiceCtrlHandlerW(kServiceName, ServiceCtrlHandler);
        if (g_serviceStatusHandle == nullptr)
        {
            return;
        }

        g_serviceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
        g_serviceStatus.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
        g_serviceStatus.dwCurrentState = SERVICE_RUNNING;
        SetServiceStatus(g_serviceStatusHandle, &g_serviceStatus);

        RunWorkerLoop();

        g_serviceStatus.dwCurrentState = SERVICE_STOPPED;
        SetServiceStatus(g_serviceStatusHandle, &g_serviceStatus);
    }
}

int wmain(int argc, wchar_t* argv[])
{
    if (argc >= 2 && _wcsicmp(argv[1], L"--console") == 0)
    {
        wprintf(L"WatchKeyMockAuth running in console mode...\n");
        RunWorkerLoop();
        return 0;
    }

    SERVICE_TABLE_ENTRYW table[] =
    {
        { const_cast<LPWSTR>(kServiceName), ServiceMain },
        { nullptr, nullptr }
    };

    if (!StartServiceCtrlDispatcherW(table))
    {
        return static_cast<int>(GetLastError());
    }
    return 0;
}
