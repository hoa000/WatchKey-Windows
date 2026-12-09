#pragma once

#include "WatchKeyProtocol.h"
#include "WatchKeyCrypto.h"
#include "WatchKeyRfcommClient.h"

#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace watchkey::vault {

inline constexpr char kVaultPubkeySignDomain[] = "WatchKey vault pubkey v1";  // + '\0'
inline constexpr char kVaultUnwrapSignDomain[] = "WatchKey vault unwrap v1";  // + '\0'
inline constexpr char kRewrapInfo[]            = "WatchKey vault rewrap v1";  // no '\0'
inline constexpr char kCredentialAadPrefix[]   = "WatchKey vault secret v1";  // + '\0'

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

inline std::vector<uint8_t> EnrollVaultPubKey(
    watchkey::rfcomm::RfcommClient& client,
    const std::vector<uint8_t>& identityPubDer,
    int64_t maxRttMs,
    int64_t& outRttMs)
{
    auto nonce = watchkey::crypto::RandomBytes(16);
    auto ex = client.Exchange(kWatchKeyOpVaultPub, nonce, maxRttMs);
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

inline void SealCredentialToVault(
    const WatchKeyCredentialPayload& cred,
    const std::vector<uint8_t>& identityPubDer,
    const std::vector<uint8_t>& vaultPubDer,
    const std::wstring& vaultPath)
{
    std::string fp = watchkey::crypto::CalculateFingerprint(identityPubDer);
    watchkey::crypto::SecureBytes dek(watchkey::crypto::RandomBytes(32));
    auto iv = watchkey::crypto::RandomBytes(12);

    std::vector<uint8_t> aad;
    aad.insert(aad.end(), kCredentialAadPrefix, kCredentialAadPrefix + sizeof(kCredentialAadPrefix));
    aad.insert(aad.end(), fp.begin(), fp.end());

    auto ciphertext = watchkey::crypto::Aes256GcmEncrypt(
        dek.data.data(),
        iv.data(),
        reinterpret_cast<const uint8_t*>(&cred),
        sizeof(cred),
        aad.data(),
        aad.size()
    );

    auto wrappedDek = watchkey::crypto::Rsa2048OaepSha256Mgf1Sha1Encrypt(
        vaultPubDer,
        dek.data.data(),
        dek.data.size()
    );
    dek.Wipe();

    watchkey::crypto::VaultEnvelope env;
    env.identityFingerprint = fp;
    std::memcpy(env.iv.data(), iv.data(), 12);
    std::memcpy(env.wrappedDek.data(), wrappedDek.data(), 256);
    env.ciphertext = std::move(ciphertext);

    auto serialized = env.Serialize();
    auto protectedBlob = watchkey::crypto::DpapiProtectMachine(serialized.data(), serialized.size());
    watchkey::crypto::SecureWipe(serialized);

    watchkey::crypto::WriteFileBytes(vaultPath, protectedBlob.data(), protectedBlob.size());
}

struct UnwrapResult {
    WatchKeyCredentialPayload cred{};
    int64_t connectMs = 0;
    int64_t rttMs = 0;
    bool reusedPreconnect = false;

    ~UnwrapResult() {
        SecureZeroMemory(&cred, sizeof(cred));
    }
};

inline void UnwrapCredentialWithWatch(
    watchkey::rfcomm::RfcommClient& client,
    const std::vector<uint8_t>& identityPubDer,
    const std::wstring& vaultPath,
    int64_t maxRttMs,
    UnwrapResult& outResult)
{
    SecureZeroMemory(&outResult.cred, sizeof(outResult.cred));

    std::string fp = watchkey::crypto::CalculateFingerprint(identityPubDer);
    auto diskBlob = watchkey::crypto::ReadFileBytes(vaultPath);
    auto rawEnv = watchkey::crypto::DpapiUnprotectMachine(diskBlob.data(), diskBlob.size());
    auto env = watchkey::crypto::VaultEnvelope::Deserialize(rawEnv.data.data(), rawEnv.data.size());
    rawEnv.Wipe();

    if (env.identityFingerprint != fp) {
        throw std::runtime_error("Vault identity fingerprint mismatch");
    }

    watchkey::crypto::EphemeralEcdhP256 eph;
    auto pcEphPub = eph.ExportPublicKeyUncompressed();
    auto nonce = watchkey::crypto::RandomBytes(16);

    std::vector<uint8_t> payload;
    payload.reserve(16 + 65 + 256);
    payload.insert(payload.end(), nonce.begin(), nonce.end());
    payload.insert(payload.end(), pcEphPub.begin(), pcEphPub.end());
    payload.insert(payload.end(), env.wrappedDek.begin(), env.wrappedDek.end());

    auto ex = client.Exchange(kWatchKeyOpUnwrap, payload, maxRttMs);
    if (!ex.ok) {
        throw std::runtime_error(ex.error);
    }
    outResult.connectMs = ex.connectMs;
    outResult.rttMs = ex.rttMs;
    outResult.reusedPreconnect = ex.reusedPreconnect;

    // [ver(1B)=0x01][watchEphPub(65B)][gcmIv(12B)][ctAndTag(48B)][sigLen(1B)][ecdsaDerSig]
    const auto& resp = ex.data;
    constexpr size_t kEnvBlobLen = 65 + 12 + 48; // 125
    if (resp.size() < 1 + kEnvBlobLen + 2 || resp[0] != 0x01) {
        throw std::runtime_error("Invalid UNWRAP response header");
    }
    const uint8_t* envBlob = resp.data() + 1;
    uint8_t sigLen = resp[1 + kEnvBlobLen];
    if (resp.size() < 2 + kEnvBlobLen + sigLen) {
        throw std::runtime_error("Truncated UNWRAP signature");
    }
    const uint8_t* sig = resp.data() + 2 + kEnvBlobLen;

    auto pcPubHash = watchkey::crypto::Sha256(pcEphPub.data(), pcEphPub.size());
    auto envBlobHash = watchkey::crypto::Sha256(envBlob, kEnvBlobLen);

    std::vector<uint8_t> signInput;
    signInput.insert(signInput.end(), kVaultUnwrapSignDomain, kVaultUnwrapSignDomain + sizeof(kVaultUnwrapSignDomain));
    signInput.insert(signInput.end(), nonce.begin(), nonce.end());
    signInput.insert(signInput.end(), pcPubHash.begin(), pcPubHash.end());
    signInput.insert(signInput.end(), envBlobHash.begin(), envBlobHash.end());

    if (!watchkey::crypto::VerifyEcdsaP256Der(identityPubDer, sig, sigLen, signInput.data(), signInput.size())) {
        throw std::runtime_error("UNWRAP ECDSA identity signature verification failed");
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

    std::vector<uint8_t> credAad;
    credAad.insert(credAad.end(), kCredentialAadPrefix, kCredentialAadPrefix + sizeof(kCredentialAadPrefix));
    credAad.insert(credAad.end(), fp.begin(), fp.end());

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
}

} // namespace watchkey::vault
