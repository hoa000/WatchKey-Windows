#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32
#include <windows.h>
#include <sddl.h>
#include <unknwn.h>
#include <credentialprovider.h>
#include <ntsecapi.h>
#include <sspi.h>
#include <shlwapi.h>
#include <bcrypt.h>
#include <new>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>

#include "WatchKeyProtocol.h"

// WatchKey Credential Provider V2
// - Queries \\.\pipe\WatchKeyCpAuth (SYSTEM-only pipe) using SECURITY_IDENTIFICATION.
// - Enumerates 0 credentials when no valid grant exists; enumerates 1 credential tile
//   when a valid grant matches a user in SetUserArray.
// - Consumes the one-time grant on submit, packs KERB_INTERACTIVE_UNLOCK_LOGON /
//   KERB_INTERACTIVE_LOGON for Negotiate, and wipes all local plaintext buffers via SecureZeroMemory.

namespace
{
    volatile LONG g_dllRefCount = 0;

    void DllAddRef()  { InterlockedIncrement(&g_dllRefCount); }
    void DllRelease() { InterlockedDecrement(&g_dllRefCount); }

    void EnsureSecureWatchKeyDir()
    {
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(WATCHKEY_DIR_SDDL, SDDL_REVISION_1, &sd, nullptr))
        {
            SECURITY_ATTRIBUTES sa = {};
            sa.nLength = sizeof(sa);
            sa.lpSecurityDescriptor = sd;
            sa.bInheritHandle = FALSE;
            CreateDirectoryW(WATCHKEY_DATA_DIR, &sa);
            LocalFree(sd);
        }
        else
        {
            CreateDirectoryW(WATCHKEY_DATA_DIR, nullptr);
        }
    }

    void CpDiagLog(const wchar_t* fmt, ...)
    {
        EnsureSecureWatchKeyDir();
        const wchar_t* logPath = L"C:\\ProgramData\\WatchKey\\watchkey-cp.log";
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (GetFileAttributesExW(logPath, GetFileExInfoStandard, &fad))
        {
            ULARGE_INTEGER sz = {};
            sz.LowPart = fad.nFileSizeLow;
            sz.HighPart = fad.nFileSizeHigh;
            if (sz.QuadPart >= 2ULL * 1024ULL * 1024ULL)
            {
                MoveFileExW(logPath, L"C:\\ProgramData\\WatchKey\\watchkey-cp.log.1", MOVEFILE_REPLACE_EXISTING);
            }
        }
        FILE* fp = nullptr;
        if (_wfopen_s(&fp, logPath, L"a+, ccs=UTF-8") != 0 || fp == nullptr)
        {
            return;
        }
        SYSTEMTIME st = {};
        GetLocalTime(&st);
        fwprintf(fp, L"%04u-%02u-%02u %02u:%02u:%02u.%03u [CP pid=%lu] ",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            GetCurrentProcessId());
        va_list args;
        va_start(args, fmt);
        vfwprintf(fp, fmt, args);
        va_end(args);
        fwprintf(fp, L"\n");
        fclose(fp);
    }

    constexpr uint32_t kCrashGuardMagic = 0x574B4347u; // "WKCG"
    constexpr uint32_t kCrashGuardTripThreshold = 2u;

    struct CpCrashGuardState
    {
        uint32_t magic;
        uint32_t pendingCount;
        uint64_t lastTickMs;
    };

    bool IsSafeModeBoot()
    {
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(
                HKEY_LOCAL_MACHINE,
                L"SYSTEM\\CurrentControlSet\\Control\\SafeBoot\\Option",
                0,
                KEY_QUERY_VALUE,
                &hKey) != ERROR_SUCCESS)
        {
            return false;
        }
        DWORD optionVal = 0;
        DWORD cb = sizeof(optionVal);
        DWORD type = 0;
        bool safe = (RegQueryValueExW(hKey, L"OptionValue", nullptr, &type, reinterpret_cast<LPBYTE>(&optionVal), &cb) == ERROR_SUCCESS)
            && (type == REG_DWORD)
            && (optionVal != 0);
        RegCloseKey(hKey);
        return safe;
    }

    bool IsEmergencyDisabled()
    {
        DWORD attrs = GetFileAttributesW(WATCHKEY_EMERGENCY_FLAG_PATH);
        return (attrs != INVALID_FILE_ATTRIBUTES) && ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0);
    }

    bool ReadCrashGuardState(CpCrashGuardState& state)
    {
        state = {};
        HANDLE h = CreateFileW(
            WATCHKEY_CP_CRASH_GUARD_PATH,
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            return false;
        }
        DWORD readBytes = 0;
        BOOL ok = ReadFile(h, &state, sizeof(state), &readBytes, nullptr);
        CloseHandle(h);
        return ok && readBytes == sizeof(state) && state.magic == kCrashGuardMagic;
    }

    void WriteCrashGuardState(uint32_t pendingCount)
    {
        EnsureSecureWatchKeyDir();
        CpCrashGuardState state = {};
        state.magic = kCrashGuardMagic;
        state.pendingCount = pendingCount;
        state.lastTickMs = GetTickCount64();

        HANDLE h = CreateFileW(
            WATCHKEY_CP_CRASH_GUARD_PATH,
            GENERIC_WRITE,
            FILE_SHARE_READ,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            return;
        }
        DWORD written = 0;
        WriteFile(h, &state, sizeof(state), &written, nullptr);
        FlushFileBuffers(h);
        CloseHandle(h);
    }

    bool IsCrashGuardTripped()
    {
        CpCrashGuardState state = {};
        return ReadCrashGuardState(state) && state.pendingCount >= kCrashGuardTripThreshold;
    }

    bool ShouldBypassProvider(const wchar_t** outReason = nullptr)
    {
        if (IsSafeModeBoot())
        {
            if (outReason != nullptr) *outReason = L"safe_mode";
            return true;
        }
        if (IsEmergencyDisabled())
        {
            if (outReason != nullptr) *outReason = L"emergency_disabled";
            return true;
        }
        if (IsCrashGuardTripped())
        {
            if (outReason != nullptr) *outReason = L"crash_guard_tripped";
            return true;
        }
        return false;
    }

    class ScopedCrashGuard
    {
    public:
        ScopedCrashGuard() : m_active(false)
        {
            CpCrashGuardState state = {};
            uint32_t nextPending = 1u;
            if (ReadCrashGuardState(state))
            {
                nextPending = state.pendingCount + 1u;
            }
            WriteCrashGuardState(nextPending);
            m_active = true;
        }

        ~ScopedCrashGuard()
        {
            if (m_active)
            {
                WriteCrashGuardState(0u);
            }
        }

    private:
        bool m_active;
    };

    enum FieldId : DWORD
    {
        FID_TILE_IMAGE = 0,
        FID_LABEL = 1,
        FID_SUBMIT = 2,
        FID_COUNT = 3
    };

    const CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR kFieldDescriptors[FID_COUNT] =
    {
        { FID_TILE_IMAGE, CPFT_TILE_IMAGE,    const_cast<LPWSTR>(L"WatchKey 图标"),        GUID_NULL },
        { FID_LABEL,      CPFT_LARGE_TEXT,    const_cast<LPWSTR>(L"WatchKey 手表解锁"),    GUID_NULL },
        { FID_SUBMIT,     CPFT_SUBMIT_BUTTON, const_cast<LPWSTR>(L"确认解锁"),             GUID_NULL }
    };

    // Renders a crisp 64x64 32-bit BGRA smartwatch icon in memory (no .rc resource needed).
    HBITMAP CreateWatchIconBitmap()
    {
        constexpr int W = 64;
        constexpr int H = 64;

        BITMAPINFO bmi = {};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = W;
        bmi.bmiHeader.biHeight = -H; // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HBITMAP hbmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (hbmp == nullptr || bits == nullptr)
        {
            return nullptr;
        }

        auto* px = static_cast<uint32_t*>(bits);
        ZeroMemory(px, W * H * sizeof(uint32_t));

        auto setPx = [&](int x, int y, uint32_t bgra)
        {
            if (x >= 0 && x < W && y >= 0 && y < H)
            {
                px[y * W + x] = bgra;
            }
        };

        auto fillRect = [&](int x0, int y0, int x1, int y1, uint32_t bgra)
        {
            for (int y = y0; y <= y1; y++)
            {
                for (int x = x0; x <= x1; x++)
                {
                    setPx(x, y, bgra);
                }
            }
        };

        const uint32_t white = 0xFFFFFFFFU;
        const uint32_t accent = 0xFF4CC2FFU; // Win11 light-blue accent (BGRA)

        // Top & bottom watch straps
        fillRect(23, 6, 40, 14, white);
        fillRect(23, 49, 40, 57, white);

        // Side crown button
        fillRect(50, 27, 54, 36, white);

        // Circular watch bezel (center 31.5, 31.5; outer r=19, inner r=15)
        for (int y = 12; y <= 51; y++)
        {
            for (int x = 12; x <= 51; x++)
            {
                int dx = x - 31;
                int dy = y - 31;
                int r2 = dx * dx + dy * dy;
                if (r2 <= 19 * 19 && r2 >= 15 * 15)
                {
                    setPx(x, y, white);
                }
            }
        }

        // Watch hands / checkmark-style key indicator inside dial
        fillRect(30, 21, 32, 32, accent);
        fillRect(31, 31, 41, 33, accent);

        return hbmp;
    }

    bool WaitOverlappedWithTimeout(
        HANDLE pipe,
        OVERLAPPED& ov,
        HANDLE stopEvent,
        uint64_t deadlineTickMs,
        DWORD& outBytes)
    {
        outBytes = 0;
        uint64_t now = GetTickCount64();
        DWORD waitMs = (now < deadlineTickMs) ? static_cast<DWORD>(deadlineTickMs - now) : 0u;
        DWORD waitRes = WAIT_TIMEOUT;
        if (stopEvent != nullptr)
        {
            HANDLE waits[2] = { stopEvent, ov.hEvent };
            waitRes = WaitForMultipleObjects(2, waits, FALSE, waitMs);
            if (waitRes != WAIT_OBJECT_0 + 1)
            {
                CancelIoEx(pipe, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                return false;
            }
        }
        else
        {
            waitRes = WaitForSingleObject(ov.hEvent, waitMs);
            if (waitRes != WAIT_OBJECT_0)
            {
                CancelIoEx(pipe, &ov);
                DWORD dummy = 0;
                GetOverlappedResult(pipe, &ov, &dummy, TRUE);
                return false;
            }
        }
        return GetOverlappedResult(pipe, &ov, &outBytes, FALSE) != FALSE;
    }

    bool WriteExactOverlappedTimeout(
        HANDLE pipe,
        const void* buf,
        DWORD len,
        HANDLE stopEvent,
        uint64_t deadlineTickMs)
    {
        HANDLE hEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (hEv == nullptr) return false;
        const BYTE* p = static_cast<const BYTE*>(buf);
        DWORD total = 0;
        bool ok = true;
        while (total < len)
        {
            ResetEvent(hEv);
            OVERLAPPED ov = {};
            ov.hEvent = hEv;
            DWORD n = 0;
            if (!WriteFile(pipe, p + total, len - total, &n, &ov))
            {
                if (GetLastError() != ERROR_IO_PENDING ||
                    !WaitOverlappedWithTimeout(pipe, ov, stopEvent, deadlineTickMs, n))
                {
                    ok = false;
                    break;
                }
            }
            if (n == 0)
            {
                ok = false;
                break;
            }
            total += n;
        }
        CloseHandle(hEv);
        return ok;
    }

    bool ReadExactOverlappedTimeout(
        HANDLE pipe,
        void* buf,
        DWORD len,
        HANDLE stopEvent,
        uint64_t deadlineTickMs)
    {
        HANDLE hEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (hEv == nullptr) return false;
        BYTE* p = static_cast<BYTE*>(buf);
        DWORD total = 0;
        bool ok = true;
        while (total < len)
        {
            ResetEvent(hEv);
            OVERLAPPED ov = {};
            ov.hEvent = hEv;
            DWORD n = 0;
            if (!ReadFile(pipe, p + total, len - total, &n, &ov))
            {
                if (GetLastError() != ERROR_IO_PENDING ||
                    !WaitOverlappedWithTimeout(pipe, ov, stopEvent, deadlineTickMs, n))
                {
                    ok = false;
                    break;
                }
            }
            if (n == 0)
            {
                ok = false;
                break;
            }
            total += n;
        }
        CloseHandle(hEv);
        return ok;
    }

    bool QueryAuthPipe(
        uint32_t command,
        WatchKeyCpResponse& outResp,
        DWORD timeoutMs = 500,
        HANDLE stopEvent = nullptr)
    {
        ZeroMemory(&outResp, sizeof(outResp));

        DWORD sessionId = 0;
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &sessionId))
        {
            return false;
        }

        const uint64_t deadlineTickMs = GetTickCount64() + timeoutMs;
        HANDLE pipe = INVALID_HANDLE_VALUE;
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            if (stopEvent != nullptr && WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT)
            {
                return false;
            }
            pipe = CreateFileW(
                WATCHKEY_CP_PIPE_NAME,
                GENERIC_READ | GENERIC_WRITE,
                0,
                nullptr,
                OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                nullptr);
            if (pipe != INVALID_HANDLE_VALUE)
            {
                break;
            }
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_BUSY && attempt == 0)
            {
                uint64_t now = GetTickCount64();
                DWORD remain = (now < deadlineTickMs) ? static_cast<DWORD>(deadlineTickMs - now) : 0u;
                if (remain > 0)
                {
                    WaitNamedPipeW(WATCHKEY_CP_PIPE_NAME, remain > 200u ? 200u : remain);
                    continue;
                }
            }
            CpDiagLog(L"CreateFileW(%ls) failed err=%lu session=%lu",
                WATCHKEY_CP_PIPE_NAME, err, sessionId);
            return false;
        }
        if (pipe == INVALID_HANDLE_VALUE)
        {
            return false;
        }

        WatchKeyCpRequest req = {};
        req.version = WATCHKEY_STAGE2_VERSION;
        req.command = command;
        req.sessionId = sessionId;
        BCryptGenRandom(nullptr, req.nonce, sizeof(req.nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG);

        bool ok = WriteExactOverlappedTimeout(pipe, &req, sizeof(req), stopEvent, deadlineTickMs) &&
                  ReadExactOverlappedTimeout(pipe, &outResp, sizeof(outResp), stopEvent, deadlineTickMs);

        CloseHandle(pipe);

        if (!ok ||
            outResp.version != WATCHKEY_STAGE2_VERSION ||
            memcmp(outResp.echoNonce, req.nonce, sizeof(req.nonce)) != 0)
        {
            if (!ok)
            {
                CpDiagLog(L"QueryAuthPipe cmd=%lu timed out or failed (timeout=%lums, session=%lu)",
                    static_cast<unsigned long>(command), static_cast<unsigned long>(timeoutMs), sessionId);
            }
            SecureZeroMemory(&outResp, sizeof(outResp));
            return false;
        }

        return true;
    }

    HRESULT LookupNegotiatePackage(ULONG* outAuthPackage)
    {
        HANDLE hLsa = nullptr;
        NTSTATUS st = LsaConnectUntrusted(&hLsa);
        if (st != 0 || hLsa == nullptr)
        {
            return E_FAIL;
        }

        static const char kNegotiatePackage[] = "Negotiate";
        LSA_STRING pkgName = {};
        pkgName.Buffer = const_cast<PCHAR>(kNegotiatePackage);
        pkgName.Length = static_cast<USHORT>(strlen(kNegotiatePackage));
        pkgName.MaximumLength = pkgName.Length;

        ULONG pkgId = 0;
        st = LsaLookupAuthenticationPackage(hLsa, &pkgName, &pkgId);
        LsaDeregisterLogonProcess(hLsa);

        if (st != 0)
        {
            return E_FAIL;
        }

        *outAuthPackage = pkgId;
        return S_OK;
    }

    HRESULT PackInteractiveOrUnlockLogon(
        CREDENTIAL_PROVIDER_USAGE_SCENARIO usageScenario,
        const wchar_t* domain,
        const wchar_t* username,
        const wchar_t* password,
        BYTE** outBuf,
        DWORD* outSize)
    {
        *outBuf = nullptr;
        *outSize = 0;

        const bool isUnlock = (usageScenario == CPUS_UNLOCK_WORKSTATION);
        const size_t headerSize = isUnlock
            ? sizeof(KERB_INTERACTIVE_UNLOCK_LOGON)
            : sizeof(KERB_INTERACTIVE_LOGON);

        const USHORT domBytes = static_cast<USHORT>(wcslen(domain) * sizeof(wchar_t));
        const USHORT userBytes = static_cast<USHORT>(wcslen(username) * sizeof(wchar_t));
        const USHORT passBytes = static_cast<USHORT>(wcslen(password) * sizeof(wchar_t));

        const DWORD totalSize =
            static_cast<DWORD>(headerSize) + domBytes + userBytes + passBytes;

        BYTE* buf = static_cast<BYTE*>(CoTaskMemAlloc(totalSize));
        if (buf == nullptr)
        {
            return E_OUTOFMEMORY;
        }
        ZeroMemory(buf, totalSize);

        // KERB_INTERACTIVE_UNLOCK_LOGON begins with KERB_INTERACTIVE_LOGON Logon at offset 0.
        auto* logon = reinterpret_cast<KERB_INTERACTIVE_LOGON*>(buf);
        logon->MessageType = isUnlock ? KerbWorkstationUnlockLogon : KerbInteractiveLogon;

        BYTE* cursor = buf + headerSize;

        logon->LogonDomainName.Length = domBytes;
        logon->LogonDomainName.MaximumLength = domBytes;
        logon->LogonDomainName.Buffer = reinterpret_cast<PWSTR>(cursor);
        if (domBytes > 0)
        {
            memcpy(cursor, domain, domBytes);
            cursor += domBytes;
        }

        logon->UserName.Length = userBytes;
        logon->UserName.MaximumLength = userBytes;
        logon->UserName.Buffer = reinterpret_cast<PWSTR>(cursor);
        if (userBytes > 0)
        {
            memcpy(cursor, username, userBytes);
            cursor += userBytes;
        }

        logon->Password.Length = passBytes;
        logon->Password.MaximumLength = passBytes;
        logon->Password.Buffer = reinterpret_cast<PWSTR>(cursor);
        if (passBytes > 0)
        {
            memcpy(cursor, password, passBytes);
        }

        // Convert pointers to offsets relative to buffer start (required by LSA serialization).
        logon->LogonDomainName.Buffer =
            reinterpret_cast<PWSTR>(reinterpret_cast<BYTE*>(logon->LogonDomainName.Buffer) - buf);
        logon->UserName.Buffer =
            reinterpret_cast<PWSTR>(reinterpret_cast<BYTE*>(logon->UserName.Buffer) - buf);
        logon->Password.Buffer =
            reinterpret_cast<PWSTR>(reinterpret_cast<BYTE*>(logon->Password.Buffer) - buf);

        *outBuf = buf;
        *outSize = totalSize;
        return S_OK;
    }

    class WatchKeyCredential final : public ICredentialProviderCredential2
    {
    public:
        WatchKeyCredential(
            CREDENTIAL_PROVIDER_USAGE_SCENARIO usageScenario,
            const wchar_t* userSid,
            const wchar_t* username,
            volatile LONG* submittedFlag)
            : m_refCount(1)
            , m_usageScenario(usageScenario)
            , m_submittedFlag(submittedFlag)
        {
            DllAddRef();
            wcsncpy_s(m_userSid, userSid, _TRUNCATE);
            wcsncpy_s(m_username, username, _TRUNCATE);
        }

        IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }

        IFACEMETHODIMP_(ULONG) Release() override
        {
            LONG c = InterlockedDecrement(&m_refCount);
            if (c == 0) delete this;
            return c;
        }

        IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
        {
            if (ppv == nullptr) return E_POINTER;
            if (IsEqualIID(riid, IID_IUnknown) ||
                IsEqualIID(riid, IID_ICredentialProviderCredential) ||
                IsEqualIID(riid, IID_ICredentialProviderCredential2))
            {
                *ppv = static_cast<ICredentialProviderCredential2*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }

        IFACEMETHODIMP Advise(ICredentialProviderCredentialEvents* /*pcpce*/) override { return S_OK; }
        IFACEMETHODIMP UnAdvise() override { return S_OK; }

        IFACEMETHODIMP SetSelected(BOOL* pbAutoLogon) override
        {
            if (pbAutoLogon != nullptr)
            {
                // Stage 2 strictly requires manual click; no auto-submit.
                *pbAutoLogon = FALSE;
            }
            return S_OK;
        }

        IFACEMETHODIMP SetDeselected() override { return S_OK; }

        IFACEMETHODIMP GetFieldState(
            DWORD dwFieldID,
            CREDENTIAL_PROVIDER_FIELD_STATE* pcpfs,
            CREDENTIAL_PROVIDER_FIELD_INTERACTIVE_STATE* pcpfis) override
        {
            if (pcpfs == nullptr || pcpfis == nullptr) return E_POINTER;
            if (dwFieldID == FID_TILE_IMAGE)
            {
                *pcpfs = CPFS_DISPLAY_IN_BOTH;
                *pcpfis = CPFIS_NONE;
                return S_OK;
            }
            if (dwFieldID == FID_LABEL)
            {
                *pcpfs = CPFS_DISPLAY_IN_BOTH;
                *pcpfis = CPFIS_NONE;
                return S_OK;
            }
            if (dwFieldID == FID_SUBMIT)
            {
                *pcpfs = CPFS_DISPLAY_IN_SELECTED_TILE;
                *pcpfis = CPFIS_FOCUSED;
                return S_OK;
            }
            return E_INVALIDARG;
        }

        IFACEMETHODIMP GetStringValue(DWORD dwFieldID, LPWSTR* ppwsz) override
        {
            if (ppwsz == nullptr) return E_POINTER;
            *ppwsz = nullptr;
            if (dwFieldID == FID_LABEL)
            {
                return SHStrDupW(L"WatchKey 临时授权已就绪（点击确认解锁）", ppwsz);
            }
            if (dwFieldID == FID_SUBMIT)
            {
                return SHStrDupW(L"确认解锁", ppwsz);
            }
            return E_INVALIDARG;
        }

        IFACEMETHODIMP GetBitmapValue(DWORD dwFieldID, HBITMAP* phbmp) override
        {
            if (phbmp == nullptr) return E_POINTER;
            *phbmp = nullptr;
            if (dwFieldID == FID_TILE_IMAGE)
            {
                *phbmp = CreateWatchIconBitmap();
                return (*phbmp != nullptr) ? S_OK : E_OUTOFMEMORY;
            }
            return E_INVALIDARG;
        }

        IFACEMETHODIMP GetCheckboxValue(DWORD /*dwFieldID*/, BOOL* pbChecked, LPWSTR* ppwszLabel) override
        {
            if (pbChecked != nullptr) *pbChecked = FALSE;
            if (ppwszLabel != nullptr) *ppwszLabel = nullptr;
            return E_NOTIMPL;
        }

        IFACEMETHODIMP GetSubmitButtonValue(DWORD dwFieldID, DWORD* pdwAdjacentTo) override
        {
            if (pdwAdjacentTo == nullptr) return E_POINTER;
            if (dwFieldID == FID_SUBMIT)
            {
                *pdwAdjacentTo = FID_LABEL;
                return S_OK;
            }
            return E_INVALIDARG;
        }

        IFACEMETHODIMP GetComboBoxValueCount(DWORD /*dwFieldID*/, DWORD* pcItems, DWORD* pdwSelectedItem) override
        {
            if (pcItems != nullptr) *pcItems = 0;
            if (pdwSelectedItem != nullptr) *pdwSelectedItem = 0;
            return E_NOTIMPL;
        }

        IFACEMETHODIMP GetComboBoxValueAt(DWORD /*dwFieldID*/, DWORD /*dwItem*/, LPWSTR* ppwszItem) override
        {
            if (ppwszItem != nullptr) *ppwszItem = nullptr;
            return E_NOTIMPL;
        }

        IFACEMETHODIMP SetStringValue(DWORD /*dwFieldID*/, LPCWSTR /*psz*/) override { return E_NOTIMPL; }
        IFACEMETHODIMP SetCheckboxValue(DWORD /*dwFieldID*/, BOOL /*bChecked*/) override { return E_NOTIMPL; }
        IFACEMETHODIMP SetComboBoxSelectedValue(DWORD /*dwFieldID*/, DWORD /*dwSelectedItem*/) override { return E_NOTIMPL; }
        IFACEMETHODIMP CommandLinkClicked(DWORD /*dwFieldID*/) override { return E_NOTIMPL; }

        IFACEMETHODIMP GetSerialization(
            CREDENTIAL_PROVIDER_GET_SERIALIZATION_RESPONSE* pcpgsr,
            CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* pcpcs,
            LPWSTR* ppwszOptionalStatusText,
            CREDENTIAL_PROVIDER_STATUS_ICON* pcpsiOptionalStatusIcon) override
        {
            if (pcpgsr == nullptr || pcpcs == nullptr) return E_POINTER;
            *pcpgsr = CPGSR_NO_CREDENTIAL_NOT_FINISHED;
            ZeroMemory(pcpcs, sizeof(*pcpcs));
            if (ppwszOptionalStatusText != nullptr) *ppwszOptionalStatusText = nullptr;
            if (pcpsiOptionalStatusIcon != nullptr) *pcpsiOptionalStatusIcon = CPSI_NONE;

            WatchKeyCpResponse resp = {};
            if (!QueryAuthPipe(WATCHKEY_CP_CMD_CONSUME_GRANT, resp, 1000) ||
                resp.status != WATCHKEY_CP_STATUS_AUTHORIZED ||
                _wcsicmp(resp.userSid, m_userSid) != 0)
            {
                SecureZeroMemory(&resp, sizeof(resp));
                if (ppwszOptionalStatusText != nullptr)
                {
                    SHStrDupW(L"WatchKey 授权已过期或已使用，请使用系统密码/PIN。", ppwszOptionalStatusText);
                }
                if (pcpsiOptionalStatusIcon != nullptr)
                {
                    *pcpsiOptionalStatusIcon = CPSI_WARNING;
                }
                return S_OK;
            }

            ULONG authPkg = 0;
            HRESULT hr = LookupNegotiatePackage(&authPkg);
            if (SUCCEEDED(hr))
            {
                hr = PackInteractiveOrUnlockLogon(
                    m_usageScenario,
                    resp.domain,
                    resp.username,
                    resp.password,
                    &pcpcs->rgbSerialization,
                    &pcpcs->cbSerialization);
            }

            // Immediately wipe plaintext credential received from pipe.
            SecureZeroMemory(&resp, sizeof(resp));
            CpDiagLog(L"GetSerialization cpus=%d hr=0x%08lx pkg=%lu",
                static_cast<int>(m_usageScenario), static_cast<unsigned long>(hr), authPkg);

            if (FAILED(hr))
            {
                return hr;
            }

            if (m_submittedFlag != nullptr)
            {
                InterlockedExchange(m_submittedFlag, 1);
            }
            pcpcs->ulAuthenticationPackage = authPkg;
            pcpcs->clsidCredentialProvider = CLSID_WatchKeyZeroProvider;
            *pcpgsr = CPGSR_RETURN_CREDENTIAL_FINISHED;
            return S_OK;
        }

        IFACEMETHODIMP ReportResult(
            NTSTATUS /*ntsStatus*/,
            NTSTATUS /*ntsSubstatus*/,
            LPWSTR* ppwszOptionalStatusText,
            CREDENTIAL_PROVIDER_STATUS_ICON* pcpsiOptionalStatusIcon) override
        {
            if (ppwszOptionalStatusText != nullptr) *ppwszOptionalStatusText = nullptr;
            if (pcpsiOptionalStatusIcon != nullptr) *pcpsiOptionalStatusIcon = CPSI_NONE;
            return S_OK;
        }

        // ICredentialProviderCredential2
        IFACEMETHODIMP GetUserSid(LPWSTR* ppszSid) override
        {
            if (ppszSid == nullptr) return E_POINTER;
            return SHStrDupW(m_userSid, ppszSid);
        }

    private:
        ~WatchKeyCredential() { DllRelease(); }

        volatile LONG m_refCount;
        CREDENTIAL_PROVIDER_USAGE_SCENARIO m_usageScenario;
        volatile LONG* m_submittedFlag;
        wchar_t m_userSid[128] = {};
        wchar_t m_username[128] = {};
    };

    class WatchKeyProvider final
        : public ICredentialProvider
        , public ICredentialProviderSetUserArray
    {
    public:
        WatchKeyProvider()
            : m_refCount(1)
            , m_usageScenario(CPUS_INVALID)
            , m_userArray(nullptr)
            , m_credential(nullptr)
            , m_events(nullptr)
            , m_adviseContext(0)
            , m_watchStopEvent(nullptr)
            , m_watchThread(nullptr)
            , m_lastSeenGrantId(0)
            , m_autoSubmittedThisCycle(0)
        {
            DllAddRef();
        }

        IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }

        IFACEMETHODIMP_(ULONG) Release() override
        {
            LONG c = InterlockedDecrement(&m_refCount);
            if (c == 0) delete this;
            return c;
        }

        IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
        {
            if (ppv == nullptr) return E_POINTER;
            if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_ICredentialProvider))
            {
                *ppv = static_cast<ICredentialProvider*>(this);
                AddRef();
                return S_OK;
            }
            if (IsEqualIID(riid, IID_ICredentialProviderSetUserArray))
            {
                *ppv = static_cast<ICredentialProviderSetUserArray*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }

        IFACEMETHODIMP SetUsageScenario(
            CREDENTIAL_PROVIDER_USAGE_SCENARIO cpus,
            DWORD dwFlags) override
        {
            const wchar_t* bypassReason = nullptr;
            if (ShouldBypassProvider(&bypassReason))
            {
                CpDiagLog(L"SetUsageScenario bypassed (%ls)", bypassReason);
                return E_NOTIMPL;
            }
            ScopedCrashGuard crashGuard;
            CpDiagLog(L"SetUsageScenario cpus=%d flags=0x%lx", static_cast<int>(cpus), dwFlags);
            // Windows 11 lock screen (Win+L) invokes CPUS_LOGON (1) or CPUS_UNLOCK_WORKSTATION (2).
            if (cpus == CPUS_LOGON || cpus == CPUS_UNLOCK_WORKSTATION)
            {
                m_usageScenario = cpus;
                return S_OK;
            }
            return E_NOTIMPL;
        }

        IFACEMETHODIMP SetSerialization(
            const CREDENTIAL_PROVIDER_CREDENTIAL_SERIALIZATION* /*pcpcs*/) override
        {
            return E_NOTIMPL;
        }

        IFACEMETHODIMP Advise(ICredentialProviderEvents* pcpe, UINT_PTR upAdviseContext) override
        {
            StopGrantWatcher();
            if (m_events != nullptr)
            {
                m_events->Release();
                m_events = nullptr;
            }

            if (pcpe != nullptr)
            {
                m_events = pcpe;
                m_events->AddRef();
                m_adviseContext = upAdviseContext;
                StartGrantWatcher();
            }
            return S_OK;
        }

        IFACEMETHODIMP UnAdvise() override
        {
            StopGrantWatcher();
            if (m_events != nullptr)
            {
                m_events->Release();
                m_events = nullptr;
            }
            m_adviseContext = 0;
            return S_OK;
        }

        IFACEMETHODIMP GetFieldDescriptorCount(DWORD* pdwCount) override
        {
            if (pdwCount == nullptr) return E_POINTER;
            *pdwCount = FID_COUNT;
            return S_OK;
        }

        IFACEMETHODIMP GetFieldDescriptorAt(
            DWORD dwIndex,
            CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR** ppcpfd) override
        {
            if (ppcpfd == nullptr) return E_POINTER;
            *ppcpfd = nullptr;
            if (dwIndex >= FID_COUNT) return E_INVALIDARG;

            auto* desc = static_cast<CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR*>(
                CoTaskMemAlloc(sizeof(CREDENTIAL_PROVIDER_FIELD_DESCRIPTOR)));
            if (desc == nullptr) return E_OUTOFMEMORY;

            *desc = kFieldDescriptors[dwIndex];
            HRESULT hr = SHStrDupW(kFieldDescriptors[dwIndex].pszLabel, &desc->pszLabel);
            if (FAILED(hr))
            {
                CoTaskMemFree(desc);
                return hr;
            }

            *ppcpfd = desc;
            return S_OK;
        }

        IFACEMETHODIMP GetCredentialCount(
            DWORD* pdwCount,
            DWORD* pdwDefault,
            BOOL* pbAutoLogonWithDefault) override
        {
            if (pdwCount == nullptr || pdwDefault == nullptr || pbAutoLogonWithDefault == nullptr)
            {
                return E_POINTER;
            }

            ClearCredential();
            *pdwCount = 0;
            *pdwDefault = CREDENTIAL_PROVIDER_NO_DEFAULT;
            *pbAutoLogonWithDefault = FALSE;

            const wchar_t* bypassReason = nullptr;
            if (ShouldBypassProvider(&bypassReason))
            {
                CpDiagLog(L"GetCredentialCount bypassed (%ls) -> 0", bypassReason);
                return S_OK;
            }
            ScopedCrashGuard crashGuard;

            WatchKeyCpResponse resp = {};
            if (!QueryAuthPipe(WATCHKEY_CP_CMD_QUERY_STATUS, resp) ||
                resp.status != WATCHKEY_CP_STATUS_AUTHORIZED ||
                resp.userSid[0] == L'\0')
            {
                CpDiagLog(L"GetCredentialCount -> 0 (status=%u, sidEmpty=%d)",
                    resp.status, resp.userSid[0] == L'\0' ? 1 : 0);
                SecureZeroMemory(&resp, sizeof(resp));
                return S_OK;
            }

            if (!IsSidInUserArray(resp.userSid))
            {
                CpDiagLog(L"GetCredentialCount -> 0 (SID %ls not in userArray)", resp.userSid);
                SecureZeroMemory(&resp, sizeof(resp));
                return S_OK;
            }

            m_lastSeenGrantId = resp.grantId;
            const bool alreadySubmitted = (InterlockedCompareExchange(&m_autoSubmittedThisCycle, 0, 0) != 0);
            const bool allowAuto = (resp.autoSubmit != 0) && !alreadySubmitted;

            m_credential = new (std::nothrow) WatchKeyCredential(
                m_usageScenario, resp.userSid, resp.username, &m_autoSubmittedThisCycle);
            CpDiagLog(L"GetCredentialCount -> 1 (user=%ls grantId=%llu allowAuto=%d)",
                resp.username, static_cast<unsigned long long>(resp.grantId), allowAuto ? 1 : 0);
            SecureZeroMemory(&resp, sizeof(resp));

            if (m_credential != nullptr)
            {
                *pdwCount = 1;
                if (allowAuto)
                {
                    *pdwDefault = 0;
                    *pbAutoLogonWithDefault = TRUE;
                }
                else
                {
                    *pdwDefault = CREDENTIAL_PROVIDER_NO_DEFAULT;
                    *pbAutoLogonWithDefault = FALSE;
                }
            }
            return S_OK;
        }

        IFACEMETHODIMP GetCredentialAt(
            DWORD dwIndex,
            ICredentialProviderCredential** ppcpc) override
        {
            if (ppcpc == nullptr) return E_POINTER;
            *ppcpc = nullptr;
            if (dwIndex != 0 || m_credential == nullptr) return E_INVALIDARG;

            return m_credential->QueryInterface(IID_PPV_ARGS(ppcpc));
        }

        // ICredentialProviderSetUserArray
        IFACEMETHODIMP SetUserArray(ICredentialProviderUserArray* users) override
        {
            if (m_userArray != nullptr)
            {
                m_userArray->Release();
                m_userArray = nullptr;
            }
            if (users != nullptr)
            {
                m_userArray = users;
                m_userArray->AddRef();
            }
            return S_OK;
        }

    private:
        ~WatchKeyProvider()
        {
            StopGrantWatcher();
            if (m_events != nullptr)
            {
                m_events->Release();
                m_events = nullptr;
            }
            ClearCredential();
            if (m_userArray != nullptr)
            {
                m_userArray->Release();
                m_userArray = nullptr;
            }
            DllRelease();
        }

        static DWORD WINAPI GrantWatcherProc(LPVOID param)
        {
            auto* self = static_cast<WatchKeyProvider*>(param);
            HANDLE hGrantEvent = OpenEventW(SYNCHRONIZE, FALSE, WATCHKEY_GRANT_EVENT_NAME);
            bool hasPendingPoll = true;

            for (;;)
            {
                if (!hasPendingPoll)
                {
                    if (hGrantEvent == nullptr)
                    {
                        hGrantEvent = OpenEventW(SYNCHRONIZE, FALSE, WATCHKEY_GRANT_EVENT_NAME);
                    }
                    if (hGrantEvent != nullptr)
                    {
                        HANDLE waits[2] = { self->m_watchStopEvent, hGrantEvent };
                        DWORD w = WaitForMultipleObjects(2, waits, FALSE, 500);
                        if (w == WAIT_OBJECT_0)
                        {
                            break;
                        }
                    }
                    else
                    {
                        if (WaitForSingleObject(self->m_watchStopEvent, 500) != WAIT_TIMEOUT)
                        {
                            break;
                        }
                    }
                }
                hasPendingPoll = false;

                if (WaitForSingleObject(self->m_watchStopEvent, 0) != WAIT_TIMEOUT)
                {
                    break;
                }

                if (ShouldBypassProvider())
                {
                    CpDiagLog(L"GrantWatcher stopping due to failsafe bypass");
                    break;
                }

                WatchKeyCpResponse resp = {};
                if (QueryAuthPipe(WATCHKEY_CP_CMD_QUERY_STATUS, resp, 500, self->m_watchStopEvent) &&
                    resp.status == WATCHKEY_CP_STATUS_AUTHORIZED &&
                    resp.grantId != 0 &&
                    resp.grantId != self->m_lastSeenGrantId)
                {
                    self->m_lastSeenGrantId = resp.grantId;
                    SecureZeroMemory(&resp, sizeof(resp));
                    CpDiagLog(L"GrantWatcher detected new grantId=%llu -> CredentialsChanged",
                        static_cast<unsigned long long>(self->m_lastSeenGrantId));
                    if (self->m_events != nullptr)
                    {
                        self->m_events->CredentialsChanged(self->m_adviseContext);
                    }
                    // Brief sleep to avoid busy-looping while the manual-reset event remains signaled
                    // until LogonUI consumes the grant.
                    if (WaitForSingleObject(self->m_watchStopEvent, 200) != WAIT_TIMEOUT)
                    {
                        break;
                    }
                }
                else
                {
                    SecureZeroMemory(&resp, sizeof(resp));
                    if (hGrantEvent != nullptr && WaitForSingleObject(hGrantEvent, 0) == WAIT_OBJECT_0)
                    {
                        // Event signaled for another session or already seen grant; avoid spinning.
                        if (WaitForSingleObject(self->m_watchStopEvent, 200) != WAIT_TIMEOUT)
                        {
                            break;
                        }
                    }
                }
            }

            if (hGrantEvent != nullptr)
            {
                CloseHandle(hGrantEvent);
            }
            return 0;
        }

        void StartGrantWatcher()
        {
            if (m_watchThread != nullptr) return;
            m_watchStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (m_watchStopEvent != nullptr)
            {
                m_watchThread = CreateThread(nullptr, 0, GrantWatcherProc, this, 0, nullptr);
            }
        }

        void StopGrantWatcher()
        {
            if (m_watchStopEvent != nullptr)
            {
                SetEvent(m_watchStopEvent);
            }
            if (m_watchThread != nullptr)
            {
                WaitForSingleObject(m_watchThread, 2000);
                CloseHandle(m_watchThread);
                m_watchThread = nullptr;
            }
            if (m_watchStopEvent != nullptr)
            {
                CloseHandle(m_watchStopEvent);
                m_watchStopEvent = nullptr;
            }
        }

        void ClearCredential()
        {
            if (m_credential != nullptr)
            {
                m_credential->Release();
                m_credential = nullptr;
            }
        }

        bool IsSidInUserArray(const wchar_t* targetSid)
        {
            if (m_userArray == nullptr)
            {
                return false;
            }
            DWORD count = 0;
            if (FAILED(m_userArray->GetCount(&count)))
            {
                return false;
            }
            for (DWORD i = 0; i < count; i++)
            {
                ICredentialProviderUser* user = nullptr;
                if (SUCCEEDED(m_userArray->GetAt(i, &user)) && user != nullptr)
                {
                    LPWSTR sid = nullptr;
                    bool match = false;
                    if (SUCCEEDED(user->GetSid(&sid)) && sid != nullptr)
                    {
                        match = (_wcsicmp(sid, targetSid) == 0);
                        CoTaskMemFree(sid);
                    }
                    user->Release();
                    if (match) return true;
                }
            }
            return false;
        }

        volatile LONG m_refCount;
        CREDENTIAL_PROVIDER_USAGE_SCENARIO m_usageScenario;
        ICredentialProviderUserArray* m_userArray;
        WatchKeyCredential* m_credential;
        ICredentialProviderEvents* m_events;
        UINT_PTR m_adviseContext;
        HANDLE m_watchStopEvent;
        HANDLE m_watchThread;
        uint64_t m_lastSeenGrantId;
        volatile LONG m_autoSubmittedThisCycle;
    };

    class WatchKeyClassFactory final : public IClassFactory
    {
    public:
        WatchKeyClassFactory() : m_refCount(1) { DllAddRef(); }

        IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }

        IFACEMETHODIMP_(ULONG) Release() override
        {
            LONG c = InterlockedDecrement(&m_refCount);
            if (c == 0) delete this;
            return c;
        }

        IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
        {
            if (ppv == nullptr) return E_POINTER;
            if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory))
            {
                *ppv = static_cast<IClassFactory*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }

        IFACEMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override
        {
            if (ppv == nullptr) return E_POINTER;
            *ppv = nullptr;
            if (pUnkOuter != nullptr) return CLASS_E_NOAGGREGATION;

            auto* provider = new (std::nothrow) WatchKeyProvider();
            if (provider == nullptr) return E_OUTOFMEMORY;

            HRESULT hr = provider->QueryInterface(riid, ppv);
            provider->Release();
            return hr;
        }

        IFACEMETHODIMP LockServer(BOOL fLock) override
        {
            if (fLock) DllAddRef(); else DllRelease();
            return S_OK;
        }

    private:
        ~WatchKeyClassFactory() { DllRelease(); }
        volatile LONG m_refCount;
    };
}

BOOL WINAPI DllMain(HINSTANCE hInstance, DWORD dwReason, LPVOID /*lpReserved*/)
{
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hInstance);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow()
{
    return g_dllRefCount == 0 ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv)
{
    if (ppv == nullptr) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(rclsid, CLSID_WatchKeyZeroProvider))
    {
        return CLASS_E_CLASSNOTAVAILABLE;
    }

    const wchar_t* bypassReason = nullptr;
    if (ShouldBypassProvider(&bypassReason))
    {
        CpDiagLog(L"DllGetClassObject bypassed (%ls)", bypassReason);
        return CLASS_E_CLASSNOTAVAILABLE;
    }

    auto* factory = new (std::nothrow) WatchKeyClassFactory();
    if (factory == nullptr) return E_OUTOFMEMORY;

    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}
