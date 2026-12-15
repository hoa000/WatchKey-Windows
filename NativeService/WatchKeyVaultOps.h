#pragma once

#include "WatchKeyProtocol.h"
#include "WatchKeyCrypto.h"
#include "WatchKeyTransport.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace watchkey::vault {

inline constexpr char kVaultPubkeySignDomain[] = "WatchKey vault pubkey v1";  // + '\0'
inline constexpr char kVaultUnwrapSignDomain[] = "WatchKey vault unwrap v1";  // + '\0'
inline constexpr char kPcUnwrapSignDomain[]    = "WatchKey pc unwrap v1";     // + '\0'
inline constexpr char kRewrapInfo[]            = "WatchKey vault rewrap v1";  // no '\0'
inline constexpr char kCredentialAadPrefixV2[] = "WatchKey vault secret v2";  // + '\0'
inline constexpr char kCredentialAadPrefixV4[] = "WatchKey vault secret v4";  // + '\0'

inline constexpr int64_t kConfirmedMaxRttMs = 15000;
inline constexpr int64_t kBiometricMaxRttMs = 20000;

inline uint64_t ParseBtAddr(const std::wstring& s) {
    uint64_t val = 0;
    int digits = 0;
    for (wchar_t c : s) {
        if (c == L':' || c == L'-' || c == L' ') continue;
        uint64_t d = 0;
        if (c >= L'0' && c <= L'9') d = static_cast<uint64_t>(c - L'0');
        else if (c >= L'a' && c <= L'f') d = static_cast<uint64_t>(c - L'a' + 10);
        else if (c >= L'A' && c <= L'F') d = static_cast<uint64_t>(c - L'A' + 10);
        else throw std::runtime_error("Invalid Bluetooth address format");
        val = (val << 4) | d;
        ++digits;
    }
    if (digits != 12) throw std::runtime_error("Bluetooth address must be 12 hex digits");
    return val;
}

inline std::vector<uint8_t> BuildCredentialAadV2(
    const std::string& identityFp,
    const std::string& machineGuid,
    const std::string& userSid)
{
    std::vector<uint8_t> aad;
    aad.insert(aad.end(), kCredentialAadPrefixV2, kCredentialAadPrefixV2 + sizeof(kCredentialAadPrefixV2));
    aad.insert(aad.end(), identityFp.begin(), identityFp.end());
    aad.push_back('|');
    aad.insert(aad.end(), machineGuid.begin(), machineGuid.end());
    aad.push_back('|');
    aad.insert(aad.end(), userSid.begin(), userSid.end());
    return aad;
}

inline std::vector<uint8_t> BuildCredentialAadV4(
    const std::string& machineGuid,
    const std::string& userSid)
{
    std::vector<uint8_t> aad;
    aad.insert(aad.end(), kCredentialAadPrefixV4, kCredentialAadPrefixV4 + sizeof(kCredentialAadPrefixV4));
    aad.insert(aad.end(), machineGuid.begin(), machineGuid.end());
    aad.push_back('|');
    aad.insert(aad.end(), userSid.begin(), userSid.end());
    return aad;
}

struct DeviceKeyMaterial {
    std::string deviceId;
    std::string identityFingerprint;
    std::vector<uint8_t> vaultPubDer;
};

inline std::vector<uint8_t> FetchDeviceIdentityPubKey(
    watchkey::transport::ITransport& transport,
    int64_t maxRttMs)
{
    std::vector<uint8_t> emptyPayload;
    auto ex = transport.Exchange(kWatchKeyOpIdentityPub, emptyPayload, maxRttMs);
    if (!ex.ok) {
        throw std::runtime_error("IDENTITYPUB exchange failed: " + ex.error);
    }
    if (ex.data.size() < 64 || ex.data.size() > 160) {
        throw std::runtime_error("Invalid IDENTITYPUB DER length");
    }
    // Validate SPKI DER structure via CNG import (throws if malformed)
    (void)watchkey::crypto::CalculateFingerprint(ex.data);
    return ex.data;
}

