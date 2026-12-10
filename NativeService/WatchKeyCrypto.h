#pragma once

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

namespace watchkey::crypto {

// RAII buffer that securely wipes memory on destruction
struct SecureBytes {
    std::vector<uint8_t> data;
    SecureBytes() = default;
    explicit SecureBytes(size_t n) : data(n, 0) {}
    explicit SecureBytes(std::vector<uint8_t>&& v) : data(std::move(v)) {}
    SecureBytes(const SecureBytes&) = delete;
    SecureBytes& operator=(const SecureBytes&) = delete;
    SecureBytes(SecureBytes&& other) noexcept : data(std::move(other.data)) {}
    SecureBytes& operator=(SecureBytes&& other) noexcept {
        if (this != &other) {
            Wipe();
            data = std::move(other.data);
        }
        return *this;
    }
    ~SecureBytes() { Wipe(); }
    void Wipe() {
        if (!data.empty()) {
            SecureZeroMemory(data.data(), data.size());
            data.clear();
        }
    }
};

inline void SecureWipe(void* ptr, size_t len) {
    if (ptr && len > 0) SecureZeroMemory(ptr, len);
}

inline void SecureWipe(std::vector<uint8_t>& v) {
    if (!v.empty()) {
        SecureZeroMemory(v.data(), v.size());
        v.clear();
    }
}

inline std::vector<uint8_t> RandomBytes(size_t len) {
    std::vector<uint8_t> out(len);
    if (len > 0) {
        NTSTATUS st = BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (!NT_SUCCESS(st)) {
            throw std::runtime_error("BCryptGenRandom failed");
        }
    }
    return out;
}

inline std::vector<uint8_t> HashBytes(LPCWSTR algId, const uint8_t* data, size_t len) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, algId, nullptr, 0);
    if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptOpenAlgorithmProvider(hash) failed");

    DWORD hashLen = 0, cbData = 0;
    st = BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData, 0);
    if (!NT_SUCCESS(st)) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("BCryptGetProperty(HASH_LENGTH) failed");
    }

    std::vector<uint8_t> out(hashLen);
    st = BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0);
    if (NT_SUCCESS(st) && len > 0) {
        st = BCryptHashData(hHash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0);
    }
    if (NT_SUCCESS(st)) {
        st = BCryptFinishHash(hHash, out.data(), hashLen, 0);
    }
    if (hHash) BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!NT_SUCCESS(st)) throw std::runtime_error("Hash computation failed");
    return out;
}

inline std::array<uint8_t, 32> Sha256(const uint8_t* data, size_t len) {
    auto v = HashBytes(BCRYPT_SHA256_ALGORITHM, data, len);
    std::array<uint8_t, 32> out{};
    std::memcpy(out.data(), v.data(), 32);
    return out;
}

inline std::array<uint8_t, 32> Sha256(const std::vector<uint8_t>& v) {
    return Sha256(v.data(), v.size());
}

inline std::array<uint8_t, 20> Sha1(const uint8_t* data, size_t len) {
    auto v = HashBytes(BCRYPT_SHA1_ALGORITHM, data, len);
    std::array<uint8_t, 20> out{};
    std::memcpy(out.data(), v.data(), 20);
    return out;
}

inline std::array<uint8_t, 32> HmacSha256(const uint8_t* key, size_t keyLen, const uint8_t* data, size_t dataLen) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptOpenAlgorithmProvider(HMAC) failed");

    std::array<uint8_t, 32> out{};
    st = BCryptCreateHash(hAlg, &hHash, nullptr, 0, const_cast<PUCHAR>(key), static_cast<ULONG>(keyLen), 0);
    if (NT_SUCCESS(st) && dataLen > 0) {
        st = BCryptHashData(hHash, const_cast<PUCHAR>(data), static_cast<ULONG>(dataLen), 0);
    }
    if (NT_SUCCESS(st)) {
        st = BCryptFinishHash(hHash, out.data(), static_cast<ULONG>(out.size()), 0);
    }
    if (hHash) BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!NT_SUCCESS(st)) throw std::runtime_error("HMAC-SHA256 failed");
    return out;
}

// RFC 5869 HKDF-SHA256 (for outputLen <= 32*255)
inline SecureBytes HkdfSha256(
    const uint8_t* ikm, size_t ikmLen,
    const uint8_t* salt, size_t saltLen,
    const uint8_t* info, size_t infoLen,
    size_t outLen)
{
    uint8_t zeroSalt[32]{};
    const uint8_t* actualSalt = (salt && saltLen > 0) ? salt : zeroSalt;
    size_t actualSaltLen = (salt && saltLen > 0) ? saltLen : sizeof(zeroSalt);

    auto prk = HmacSha256(actualSalt, actualSaltLen, ikm, ikmLen);
    SecureBytes okm;
    okm.data.reserve(outLen);

    std::vector<uint8_t> tPrev;
    uint8_t counter = 1;
    while (okm.data.size() < outLen) {
        std::vector<uint8_t> msg;
        msg.reserve(tPrev.size() + infoLen + 1);
        msg.insert(msg.end(), tPrev.begin(), tPrev.end());
        if (info && infoLen > 0) msg.insert(msg.end(), info, info + infoLen);
        msg.push_back(counter++);

        auto t = HmacSha256(prk.data(), prk.size(), msg.data(), msg.size());
        SecureWipe(msg);
        tPrev.assign(t.begin(), t.end());
        size_t take = std::min(t.size(), outLen - okm.data.size());
        okm.data.insert(okm.data.end(), t.begin(), t.begin() + take);
        SecureWipe(t.data(), t.size());
    }
    SecureWipe(prk.data(), prk.size());
    SecureWipe(tPrev);
    return okm;
}

