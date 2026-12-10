#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <sddl.h>
#include <winrt/base.h>

#include "WatchKeyVaultOps.h"

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool LookupLocalUserSid(const std::wstring& username, std::wstring& outSid, std::wstring& outDomain) {
    DWORD sidSize = 0;
    DWORD domSize = 0;
    SID_NAME_USE use = SidTypeUnknown;
    LookupAccountNameW(nullptr, username.c_str(), nullptr, &sidSize, nullptr, &domSize, &use);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return false;
    }

    std::vector<BYTE> sidBuf(sidSize);
    std::wstring domBuf(domSize, L'\0');
    if (!LookupAccountNameW(nullptr, username.c_str(), sidBuf.data(), &sidSize, domBuf.data(), &domSize, &use)) {
        return false;
    }

    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(sidBuf.data(), &sidStr)) {
        return false;
    }
    outSid = sidStr;
    LocalFree(sidStr);

    if (!domBuf.empty() && domBuf.back() == L'\0') {
        domBuf.resize(wcslen(domBuf.c_str()));
    }
    outDomain = domBuf;
    return true;
}

std::wstring ReadPasswordNoEcho() {
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    DWORD oldMode = 0;
    bool hasConsole = GetConsoleMode(hIn, &oldMode) != 0;
    if (hasConsole) {
        SetConsoleMode(hIn, oldMode & ~ENABLE_ECHO_INPUT);
    }

    std::wcout << L"Password (not echoed): " << std::flush;
    std::wstring pw;
    std::getline(std::wcin, pw);
    std::wcout << L"\n";

    if (hasConsole) {
        SetConsoleMode(hIn, oldMode);
    }
    return pw;
}

void PrintUsage() {
    std::wcout << L"WatchKeyVaultCli - Native CNG Vault Management Tool\n"
               << L"Commands:\n"
               << L"  enroll      --addr <MAC> --id-pub <path> --out-vault-pub <path>\n"
               << L"  seal        --username <user> [--domain <dom>] [--sid <S-1-...>]\n"
               << L"              --id-pub <path> --vault-pub <path> --vault <path>\n"
               << L"  unwrap-test --addr <MAC> --id-pub <path> --vault <path>\n"
               << L"              [--max-rtt-ms <ms>]\n";
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc < 2) {
        PrintUsage();
        return 2;
    }

    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    std::wstring cmd = argv[1];
    std::wstring btAddrStr;
    std::wstring idPubPath = WATCHKEY_ID_PUB_PATH;
    std::wstring vaultPubPath = WATCHKEY_VAULT_PUB_PATH;
    std::wstring vaultPath = WATCHKEY_VAULT_PATH;
    std::wstring username;
    std::wstring domain;
    std::wstring userSid;
#ifdef WATCHKEY_DEV_CLI
    std::wstring testPassword;
    std::wstring expectPassword;
    bool hasTestPassword = false;
    bool hasExpectPassword = false;
#endif
    int64_t maxRttMs = 2000;

    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        auto nextArg = [&]() -> std::wstring {
            if (i + 1 >= argc) throw std::runtime_error("Missing value for argument");
            return argv[++i];
        };
        if (a == L"--addr") btAddrStr = nextArg();
        else if (a == L"--id-pub") idPubPath = nextArg();
        else if (a == L"--vault-pub" || a == L"--out-vault-pub") vaultPubPath = nextArg();
        else if (a == L"--vault") vaultPath = nextArg();
        else if (a == L"--username") username = nextArg();
        else if (a == L"--domain") domain = nextArg();
        else if (a == L"--sid") userSid = nextArg();
#ifdef WATCHKEY_DEV_CLI
        else if (a == L"--test-password") { testPassword = nextArg(); hasTestPassword = true; }
        else if (a == L"--expect-password") { expectPassword = nextArg(); hasExpectPassword = true; }
