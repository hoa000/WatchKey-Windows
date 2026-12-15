#pragma once

#include "WatchKeyProtocol.h"
#include "WatchKeyCrypto.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace watchkey::registry {

struct GlobalSettings {
    bool autoLock = false;
    int autoLockIdleSec = 15;
    bool autoSubmit = true;
    int postLockCooldownSec = 5;
    int retryCooldownSec = 3;
    int grantTtlSec = 15;
    int maxRttMsSilent = 2000;
    int maxRttMsConfirmed = 15000;
    int maxRttMsBiometric = 20000;
    int watchConfirmTimeoutSec = 12;
    std::wstring vaultPath = WATCHKEY_VAULT_PATH;
    std::wstring pcKeyPath = WATCHKEY_PC_KEY_PATH;
    std::wstring logPath = WATCHKEY_SERVICE_LOG;
};

struct DeviceEntry {
    std::string deviceId;             // 12-char lowercase hex (first 6B of identity fingerprint)
    std::string name;                 // Friendly name, e.g. "OPPO Watch X3"
    std::string deviceType = "watch"; // "watch" | "phone" | "ios"
    std::string transport = "rfcomm"; // "rfcomm" | future: "ble_gatt", "lan_tls"
    std::string address;              // Bluetooth MAC e.g. "04:24:05:2A:E6:AC"
    std::string identityFingerprint;
    std::string idPubFile;            // Relative to C:\ProgramData\WatchKey or absolute
    std::string vaultPubFile;         // Relative to C:\ProgramData\WatchKey or absolute
    bool enabled = true;
    int priority = 10;                // Smaller = higher priority
    std::string unlockPolicy = "silent_or_confirm"; // "silent_or_confirm" | "require_confirm" | "require_biometric"
    int nearRssi = -62;
    int farRssi = -80;
    int nearSamples = 2;
    int farSamples = 4;
    int farTimeoutSec = 10;
    int lockGraceSec = 3;
    bool participatesAutoLock = true;

    int PreconnectRssi() const { return nearRssi - 10; }
};

struct DeviceRegistry {
    int schemaVersion = 1;
    GlobalSettings global;
    std::vector<DeviceEntry> devices;

    DeviceEntry* FindById(const std::string& id) {
        for (auto& d : devices) {
            if (d.deviceId == id) return &d;
        }
        return nullptr;
    }

    const DeviceEntry* FindById(const std::string& id) const {
        for (const auto& d : devices) {
            if (d.deviceId == id) return &d;
        }
        return nullptr;
    }

    void UpsertDevice(const DeviceEntry& entry) {
        for (auto& d : devices) {
            if (d.deviceId == entry.deviceId) {
                d = entry;
                return;
            }
        }
        devices.push_back(entry);
    }

    bool RemoveDevice(const std::string& id) {
        auto it = std::remove_if(devices.begin(), devices.end(), [&](const DeviceEntry& d) {
            return d.deviceId == id;
        });
        if (it == devices.end()) return false;
        devices.erase(it, devices.end());
        return true;
    }

    void SortByPriority() {
        std::stable_sort(devices.begin(), devices.end(), [](const DeviceEntry& a, const DeviceEntry& b) {
            return a.priority < b.priority;
        });
    }
};

inline std::wstring ResolveDataFilePath(const std::string& relOrAbs, const std::wstring& dataDir = WATCHKEY_DATA_DIR) {
    std::wstring w = watchkey::crypto::Utf8ToWide(relOrAbs);
    if (w.size() >= 2 && (w[1] == L':' || (w[0] == L'\\' && w[1] == L'\\'))) {
        return w;
    }
    for (auto& ch : w) {
        if (ch == L'/') ch = L'\\';
    }
    if (dataDir.empty()) return w;
    if (dataDir.back() == L'\\') return dataDir + w;
    return dataDir + L"\\" + w;
}

namespace detail {

inline std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c >= 0x20) out.push_back(static_cast<char>(c));
    }
    return out;
}

