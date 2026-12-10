#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include "WatchKeyCrypto.h"
#include "WatchKeyDeviceRegistry.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_passed = 0;

void Check(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        std::exit(1);
    }
    ++g_passed;
}

std::vector<uint8_t> EncodeDerInt(const uint8_t raw32[32]) {
    size_t i = 0;
    while (i < 31 && raw32[i] == 0) ++i;
    std::vector<uint8_t> out;
    out.push_back(0x02);
    bool needPad = (raw32[i] & 0x80) != 0;
    size_t len = (32 - i) + (needPad ? 1 : 0);
    out.push_back(static_cast<uint8_t>(len));
    if (needPad) out.push_back(0x00);
    out.insert(out.end(), raw32 + i, raw32 + 32);
    return out;
}

std::vector<uint8_t> Raw64ToDer(const std::array<uint8_t, 64>& raw) {
    auto r = EncodeDerInt(raw.data());
    auto s = EncodeDerInt(raw.data() + 32);
    std::vector<uint8_t> seq;
    seq.push_back(0x30);
    seq.push_back(static_cast<uint8_t>(r.size() + s.size()));
    seq.insert(seq.end(), r.begin(), r.end());
    seq.insert(seq.end(), s.begin(), s.end());
    return seq;
}

std::vector<uint8_t> BuildP256SpkiDer(const std::array<uint8_t, 65>& pub65) {
    static constexpr uint8_t kPrefix[26] = {
        0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86,
        0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x08, 0x2A,
        0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07, 0x03,
        0x42, 0x00
    };
    std::vector<uint8_t> out(kPrefix, kPrefix + sizeof(kPrefix));
    out.insert(out.end(), pub65.begin(), pub65.end());
    return out;
}

void TestStrictDerEcdsa() {
    uint8_t raw[64]{};

    // Valid minimal DER (r=1, s=2)
    const uint8_t valid[] = {0x30, 0x06, 0x02, 0x01, 0x01, 0x02, 0x01, 0x02};
    Check(watchkey::crypto::ParseDerEcdsaSigP256(valid, sizeof(valid), raw), "valid minimal DER");
    Check(raw[31] == 1 && raw[63] == 2, "valid r/s values");

    // Non-minimal sequence length (0x81 0x06) must be rejected
    const uint8_t nonMinLen[] = {0x30, 0x81, 0x06, 0x02, 0x01, 0x01, 0x02, 0x01, 0x02};
    Check(!watchkey::crypto::ParseDerEcdsaSigP256(nonMinLen, sizeof(nonMinLen), raw), "reject non-minimal seq len");

    // r == 0 must be rejected
    const uint8_t zeroR[] = {0x30, 0x06, 0x02, 0x01, 0x00, 0x02, 0x01, 0x02};
    Check(!watchkey::crypto::ParseDerEcdsaSigP256(zeroR, sizeof(zeroR), raw), "reject r == 0");

    // Negative integer (0x80 without leading 0x00) must be rejected
    const uint8_t negInt[] = {0x30, 0x06, 0x02, 0x01, 0x80, 0x02, 0x01, 0x02};
    Check(!watchkey::crypto::ParseDerEcdsaSigP256(negInt, sizeof(negInt), raw), "reject negative integer");

    // Redundant leading zero (0x00 0x01) must be rejected
    const uint8_t extraZero[] = {0x30, 0x07, 0x02, 0x02, 0x00, 0x01, 0x02, 0x01, 0x02};
    Check(!watchkey::crypto::ParseDerEcdsaSigP256(extraZero, sizeof(extraZero), raw), "reject redundant leading zero");

    // Trailing garbage must be rejected
    const uint8_t trailing[] = {0x30, 0x06, 0x02, 0x01, 0x01, 0x02, 0x01, 0x02, 0xFF};
    Check(!watchkey::crypto::ParseDerEcdsaSigP256(trailing, sizeof(trailing), raw), "reject trailing garbage");
}