// Calculate WatchKey identity fingerprint: SHA256("WatchKey enrollment fingerprint v1\0" || spkiDer)[:16] formatted XXXX-XXXX-...
inline std::string CalculateFingerprint(const std::vector<uint8_t>& spkiDer) {
    static const char kPrefix[] = "WatchKey enrollment fingerprint v1";
    std::vector<uint8_t> buf;
    buf.reserve(sizeof(kPrefix) + spkiDer.size());
    buf.insert(buf.end(), kPrefix, kPrefix + sizeof(kPrefix)); // includes trailing '\0'
    buf.insert(buf.end(), spkiDer.begin(), spkiDer.end());
    auto digest = Sha256(buf);

    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(39);
    for (int i = 0; i < 16; ++i) {
        if (i > 0 && (i % 2) == 0) out.push_back('-');
        out.push_back(kHex[(digest[i] >> 4) & 0x0F]);
        out.push_back(kHex[digest[i] & 0x0F]);
    }
    return out;
}

// Strict ASN.1 DER length reader (rejects non-minimal encodings)
inline bool ReadDerLengthStrict(const uint8_t* der, size_t len, size_t& pos, size_t& outLen) {
    if (pos >= len) return false;
    uint8_t first = der[pos++];
    if ((first & 0x80) == 0) {
        outLen = first;
        return pos + outLen <= len;
    }
    size_t nb = first & 0x7F;
    if (nb == 0 || nb > 4 || pos + nb > len) return false;
    // Minimal length encoding: first length byte must not be 0x00
    if (der[pos] == 0x00) return false;
    size_t val = 0;
    for (size_t i = 0; i < nb; ++i) {
        val = (val << 8) | der[pos++];
    }
    // Long form must only be used for lengths >= 128
    if (val < 128) return false;
    if (pos + val > len) return false;
    outLen = val;
    return true;
}

// Parse strict ASN.1 DER ECDSA signature into raw 64-byte (r || s) for P-256
inline bool ParseDerEcdsaSigP256(const uint8_t* der, size_t len, uint8_t raw64[64]) {
    if (!der || len < 8 || der[0] != 0x30) return false;
    size_t pos = 1;
    size_t seqLen = 0;
    if (!ReadDerLengthStrict(der, len, pos, seqLen)) return false;
    if (pos + seqLen != len) return false;

    auto readInt = [&](uint8_t dst[32]) -> bool {
        if (pos >= len || der[pos++] != 0x02) return false;
        size_t intLen = 0;
        if (!ReadDerLengthStrict(der, len, pos, intLen)) return false;
        if (intLen == 0) return false;
        const uint8_t* p = der + pos;
        pos += intLen;

        // Negative integer is forbidden in ECDSA (r, s > 0)
        if (p[0] & 0x80) return false;
        // Leading 0x00 is only valid if followed by a byte with MSB set
        if (intLen > 1 && p[0] == 0x00) {
            if ((p[1] & 0x80) == 0) return false;
            ++p;
            --intLen;
        }
        if (intLen == 0 || intLen > 32) return false;

        // Reject r == 0 or s == 0
        bool allZero = true;
        for (size_t i = 0; i < intLen; ++i) {
            if (p[i] != 0) { allZero = false; break; }
        }
        if (allZero) return false;

        std::memset(dst, 0, 32);
        std::memcpy(dst + (32 - intLen), p, intLen);
        return true;
    };

    return readInt(raw64) && readInt(raw64 + 32) && pos == len;
}