class MiniJson {
public:
    explicit MiniJson(const std::string& src) : s_(src) {}

    void SkipWs() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\r' || s_[p_] == '\n')) ++p_;
    }

    bool Consume(char ch) {
        SkipWs();
        if (p_ < s_.size() && s_[p_] == ch) { ++p_; return true; }
        return false;
    }

    char Peek() {
        SkipWs();
        return p_ < s_.size() ? s_[p_] : '\0';
    }

    std::string ParseString() {
        SkipWs();
        if (p_ >= s_.size() || s_[p_] != '"') throw std::runtime_error("JSON expected string");
        ++p_;
        std::string out;
        while (p_ < s_.size()) {
            char c = s_[p_++];
            if (c == '"') return out;
            if (c == '\\' && p_ < s_.size()) {
                char e = s_[p_++];
                if (e == '"' || e == '\\' || e == '/') out.push_back(e);
                else if (e == 'n') out.push_back('\n');
                else if (e == 'r') out.push_back('\r');
                else if (e == 't') out.push_back('\t');
                else out.push_back(e);
            } else {
                out.push_back(c);
            }
        }
        throw std::runtime_error("JSON unterminated string");
    }

    int ParseInt() {
        SkipWs();
        size_t start = p_;
        if (p_ < s_.size() && (s_[p_] == '-' || s_[p_] == '+')) ++p_;
        while (p_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[p_]))) ++p_;
        if (p_ == start) throw std::runtime_error("JSON expected int");
        return std::stoi(s_.substr(start, p_ - start));
    }

    bool ParseBool() {
        SkipWs();
        if (s_.compare(p_, 4, "true") == 0) { p_ += 4; return true; }
        if (s_.compare(p_, 5, "false") == 0) { p_ += 5; return false; }
        throw std::runtime_error("JSON expected bool");
    }

    void SkipValue() {
        char c = Peek();
        if (c == '"') {
            (void)ParseString();
        } else if (c == '{') {
            Consume('{');
            if (!Consume('}')) {
                for (;;) {
                    (void)ParseString();
                    if (!Consume(':')) throw std::runtime_error("JSON expected ':'");
                    SkipValue();
                    if (Consume('}')) break;
                    if (!Consume(',')) throw std::runtime_error("JSON expected ',' or '}'");
                }
            }
        } else if (c == '[') {
            Consume('[');
            if (!Consume(']')) {
                for (;;) {
                    SkipValue();
                    if (Consume(']')) break;
                    if (!Consume(',')) throw std::runtime_error("JSON expected ',' or ']'");
                }
            }
        } else {
            while (p_ < s_.size() && s_[p_] != ',' && s_[p_] != '}' && s_[p_] != ']' &&
                   s_[p_] != ' ' && s_[p_] != '\r' && s_[p_] != '\n' && s_[p_] != '\t') {
                ++p_;
            }
        }
    }

private:
    const std::string& s_;
    size_t p_ = 0;
};

} // namespace detail

