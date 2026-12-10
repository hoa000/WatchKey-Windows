#pragma once

#include "WatchKeyTransport.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.Rfcomm.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>

#include <chrono>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace watchkey::rfcomm {

constexpr winrt::guid kRfcommWinrtUuid{
    0x7d2a0021, 0x8f3b, 0x4c91, {0xa2, 0xd0, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc}
};

using ExchangeResult = watchkey::transport::ExchangeResult;

class RfcommClient final : public watchkey::transport::ITransport {
public:
    explicit RfcommClient(uint64_t btAddr) : btAddr_(btAddr) {}
    ~RfcommClient() override { CloseAll(); }

    RfcommClient(const RfcommClient&) = delete;
    RfcommClient& operator=(const RfcommClient&) = delete;

    const char* TypeName() const override { return "rfcomm"; }

    void ClosePreconnected() override {
        std::lock_guard<std::mutex> lock(mu_);
        DisposePreSocketLocked();
    }

    void CloseAll() override {
        std::lock_guard<std::mutex> lock(mu_);
        DisposeServiceLocked();
    }

    bool Preconnect() override {
        std::lock_guard<std::mutex> lock(mu_);
        try {
            if (preSocket_) {
                auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - preConnectedAt_).count();
                if (age < 12000) {
                    return true;
                }
                DisposePreSocketLocked();
            }
            if (!EnsureServiceLocked(false)) {
                return false;
            }
            winrt::Windows::Networking::Sockets::StreamSocket sock;
            sock.ConnectAsync(
                service_.ConnectionHostName(),
                service_.ConnectionServiceName(),
                winrt::Windows::Networking::Sockets::SocketProtectionLevel::BluetoothEncryptionAllowNullAuthentication
            ).get();
            preSocket_ = std::move(sock);
            preConnectedAt_ = std::chrono::steady_clock::now();
            return true;
        } catch (...) {
            DisposePreSocketLocked();
            return false;
        }
    }

    ExchangeResult Exchange(uint8_t op, const std::vector<uint8_t>& payload, int64_t maxRttMs = 0) override {
        std::lock_guard<std::mutex> lock(mu_);
        ExchangeResult res;

        for (int attempt = 0; attempt < 2; ++attempt) {
            winrt::Windows::Networking::Sockets::StreamSocket sock{nullptr};
            bool fromPre = false;
            auto tConnStart = std::chrono::steady_clock::now();

            try {
                if (attempt == 0 && preSocket_) {
                    auto age = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - preConnectedAt_).count();
                    if (age < 15000) {
                        sock = std::move(preSocket_);
                        preSocket_ = nullptr;
                        fromPre = true;
                    } else {
                        DisposePreSocketLocked();
                    }
                }

                if (!sock) {
                    if (!EnsureServiceLocked(attempt > 0)) {
                        res.error = "RFCOMM service not found";
                        continue;
                    }
                    sock = winrt::Windows::Networking::Sockets::StreamSocket();
                    sock.ConnectAsync(
                        service_.ConnectionHostName(),
                        service_.ConnectionServiceName(),
                        winrt::Windows::Networking::Sockets::SocketProtectionLevel::BluetoothEncryptionAllowNullAuthentication
                    ).get();
                }

                res.reusedPreconnect = fromPre;
                res.connectMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - tConnStart).count();

                auto tRttStart = std::chrono::steady_clock::now();
                winrt::Windows::Storage::Streams::DataWriter writer(sock.OutputStream());
                winrt::Windows::Storage::Streams::DataReader reader(sock.InputStream());
                writer.ByteOrder(winrt::Windows::Storage::Streams::ByteOrder::BigEndian);
                reader.ByteOrder(winrt::Windows::Storage::Streams::ByteOrder::BigEndian);

                writer.WriteUInt16(static_cast<uint16_t>(1 + payload.size()));
                writer.WriteByte(op);
                if (!payload.empty()) {
                    writer.WriteBytes(payload);
                }
                writer.StoreAsync().get();

                if (reader.LoadAsync(2).get() < 2) {
                    throw std::runtime_error("Truncated RFCOMM response header");
                }
                uint16_t respLen = reader.ReadUInt16();
                if (respLen == 0 || reader.LoadAsync(respLen).get() < respLen) {
                    throw std::runtime_error("Truncated RFCOMM response body");
                }

                uint8_t status = reader.ReadByte();
                std::vector<uint8_t> respData(respLen - 1);
                if (!respData.empty()) {
                    reader.ReadBytes(respData);
                }
                res.rttMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - tRttStart).count();

                writer.DetachStream();
                reader.DetachStream();
                sock.Close();

                res.status = status;
                res.data = std::move(respData);
                if (status != 0) {
                    res.ok = false;
                    res.error = (status == 1)
                        ? "Watch rejected request (off-body/locked/user denied)"
                        : ("Watch returned status=" + std::to_string(status));
                    return res;
                }
                if (maxRttMs > 0 && res.rttMs > maxRttMs) {
                    res.ok = false;
                    res.error = "RFCOMM RTT exceeded limit (" + std::to_string(res.rttMs) + "ms > " + std::to_string(maxRttMs) + "ms)";
                    return res;
                }
                res.ok = true;
                return res;
            } catch (winrt::hresult_error const& ex) {
                if (sock) { try { sock.Close(); } catch (...) {} }
                if (!fromPre) DisposeServiceLocked();
                res.error = "WinRT error hr=" + std::to_string(static_cast<int32_t>(ex.code()));
            } catch (std::exception const& ex) {
                if (sock) { try { sock.Close(); } catch (...) {} }
                if (!fromPre) DisposeServiceLocked();
                res.error = ex.what();
            }
        }
        return res;
    }