// Verify ECDSA-P256-SHA256 signature against SPKI DER public key
inline bool VerifyEcdsaP256Der(
    const std::vector<uint8_t>& spkiDer,
    const uint8_t* derSig, size_t derSigLen,
    const uint8_t* message, size_t messageLen)
{
    static constexpr uint8_t kSpkiP256Prefix[27] = {
        0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86,
        0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x08, 0x2A,
        0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03,
        0x42, 0x00, 0x04
    };
    if (spkiDer.size() != 91 || std::memcmp(spkiDer.data(), kSpkiP256Prefix, 27) != 0) {
        return false;
    }

    uint8_t rawSig[64]{};
    if (!ParseDerEcdsaSigP256(derSig, derSigLen, rawSig)) {
        return false;
    }

    auto hash = Sha256(message, messageLen);

    std::vector<uint8_t> keyBlob(sizeof(BCRYPT_ECCKEY_BLOB) + 64);
    auto* hdr = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(keyBlob.data());
    hdr->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    hdr->cbKey = 32;
    std::memcpy(keyBlob.data() + sizeof(BCRYPT_ECCKEY_BLOB), spkiDer.data() + 27, 64);

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
    if (!NT_SUCCESS(st)) return false;

    st = BCryptImportKeyPair(hAlg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &hKey, keyBlob.data(), static_cast<ULONG>(keyBlob.size()), 0);
    bool valid = false;
    if (NT_SUCCESS(st)) {
        st = BCryptVerifySignature(hKey, nullptr, hash.data(), static_cast<ULONG>(hash.size()), rawSig, sizeof(rawSig), 0);
        valid = NT_SUCCESS(st);
        BCryptDestroyKey(hKey);
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return valid;
}

// Ephemeral ECDH P-256 keypair (holds CNG handle until destroyed)
class EphemeralEcdhP256 {
public:
    EphemeralEcdhP256() {
        NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg_, BCRYPT_ECDH_P256_ALGORITHM, nullptr, 0);
        if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptOpenAlgorithmProvider(ECDH_P256) failed");
        st = BCryptGenerateKeyPair(hAlg_, &hKey_, 256, 0);
        if (!NT_SUCCESS(st)) {
            Cleanup();
            throw std::runtime_error("BCryptGenerateKeyPair(ECDH_P256) failed");
        }
        st = BCryptFinalizeKeyPair(hKey_, 0);
        if (!NT_SUCCESS(st)) {
            Cleanup();
            throw std::runtime_error("BCryptFinalizeKeyPair(ECDH_P256) failed");
        }
    }

    ~EphemeralEcdhP256() { Cleanup(); }
    EphemeralEcdhP256(const EphemeralEcdhP256&) = delete;
    EphemeralEcdhP256& operator=(const EphemeralEcdhP256&) = delete;

    // Export 65-byte uncompressed X9.62 public key: 0x04 || X(32) || Y(32)
    std::array<uint8_t, 65> ExportPublicKeyUncompressed() const {
        DWORD cbBlob = 0;
        NTSTATUS st = BCryptExportKey(hKey_, nullptr, BCRYPT_ECCPUBLIC_BLOB, nullptr, 0, &cbBlob, 0);
        if (!NT_SUCCESS(st) || cbBlob != sizeof(BCRYPT_ECCKEY_BLOB) + 64) {
            throw std::runtime_error("BCryptExportKey(ECDH) failed");
        }
        std::vector<uint8_t> blob(cbBlob);
        st = BCryptExportKey(hKey_, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(), cbBlob, &cbBlob, 0);
        if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptExportKey(ECDH) read failed");

        std::array<uint8_t, 65> pub{};
        pub[0] = 0x04;
        std::memcpy(pub.data() + 1, blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), 64);
        return pub;
    }

    // Derive 32-byte big-endian ECDH shared secret with peer's 65-byte uncompressed public key
    SecureBytes DeriveSharedSecret(const uint8_t peerPub65[65]) const {
        if (!peerPub65 || peerPub65[0] != 0x04) {
            throw std::runtime_error("Invalid peer ECDH uncompressed public key");
        }
        std::vector<uint8_t> peerBlob(sizeof(BCRYPT_ECCKEY_BLOB) + 64);
        auto* hdr = reinterpret_cast<BCRYPT_ECCKEY_BLOB*>(peerBlob.data());
        hdr->dwMagic = BCRYPT_ECDH_PUBLIC_P256_MAGIC;
        hdr->cbKey = 32;
        std::memcpy(peerBlob.data() + sizeof(BCRYPT_ECCKEY_BLOB), peerPub65 + 1, 64);

        BCRYPT_KEY_HANDLE hPeerKey = nullptr;
        NTSTATUS st = BCryptImportKeyPair(hAlg_, nullptr, BCRYPT_ECCPUBLIC_BLOB, &hPeerKey, peerBlob.data(), static_cast<ULONG>(peerBlob.size()), 0);
        if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptImportKeyPair(peer ECDH) failed");

        BCRYPT_SECRET_HANDLE hSecret = nullptr;
        st = BCryptSecretAgreement(hKey_, hPeerKey, &hSecret, 0);
        BCryptDestroyKey(hPeerKey);
        if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptSecretAgreement failed");

        DWORD cbSecret = 0;
        st = BCryptDeriveKey(hSecret, BCRYPT_KDF_RAW_SECRET, nullptr, nullptr, 0, &cbSecret, 0);
        if (!NT_SUCCESS(st) || cbSecret != 32) {
            BCryptDestroySecret(hSecret);
            throw std::runtime_error("BCryptDeriveKey(RAW_SECRET size) failed");
        }
        SecureBytes secret(cbSecret);
        st = BCryptDeriveKey(hSecret, BCRYPT_KDF_RAW_SECRET, nullptr, secret.data.data(), cbSecret, &cbSecret, 0);
        BCryptDestroySecret(hSecret);
        if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptDeriveKey(RAW_SECRET) failed");

        // Windows CNG BCRYPT_KDF_RAW_SECRET outputs little-endian; reverse to standard big-endian X coordinate
        std::reverse(secret.data.begin(), secret.data.end());
        return secret;
    }

private:
    void Cleanup() {
        if (hKey_) { BCryptDestroyKey(hKey_); hKey_ = nullptr; }
        if (hAlg_) { BCryptCloseAlgorithmProvider(hAlg_, 0); hAlg_ = nullptr; }
    }
    BCRYPT_ALG_HANDLE hAlg_ = nullptr;
    BCRYPT_KEY_HANDLE hKey_ = nullptr;
};

// AES-256-GCM Encrypt -> returns ciphertext || 16-byte tag
inline std::vector<uint8_t> Aes256GcmEncrypt(
    const uint8_t key32[32],
    const uint8_t iv12[12],
    const uint8_t* plaintext, size_t ptLen,
    const uint8_t* aad, size_t aadLen)
{
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0);
    if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptOpenAlgorithmProvider(AES) failed");

    st = BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                           static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_GCM)), 0);
    if (!NT_SUCCESS(st)) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("BCryptSetProperty(GCM) failed");
    }

    st = BCryptGenerateSymmetricKey(hAlg, &hKey, nullptr, 0, const_cast<PUCHAR>(key32), 32, 0);
    if (!NT_SUCCESS(st)) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("BCryptGenerateSymmetricKey(AES) failed");
    }

    std::vector<uint8_t> out(ptLen + 16);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = const_cast<PUCHAR>(iv12);
    authInfo.cbNonce = 12;
    authInfo.pbAuthData = const_cast<PUCHAR>(aad);
    authInfo.cbAuthData = static_cast<ULONG>(aadLen);
    authInfo.pbTag = out.data() + ptLen;
    authInfo.cbTag = 16;

    DWORD cbResult = 0;
    st = BCryptEncrypt(hKey, const_cast<PUCHAR>(plaintext), static_cast<ULONG>(ptLen),
                       &authInfo, nullptr, 0, out.data(), static_cast<ULONG>(ptLen), &cbResult, 0);
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!NT_SUCCESS(st) || cbResult != ptLen) {
        throw std::runtime_error("AES-256-GCM encrypt failed");
    }
    return out;
}