#endif
        else if (a == L"--max-rtt-ms") maxRttMs = std::stoll(nextArg());
    }

    try {
        if (cmd == L"enroll") {
            if (btAddrStr.empty()) {
                throw std::runtime_error("--addr is required");
            }
            auto idPub = watchkey::crypto::ReadFileBytes(idPubPath);
            std::string fp = watchkey::crypto::CalculateFingerprint(idPub);
            std::printf("[INFO] Identity fingerprint: %s\n", fp.c_str());

            uint64_t btAddr = watchkey::vault::ParseBtAddr(btAddrStr);
            watchkey::rfcomm::RfcommClient client(btAddr);
            int64_t rttMs = 0;
            auto vaultPub = watchkey::vault::EnrollVaultPubKey(client, idPub, maxRttMs, rttMs);
            watchkey::crypto::WriteFileBytes(vaultPubPath, vaultPub.data(), vaultPub.size());

            std::wcout << L"[OK] Verified & saved watch RSA-2048 vault pubkey to: " << vaultPubPath
                       << L" (" << vaultPub.size() << L" bytes, RTT=" << rttMs << L" ms)\n";
            return 0;
        }

        if (cmd == L"seal") {
            if (username.empty()) {
                throw std::runtime_error("--username is required");
            }
            if (userSid.empty() || domain.empty()) {
                std::wstring resolvedSid, resolvedDom;
                if (!LookupLocalUserSid(username, resolvedSid, resolvedDom)) {
                    throw std::runtime_error("LookupAccountNameW failed; provide --sid and --domain explicitly");
                }
                if (userSid.empty()) userSid = resolvedSid;
                if (domain.empty()) domain = resolvedDom;
            }

#ifdef WATCHKEY_DEV_CLI
            std::wstring pw = hasTestPassword ? testPassword : ReadPasswordNoEcho();
#else
            std::wstring pw = ReadPasswordNoEcho();
#endif

            WatchKeyCredentialPayload cred{};
            cred.version = 1;
            wcsncpy_s(cred.userSid, userSid.c_str(), _TRUNCATE);
            wcsncpy_s(cred.domain, domain.c_str(), _TRUNCATE);
            wcsncpy_s(cred.username, username.c_str(), _TRUNCATE);
            wcsncpy_s(cred.password, pw.c_str(), _TRUNCATE);

            if (!pw.empty()) SecureZeroMemory(pw.data(), pw.size() * sizeof(wchar_t));
#ifdef WATCHKEY_DEV_CLI
            if (!testPassword.empty()) SecureZeroMemory(testPassword.data(), testPassword.size() * sizeof(wchar_t));
#endif

            auto idPub = watchkey::crypto::ReadFileBytes(idPubPath);
            auto vaultPub = watchkey::crypto::ReadFileBytes(vaultPubPath);

            watchkey::vault::SealCredentialToVault(cred, idPub, vaultPub, vaultPath);
            SecureZeroMemory(&cred, sizeof(cred));

            std::wcout << L"[OK] Sealed credential for " << domain << L"\\" << username
                       << L" (SID=" << userSid << L") into: " << vaultPath << L"\n";
            return 0;
        }

        if (cmd == L"unwrap-test") {
            if (btAddrStr.empty()) {
                throw std::runtime_error("--addr is required");
            }
            auto idPub = watchkey::crypto::ReadFileBytes(idPubPath);
            uint64_t btAddr = watchkey::vault::ParseBtAddr(btAddrStr);
            watchkey::rfcomm::RfcommClient client(btAddr);

            watchkey::vault::UnwrapResult res;
            watchkey::vault::UnwrapCredentialWithWatch(client, idPub, vaultPath, maxRttMs, res);

#ifdef WATCHKEY_DEV_CLI
            bool matched = !hasExpectPassword || (expectPassword == res.cred.password);
#else
            bool matched = true;
#endif
            size_t pwLen = wcslen(res.cred.password);

            std::wcout << L"[OK] Unwrap succeeded! user=" << res.cred.domain << L"\\" << res.cred.username
                       << L" sid=" << res.cred.userSid
                       << L" pwLen=" << pwLen
                       << L" matched=" << (matched ? L"true" : L"false")
                       << L" connect_ms=" << res.connectMs
                       << L" rtt_ms=" << res.rttMs << L"\n";

#ifdef WATCHKEY_DEV_CLI
            if (!expectPassword.empty()) SecureZeroMemory(expectPassword.data(), expectPassword.size() * sizeof(wchar_t));
#endif
            return matched ? 0 : 1;
        }

        PrintUsage();
        return 2;
    } catch (std::exception const& ex) {
        std::cerr << "[ERROR] " << ex.what() << "\n";
        return 1;
    }
}
