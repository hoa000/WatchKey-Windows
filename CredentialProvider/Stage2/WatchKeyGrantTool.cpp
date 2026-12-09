#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "WatchKeyStage2Protocol.h"

namespace
{
    bool ReadPasswordNoEcho(wchar_t* buffer, size_t maxChars)
    {
        HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
        DWORD origMode = 0;
        bool isConsole = GetConsoleMode(hIn, &origMode) != 0;
        if (isConsole)
        {
            SetConsoleMode(hIn, origMode & ~ENABLE_ECHO_INPUT);
        }

        bool ok = fgetws(buffer, static_cast<int>(maxChars), stdin) != nullptr;

        if (isConsole)
        {
            SetConsoleMode(hIn, origMode);
            wprintf(L"\n");
        }

        if (!ok)
        {
            return false;
        }

        size_t len = wcslen(buffer);
        while (len > 0 && (buffer[len - 1] == L'\r' || buffer[len - 1] == L'\n'))
        {
            buffer[--len] = L'\0';
        }
        return true;
    }
}

int wmain(int argc, wchar_t* argv[])
{
    if (argc < 2)
    {
        wprintf(L"Usage: WatchKeyGrantTool.exe <username> [ttlSeconds=30] [--auto] [--delay <sec>] [--session <id>]\n");
        return 2;
    }

    const wchar_t* username = argv[1];
    uint32_t ttlSeconds = 30;
    uint32_t autoSubmit = 0;
    uint32_t delaySeconds = 0;
    uint32_t sessionId = static_cast<uint32_t>(WTSGetActiveConsoleSessionId());

    for (int i = 2; i < argc; i++)
    {
        if (_wcsicmp(argv[i], L"--auto") == 0)
        {
            autoSubmit = 1;
        }
        else if (_wcsicmp(argv[i], L"--delay") == 0 && i + 1 < argc)
        {
            delaySeconds = static_cast<uint32_t>(_wtoi(argv[++i]));
        }
        else if (_wcsicmp(argv[i], L"--session") == 0 && i + 1 < argc)
        {
            sessionId = static_cast<uint32_t>(_wtoi(argv[++i]));
        }
        else if (argv[i][0] != L'-')
        {
            ttlSeconds = static_cast<uint32_t>(_wtoi(argv[i]));
        }
    }

    BYTE sidBuf[SECURITY_MAX_SID_SIZE] = {};
    DWORD sidSize = sizeof(sidBuf);
    wchar_t domainBuf[128] = {};
    DWORD domainSize = 128;
    SID_NAME_USE sidUse = SidTypeUnknown;

    if (!LookupAccountNameW(nullptr, username, sidBuf, &sidSize, domainBuf, &domainSize, &sidUse))
    {
        wprintf(L"[ERROR] LookupAccountNameW failed for '%ls' (err=%lu)\n", username, GetLastError());
        return 1;
    }

    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(sidBuf, &sidStr))
    {
        wprintf(L"[ERROR] ConvertSidToStringSidW failed (err=%lu)\n", GetLastError());
        return 1;
    }

    WatchKeyGrantIssueRequest req = {};
    req.version = WATCHKEY_STAGE2_VERSION;
    req.sessionId = sessionId;
    req.ttlSeconds = ttlSeconds;
    req.autoSubmit = autoSubmit;
    wcsncpy_s(req.userSid, sidStr, _TRUNCATE);
    wcsncpy_s(req.domain, domainBuf, _TRUNCATE);
    wcsncpy_s(req.username, username, _TRUNCATE);
    LocalFree(sidStr);

    wprintf(L"Enter test password for %ls\\%ls (hidden, press Enter): ", req.domain, req.username);
    fflush(stdout);
    if (!ReadPasswordNoEcho(req.password, _countof(req.password)))
    {
        SecureZeroMemory(&req, sizeof(req));
        wprintf(L"[ERROR] Failed to read password.\n");
        return 1;
    }

    if (delaySeconds > 0)
    {
        wprintf(L"Waiting %u seconds before issuing grant (press Win+L now to test async lock-screen unlock)...\n",
            delaySeconds);
        fflush(stdout);
        Sleep(delaySeconds * 1000U);
    }

    HANDLE pipe = CreateFileW(
        WATCHKEY_ADMIN_PIPE_NAME,
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
        nullptr);

    if (pipe == INVALID_HANDLE_VALUE)
    {
        DWORD err = GetLastError();
        SecureZeroMemory(&req, sizeof(req));
        wprintf(L"[ERROR] Cannot connect to %ls (err=%lu). Is WatchKeyMockAuth service running?\n",
            WATCHKEY_ADMIN_PIPE_NAME, err);
        return 1;
    }

    DWORD written = 0;
    BOOL writeOk = WriteFile(pipe, &req, sizeof(req), &written, nullptr);
    SecureZeroMemory(&req, sizeof(req));

    WatchKeyGrantIssueResponse resp = {};
    DWORD readBytes = 0;
    BOOL readOk = writeOk && ReadFile(pipe, &resp, sizeof(resp), &readBytes, nullptr);
    CloseHandle(pipe);

    if (!readOk || readBytes != sizeof(resp) || resp.ok == 0)
    {
        wprintf(L"[ERROR] Grant failed: %ls\n", resp.message[0] ? resp.message : L"IPC error");
        return 1;
    }

    wprintf(L"[OK] Issued one-time mock grant (session=%u, ttl=%us, auto=%u).\n",
        sessionId, resp.ttlSeconds, autoSubmit);
    return 0;
}