inline std::vector<uint8_t> EnrollVaultPubKey(
    watchkey::transport::ITransport& transport,
    const std::vector<uint8_t>& identityPubDer,
    int64_t maxRttMs,
    int64_t& outRttMs,
    const std::wstring& pcKeyPath = WATCHKEY_PC_KEY_PATH)
{
    auto pcPrivBlob = watchkey::crypto::LoadOrCreatePcIdentityKey(pcKeyPath);
    auto pcPub = watchkey::crypto::ExtractEcdsaP256PublicUncompressed(pcPrivBlob);
    pcPrivBlob.Wipe();

    auto nonce = watchkey::crypto::RandomBytes(16);
    std::vector<uint8_t> reqPayload;
    reqPayload.reserve(16 + 65);
    reqPayload.insert(reqPayload.end(), nonce.begin(), nonce.end());
    reqPayload.insert(reqPayload.end(), pcPub.begin(), pcPub.end());

    auto ex = transport.Exchange(kWatchKeyOpVaultPub, reqPayload, maxRttMs);
    if (!ex.ok) {
        throw std::runtime_error("VAULTPUB exchange failed: " + ex.error);
    }
    outRttMs = ex.rttMs;

    const auto& resp = ex.data;
    if (resp.size() < 5 || resp[0] != 0x02) {
        throw std::runtime_error("Invalid VAULTPUB response header");
    }
    uint16_t pubLen = static_cast<uint16_t>((resp[1] << 8) | resp[2]);
    if (resp.size() < static_cast<size_t>(3 + pubLen + 1)) {
        throw std::runtime_error("Truncated VAULTPUB response");
    }
    std::vector<uint8_t> vaultPubDer(resp.begin() + 3, resp.begin() + 3 + pubLen);
    uint8_t sigLen = resp[3 + pubLen];
    if (resp.size() < static_cast<size_t>(4 + pubLen + sigLen)) {
        throw std::runtime_error("Truncated VAULTPUB signature");
    }
    const uint8_t* sig = resp.data() + 4 + pubLen;

    auto pubHash = watchkey::crypto::Sha256(vaultPubDer);
    std::vector<uint8_t> signInput;
    signInput.insert(signInput.end(), kVaultPubkeySignDomain, kVaultPubkeySignDomain + sizeof(kVaultPubkeySignDomain));
    signInput.insert(signInput.end(), nonce.begin(), nonce.end());
    signInput.insert(signInput.end(), pubHash.begin(), pubHash.end());

    if (!watchkey::crypto::VerifyEcdsaP256Der(identityPubDer, sig, sigLen, signInput.data(), signInput.size())) {
        throw std::runtime_error("VAULTPUB ECDSA identity signature verification failed");
    }

    std::vector<uint8_t> mod, exp;
    if (!watchkey::crypto::ParseRsaSpkiDer(vaultPubDer, mod, exp)) {
        throw std::runtime_error("VAULTPUB is not a valid RSA-2048 SPKI DER");
    }
    return vaultPubDer;
}

// Single-ciphertext, multi-envelope vault sealing (WKV4)
inline void SealCredentialToMultiVault(
    const WatchKeyCredentialPayload& cred,
    const std::vector<DeviceKeyMaterial>& targetDevices,
    const std::wstring& vaultPath)
{
    if (targetDevices.empty()) {
        throw std::runtime_error("At least one enrolled device is required to seal vault");
    }
    std::string machineGuid = watchkey::crypto::ReadWindowsMachineGuid();
    std::string userSid = watchkey::crypto::WideToUtf8(cred.userSid);
    if (userSid.empty()) {
        throw std::runtime_error("Credential userSid must not be empty");
    }

    watchkey::crypto::SecureBytes dek(watchkey::crypto::RandomBytes(32));
    auto iv = watchkey::crypto::RandomBytes(12);
    auto aad = BuildCredentialAadV4(machineGuid, userSid);

    auto ciphertext = watchkey::crypto::Aes256GcmEncrypt(
        dek.data.data(),
        iv.data(),
        reinterpret_cast<const uint8_t*>(&cred),
        sizeof(cred),
        aad.data(),
        aad.size()
    );

    watchkey::crypto::MultiVaultEnvelope env;
    env.userSid = userSid;
    std::memcpy(env.iv.data(), iv.data(), 12);
    env.ciphertext = std::move(ciphertext);

    for (const auto& dev : targetDevices) {
        auto wrapped = watchkey::crypto::Rsa2048OaepSha256Mgf1Sha1Encrypt(
            dev.vaultPubDer,
            dek.data.data(),
            dek.data.size()
        );
        watchkey::crypto::VaultDeviceSlot slot;
        slot.deviceId = dev.deviceId;
        slot.identityFingerprint = dev.identityFingerprint;
        std::memcpy(slot.wrappedDek.data(), wrapped.data(), 256);
        env.UpsertSlot(slot);
    }
    dek.Wipe();

    auto serialized = env.Serialize();
    auto protectedBlob = watchkey::crypto::DpapiProtectMachine(serialized.data(), serialized.size());
    watchkey::crypto::SecureWipe(serialized);

    watchkey::crypto::WriteFileBytes(vaultPath, protectedBlob.data(), protectedBlob.size());
}