// AES-256-GCM Decrypt from ciphertext || 16-byte tag
inline SecureBytes Aes256GcmDecrypt(
    const uint8_t key32[32],
    const uint8_t iv12[12],
    const uint8_t* ctAndTag, size_t ctAndTagLen,
    const uint8_t* aad, size_t aadLen)
{
    if (ctAndTagLen < 16) throw std::runtime_error("AES-256-GCM ciphertext too short");
    size_t ctLen = ctAndTagLen - 16;

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0);
    if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptOpenAlgorithmProvider(AES) failed");

    st = BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                           static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_GCM)), 0);
    if (!NT_SUCCESS(st)) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("BCryptSetProperty(GCM) failed");
    }

    st = BCryptGenerateSymmetricKey(hAlg, &hKey, nullptr, 0, const_cast<PUCHAR>(key32), 32, 0);
    if (!NT_SUCCESS(st)) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("BCryptGenerateSymmetricKey(AES) failed");
    }

    SecureBytes pt(ctLen);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = const_cast<PUCHAR>(iv12);
    authInfo.cbNonce = 12;
    authInfo.pbAuthData = const_cast<PUCHAR>(aad);
    authInfo.cbAuthData = static_cast<ULONG>(aadLen);
    authInfo.pbTag = const_cast<PUCHAR>(ctAndTag + ctLen);
    authInfo.cbTag = 16;

    DWORD cbResult = 0;
    st = BCryptDecrypt(hKey, const_cast<PUCHAR>(ctAndTag), static_cast<ULONG>(ctLen),
                       &authInfo, nullptr, 0, pt.data.data(), static_cast<ULONG>(ctLen), &cbResult, 0);
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!NT_SUCCESS(st) || cbResult != ctLen) {
        pt.Wipe();
        throw std::runtime_error("AES-256-GCM decrypt/auth failed");
    }
    return pt;
}

// Parse strict RSA-2048 SubjectPublicKeyInfo DER -> modulus & public exponent
inline bool ParseRsaSpkiDer(const std::vector<uint8_t>& der, std::vector<uint8_t>& modulus, std::vector<uint8_t>& exponent) {
    // OID 1.2.840.113549.1.1.1 (rsaEncryption) + ASN.1 NULL
    static constexpr uint8_t kRsaAlgIdContent[13] = {
        0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01,
        0x05, 0x00
    };
    size_t pos = 0;
    auto readTlv = [&](uint8_t expectedTag, size_t& contentEnd) -> bool {
        if (pos >= der.size() || der[pos++] != expectedTag) return false;
        size_t contentLen = 0;
        if (!ReadDerLengthStrict(der.data(), der.size(), pos, contentLen)) return false;
        contentEnd = pos + contentLen;
        return true;
    };

    size_t outerEnd = 0, algEnd = 0, bitStrEnd = 0, rsaSeqEnd = 0, modEnd = 0, expEnd = 0;
    if (!readTlv(0x30, outerEnd) || outerEnd != der.size()) return false;
    if (!readTlv(0x30, algEnd)) return false;
    if (algEnd - pos != sizeof(kRsaAlgIdContent) ||
        std::memcmp(der.data() + pos, kRsaAlgIdContent, sizeof(kRsaAlgIdContent)) != 0) {
        return false;
    }
    pos = algEnd;

    if (!readTlv(0x03, bitStrEnd) || bitStrEnd != outerEnd) return false;
    if (pos >= bitStrEnd || der[pos++] != 0x00) return false; // unused bits = 0
    if (!readTlv(0x30, rsaSeqEnd) || rsaSeqEnd != bitStrEnd) return false;

    if (!readTlv(0x02, modEnd)) return false;
    if (pos >= modEnd || (der[pos] & 0x80)) return false;
    if (modEnd - pos > 1 && der[pos] == 0x00) {
        if ((der[pos + 1] & 0x80) == 0) return false;
        ++pos;
    }
    modulus.assign(der.begin() + pos, der.begin() + modEnd);
    pos = modEnd;

    if (!readTlv(0x02, expEnd) || expEnd != rsaSeqEnd) return false;
    if (pos >= expEnd || (der[pos] & 0x80)) return false;
    if (expEnd - pos > 1 && der[pos] == 0x00) {
        if ((der[pos + 1] & 0x80) == 0) return false;
        ++pos;
    }
    exponent.assign(der.begin() + pos, der.begin() + expEnd);
    return modulus.size() == 256 && !exponent.empty() && exponent.size() <= 4;
}