inline std::string SerializeRegistryJson(const DeviceRegistry& reg) {
    using detail::JsonEscape;
    std::ostringstream os;
    os << "{\n";
    os << "  \"schema_version\": " << reg.schemaVersion << ",\n";
    os << "  \"global\": {\n";
    os << "    \"auto_lock\": " << (reg.global.autoLock ? "true" : "false") << ",\n";
    os << "    \"auto_lock_idle_sec\": " << reg.global.autoLockIdleSec << ",\n";
    os << "    \"auto_submit\": " << (reg.global.autoSubmit ? "true" : "false") << ",\n";
    os << "    \"post_lock_cooldown_sec\": " << reg.global.postLockCooldownSec << ",\n";
    os << "    \"retry_cooldown_sec\": " << reg.global.retryCooldownSec << ",\n";
    os << "    \"grant_ttl_sec\": " << reg.global.grantTtlSec << ",\n";
    os << "    \"max_rtt_ms_silent\": " << reg.global.maxRttMsSilent << ",\n";
    os << "    \"max_rtt_ms_confirmed\": " << reg.global.maxRttMsConfirmed << ",\n";
    os << "    \"max_rtt_ms_biometric\": " << reg.global.maxRttMsBiometric << ",\n";
    os << "    \"watch_confirm_timeout_sec\": " << reg.global.watchConfirmTimeoutSec << "\n";
    os << "  },\n";
    os << "  \"devices\": [\n";
    for (size_t i = 0; i < reg.devices.size(); ++i) {
        const auto& d = reg.devices[i];
        os << "    {\n";
        os << "      \"device_id\": \"" << JsonEscape(d.deviceId) << "\",\n";
        os << "      \"name\": \"" << JsonEscape(d.name) << "\",\n";
        os << "      \"device_type\": \"" << JsonEscape(d.deviceType) << "\",\n";
        os << "      \"transport\": \"" << JsonEscape(d.transport) << "\",\n";
        os << "      \"address\": \"" << JsonEscape(d.address) << "\",\n";
        os << "      \"identity_fingerprint\": \"" << JsonEscape(d.identityFingerprint) << "\",\n";
        os << "      \"id_pub_file\": \"" << JsonEscape(d.idPubFile) << "\",\n";
        os << "      \"vault_pub_file\": \"" << JsonEscape(d.vaultPubFile) << "\",\n";
        os << "      \"enabled\": " << (d.enabled ? "true" : "false") << ",\n";
        os << "      \"priority\": " << d.priority << ",\n";
        os << "      \"unlock_policy\": \"" << JsonEscape(d.unlockPolicy) << "\",\n";
        os << "      \"near_rssi\": " << d.nearRssi << ",\n";
        os << "      \"far_rssi\": " << d.farRssi << ",\n";
        os << "      \"near_samples\": " << d.nearSamples << ",\n";
        os << "      \"far_samples\": " << d.farSamples << ",\n";
        os << "      \"far_timeout_sec\": " << d.farTimeoutSec << ",\n";
        os << "      \"lock_grace_sec\": " << d.lockGraceSec << ",\n";
        os << "      \"participates_auto_lock\": " << (d.participatesAutoLock ? "true" : "false") << "\n";
        os << "    }" << (i + 1 < reg.devices.size() ? "," : "") << "\n";
    }
    os << "  ]\n";
    os << "}\n";
    return os.str();
}