// Single-device convenience wrapper (writes WKV4 with 1 slot)
inline void SealCredentialToVault(
    const WatchKeyCredentialPayload& cred,
    const std::vector<uint8_t>& identityPubDer,
    const std::vector<uint8_t>& vaultPubDer,
    const std::wstring& vaultPath)
{
    std::string fp = watchkey::crypto::CalculateFingerprint(identityPubDer);
    DeviceKeyMaterial d;
    d.deviceId = watchkey::crypto::DeviceIdFromFingerprint(fp);
    d.identityFingerprint = fp;
    d.vaultPubDer = vaultPubDer;
    SealCredentialToMultiVault(cred, {d}, vaultPath);
}

struct UnwrapPolicyLimits {
    std::string unlockPolicy = "silent_or_confirm"; // "silent_or_confirm" | "require_confirm" | "require_biometric"
    int64_t maxRttMsSilent = 2000;
    int64_t maxRttMsConfirmed = kConfirmedMaxRttMs;
    int64_t maxRttMsBiometric = kBiometricMaxRttMs;
    int watchConfirmTimeoutMs = 12000;
};

struct UnwrapResult {
    WatchKeyCredentialPayload cred{};
    int64_t connectMs = 0;
    int64_t rttMs = 0;
    bool reusedPreconnect = false;
    bool userConfirmed = false;
    bool biometricConfirmed = false;

    ~UnwrapResult() {
        SecureZeroMemory(&cred, sizeof(cred));
    }
};