// RFC 8017 MGF1 with SHA-1 (matches Android Keystore OAEPWithSHA-256AndMGF1Padding)
inline std::vector<uint8_t> Mgf1Sha1(const uint8_t* seed, size_t seedLen, size_t maskLen) {
    std::vector<uint8_t> out;
    out.reserve(maskLen);
    std::vector<uint8_t> buf(seedLen + 4);
    std::memcpy(buf.data(), seed, seedLen);
    for (uint32_t counter = 0; out.size() < maskLen; ++counter) {
        buf[seedLen + 0] = static_cast<uint8_t>((counter >> 24) & 0xFF);
        buf[seedLen + 1] = static_cast<uint8_t>((counter >> 16) & 0xFF);
        buf[seedLen + 2] = static_cast<uint8_t>((counter >> 8) & 0xFF);
        buf[seedLen + 3] = static_cast<uint8_t>(counter & 0xFF);
        auto h = Sha1(buf.data(), buf.size());
        size_t take = std::min(h.size(), maskLen - out.size());
        out.insert(out.end(), h.begin(), h.begin() + take);
    }
    return out;
}

// RSA-2048 OAEP(SHA-256, MGF1-SHA1) encryption — byte-for-byte compatible with Android 11 Keystore
inline std::vector<uint8_t> Rsa2048OaepSha256Mgf1Sha1Encrypt(
    const std::vector<uint8_t>& rsaSpkiDer,
    const uint8_t* msg, size_t msgLen)
{
    constexpr size_t k = 256;     // RSA-2048 modulus bytes
    constexpr size_t hLen = 32;   // SHA-256
    if (msgLen > k - 2 * hLen - 2) {
        throw std::runtime_error("RSA OAEP message too long");
    }

    std::vector<uint8_t> mod, exp;
    if (!ParseRsaSpkiDer(rsaSpkiDer, mod, exp)) {
        throw std::runtime_error("Invalid RSA-2048 SPKI DER");
    }

    // 1. Construct EME-OAEP encoded message EM (256 bytes)
    auto lHash = Sha256(nullptr, 0); // SHA-256("")
    size_t dbLen = k - hLen - 1;     // 223
    std::vector<uint8_t> db(dbLen, 0);
    std::memcpy(db.data(), lHash.data(), hLen);
    db[dbLen - msgLen - 1] = 0x01;
    std::memcpy(db.data() + (dbLen - msgLen), msg, msgLen);

    auto seed = RandomBytes(hLen);
    auto dbMask = Mgf1Sha1(seed.data(), seed.size(), dbLen);
    for (size_t i = 0; i < dbLen; ++i) db[i] ^= dbMask[i];

    auto seedMask = Mgf1Sha1(db.data(), db.size(), hLen);
    for (size_t i = 0; i < hLen; ++i) seed[i] ^= seedMask[i];

    std::vector<uint8_t> em(k, 0);
    em[0] = 0x00;
    std::memcpy(em.data() + 1, seed.data(), hLen);
    std::memcpy(em.data() + 1 + hLen, db.data(), dbLen);

    SecureWipe(seed);
    SecureWipe(db);
    SecureWipe(dbMask);
    SecureWipe(seedMask);

    // 2. Raw RSA public-key exponentiation via CNG BCRYPT_PAD_NONE
    std::vector<uint8_t> keyBlob(sizeof(BCRYPT_RSAKEY_BLOB) + exp.size() + mod.size());
    auto* hdr = reinterpret_cast<BCRYPT_RSAKEY_BLOB*>(keyBlob.data());
    hdr->Magic = BCRYPT_RSAPUBLIC_MAGIC;
    hdr->BitLength = 2048;
    hdr->cbPublicExp = static_cast<ULONG>(exp.size());
    hdr->cbModulus = static_cast<ULONG>(mod.size());
    hdr->cbPrime1 = 0;
    hdr->cbPrime2 = 0;
    std::memcpy(keyBlob.data() + sizeof(BCRYPT_RSAKEY_BLOB), exp.data(), exp.size());
    std::memcpy(keyBlob.data() + sizeof(BCRYPT_RSAKEY_BLOB) + exp.size(), mod.data(), mod.size());

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_RSA_ALGORITHM, nullptr, 0);
    if (!NT_SUCCESS(st)) {
        SecureWipe(em);
        throw std::runtime_error("BCryptOpenAlgorithmProvider(RSA) failed");
    }
    st = BCryptImportKeyPair(hAlg, nullptr, BCRYPT_RSAPUBLIC_BLOB, &hKey, keyBlob.data(), static_cast<ULONG>(keyBlob.size()), 0);
    if (!NT_SUCCESS(st)) {
        SecureWipe(em);
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("BCryptImportKeyPair(RSA) failed");
    }

    std::vector<uint8_t> ct(k);
    DWORD cbResult = 0;
    st = BCryptEncrypt(hKey, em.data(), static_cast<ULONG>(em.size()), nullptr, nullptr, 0,
                       ct.data(), static_cast<ULONG>(ct.size()), &cbResult, BCRYPT_PAD_NONE);
    SecureWipe(em);
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!NT_SUCCESS(st) || cbResult != k) {
        throw std::runtime_error("BCryptEncrypt(RSA raw) failed");
    }
    return ct;
}

// DPAPI LOCAL_MACHINE protect/unprotect
inline std::vector<uint8_t> DpapiProtectMachine(const uint8_t* data, size_t len) {
    DATA_BLOB in{static_cast<DWORD>(len), const_cast<BYTE*>(data)};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"WatchKeyVaultV2", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        throw std::runtime_error("CryptProtectData(LOCAL_MACHINE) failed gle=" + std::to_string(GetLastError()));
    }
    std::vector<uint8_t> result(out.pbData, out.pbData + out.cbData);
    LocalFree(out.pbData);
    return result;
}

