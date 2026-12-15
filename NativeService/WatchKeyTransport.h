#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace watchkey::transport {

struct ExchangeResult {
    bool ok = false;
    uint8_t status = 0xFF;
    int64_t connectMs = 0;
    int64_t rttMs = 0;
    bool reusedPreconnect = false;
    std::vector<uint8_t> data;
    std::string error;
};

// Thin transport abstraction decoupling WatchKey framing (AUTH / UNWRAP / VAULTPUB)
// from underlying channel (Classic BT RFCOMM today; BLE GATT for iOS or LAN TLS in future).
class ITransport {
public:
    virtual ~ITransport() = default;
    virtual const char* TypeName() const = 0;
    virtual bool Preconnect() = 0;
    virtual ExchangeResult Exchange(uint8_t op, const std::vector<uint8_t>& payload, int64_t maxRttMs = 0) = 0;
    virtual void ClosePreconnected() = 0;
    virtual void CancelInFlight() {}
    virtual void CloseAll() = 0;
};

} // namespace watchkey::transport