// Unwrap only the 32-byte DEK via an authorized device transport (used by both unlock & passwordless slot expansion).
inline watchkey::crypto::SecureBytes UnwrapDekWithDevice(
    watchkey::transport::ITransport& transport,
    const std::vector<uint8_t>& identityPubDer,
    const std::array<uint8_t, 256>& wrappedDek,
    const UnwrapPolicyLimits& policy,
    int64_t& outConnectMs,
    int64_t& outRttMs,
    bool& outReusedPreconnect,
    bool& outUserConfirmed,
    bool& outBiometricConfirmed,
    const std::wstring& pcKeyPath = WATCHKEY_PC_KEY_PATH)
{
    auto pcPrivBlob = watchkey::crypto::LoadPcIdentityKey(pcKeyPath);

    watchkey::crypto::EphemeralEcdhP256 eph;
    auto pcEphPub = eph.ExportPublicKeyUncompressed();
    auto nonce = watchkey::crypto::RandomBytes(16);

    auto wrappedDekHash = watchkey::crypto::Sha256(wrappedDek.data(), wrappedDek.size());
    std::vector<uint8_t> pcSignInput;
    pcSignInput.reserve(sizeof(kPcUnwrapSignDomain) + 16 + 65 + 32);
    pcSignInput.insert(pcSignInput.end(), kPcUnwrapSignDomain, kPcUnwrapSignDomain + sizeof(kPcUnwrapSignDomain));
    pcSignInput.insert(pcSignInput.end(), nonce.begin(), nonce.end());
    pcSignInput.insert(pcSignInput.end(), pcEphPub.begin(), pcEphPub.end());
    pcSignInput.insert(pcSignInput.end(), wrappedDekHash.begin(), wrappedDekHash.end());

    auto pcSigRaw64 = watchkey::crypto::SignEcdsaP256Raw64(pcPrivBlob, pcSignInput.data(), pcSignInput.size());
    pcPrivBlob.Wipe();

    std::vector<uint8_t> payload;
    payload.reserve(16 + 65 + 256 + 64 + 2);
    payload.insert(payload.end(), nonce.begin(), nonce.end());
    payload.insert(payload.end(), pcEphPub.begin(), pcEphPub.end());
    payload.insert(payload.end(), wrappedDek.begin(), wrappedDek.end());
    payload.insert(payload.end(), pcSigRaw64.begin(), pcSigRaw64.end());
    uint16_t confirmTimeoutMs = static_cast<uint16_t>(std::clamp(policy.watchConfirmTimeoutMs, 3000, 60000));
    payload.push_back(static_cast<uint8_t>((confirmTimeoutMs >> 8) & 0xFF));
    payload.push_back(static_cast<uint8_t>(confirmTimeoutMs & 0xFF));

    auto ex = transport.Exchange(kWatchKeyOpUnwrap, payload, 0);
    if (!ex.ok) {
        throw std::runtime_error(ex.error);
    }
    outConnectMs = ex.connectMs;
    outRttMs = ex.rttMs;
    outReusedPreconnect = ex.reusedPreconnect;

    const auto& resp = ex.data;
    constexpr size_t kEnvBlobLen = 65 + 12 + 48; // 125
    if (resp.size() < 2 + kEnvBlobLen + 2 || resp[0] != 0x02) {
        throw std::runtime_error("Invalid UNWRAP v2 response header");
    }
    uint8_t flags = resp[1];
    const uint8_t* envBlob = resp.data() + 2;
    uint8_t sigLen = resp[2 + kEnvBlobLen];
    if (resp.size() < 3 + kEnvBlobLen + sigLen) {
        throw std::runtime_error("Truncated UNWRAP signature");
    }
    const uint8_t* sig = resp.data() + 3 + kEnvBlobLen;

    auto pcPubHash = watchkey::crypto::Sha256(pcEphPub.data(), pcEphPub.size());
    auto envBlobHash = watchkey::crypto::Sha256(envBlob, kEnvBlobLen);

    std::vector<uint8_t> signInput;
    signInput.insert(signInput.end(), kVaultUnwrapSignDomain, kVaultUnwrapSignDomain + sizeof(kVaultUnwrapSignDomain));
    signInput.insert(signInput.end(), nonce.begin(), nonce.end());
    signInput.insert(signInput.end(), pcPubHash.begin(), pcPubHash.end());
    signInput.push_back(flags);
    signInput.insert(signInput.end(), envBlobHash.begin(), envBlobHash.end());

    if (!watchkey::crypto::VerifyEcdsaP256Der(identityPubDer, sig, sigLen, signInput.data(), signInput.size())) {
        throw std::runtime_error("UNWRAP ECDSA identity signature verification failed");
    }

    outUserConfirmed = (flags & kWatchKeyUnwrapFlagUserConfirmed) != 0;
    outBiometricConfirmed = (flags & kWatchKeyUnwrapFlagBiometricConfirmed) != 0;

    // Enforce device unlock policy strictly against signed flags
    if (policy.unlockPolicy == "require_biometric" && !(outUserConfirmed && outBiometricConfirmed)) {
        throw std::runtime_error("Device policy requires biometric confirmation");
    }
    if (policy.unlockPolicy == "require_confirm" && !outUserConfirmed) {
        throw std::runtime_error("Device policy requires explicit user confirmation");
    }

    int64_t effectiveMaxRtt = policy.maxRttMsSilent;
    int64_t minConfirmedRtt = static_cast<int64_t>(std::clamp(policy.watchConfirmTimeoutMs, 3000, 60000)) + 3000;
    if (outBiometricConfirmed) {
        effectiveMaxRtt = std::max<int64_t>(effectiveMaxRtt, std::max<int64_t>(policy.maxRttMsBiometric, minConfirmedRtt));
    } else if (outUserConfirmed) {
        effectiveMaxRtt = std::max<int64_t>(effectiveMaxRtt, std::max<int64_t>(policy.maxRttMsConfirmed, minConfirmedRtt));
    }
    if (effectiveMaxRtt > 0 && ex.rttMs > effectiveMaxRtt) {
        throw std::runtime_error(
            "Transport RTT exceeded limit (" + std::to_string(ex.rttMs) + "ms > " + std::to_string(effectiveMaxRtt) + "ms)");
    }

    const uint8_t* watchEphPub = envBlob;
    const uint8_t* rewrapIv = envBlob + 65;
    const uint8_t* rewrapCt = envBlob + 77;

    auto sharedSecret = eph.DeriveSharedSecret(watchEphPub);
    auto wrapKey = watchkey::crypto::HkdfSha256(
        sharedSecret.data.data(), sharedSecret.data.size(),
        nonce.data(), nonce.size(),
        reinterpret_cast<const uint8_t*>(kRewrapInfo), std::strlen(kRewrapInfo),
        32
    );
    sharedSecret.Wipe();

    std::vector<uint8_t> rewrapAad;
    rewrapAad.insert(rewrapAad.end(), kRewrapInfo, kRewrapInfo + std::strlen(kRewrapInfo));
    rewrapAad.insert(rewrapAad.end(), nonce.begin(), nonce.end());

    auto dek = watchkey::crypto::Aes256GcmDecrypt(
        wrapKey.data.data(),
        rewrapIv,
        rewrapCt, 48,
        rewrapAad.data(), rewrapAad.size()
    );
    wrapKey.Wipe();
    if (dek.data.size() != 32) {
        dek.Wipe();
        throw std::runtime_error("Unwrapped DEK length is not 32 bytes");
    }
    return dek;
}

