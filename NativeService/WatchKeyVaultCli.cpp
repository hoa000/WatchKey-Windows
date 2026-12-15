#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <sddl.h>
#include <winrt/base.h>

#include "WatchKeyDeviceRegistry.h"
#include "WatchKeyRfcommClient.h"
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
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;

    std::vector<BYTE> sidBuf(sidSize);
    std::wstring domBuf(domSize, L'\0');
    if (!LookupAccountNameW(nullptr, username.c_str(), sidBuf.data(), &sidSize, domBuf.data(), &domSize, &use)) {
        return false;
    }

    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(sidBuf.data(), &sidStr)) return false;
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
    std::wcout << L"WatchKeyVaultCli - Multi-Device Native CNG Vault Tool\n"
               << L"Commands:\n"
               << L"  enroll          --addr <MAC> [--id-pub <path>] [--name <label>] [--type watch|phone]\n"
               << L"                  [--out-vault-pub <path>] [--device-id <id>]\n"
               << L"  seal            --username <user> [--domain <dom>] [--sid <S-1-...>] [--vault <path>]\n"
               << L"                  (seals single ciphertext + wrapped DEK slots for all enrolled devices)\n"
               << L"  add-device-slot --from-device <idA> --to-device <idB> [--vault <path>]\n"
               << L"                  (adds a new device slot without re-entering Windows password)\n"
               << L"  revoke-device   --device-id <id> [--vault <path>]\n"
               << L"  unwrap-test     [--device-id <id> | --addr <MAC>] [--vault <path>] [--max-rtt-ms <ms>]\n";
}

