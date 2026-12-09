#pragma once

#include <stdint.h>

// Strict-ACL Named Pipe contract between Session 0 WatchKey LocalSystem Service
// and the LogonUI Credential Provider DLL.
//
// Security requirements (enforced in Stage 2+ when pipe client is enabled):
// 1. Pipe name: \\.\pipe\WatchKeyCpAuth
// 2. Pipe server SDDL: "D:(A;;GA;;;SY)"  (ONLY LocalSystem / SYSTEM allowed)
// 3. Pipe creation flags: PIPE_REJECT_REMOTE_CLIENTS | FILE_FLAG_FIRST_PIPE_INSTANCE
// 4. Client (CP in LogonUI) opens with SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION
//    so the pipe server can verify client identity without impersonation abuse.
// 5. Server verifies GetNamedPipeClientProcessId -> token is SYSTEM and image is LogonUI.exe
//    in the target locked interactive session.
// 6. Plaintext credential buffers (if any in Stage 2+) MUST be wiped with SecureZeroMemory
//    immediately after serialization.

#define WATCHKEY_CP_PIPE_NAME L"\\\\.\\pipe\\WatchKeyCpAuth"
#define WATCHKEY_CP_PIPE_SDDL L"D:(A;;GA;;;SY)"

static const uint32_t WATCHKEY_PIPE_PROTOCOL_VERSION = 1;

enum WatchKeyPipeCommand : uint32_t
{
    WATCHKEY_CMD_QUERY_AUTH_STATUS = 1,
    WATCHKEY_CMD_CONSUME_UNLOCK_GRANT = 2
};

enum WatchKeyPipeStatus : uint32_t
{
    WATCHKEY_STATUS_DENIED = 0,
    WATCHKEY_STATUS_AUTHORIZED_MOCK = 1,
    WATCHKEY_STATUS_EXPIRED = 2,
    WATCHKEY_STATUS_ALREADY_CONSUMED = 3,
    WATCHKEY_STATUS_SESSION_MISMATCH = 4,
    WATCHKEY_STATUS_PROTOCOL_ERROR = 5
};

#pragma pack(push, 1)
struct WatchKeyPipeRequest
{
    uint32_t version;           // WATCHKEY_PIPE_PROTOCOL_VERSION
    uint32_t command;           // WatchKeyPipeCommand
    uint32_t sessionId;         // Current interactive WTS session ID
    uint32_t lockCycleId;       // Monotonic lock-screen cycle counter
    uint8_t  requestNonce[16];  // One-time challenge nonce for IPC anti-replay
};

struct WatchKeyPipeResponse
{
    uint32_t version;           // WATCHKEY_PIPE_PROTOCOL_VERSION
    uint32_t status;            // WatchKeyPipeStatus
    uint32_t sessionId;         // Bound WTS session ID
    uint32_t lockCycleId;       // Bound lock-screen cycle counter
    uint64_t expiresUnixMs;     // Short-lived grant expiry (UTC ms)
    uint8_t  echoNonce[16];     // Must match WatchKeyPipeRequest.requestNonce
    uint8_t  watchKeyFpSha256[16]; // First 128 bits of registered watch key fingerprint
    // Stage 1 (Zero-Credential MVP) carries NO credential payload.
    // Stage 2+ will append encrypted/ephemeral credential fields and wipe with SecureZeroMemory.
};
#pragma pack(pop)