inline void UnwrapCredentialWithDevice(
    watchkey::transport::ITransport& transport,
    const std::vector<uint8_t>& identityPubDer,
    const std::wstring& vaultPath,
    const UnwrapPolicyLimits& policy,
    UnwrapResult& outResult,
    const std::wstring& pcKeyPath = WATCHKEY_PC_KEY_PATH)
{
    SecureZeroMemory(&outResult.cred, sizeof(outResult.cred));
    outResult.userConfirmed = false;
    outResult.biometricConfirmed = false;

    std::string fp = watchkey::crypto::CalculateFingerprint(identityPubDer);
    std::string devId = watchkey::crypto::DeviceIdFromFingerprint(fp);
    std::string machineGuid = watchkey::crypto::ReadWindowsMachineGuid();

    auto diskBlob = watchkey::crypto::ReadFileBytes(vaultPath);
    auto rawEnv = watchkey::crypto::DpapiUnprotectMachine(diskBlob.data(), diskBlob.size());
    auto env = watchkey::crypto::MultiVaultEnvelope::DeserializeAny(rawEnv.data.data(), rawEnv.data.size());
    rawEnv.Wipe();

    const auto* slot = env.FindSlot(devId, fp);
    if (!slot) {
        throw std::runtime_error("No vault slot found for device " + devId);
    }

    auto dek = UnwrapDekWithDevice(
        transport,
        identityPubDer,
        slot->wrappedDek,
        policy,
        outResult.connectMs,
        outResult.rttMs,
        outResult.reusedPreconnect,
        outResult.userConfirmed,
        outResult.biometricConfirmed,
        pcKeyPath
    );

    auto credAad = env.isLegacyV3
        ? BuildCredentialAadV2(fp, machineGuid, env.userSid)
        : BuildCredentialAadV4(machineGuid, env.userSid);

    auto plaintext = watchkey::crypto::Aes256GcmDecrypt(
        dek.data.data(),
        env.iv.data(),
        env.ciphertext.data(), env.ciphertext.size(),
        credAad.data(), credAad.size()
    );
    dek.Wipe();

    if (plaintext.data.size() != sizeof(WatchKeyCredentialPayload)) {
        plaintext.Wipe();
        throw std::runtime_error("Decrypted credential payload size mismatch");
    }

    std::memcpy(&outResult.cred, plaintext.data.data(), sizeof(WatchKeyCredentialPayload));
    plaintext.Wipe();
    if (outResult.cred.version != 1) {
        SecureZeroMemory(&outResult.cred, sizeof(outResult.cred));
        throw std::runtime_error("Unsupported credential payload version");
    }
    if (watchkey::crypto::WideToUtf8(outResult.cred.userSid) != env.userSid) {
        SecureZeroMemory(&outResult.cred, sizeof(outResult.cred));
        throw std::runtime_error("Vault credential UserSID mismatch");
    }
}

// Backward-compatible overload for single-device callers
inline void UnwrapCredentialWithWatch(
    watchkey::transport::ITransport& transport,
    const std::vector<uint8_t>& identityPubDer,
    const std::wstring& vaultPath,
    int64_t maxRttMs,
    UnwrapResult& outResult,
    const std::wstring& pcKeyPath = WATCHKEY_PC_KEY_PATH)
{
    UnwrapPolicyLimits policy;
    policy.maxRttMsSilent = maxRttMs;
    UnwrapCredentialWithDevice(transport, identityPubDer, vaultPath, policy, outResult, pcKeyPath);
}

