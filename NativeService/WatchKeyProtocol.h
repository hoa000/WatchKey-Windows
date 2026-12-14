#pragma once

#include <cstdint>
#include <guiddef.h>
#include <windows.h>

// Official CLSID for WatchKey Credential Provider V2
// {9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}
static const GUID CLSID_WatchKeyZeroProvider =
{
    0x9c7b4e21, 0x6a38, 0x4f1d,
    { 0x9b, 0x2a, 0x7e, 0x5c, 0x8d, 0x1f, 0x4a, 0x01 }
};

#define WATCHKEY_PROVIDER_CLSID_STRING  L"{9C7B4E21-6A38-4F1D-9B2A-7E5C8D1F4A01}"
#define WATCHKEY_PROVIDER_FRIENDLY_NAME L"WatchKey Bluetooth Credential Provider"

// Shared IPC protocol with WatchKey Credential Provider (compatible with Stage 2/3 DLL)
// - \\.\pipe\WatchKeyCpAuth : SDDL "D:(A;;GA;;;SY)" (SYSTEM only; server verifies LogonUI.exe)

#define WATCHKEY_CP_PIPE_NAME    L"\\\\.\\pipe\\WatchKeyCpAuth"
#define WATCHKEY_CP_PIPE_SDDL    L"D:(A;;GA;;;SY)"
#define WATCHKEY_GRANT_EVENT_NAME L"Global\\WatchKeyGrantReady"

#define WATCHKEY_SERVICE_NAME      L"WatchKeyService"
#define WATCHKEY_DATA_DIR          L"C:\\ProgramData\\WatchKey"
#define WATCHKEY_DEVICES_DIR       L"C:\\ProgramData\\WatchKey\\devices"
#define WATCHKEY_DEVICES_JSON_PATH L"C:\\ProgramData\\WatchKey\\devices.json"
#define WATCHKEY_CONFIG_PATH       L"C:\\ProgramData\\WatchKey\\config.ini"
#define WATCHKEY_VAULT_PATH        L"C:\\ProgramData\\WatchKey\\vault.bin"
#define WATCHKEY_ID_PUB_PATH       L"C:\\ProgramData\\WatchKey\\watchkey_public_key.der"
#define WATCHKEY_VAULT_PUB_PATH    L"C:\\ProgramData\\WatchKey\\watchkey_vault_pubkey.der"
#define WATCHKEY_PC_KEY_PATH       L"C:\\ProgramData\\WatchKey\\pc_identity_key.bin"
#define WATCHKEY_SERVICE_LOG       L"C:\\ProgramData\\WatchKey\\watchkey-service.log"
#define WATCHKEY_STATUS_PATH       L"C:\\ProgramData\\WatchKey\\status.json"
#define WATCHKEY_USER_INPUT_PATH   L"C:\\ProgramData\\WatchKey\\user-input.json"
#define WATCHKEY_EMERGENCY_FLAG_PATH L"C:\\ProgramData\\WatchKey\\emergency-disabled.flag"
#define WATCHKEY_CP_CRASH_GUARD_PATH L"C:\\ProgramData\\WatchKey\\cp-crash-guard.dat"

// Restrict ProgramData\WatchKey to SYSTEM + Administrators only
#define WATCHKEY_DIR_SDDL        L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"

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
    uint32_t autoSubmit;
    uint64_t grantId;
    uint8_t  echoNonce[16];
    wchar_t  userSid[128];
    wchar_t  domain[128];
    wchar_t  username[128];
    wchar_t  password[128];
};

// Plaintext credential payload encrypted inside vault.bin by AES-256-GCM(DEK)
struct WatchKeyCredentialPayload
{
    uint32_t version;        // = 1
    wchar_t  userSid[128];
    wchar_t  domain[128];
    wchar_t  username[128];
    wchar_t  password[128];
};
#pragma pack(pop)

// BLE advertisement service UUID: 7d2a0001-8f3b-4c91-a2d0-123456789abc
constexpr GUID kWatchKeyBleServiceGuid{
    0x7d2a0001, 0x8f3b, 0x4c91, {0xa2, 0xd0, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc}
};

// Classic Bluetooth RFCOMM service UUID: 7d2a0021-8f3b-4c91-a2d0-123456789abc
constexpr GUID kWatchKeyRfcommServiceGuid{
    0x7d2a0021, 0x8f3b, 0x4c91, {0xa2, 0xd0, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc}
};

constexpr uint8_t kWatchKeyOpAuth             = 0x00;
constexpr uint8_t kWatchKeyOpUnwrap           = 0x01;
constexpr uint8_t kWatchKeyOpVaultPub         = 0x02;
constexpr uint8_t kWatchKeyOpIdentityPub      = 0x03;
constexpr uint8_t kWatchKeyOpEmergencyDisable = 0x04;

constexpr uint8_t kWatchKeyUnwrapFlagUserConfirmed      = 0x01;
constexpr uint8_t kWatchKeyUnwrapFlagBiometricConfirmed = 0x02;

// BLE 30-byte single-packet Manufacturer Specific Data identification
// [CompanyId(2B LE): 0x7D2A][ver(1B): 0x01][flags(1B)][short_id(6B)]
constexpr uint16_t kWatchKeyBleCompanyId     = 0x7D2A;
constexpr uint8_t  kWatchKeyBleMfgVersion    = 0x01;
constexpr uint8_t  kWatchKeyBleFlagTypeMask  = 0x03; // 0=watch, 1=phone, 2=ios
constexpr uint8_t  kWatchKeyBleFlagOnDemand         = 0x04;
constexpr uint8_t  kWatchKeyBleFlagCharging         = 0x08;
constexpr uint8_t  kWatchKeyBleFlagEmergencyDisable = 0x10;