inline SecureBytes DpapiUnprotectMachine(const uint8_t* data, size_t len) {
    DATA_BLOB in{static_cast<DWORD>(len), const_cast<BYTE*>(data)};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        throw std::runtime_error("CryptUnprotectData failed gle=" + std::to_string(GetLastError()));
    }
    SecureBytes result;
    result.data.assign(out.pbData, out.pbData + out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return result;
}

inline std::vector<uint8_t> ReadFileBytes(const std::wstring& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) throw std::runtime_error("Failed to open file for reading");
    auto sz = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (sz > 0 && !ifs.read(reinterpret_cast<char*>(buf.data()), sz)) {
        throw std::runtime_error("Failed to read file");
    }
    return buf;
}

inline void WriteFileBytes(const std::wstring& path, const uint8_t* data, size_t len) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) throw std::runtime_error("Failed to open file for writing");
    if (len > 0) ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
    if (!ofs) throw std::runtime_error("Failed to write file");
}

// PC Identity ECDSA P-256 keypair (CNG BCRYPT_ECCPRIVATE_BLOB protected at rest by DPAPI LOCAL_MACHINE)
inline SecureBytes GenerateEcdsaP256PrivateBlob() {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
    if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptOpenAlgorithmProvider(ECDSA_P256) failed");

    st = BCryptGenerateKeyPair(hAlg, &hKey, 256, 0);
    if (NT_SUCCESS(st)) st = BCryptFinalizeKeyPair(hKey, 0);
    if (!NT_SUCCESS(st)) {
        if (hKey) BCryptDestroyKey(hKey);
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("Failed to generate PC ECDSA P-256 keypair");
    }

    DWORD cbBlob = 0;
    st = BCryptExportKey(hKey, nullptr, BCRYPT_ECCPRIVATE_BLOB, nullptr, 0, &cbBlob, 0);
    SecureBytes blob(cbBlob);
    if (NT_SUCCESS(st)) {
        st = BCryptExportKey(hKey, nullptr, BCRYPT_ECCPRIVATE_BLOB, blob.data.data(), cbBlob, &cbBlob, 0);
    }
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!NT_SUCCESS(st) || blob.data.size() != sizeof(BCRYPT_ECCKEY_BLOB) + 96) {
        blob.Wipe();
        throw std::runtime_error("BCryptExportKey(ECDSA_PRIVATE) failed");
    }
    return blob;
}

inline std::array<uint8_t, 65> ExtractEcdsaP256PublicUncompressed(const SecureBytes& privBlob) {
    if (privBlob.data.size() != sizeof(BCRYPT_ECCKEY_BLOB) + 96) {
        throw std::runtime_error("Invalid PC ECDSA P-256 private blob size");
    }
    std::array<uint8_t, 65> pub{};
    pub[0] = 0x04;
    std::memcpy(pub.data() + 1, privBlob.data.data() + sizeof(BCRYPT_ECCKEY_BLOB), 64);
    return pub;
}

inline std::array<uint8_t, 64> SignEcdsaP256Raw64(
    const SecureBytes& privBlob,
    const uint8_t* message, size_t messageLen)
{
    if (privBlob.data.size() != sizeof(BCRYPT_ECCKEY_BLOB) + 96) {
        throw std::runtime_error("Invalid PC ECDSA P-256 private blob");
    }
    auto hash = Sha256(message, messageLen);

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_KEY_HANDLE hKey = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0);
    if (!NT_SUCCESS(st)) throw std::runtime_error("BCryptOpenAlgorithmProvider(ECDSA_P256) failed");

    st = BCryptImportKeyPair(
        hAlg, nullptr, BCRYPT_ECCPRIVATE_BLOB, &hKey,
        const_cast<PUCHAR>(privBlob.data.data()), static_cast<ULONG>(privBlob.data.size()), 0);
    if (!NT_SUCCESS(st)) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        throw std::runtime_error("BCryptImportKeyPair(ECDSA_PRIVATE) failed");
    }

    std::array<uint8_t, 64> rawSig{};
    DWORD cbSig = 0;
    st = BCryptSignHash(hKey, nullptr, hash.data(), static_cast<ULONG>(hash.size()),
                        rawSig.data(), static_cast<ULONG>(rawSig.size()), &cbSig, 0);
    BCryptDestroyKey(hKey);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    if (!NT_SUCCESS(st) || cbSig != 64) {
        throw std::runtime_error("BCryptSignHash(ECDSA_P256) failed");
    }
    return rawSig;
}

inline SecureBytes LoadPcIdentityKey(const std::wstring& path) {
    auto protectedBlob = ReadFileBytes(path);
    return DpapiUnprotectMachine(protectedBlob.data(), protectedBlob.size());
}

inline SecureBytes LoadOrCreatePcIdentityKey(const std::wstring& path) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return LoadPcIdentityKey(path);
    }
    auto privBlob = GenerateEcdsaP256PrivateBlob();
    auto protectedBlob = DpapiProtectMachine(privBlob.data.data(), privBlob.data.size());
    WriteFileBytes(path, protectedBlob.data(), protectedBlob.size());
    return privBlob;
}

inline std::string ReadWindowsMachineGuid() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0,
                      KEY_READ | KEY_WOW64_64KEY, &hKey) != ERROR_SUCCESS) {
        throw std::runtime_error("Failed to open Cryptography registry key for MachineGuid");
    }
    wchar_t buf[128]{};
    DWORD cb = sizeof(buf);
    DWORD type = 0;
    LONG rc = RegQueryValueExW(hKey, L"MachineGuid", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &cb);
    RegCloseKey(hKey);
    if (rc != ERROR_SUCCESS || type != REG_SZ || buf[0] == L'\0') {
        throw std::runtime_error("Failed to read MachineGuid from registry");
    }
    std::string out;
    for (size_t i = 0; buf[i] != L'\0'; ++i) {
        out.push_back(static_cast<char>(buf[i] & 0x7F));
    }
    return out;
}