inline DeviceRegistry ParseRegistryJson(const std::string& jsonText) {
    // Strip UTF-8 BOM if present
    std::string clean = jsonText;
    if (clean.size() >= 3 &&
        static_cast<unsigned char>(clean[0]) == 0xEF &&
        static_cast<unsigned char>(clean[1]) == 0xBB &&
        static_cast<unsigned char>(clean[2]) == 0xBF) {
        clean.erase(0, 3);
    }

    detail::MiniJson jp(clean);
    DeviceRegistry reg;
    if (!jp.Consume('{')) throw std::runtime_error("devices.json must start with '{'");
    if (!jp.Consume('}')) {
        for (;;) {
            std::string key = jp.ParseString();
            if (!jp.Consume(':')) throw std::runtime_error("devices.json expected ':'");
            if (key == "schema_version") {
                reg.schemaVersion = jp.ParseInt();
            } else if (key == "global") {
                if (!jp.Consume('{')) throw std::runtime_error("global must be object");
                if (!jp.Consume('}')) {
                    for (;;) {
                        std::string gk = jp.ParseString();
                        if (!jp.Consume(':')) throw std::runtime_error("global expected ':'");
                        if (gk == "auto_lock") reg.global.autoLock = jp.ParseBool();
                        else if (gk == "auto_lock_idle_sec") reg.global.autoLockIdleSec = std::max(0, jp.ParseInt());
                        else if (gk == "auto_submit") reg.global.autoSubmit = jp.ParseBool();
                        else if (gk == "post_lock_cooldown_sec") reg.global.postLockCooldownSec = std::max(0, jp.ParseInt());
                        else if (gk == "retry_cooldown_sec") reg.global.retryCooldownSec = std::max(1, jp.ParseInt());
                        else if (gk == "grant_ttl_sec") reg.global.grantTtlSec = std::max(5, jp.ParseInt());
                        else if (gk == "max_rtt_ms_silent") reg.global.maxRttMsSilent = std::max(500, jp.ParseInt());
                        else if (gk == "max_rtt_ms_confirmed") reg.global.maxRttMsConfirmed = std::max(2000, jp.ParseInt());
                        else if (gk == "max_rtt_ms_biometric") reg.global.maxRttMsBiometric = std::max(2000, jp.ParseInt());
                        else if (gk == "watch_confirm_timeout_sec") reg.global.watchConfirmTimeoutSec = std::clamp(jp.ParseInt(), 5, 60);
                        else jp.SkipValue();
                        if (jp.Consume('}')) break;
                        if (!jp.Consume(',')) throw std::runtime_error("global expected ',' or '}'");
                    }
                }
            } else if (key == "devices") {
                if (!jp.Consume('[')) throw std::runtime_error("devices must be array");
                if (!jp.Consume(']')) {
                    for (;;) {
                        DeviceEntry d;
                        if (!jp.Consume('{')) throw std::runtime_error("device entry must be object");
                        if (!jp.Consume('}')) {
                            for (;;) {
                                std::string dk = jp.ParseString();
                                if (!jp.Consume(':')) throw std::runtime_error("device expected ':'");
                                if (dk == "device_id") d.deviceId = jp.ParseString();
                                else if (dk == "name") d.name = jp.ParseString();
                                else if (dk == "device_type") d.deviceType = jp.ParseString();
                                else if (dk == "transport") d.transport = jp.ParseString();
                                else if (dk == "address") d.address = jp.ParseString();
                                else if (dk == "identity_fingerprint") d.identityFingerprint = jp.ParseString();
                                else if (dk == "id_pub_file") d.idPubFile = jp.ParseString();
                                else if (dk == "vault_pub_file") d.vaultPubFile = jp.ParseString();
                                else if (dk == "enabled") d.enabled = jp.ParseBool();
                                else if (dk == "priority") d.priority = jp.ParseInt();
                                else if (dk == "unlock_policy") d.unlockPolicy = jp.ParseString();
                                else if (dk == "near_rssi") d.nearRssi = jp.ParseInt();
                                else if (dk == "far_rssi") d.farRssi = jp.ParseInt();
                                else if (dk == "near_samples") d.nearSamples = std::max(1, jp.ParseInt());
                                else if (dk == "far_samples") d.farSamples = std::max(1, jp.ParseInt());
                                else if (dk == "far_timeout_sec") d.farTimeoutSec = std::max(3, jp.ParseInt());
                                else if (dk == "lock_grace_sec") d.lockGraceSec = std::max(0, jp.ParseInt());
                                else if (dk == "participates_auto_lock") d.participatesAutoLock = jp.ParseBool();
                                else jp.SkipValue();
                                if (jp.Consume('}')) break;
                                if (!jp.Consume(',')) throw std::runtime_error("device expected ',' or '}'");
                            }
                        }
                        if (!d.deviceId.empty()) {
                            reg.devices.push_back(std::move(d));
                        }
                        if (jp.Consume(']')) break;
                        if (!jp.Consume(',')) throw std::runtime_error("devices expected ',' or ']'");
                    }
                }
            } else {
                jp.SkipValue();
            }
            if (jp.Consume('}')) break;
            if (!jp.Consume(',')) throw std::runtime_error("devices.json expected ',' or '}'");
        }
    }
    reg.SortByPriority();
    return reg;
}