// Passwordless multi-device expansion: unwrap DEK using an existing authorized device,
// wrap for the new device's vault public key, and upsert its slot in WKV4 vault.bin.
inline void AddDeviceSlotWithExistingDevice(
    watchkey::transport::ITransport& existingTransport,
    const std::vector<uint8_t>& existingIdPubDer,
    const DeviceKeyMaterial& newDevice,
    const std::wstring& vaultPath,
    const UnwrapPolicyLimits& existingPolicy = {},
    const std::wstring& pcKeyPath = WATCHKEY_PC_KEY_PATH)
{
    std::string existingFp = watchkey::crypto::CalculateFingerprint(existingIdPubDer);
    std::string existingDevId = watchkey::crypto::DeviceIdFromFingerprint(existingFp);
    std::string machineGuid = watchkey::crypto::ReadWindowsMachineGuid();

    auto diskBlob = watchkey::crypto::ReadFileBytes(vaultPath);
    auto rawEnv = watchkey::crypto::DpapiUnprotectMachine(diskBlob.data(), diskBlob.size());
    auto env = watchkey::crypto::MultiVaultEnvelope::DeserializeAny(rawEnv.data.data(), rawEnv.data.size());
    rawEnv.Wipe();

    const auto* existingSlot = env.FindSlot(existingDevId, existingFp);
    if (!existingSlot) {
        throw std::runtime_error("Existing device has no slot in vault");
    }

    int64_t connMs = 0, rttMs = 0;
    bool pre = false, conf = false, bio = false;
    auto dek = UnwrapDekWithDevice(
        existingTransport, existingIdPubDer, existingSlot->wrappedDek, existingPolicy,
        connMs, rttMs, pre, conf, bio, pcKeyPath);

    // If upgrading from legacy WKV3, re-encrypt ciphertext under WKV4 AAD with the same DEK.
    if (env.isLegacyV3) {
        auto oldAad = BuildCredentialAadV2(existingFp, machineGuid, env.userSid);
        auto pt = watchkey::crypto::Aes256GcmDecrypt(
            dek.data.data(), env.iv.data(), env.ciphertext.data(), env.ciphertext.size(),
            oldAad.data(), oldAad.size());
        auto newIv = watchkey::crypto::RandomBytes(12);
        auto newAad = BuildCredentialAadV4(machineGuid, env.userSid);
        env.ciphertext = watchkey::crypto::Aes256GcmEncrypt(
            dek.data.data(), newIv.data(), pt.data.data(), pt.data.size(),
            newAad.data(), newAad.size());
        pt.Wipe();
        std::memcpy(env.iv.data(), newIv.data(), 12);
        env.isLegacyV3 = false;
    }

    auto wrappedNew = watchkey::crypto::Rsa2048OaepSha256Mgf1Sha1Encrypt(
        newDevice.vaultPubDer, dek.data.data(), dek.data.size());
    dek.Wipe();

    watchkey::crypto::VaultDeviceSlot newSlot;
    newSlot.deviceId = newDevice.deviceId;
    newSlot.identityFingerprint = newDevice.identityFingerprint;
    std::memcpy(newSlot.wrappedDek.data(), wrappedNew.data(), 256);
    env.UpsertSlot(newSlot);

    auto serialized = env.Serialize();
    auto protectedBlob = watchkey::crypto::DpapiProtectMachine(serialized.data(), serialized.size());
    watchkey::crypto::SecureWipe(serialized);
    watchkey::crypto::WriteFileBytes(vaultPath, protectedBlob.data(), protectedBlob.size());
}

// Revoke a device slot from WKV4 vault without requiring password re-entry
inline bool RevokeDeviceSlotFromVault(const std::string& deviceId, const std::wstring& vaultPath) {
    auto diskBlob = watchkey::crypto::ReadFileBytes(vaultPath);
    auto rawEnv = watchkey::crypto::DpapiUnprotectMachine(diskBlob.data(), diskBlob.size());
    auto env = watchkey::crypto::MultiVaultEnvelope::DeserializeAny(rawEnv.data.data(), rawEnv.data.size());
    rawEnv.Wipe();

    if (env.isLegacyV3) {
        throw std::runtime_error("Cannot revoke slot from legacy WKV3 vault; re-seal vault first");
    }
    if (!env.RemoveSlot(deviceId)) {
        return false;
    }

    auto serialized = env.Serialize();
    auto protectedBlob = watchkey::crypto::DpapiProtectMachine(serialized.data(), serialized.size());
    watchkey::crypto::SecureWipe(serialized);
    watchkey::crypto::WriteFileBytes(vaultPath, protectedBlob.data(), protectedBlob.size());
    return true;
}

} // namespace watchkey::vault