void TestPcIdentitySignAndVerify() {
    auto privBlob = watchkey::crypto::GenerateEcdsaP256PrivateBlob();
    auto pub65 = watchkey::crypto::ExtractEcdsaP256PublicUncompressed(privBlob);
    auto spkiDer = BuildP256SpkiDer(pub65);

    const std::string msg = "WatchKey pc unwrap v1 test message";
    auto rawSig = watchkey::crypto::SignEcdsaP256Raw64(
        privBlob, reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
    auto derSig = Raw64ToDer(rawSig);

    Check(watchkey::crypto::VerifyEcdsaP256Der(
        spkiDer, derSig.data(), derSig.size(),
        reinterpret_cast<const uint8_t*>(msg.data()), msg.size()),
        "PC ECDSA sign + DER verify roundtrip");

    std::string badMsg = msg;
    badMsg[0] ^= 0x01;
    Check(!watchkey::crypto::VerifyEcdsaP256Der(
        spkiDer, derSig.data(), derSig.size(),
        reinterpret_cast<const uint8_t*>(badMsg.data()), badMsg.size()),
        "PC ECDSA verify rejects tampered message");
}

void TestEcdhHkdfAesGcm() {
    watchkey::crypto::EphemeralEcdhP256 a;
    watchkey::crypto::EphemeralEcdhP256 b;
    auto pubA = a.ExportPublicKeyUncompressed();
    auto pubB = b.ExportPublicKeyUncompressed();

    auto secA = a.DeriveSharedSecret(pubB.data());
    auto secB = b.DeriveSharedSecret(pubA.data());
    Check(secA.data.size() == 32 && secA.data == secB.data, "ECDH P-256 shared secrets match");

    auto salt = watchkey::crypto::RandomBytes(16);
    const char info[] = "WatchKey vault rewrap v1";
    auto keyA = watchkey::crypto::HkdfSha256(
        secA.data.data(), secA.data.size(),
        salt.data(), salt.size(),
        reinterpret_cast<const uint8_t*>(info), std::strlen(info), 32);
    auto keyB = watchkey::crypto::HkdfSha256(
        secB.data.data(), secB.data.size(),
        salt.data(), salt.size(),
        reinterpret_cast<const uint8_t*>(info), std::strlen(info), 32);
    Check(keyA.data == keyB.data, "HKDF-SHA256 derived keys match");

    auto iv = watchkey::crypto::RandomBytes(12);
    const std::string ptStr = "WatchKey secret payload 12345";
    const std::string aadStr = "WatchKey AAD v2";
    auto ct = watchkey::crypto::Aes256GcmEncrypt(
        keyA.data.data(), iv.data(),
        reinterpret_cast<const uint8_t*>(ptStr.data()), ptStr.size(),
        reinterpret_cast<const uint8_t*>(aadStr.data()), aadStr.size());

    auto pt = watchkey::crypto::Aes256GcmDecrypt(
        keyB.data.data(), iv.data(),
        ct.data(), ct.size(),
        reinterpret_cast<const uint8_t*>(aadStr.data()), aadStr.size());
    Check(pt.data.size() == ptStr.size() && std::memcmp(pt.data.data(), ptStr.data(), ptStr.size()) == 0,
          "AES-256-GCM decrypt matches plaintext");

    bool aadFailed = false;
    try {
        const std::string badAad = "WatchKey AAD v2 tampered";
        watchkey::crypto::Aes256GcmDecrypt(
            keyB.data.data(), iv.data(),
            ct.data(), ct.size(),
            reinterpret_cast<const uint8_t*>(badAad.data()), badAad.size());
    } catch (...) {
        aadFailed = true;
    }
    Check(aadFailed, "AES-256-GCM rejects mismatched AAD");
}

void TestStrictRsaSpkiDer() {
    // Build a syntactically valid 2048-bit RSA SPKI DER
    std::vector<uint8_t> mod(256, 0x11);
    mod[0] = 0x81; // MSB set -> requires leading 0x00 in ASN.1 INTEGER
    std::vector<uint8_t> exp = {0x01, 0x00, 0x01};

    std::vector<uint8_t> rsaSeq;
    rsaSeq.push_back(0x02); rsaSeq.push_back(0x82); rsaSeq.push_back(0x01); rsaSeq.push_back(0x01);
    rsaSeq.push_back(0x00);
    rsaSeq.insert(rsaSeq.end(), mod.begin(), mod.end());
    rsaSeq.push_back(0x02); rsaSeq.push_back(0x03);
    rsaSeq.insert(rsaSeq.end(), exp.begin(), exp.end());

    std::vector<uint8_t> rsaSeqTlv = {0x30, 0x82,
        static_cast<uint8_t>((rsaSeq.size() >> 8) & 0xFF),
        static_cast<uint8_t>(rsaSeq.size() & 0xFF)};
    rsaSeqTlv.insert(rsaSeqTlv.end(), rsaSeq.begin(), rsaSeq.end());

    size_t bitStrLen = 1 + rsaSeqTlv.size();
    std::vector<uint8_t> bitStr = {0x03, 0x82,
        static_cast<uint8_t>((bitStrLen >> 8) & 0xFF),
        static_cast<uint8_t>(bitStrLen & 0xFF),
        0x00};
    bitStr.insert(bitStr.end(), rsaSeqTlv.begin(), rsaSeqTlv.end());

    const uint8_t algId[] = {0x30, 0x0D, 0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01, 0x05, 0x00};
    size_t outerLen = sizeof(algId) + bitStr.size();
    std::vector<uint8_t> spki = {0x30, 0x82,
        static_cast<uint8_t>((outerLen >> 8) & 0xFF),
        static_cast<uint8_t>(outerLen & 0xFF)};
    spki.insert(spki.end(), algId, algId + sizeof(algId));
    spki.insert(spki.end(), bitStr.begin(), bitStr.end());

    std::vector<uint8_t> parsedMod, parsedExp;
    Check(watchkey::crypto::ParseRsaSpkiDer(spki, parsedMod, parsedExp), "valid RSA-2048 SPKI DER");
    Check(parsedMod == mod && parsedExp == exp, "parsed RSA modulus & exponent match");

    // Trailing byte must be rejected
    auto withTrail = spki;
    withTrail.push_back(0x00);
    Check(!watchkey::crypto::ParseRsaSpkiDer(withTrail, parsedMod, parsedExp), "reject RSA SPKI with trailing byte");

    // Wrong OID must be rejected
    auto badOid = spki;
    badOid[12] ^= 0x01;
    Check(!watchkey::crypto::ParseRsaSpkiDer(badOid, parsedMod, parsedExp), "reject RSA SPKI with wrong OID");
}

void TestVaultEnvelopeV3AndMachineGuid() {
    auto mg = watchkey::crypto::ReadWindowsMachineGuid();
    Check(mg.size() >= 16, "ReadWindowsMachineGuid returns non-empty GUID");

    watchkey::crypto::VaultEnvelope env;
    env.identityFingerprint = "A4E1-F0AD-93FE-810A-E25F-2D8D-828F-EE45";
    env.userSid = "S-1-5-21-1000-2000-3000-1001";
    env.iv.fill(0xAA);
    env.wrappedDek.fill(0xBB);
    env.ciphertext = {1, 2, 3, 4, 5, 6, 7, 8};

    auto blob = env.Serialize();
    auto parsed = watchkey::crypto::VaultEnvelope::Deserialize(blob.data(), blob.size());
    Check(parsed.identityFingerprint == env.identityFingerprint, "WKV3 fingerprint roundtrip");
    Check(parsed.userSid == env.userSid, "WKV3 userSid roundtrip");
    Check(parsed.iv == env.iv && parsed.wrappedDek == env.wrappedDek && parsed.ciphertext == env.ciphertext,
          "WKV3 payload roundtrip");

    bool legacyRejected = false;
    try {
        blob[3] = '2'; // WKV2
        watchkey::crypto::VaultEnvelope::Deserialize(blob.data(), blob.size());
    } catch (...) {
        legacyRejected = true;
    }
    Check(legacyRejected, "WKV3 deserializer rejects legacy WKV2 magic");
}

void TestMultiVaultWkv4AndRegistry() {
    // 1. WKV4 multi-slot roundtrip & revoke
    watchkey::crypto::MultiVaultEnvelope mv;
    mv.userSid = "S-1-5-21-1000-2000-3000-1001";
    mv.iv.fill(0x55);
    mv.ciphertext = {10, 20, 30, 40, 50, 60};

    watchkey::crypto::VaultDeviceSlot s1;
    s1.deviceId = "a4e1f0ad93fe";
    s1.identityFingerprint = "A4E1-F0AD-93FE-810A-E25F-2D8D-828F-EE45";
    s1.wrappedDek.fill(0x11);

    watchkey::crypto::VaultDeviceSlot s2;
    s2.deviceId = "9f3c2188b01e";
    s2.identityFingerprint = "9F3C-2188-B01E-0001-0002-0003-0004-0005";
    s2.wrappedDek.fill(0x22);

    mv.UpsertSlot(s1);
    mv.UpsertSlot(s2);

    auto blob = mv.Serialize();
    auto parsed = watchkey::crypto::MultiVaultEnvelope::DeserializeAny(blob.data(), blob.size());
    Check(!parsed.isLegacyV3, "WKV4 parsed as non-legacy");
    Check(parsed.slots.size() == 2, "WKV4 has 2 device slots");
    Check(parsed.FindSlot("a4e1f0ad93fe", "") != nullptr, "WKV4 finds slot 1");
    Check(parsed.FindSlot("9f3c2188b01e", "") != nullptr, "WKV4 finds slot 2");
    Check(parsed.RemoveSlot("9f3c2188b01e") && parsed.slots.size() == 1, "WKV4 revokes slot 2");
    Check(parsed.FindSlot("9f3c2188b01e", "") == nullptr, "WKV4 slot 2 no longer present");

    // 2. Legacy WKV3 transparent compatibility via DeserializeAny
    watchkey::crypto::VaultEnvelope v3;
    v3.identityFingerprint = s1.identityFingerprint;
    v3.userSid = mv.userSid;
    v3.iv.fill(0x77);
    v3.wrappedDek.fill(0x33);
    v3.ciphertext = {9, 8, 7, 6};
    auto v3Blob = v3.Serialize();
    auto parsedV3 = watchkey::crypto::MultiVaultEnvelope::DeserializeAny(v3Blob.data(), v3Blob.size());
    Check(parsedV3.isLegacyV3 && parsedV3.slots.size() == 1, "DeserializeAny transparently reads WKV3");
    Check(parsedV3.slots[0].deviceId == "a4e1f0ad93fe", "WKV3 deviceId derived from fingerprint");

    // 3. DeviceRegistry JSON roundtrip & priority sorting
    watchkey::registry::DeviceRegistry reg;
    reg.global.autoLock = true;
    reg.global.autoLockIdleSec = 20;
    watchkey::registry::DeviceEntry phone;
    phone.deviceId = "9f3c2188b01e";
    phone.name = "OPPO Find X8";
    phone.deviceType = "phone";
    phone.address = "AA:BB:CC:DD:EE:FF";
    phone.priority = 50;
    phone.unlockPolicy = "require_biometric";
    phone.participatesAutoLock = false;

    watchkey::registry::DeviceEntry watch;
    watch.deviceId = "a4e1f0ad93fe";
    watch.name = "OPPO Watch X3";
    watch.deviceType = "watch";
    watch.address = "04:24:05:2A:E6:AC";
    watch.priority = 10;
    watch.nearRssi = -58;
    watch.farRssi = -82;

    reg.UpsertDevice(phone);
    reg.UpsertDevice(watch);
    auto json = watchkey::registry::SerializeRegistryJson(reg);
    auto parsedReg = watchkey::registry::ParseRegistryJson(json);
    Check(parsedReg.global.autoLock && parsedReg.global.autoLockIdleSec == 20, "Registry global settings roundtrip");
    Check(parsedReg.devices.size() == 2, "Registry devices count");
    Check(parsedReg.devices[0].deviceId == "a4e1f0ad93fe" && parsedReg.devices[0].PreconnectRssi() == -68,
          "Registry sorted by priority and PreconnectRssi == near - 10");
    Check(parsedReg.devices[1].unlockPolicy == "require_biometric" && !parsedReg.devices[1].participatesAutoLock,
          "Registry phone policy preserved");
}

} // namespace

int main() {
    TestStrictDerEcdsa();
    TestPcIdentitySignAndVerify();
    TestEcdhHkdfAesGcm();
    TestStrictRsaSpkiDer();
    TestVaultEnvelopeV3AndMachineGuid();
    TestMultiVaultWkv4AndRegistry();
    std::cout << "[PASS] WatchKeyCryptoTests: " << g_passed << " assertions passed.\n";
    return 0;
}