void EnsureDeviceDir(const std::string& deviceId) {
    CreateDirectoryW(WATCHKEY_DATA_DIR, nullptr);
    CreateDirectoryW(WATCHKEY_DEVICES_DIR, nullptr);
    std::wstring devDir = std::wstring(WATCHKEY_DEVICES_DIR) + L"\\" + watchkey::crypto::Utf8ToWide(deviceId);
    CreateDirectoryW(devDir.c_str(), nullptr);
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
    std::wstring deviceIdW;
    std::wstring fromDeviceW;
    std::wstring toDeviceW;
    std::wstring deviceNameW;
    std::wstring deviceTypeW = L"watch";
    std::wstring idPubPath = WATCHKEY_ID_PUB_PATH;
    std::wstring vaultPubPath = WATCHKEY_VAULT_PUB_PATH;
    std::wstring vaultPath = WATCHKEY_VAULT_PATH;
    std::wstring username;
    std::wstring domain;
    std::wstring userSid;
    bool hasExplicitIdPub = false;
    bool hasExplicitVaultPub = false;
    int64_t maxRttMs = 2000;

    for (int i = 2; i < argc; ++i) {
        std::wstring a = argv[i];
        auto nextArg = [&]() -> std::wstring {
            if (i + 1 >= argc) throw std::runtime_error("Missing value for argument");
            return argv[++i];
        };
        if (a == L"--addr") btAddrStr = nextArg();
        else if (a == L"--device-id") deviceIdW = nextArg();
        else if (a == L"--from-device") fromDeviceW = nextArg();
        else if (a == L"--to-device") toDeviceW = nextArg();
        else if (a == L"--name") deviceNameW = nextArg();
        else if (a == L"--type") deviceTypeW = nextArg();
        else if (a == L"--id-pub") { idPubPath = nextArg(); hasExplicitIdPub = true; }
        else if (a == L"--vault-pub" || a == L"--out-vault-pub") { vaultPubPath = nextArg(); hasExplicitVaultPub = true; }
        else if (a == L"--vault") vaultPath = nextArg();
        else if (a == L"--username") username = nextArg();
        else if (a == L"--domain") domain = nextArg();
        else if (a == L"--sid") userSid = nextArg();
        else if (a == L"--max-rtt-ms") maxRttMs = std::stoll(nextArg());
    }

    try {
        if (cmd == L"enroll") {
            auto reg = watchkey::registry::LoadOrMigrateRegistry();
            std::string devIdArg = watchkey::crypto::WideToUtf8(deviceIdW.c_str());
            watchkey::registry::DeviceEntry previousEntry;
            bool hadPreviousEntry = false;
            if (!devIdArg.empty()) {
                if (const auto* existing = reg.FindById(devIdArg)) {
                    previousEntry = *existing;
                    hadPreviousEntry = true;
                    if (btAddrStr.empty()) btAddrStr = watchkey::crypto::Utf8ToWide(existing->address);
                    if (!hasExplicitIdPub && !existing->idPubFile.empty()) {
                        idPubPath = watchkey::registry::ResolveDataFilePath(existing->idPubFile);
                    }
                    if (deviceNameW.empty()) deviceNameW = watchkey::crypto::Utf8ToWide(existing->name);
                    deviceTypeW = watchkey::crypto::Utf8ToWide(existing->deviceType);
                }
            }
            if (btAddrStr.empty()) {
                throw std::runtime_error("--addr (or enrolled --device-id) is required");
            }

            uint64_t btAddr = watchkey::vault::ParseBtAddr(btAddrStr);
            watchkey::rfcomm::RfcommClient client(btAddr);

            std::vector<uint8_t> idPub;
            if (!hasExplicitIdPub) {
                try {
                    idPub = watchkey::vault::FetchDeviceIdentityPubKey(client, maxRttMs);
                    std::printf("[INFO] Fetched live device identity pubkey over RFCOMM (%zu bytes)\n", idPub.size());
                } catch (const std::exception& ex) {
                    std::printf("[WARN] Live IDENTITYPUB fetch failed (%s), falling back to local file\n", ex.what());
                    idPub = watchkey::crypto::ReadFileBytes(idPubPath);
                }
            } else {
                idPub = watchkey::crypto::ReadFileBytes(idPubPath);
            }

            std::string fp = watchkey::crypto::CalculateFingerprint(idPub);
            std::string devId = watchkey::crypto::DeviceIdFromFingerprint(fp);
            std::printf("[INFO] Identity fingerprint: %s (device_id=%s)\n", fp.c_str(), devId.c_str());

            int64_t rttMs = 0;
            auto vaultPub = watchkey::vault::EnrollVaultPubKey(client, idPub, maxRttMs, rttMs);

            EnsureDeviceDir(devId);
            std::string relIdPub = "devices/" + devId + "/identity_pub.der";
            std::string relVaultPub = "devices/" + devId + "/vault_pub.der";
            watchkey::crypto::WriteFileBytes(watchkey::registry::ResolveDataFilePath(relIdPub), idPub.data(), idPub.size());
            watchkey::crypto::WriteFileBytes(watchkey::registry::ResolveDataFilePath(relVaultPub), vaultPub.data(), vaultPub.size());
            if (!hasExplicitIdPub || devIdArg.empty() || reg.devices.size() <= 1) {
                watchkey::crypto::WriteFileBytes(WATCHKEY_ID_PUB_PATH, idPub.data(), idPub.size());
            }
            if (hasExplicitVaultPub || devIdArg.empty() || reg.devices.size() <= 1) {
                watchkey::crypto::WriteFileBytes(vaultPubPath, vaultPub.data(), vaultPub.size());
            }

            watchkey::registry::DeviceEntry entry;
            if (const auto* old = reg.FindById(devId)) {
                entry = *old;
            } else if (hadPreviousEntry) {
                entry = previousEntry;
                entry.deviceId = devId;
                reg.RemoveDevice(devIdArg);
            } else {
                entry.deviceId = devId;
                entry.deviceType = watchkey::crypto::WideToUtf8(deviceTypeW.c_str());
                entry.name = deviceNameW.empty()
                    ? (entry.deviceType == "phone" ? "Android Phone" : "WatchKey Watch")
                    : watchkey::crypto::WideToUtf8(deviceNameW.c_str());
                entry.priority = entry.deviceType == "phone" ? 50 : (10 + static_cast<int>(reg.devices.size()) * 10);
                entry.unlockPolicy = entry.deviceType == "phone" ? "require_biometric" : "silent_or_confirm";
                entry.participatesAutoLock = (entry.deviceType == "watch");
            }
            entry.address = watchkey::crypto::WideToUtf8(btAddrStr.c_str());
            entry.identityFingerprint = fp;
            entry.idPubFile = relIdPub;
            entry.vaultPubFile = relVaultPub;
            if (!deviceNameW.empty()) entry.name = watchkey::crypto::WideToUtf8(deviceNameW.c_str());
            reg.UpsertDevice(entry);
            watchkey::registry::SaveRegistryFile(reg);

            std::wcout << L"[OK] Enrolled device " << watchkey::crypto::Utf8ToWide(devId)
                       << L" (vaultPub=" << vaultPub.size() << L"B, RTT=" << rttMs << L" ms)\n";
            return 0;
        }

        if (cmd == L"seal") {
            if (username.empty()) throw std::runtime_error("--username is required");
            if (userSid.empty() || domain.empty()) {
                std::wstring resolvedSid, resolvedDom;
                if (!LookupLocalUserSid(username, resolvedSid, resolvedDom)) {
                    throw std::runtime_error("LookupAccountNameW failed; provide --sid and --domain explicitly");
                }
                if (userSid.empty()) userSid = resolvedSid;
                if (domain.empty()) domain = resolvedDom;
            }

            std::wstring pw = ReadPasswordNoEcho();

            WatchKeyCredentialPayload cred{};
            cred.version = 1;
            wcsncpy_s(cred.userSid, userSid.c_str(), _TRUNCATE);
            wcsncpy_s(cred.domain, domain.c_str(), _TRUNCATE);
            wcsncpy_s(cred.username, username.c_str(), _TRUNCATE);
            wcsncpy_s(cred.password, pw.c_str(), _TRUNCATE);
            if (!pw.empty()) SecureZeroMemory(pw.data(), pw.size() * sizeof(wchar_t));

            auto reg = watchkey::registry::LoadOrMigrateRegistry();
            std::vector<watchkey::vault::DeviceKeyMaterial> targets;
            for (const auto& d : reg.devices) {
                if (!d.enabled || d.idPubFile.empty() || d.vaultPubFile.empty()) continue;
                try {
                    auto idPub = watchkey::crypto::ReadFileBytes(watchkey::registry::ResolveDataFilePath(d.idPubFile));
                    auto vPub = watchkey::crypto::ReadFileBytes(watchkey::registry::ResolveDataFilePath(d.vaultPubFile));
                    watchkey::vault::DeviceKeyMaterial km;
                    km.identityFingerprint = watchkey::crypto::CalculateFingerprint(idPub);
                    km.deviceId = watchkey::crypto::DeviceIdFromFingerprint(km.identityFingerprint);
                    km.vaultPubDer = std::move(vPub);
                    targets.push_back(std::move(km));
                } catch (...) {
                }
            }
            if (targets.empty()) {
                auto idPub = watchkey::crypto::ReadFileBytes(idPubPath);
                auto vPub = watchkey::crypto::ReadFileBytes(vaultPubPath);
                watchkey::vault::DeviceKeyMaterial km;
                km.identityFingerprint = watchkey::crypto::CalculateFingerprint(idPub);
                km.deviceId = watchkey::crypto::DeviceIdFromFingerprint(km.identityFingerprint);
                km.vaultPubDer = std::move(vPub);
                targets.push_back(std::move(km));
            }

            watchkey::vault::SealCredentialToMultiVault(cred, targets, vaultPath);
            SecureZeroMemory(&cred, sizeof(cred));

            std::wcout << L"[OK] Sealed WKV4 multi-envelope credential for " << domain << L"\\" << username
                       << L" across " << targets.size() << L" device(s) into: " << vaultPath << L"\n";
            return 0;
        }

        if (cmd == L"add-device-slot") {
            std::string fromId = watchkey::crypto::WideToUtf8(fromDeviceW.c_str());
            std::string toId = watchkey::crypto::WideToUtf8(toDeviceW.c_str());
            if (fromId.empty() || toId.empty()) {
                throw std::runtime_error("--from-device and --to-device are required");
            }
            auto reg = watchkey::registry::LoadOrMigrateRegistry();
            const auto* fromDev = reg.FindById(fromId);
            const auto* toDev = reg.FindById(toId);
            if (!fromDev || !toDev) {
                throw std::runtime_error("Specified device not found in devices.json");
            }

            auto fromIdPub = watchkey::crypto::ReadFileBytes(watchkey::registry::ResolveDataFilePath(fromDev->idPubFile));
            auto toIdPub = watchkey::crypto::ReadFileBytes(watchkey::registry::ResolveDataFilePath(toDev->idPubFile));
            auto toVaultPub = watchkey::crypto::ReadFileBytes(watchkey::registry::ResolveDataFilePath(toDev->vaultPubFile));

            watchkey::vault::DeviceKeyMaterial newKm;
            newKm.identityFingerprint = watchkey::crypto::CalculateFingerprint(toIdPub);
            newKm.deviceId = watchkey::crypto::DeviceIdFromFingerprint(newKm.identityFingerprint);
            newKm.vaultPubDer = std::move(toVaultPub);

            watchkey::rfcomm::RfcommClient client(watchkey::vault::ParseBtAddr(watchkey::crypto::Utf8ToWide(fromDev->address)));
            watchkey::vault::UnwrapPolicyLimits policy;
            policy.unlockPolicy = fromDev->unlockPolicy;
            policy.maxRttMsSilent = reg.global.maxRttMsSilent;
            policy.maxRttMsConfirmed = reg.global.maxRttMsConfirmed;
            policy.maxRttMsBiometric = reg.global.maxRttMsBiometric;
            policy.watchConfirmTimeoutMs = std::clamp(reg.global.watchConfirmTimeoutSec, 5, 60) * 1000;

            watchkey::vault::AddDeviceSlotWithExistingDevice(client, fromIdPub, newKm, vaultPath, policy);
            std::wcout << L"[OK] Added vault slot for device " << toDeviceW
                       << L" using existing device " << fromDeviceW << L" (no password re-entry needed)\n";
            return 0;
        }

        if (cmd == L"revoke-device") {
            std::string devId = watchkey::crypto::WideToUtf8(deviceIdW.c_str());
            if (devId.empty()) throw std::runtime_error("--device-id is required");
            auto reg = watchkey::registry::LoadOrMigrateRegistry();
            bool removedFromReg = reg.RemoveDevice(devId);
            if (removedFromReg) {
                watchkey::registry::SaveRegistryFile(reg);
            }
            bool removedFromVault = false;
            try {
                removedFromVault = watchkey::vault::RevokeDeviceSlotFromVault(devId, vaultPath);
            } catch (std::exception const& ex) {
                std::cerr << "[WARN] Vault slot revoke skipped: " << ex.what() << "\n";
            }
            std::wcout << L"[OK] Revoked device " << deviceIdW
                       << L" (registry=" << (removedFromReg ? L"removed" : L"not_found")
                       << L", vault_slot=" << (removedFromVault ? L"removed" : L"not_found") << L")\n";
            return 0;
        }

        if (cmd == L"unwrap-test") {
            auto reg = watchkey::registry::LoadOrMigrateRegistry();
            std::string devId = watchkey::crypto::WideToUtf8(deviceIdW.c_str());
            watchkey::vault::UnwrapPolicyLimits policy;
            policy.maxRttMsSilent = maxRttMs;
            policy.maxRttMsConfirmed = reg.global.maxRttMsConfirmed;
            policy.maxRttMsBiometric = reg.global.maxRttMsBiometric;
            policy.watchConfirmTimeoutMs = std::clamp(reg.global.watchConfirmTimeoutSec, 5, 60) * 1000;

            if (!devId.empty()) {
                const auto* d = reg.FindById(devId);
                if (!d) throw std::runtime_error("Device not found in devices.json");
                btAddrStr = watchkey::crypto::Utf8ToWide(d->address);
                idPubPath = watchkey::registry::ResolveDataFilePath(d->idPubFile);
                policy.unlockPolicy = d->unlockPolicy;
            }
            if (btAddrStr.empty()) throw std::runtime_error("--addr or --device-id is required");

            auto idPub = watchkey::crypto::ReadFileBytes(idPubPath);
            watchkey::rfcomm::RfcommClient client(watchkey::vault::ParseBtAddr(btAddrStr));

            watchkey::vault::UnwrapResult res;
            watchkey::vault::UnwrapCredentialWithDevice(client, idPub, vaultPath, policy, res);

            size_t pwLen = wcslen(res.cred.password);
            std::wcout << L"[OK] Unwrap succeeded! user=" << res.cred.domain << L"\\" << res.cred.username
                       << L" sid=" << res.cred.userSid
                       << L" pwLen=" << pwLen
                       << L" connect_ms=" << res.connectMs
                       << L" rtt_ms=" << res.rttMs
                       << L" confirmed=" << (res.userConfirmed ? L"true" : L"false")
                       << L" biometric=" << (res.biometricConfirmed ? L"true" : L"false") << L"\n";
            return 0;
        }

        PrintUsage();
        return 2;
    } catch (std::exception const& ex) {
        std::cerr << "[ERROR] " << ex.what() << "\n";
        return 1;
    }
}
