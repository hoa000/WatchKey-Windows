#pragma once

#include <stdint.h>

// Stage 2 Credential Provider MVP IPC Protocol (VM Isolated Testing Only)
// - \\.\pipe\WatchKeyCpAuth     : SDDL "D:(A;;GA;;;SY)" (SYSTEM only; server verifies LogonUI.exe)
// - \\.\pipe\WatchKeyMockAdmin  : SDDL "D:(A;;GA;;;SY)(A;;GA;;;BA)" (SYSTEM + Administrators)

#define WATCHKEY_CP_PIPE_NAME    L"\\\\.\\pipe\\WatchKeyCpAuth"
#define WATCHKEY_CP_PIPE_SDDL    L"D:(A;;GA;;;SY)"

#define WATCHKEY_ADMIN_PIPE_NAME L"\\\\.\\pipe\\WatchKeyMockAdmin"
#define WATCHKEY_ADMIN_PIPE_SDDL L"D:(A;;GA;;;SY)(A;;GA;;;BA)"

static const uint32_t WATCHKEY_STAGE2_VERSION = 3;

enum WatchKeyCpCommand : uint32_t
{
    WATCHKEY_CP_CMD_QUERY_STATUS = 1,
    WATCHKEY_CP_CMD_CONSUME_GRANT = 2
};

enum WatchKeyCpStatus : uint32_t
{
    WATCHKEY_CP_STATUS_DENIED = 0,
    WATCHKEY_CP_STATUS_AUTHORIZED = 1,
    WATCHKEY_CP_STATUS_EXPIRED = 2,
    WATCHKEY_CP_STATUS_CONSUMED = 3,
    WATCHKEY_CP_STATUS_SESSION_MISMATCH = 4,
    WATCHKEY_CP_STATUS_ERROR = 5
};

#pragma pack(push, 1)
struct WatchKeyGrantIssueRequest
{
    uint32_t version;
    uint32_t sessionId;
    uint32_t ttlSeconds;
    uint32_t autoSubmit;        // 0 = manual click (Stage 2), 1 = one-time auto-submit (Stage 3)
    wchar_t  userSid[128];
    wchar_t  domain[128];
    wchar_t  username[128];
    wchar_t  password[128];
};

struct WatchKeyGrantIssueResponse
{
    uint32_t version;
    uint32_t ok;
    uint32_t ttlSeconds;
    wchar_t  message[128];
};

struct WatchKeyCpRequest
{
    uint32_t version;
    uint32_t command;
    uint32_t sessionId;
    uint8_t  nonce[16];
};

struct WatchKeyCpResponse
{
    uint32_t version;
    uint32_t status;
    uint32_t sessionId;
    uint32_t autoSubmit;        // 1 = allow one-time auto-submit on this lock cycle
    uint64_t grantId;           // Monotonic ID so background watcher detects new grants
    uint8_t  echoNonce[16];
    wchar_t  userSid[128];
    wchar_t  domain[128];
    wchar_t  username[128];
    wchar_t  password[128]; // Populated ONLY on WATCHKEY_CP_CMD_CONSUME_GRANT
};
#pragma pack(pop)