inline std::string WideToUtf8(const wchar_t* s) {
    if (!s || !*s) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

// Binary vault envelope stored inside DPAPI LOCAL_MACHINE blob (v3: includes userSid for AAD binding)
struct VaultEnvelope {
    std::string identityFingerprint;
    std::string userSid;
    std::array<uint8_t, 12> iv{};
    std::array<uint8_t, 256> wrappedDek{};
    std::vector<uint8_t> ciphertext; // AES-256-GCM(DEK, WatchKeyCredentialPayload) || 16B tag

    std::vector<uint8_t> Serialize() const {
        std::vector<uint8_t> out;
        out.insert(out.end(), {'W', 'K', 'V', '3'});
        uint16_t fpLen = static_cast<uint16_t>(identityFingerprint.size());
        out.push_back(static_cast<uint8_t>((fpLen >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(fpLen & 0xFF));
        out.insert(out.end(), identityFingerprint.begin(), identityFingerprint.end());
        uint16_t sidLen = static_cast<uint16_t>(userSid.size());
        out.push_back(static_cast<uint8_t>((sidLen >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(sidLen & 0xFF));
        out.insert(out.end(), userSid.begin(), userSid.end());
        out.insert(out.end(), iv.begin(), iv.end());
        out.insert(out.end(), wrappedDek.begin(), wrappedDek.end());
        uint32_t ctLen = static_cast<uint32_t>(ciphertext.size());
        out.push_back(static_cast<uint8_t>((ctLen >> 24) & 0xFF));
        out.push_back(static_cast<uint8_t>((ctLen >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((ctLen >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(ctLen & 0xFF));
        out.insert(out.end(), ciphertext.begin(), ciphertext.end());
        return out;
    }

    static VaultEnvelope Deserialize(const uint8_t* buf, size_t len) {
        if (len < 8 || std::memcmp(buf, "WKV3", 4) != 0) {
            throw std::runtime_error("Unsupported or legacy vault format (please re-seal password)");
        }
        size_t pos = 4;
        uint16_t fpLen = static_cast<uint16_t>((buf[pos] << 8) | buf[pos + 1]);
        pos += 2;
        if (pos + fpLen + 2 > len) {
            throw std::runtime_error("Truncated vault envelope (fp)");
        }
        VaultEnvelope env;
        env.identityFingerprint.assign(reinterpret_cast<const char*>(buf + pos), fpLen);
        pos += fpLen;

        uint16_t sidLen = static_cast<uint16_t>((buf[pos] << 8) | buf[pos + 1]);
        pos += 2;
        if (pos + sidLen + 12 + 256 + 4 > len) {
            throw std::runtime_error("Truncated vault envelope (body)");
        }
        env.userSid.assign(reinterpret_cast<const char*>(buf + pos), sidLen);
        pos += sidLen;

        std::memcpy(env.iv.data(), buf + pos, 12);
        pos += 12;
        std::memcpy(env.wrappedDek.data(), buf + pos, 256);
        pos += 256;
        uint32_t ctLen = (static_cast<uint32_t>(buf[pos]) << 24) |
                         (static_cast<uint32_t>(buf[pos + 1]) << 16) |
                         (static_cast<uint32_t>(buf[pos + 2]) << 8) |
                         static_cast<uint32_t>(buf[pos + 3]);
        pos += 4;
        if (pos + ctLen != len) {
            throw std::runtime_error("Invalid vault ciphertext length");
        }
        env.ciphertext.assign(buf + pos, buf + pos + ctLen);
        return env;
    }
};

inline std::string DeviceIdFromFingerprint(const std::string& fp) {
    std::string hex;
    hex.reserve(12);
    for (char c : fp) {
        if (c == '-' || c == ':' || c == ' ') continue;
        if (c >= 'A' && c <= 'F') hex.push_back(static_cast<char>(c - 'A' + 'a'));
        else if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) hex.push_back(c);
        if (hex.size() == 12) break;
    }
    return hex;
}

inline std::string BytesToHexLower(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0F]);
        out.push_back(kHex[data[i] & 0x0F]);
    }
    return out;
}

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

struct VaultDeviceSlot {
    std::string deviceId;
    std::string identityFingerprint;
    std::array<uint8_t, 256> wrappedDek{};
};

// Multi-device vault envelope (WKV4): single AES-256-GCM credential ciphertext + N per-device wrapped DEK slots.
// Also seamlessly reads legacy single-device WKV3 envelopes for zero-disruption upgrades.
struct MultiVaultEnvelope {
    bool isLegacyV3 = false;
    std::string userSid;
    std::array<uint8_t, 12> iv{};
    std::vector<uint8_t> ciphertext;
    std::vector<VaultDeviceSlot> slots;

    const VaultDeviceSlot* FindSlot(const std::string& deviceId, const std::string& fp) const {
        for (const auto& s : slots) {
            if (!deviceId.empty() && s.deviceId == deviceId) return &s;
            if (!fp.empty() && s.identityFingerprint == fp) return &s;
        }
        return nullptr;
    }

    bool RemoveSlot(const std::string& deviceId) {
        auto it = std::remove_if(slots.begin(), slots.end(), [&](const VaultDeviceSlot& s) {
            return s.deviceId == deviceId;
        });
        if (it == slots.end()) return false;
        slots.erase(it, slots.end());
        return true;
    }

    void UpsertSlot(const VaultDeviceSlot& slot) {
        for (auto& s : slots) {
            if (s.deviceId == slot.deviceId) {
                s = slot;
                return;
            }
        }
        slots.push_back(slot);
    }

    std::vector<uint8_t> Serialize() const {
        auto pushU16 = [](std::vector<uint8_t>& out, uint16_t v) {
            out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
            out.push_back(static_cast<uint8_t>(v & 0xFF));
        };
        auto pushU32 = [](std::vector<uint8_t>& out, uint32_t v) {
            out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
            out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
            out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
            out.push_back(static_cast<uint8_t>(v & 0xFF));
        };

        std::vector<uint8_t> out;
        out.insert(out.end(), {'W', 'K', 'V', '4'});
        pushU16(out, static_cast<uint16_t>(userSid.size()));
        out.insert(out.end(), userSid.begin(), userSid.end());
        out.insert(out.end(), iv.begin(), iv.end());
        pushU32(out, static_cast<uint32_t>(ciphertext.size()));
        out.insert(out.end(), ciphertext.begin(), ciphertext.end());
        pushU16(out, static_cast<uint16_t>(slots.size()));
        for (const auto& s : slots) {
            pushU16(out, static_cast<uint16_t>(s.deviceId.size()));
            out.insert(out.end(), s.deviceId.begin(), s.deviceId.end());
            pushU16(out, static_cast<uint16_t>(s.identityFingerprint.size()));
            out.insert(out.end(), s.identityFingerprint.begin(), s.identityFingerprint.end());
            pushU16(out, static_cast<uint16_t>(s.wrappedDek.size()));
            out.insert(out.end(), s.wrappedDek.begin(), s.wrappedDek.end());
        }
        return out;
    }

    static MultiVaultEnvelope DeserializeAny(const uint8_t* buf, size_t len) {
        if (len >= 4 && std::memcmp(buf, "WKV3", 4) == 0) {
            auto v3 = VaultEnvelope::Deserialize(buf, len);
            MultiVaultEnvelope m;
            m.isLegacyV3 = true;
            m.userSid = std::move(v3.userSid);
            m.iv = v3.iv;
            m.ciphertext = std::move(v3.ciphertext);
            VaultDeviceSlot slot;
            slot.deviceId = DeviceIdFromFingerprint(v3.identityFingerprint);
            slot.identityFingerprint = std::move(v3.identityFingerprint);
            slot.wrappedDek = v3.wrappedDek;
            m.slots.push_back(std::move(slot));
            return m;
        }
        if (len < 10 || std::memcmp(buf, "WKV4", 4) != 0) {
            throw std::runtime_error("Unsupported or legacy vault format (please re-seal password)");
        }
        size_t pos = 4;
        auto readU16 = [&](uint16_t& v) -> bool {
            if (pos + 2 > len) return false;
            v = static_cast<uint16_t>((buf[pos] << 8) | buf[pos + 1]);
            pos += 2;
            return true;
        };
        auto readU32 = [&](uint32_t& v) -> bool {
            if (pos + 4 > len) return false;
            v = (static_cast<uint32_t>(buf[pos]) << 24) |
                (static_cast<uint32_t>(buf[pos + 1]) << 16) |
                (static_cast<uint32_t>(buf[pos + 2]) << 8) |
                static_cast<uint32_t>(buf[pos + 3]);
            pos += 4;
            return true;
        };

        MultiVaultEnvelope m;
        uint16_t sidLen = 0;
        if (!readU16(sidLen) || pos + sidLen + 12 + 4 > len) {
            throw std::runtime_error("Truncated WKV4 header");
        }
        m.userSid.assign(reinterpret_cast<const char*>(buf + pos), sidLen);
        pos += sidLen;
        std::memcpy(m.iv.data(), buf + pos, 12);
        pos += 12;

        uint32_t ctLen = 0;
        if (!readU32(ctLen) || pos + ctLen + 2 > len) {
            throw std::runtime_error("Truncated WKV4 ciphertext");
        }
        m.ciphertext.assign(buf + pos, buf + pos + ctLen);
        pos += ctLen;

        uint16_t slotCount = 0;
        if (!readU16(slotCount) || slotCount > 64) {
            throw std::runtime_error("Invalid WKV4 slot count");
        }
        m.slots.reserve(slotCount);
        for (uint16_t i = 0; i < slotCount; ++i) {
            VaultDeviceSlot s;
            uint16_t idLen = 0, fpLen = 0, dekLen = 0;
            if (!readU16(idLen) || pos + idLen > len) throw std::runtime_error("Truncated WKV4 slot id");
            s.deviceId.assign(reinterpret_cast<const char*>(buf + pos), idLen);
            pos += idLen;
            if (!readU16(fpLen) || pos + fpLen > len) throw std::runtime_error("Truncated WKV4 slot fp");
            s.identityFingerprint.assign(reinterpret_cast<const char*>(buf + pos), fpLen);
            pos += fpLen;
            if (!readU16(dekLen) || dekLen != 256 || pos + dekLen > len) throw std::runtime_error("Invalid WKV4 wrappedDek");
            std::memcpy(s.wrappedDek.data(), buf + pos, 256);
            pos += 256;
            m.slots.push_back(std::move(s));
        }
        if (pos != len) {
            throw std::runtime_error("Trailing bytes in WKV4 envelope");
        }
        return m;
    }
};

} // namespace watchkey::crypto