private:
    void DisposePreSocketLocked() {
        if (preSocket_) {
            try { preSocket_.Close(); } catch (...) {}
            preSocket_ = nullptr;
        }
    }

    void DisposeServiceLocked() {
        DisposePreSocketLocked();
        if (service_) {
            try { service_.Close(); } catch (...) {}
            service_ = nullptr;
        }
        if (device_) {
            try { device_.Close(); } catch (...) {}
            device_ = nullptr;
        }
    }

    bool EnsureServiceLocked(bool forceUncached) {
        if (!forceUncached && device_ && service_) {
            return true;
        }
        DisposeServiceLocked();

        auto dev = winrt::Windows::Devices::Bluetooth::BluetoothDevice::FromBluetoothAddressAsync(btAddr_).get();
        if (!dev) return false;

        auto svcId = winrt::Windows::Devices::Bluetooth::Rfcomm::RfcommServiceId::FromUuid(kRfcommWinrtUuid);
        auto cacheMode = forceUncached
            ? winrt::Windows::Devices::Bluetooth::BluetoothCacheMode::Uncached
            : winrt::Windows::Devices::Bluetooth::BluetoothCacheMode::Cached;

        auto res = dev.GetRfcommServicesForIdAsync(svcId, cacheMode).get();
        if (!forceUncached &&
            (res.Error() != winrt::Windows::Devices::Bluetooth::BluetoothError::Success || res.Services().Size() == 0)) {
            res = dev.GetRfcommServicesForIdAsync(svcId, winrt::Windows::Devices::Bluetooth::BluetoothCacheMode::Uncached).get();
        }
        if (res.Error() != winrt::Windows::Devices::Bluetooth::BluetoothError::Success || res.Services().Size() == 0) {
            dev.Close();
            return false;
        }
        device_ = std::move(dev);
        service_ = res.Services().GetAt(0);
        return true;
    }

    uint64_t btAddr_;
    std::mutex mu_;
    winrt::Windows::Devices::Bluetooth::BluetoothDevice device_{nullptr};
    winrt::Windows::Devices::Bluetooth::Rfcomm::RfcommDeviceService service_{nullptr};
    winrt::Windows::Networking::Sockets::StreamSocket preSocket_{nullptr};
    std::chrono::steady_clock::time_point preConnectedAt_{};
};

} // namespace watchkey::rfcomm