inline void SaveRegistryFile(const DeviceRegistry& reg, const std::wstring& path = WATCHKEY_DEVICES_JSON_PATH) {
    std::string json = SerializeRegistryJson(reg);
    std::wstring tmp = path + L".tmp";
    watchkey::crypto::WriteFileBytes(tmp, reinterpret_cast<const uint8_t*>(json.data()), json.size());
    MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

inline DeviceRegistry LoadRegistryFile(const std::wstring& path = WATCHKEY_DEVICES_JSON_PATH) {
    auto bytes = watchkey::crypto::ReadFileBytes(path);
    std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return ParseRegistryJson(text);
}

// Smooth zero-disruption migration from legacy single-device config.ini to devices.json
inline DeviceRegistry LoadOrMigrateRegistry(
    const std::wstring& registryPath = WATCHKEY_DEVICES_JSON_PATH,
    const std::wstring& legacyIniPath = WATCHKEY_CONFIG_PATH)
{
    DWORD attrs = GetFileAttributesW(registryPath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return LoadRegistryFile(registryPath);
    }

    auto readStr = [&](const wchar_t* key, const std::wstring& defVal) -> std::wstring {
        wchar_t buf[512]{};
        GetPrivateProfileStringW(L"WatchKey", key, defVal.c_str(), buf, static_cast<DWORD>(std::size(buf)), legacyIniPath.c_str());
        return buf;
    };
    auto readInt = [&](const wchar_t* key, int defVal) -> int {
        return static_cast<int>(GetPrivateProfileIntW(L"WatchKey", key, defVal, legacyIniPath.c_str()));
    };

    DeviceRegistry reg;
    reg.global.autoLock = readInt(L"auto_lock", 0) != 0;
    reg.global.autoLockIdleSec = std::max(0, readInt(L"auto_lock_idle_sec", 15));
    reg.global.autoSubmit = readInt(L"auto_submit", 1) != 0;
    reg.global.postLockCooldownSec = std::max(0, readInt(L"post_lock_cooldown_sec", 5));
    reg.global.retryCooldownSec = std::max(1, readInt(L"retry_cooldown_sec", 3));
    reg.global.grantTtlSec = std::max(5, readInt(L"grant_ttl_sec", 15));
    reg.global.maxRttMsSilent = std::max(500, readInt(L"max_rtt_ms", 2000));
    reg.global.vaultPath = readStr(L"vault_path", WATCHKEY_VAULT_PATH);

    std::wstring addrW = readStr(L"watch_bt_addr", L"");
    std::wstring idPubW = readStr(L"id_pub_path", WATCHKEY_ID_PUB_PATH);
    if (!addrW.empty() || GetFileAttributesW(idPubW.c_str()) != INVALID_FILE_ATTRIBUTES) {
        DeviceEntry d;
        d.name = "OPPO Watch";
        d.deviceType = "watch";
        d.transport = "rfcomm";
        d.address = watchkey::crypto::WideToUtf8(addrW.c_str());
        d.idPubFile = watchkey::crypto::WideToUtf8(idPubW.c_str());
        d.vaultPubFile = watchkey::crypto::WideToUtf8(WATCHKEY_VAULT_PUB_PATH);
        d.enabled = true;
        d.priority = 10;
        d.unlockPolicy = "silent_or_confirm";
        d.nearRssi = readInt(L"near_rssi", -62);
        d.farRssi = readInt(L"far_rssi", -80);
        d.nearSamples = std::max(1, readInt(L"near_samples", 2));
        d.farSamples = std::max(1, readInt(L"far_samples", 4));
        d.farTimeoutSec = std::max(3, readInt(L"far_timeout_sec", 10));
        d.lockGraceSec = std::max(0, readInt(L"lock_grace_sec", 3));
        d.participatesAutoLock = true;

        try {
            auto idPub = watchkey::crypto::ReadFileBytes(idPubW);
            d.identityFingerprint = watchkey::crypto::CalculateFingerprint(idPub);
            d.deviceId = watchkey::crypto::DeviceIdFromFingerprint(d.identityFingerprint);
        } catch (...) {
            d.deviceId = "legacy000001";
        }
        reg.devices.push_back(std::move(d));
    }

    try {
        SaveRegistryFile(reg, registryPath);
    } catch (...) {
        // Non-fatal if read-only context
    }
    return reg;
}

} // namespace watchkey::registry
