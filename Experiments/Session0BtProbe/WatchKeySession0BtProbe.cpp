#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <winsock2.h>
#include <ws2bth.h>
#include <windows.h>
#include <wincrypt.h>
#include <sddl.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Devices.Bluetooth.Rfcomm.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::Advertisement;
using namespace winrt::Windows::Devices::Bluetooth::Rfcomm;
using namespace winrt::Windows::Networking::Sockets;
using namespace winrt::Windows::Storage::Streams;

namespace {

constexpr wchar_t kServiceName[] = L"WatchKeySession0BtProbe";
constexpr wchar_t kLogDir[] = L"C:\\ProgramData\\WatchKey";
constexpr wchar_t kLogPath[] = L"C:\\ProgramData\\WatchKey\\session0-bt-probe.log";
constexpr uint64_t kDefaultWatchBtAddr = 0x0424052AE6ACULL;

// 7d2a0001-8f3b-4c91-a2d0-123456789abc
constexpr guid kBleServiceUuid{
    0x7d2a0001, 0x8f3b, 0x4c91, {0xa2, 0xd0, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc}
};

// 7d2a0021-8f3b-4c91-a2d0-123456789abc
constexpr GUID kRfcommServiceGuid{
    0x7d2a0021, 0x8f3b, 0x4c91, {0xa2, 0xd0, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc}
};

constexpr guid kRfcommServiceWinrtGuid{
    0x7d2a0021, 0x8f3b, 0x4c91, {0xa2, 0xd0, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc}
};

std::mutex g_logMutex;
bool g_consoleMode = false;
SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
SERVICE_STATUS g_serviceStatus{};
HANDLE g_stopEvent = nullptr;

std::string CurrentTimestamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[64];
    std::snprintf(
        buf, sizeof(buf),
        "%04u-%02u-%02u %02u:%02u:%02u.%03u",
        st.wYear, st.wMonth, st.wDay,
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds
    );
    return buf;
}

void LogLine(const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    CreateDirectoryW(kLogDir, nullptr);
    std::string line = "[" + CurrentTimestamp() + "] " + msg + "\n";
    if (g_consoleMode) {
        std::fwrite(line.data(), 1, line.size(), stdout);
        std::fflush(stdout);
    }
    std::ofstream ofs(kLogPath, std::ios::app | std::ios::binary);
    if (ofs) {
        ofs.write(line.data(), static_cast<std::streamsize>(line.size()));
    }
}

std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string FormatBtAddr(uint64_t addr) {
    char buf[32];
    std::snprintf(
        buf, sizeof(buf),
        "%02llX:%02llX:%02llX:%02llX:%02llX:%02llX",
        (addr >> 40) & 0xFF, (addr >> 32) & 0xFF, (addr >> 24) & 0xFF,
        (addr >> 16) & 0xFF, (addr >> 8) & 0xFF, addr & 0xFF
    );
    return buf;
}

void LogProcessIdentity() {
    DWORD pid = GetCurrentProcessId();
    DWORD sessionId = 0xFFFFFFFF;
    ProcessIdToSessionId(pid, &sessionId);

    wchar_t userBuf[256]{};
    DWORD userLen = static_cast<DWORD>(std::size(userBuf));
    GetUserNameW(userBuf, &userLen);

    std::ostringstream oss;
    oss << "Identity: PID=" << pid
        << " SessionId=" << sessionId
        << " User=" << WideToUtf8(userBuf)
        << " Mode=" << (g_consoleMode ? "console" : "service");
    LogLine(oss.str());
}

void ProbeDpapiLocalMachine() {
    const std::string sample = "watchkey-session0-dpapi-test-v1";
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(sample.data()));
    inBlob.cbData = static_cast<DWORD>(sample.size());

    DATA_BLOB encBlob{};
    if (!CryptProtectData(&inBlob, L"WatchKeyProbe", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN, &encBlob)) {
        LogLine("DPAPI LOCAL_MACHINE: CryptProtectData FAILED gle=" + std::to_string(GetLastError()));
        return;
    }

    DATA_BLOB decBlob{};
    BOOL ok = CryptUnprotectData(&encBlob, nullptr, nullptr, nullptr, nullptr,
                                 CRYPTPROTECT_UI_FORBIDDEN, &decBlob);
    DWORD decGle = GetLastError();
    LocalFree(encBlob.pbData);

    if (!ok) {
        LogLine("DPAPI LOCAL_MACHINE: CryptUnprotectData FAILED gle=" + std::to_string(decGle));
        return;
    }

    std::string roundtrip(reinterpret_cast<const char*>(decBlob.pbData), decBlob.cbData);
    SecureZeroMemory(decBlob.pbData, decBlob.cbData);
    LocalFree(decBlob.pbData);

    LogLine(std::string("DPAPI LOCAL_MACHINE: ") + (roundtrip == sample ? "OK (roundtrip matched)" : "MISMATCH"));
}

void ProbeBleWatcher(int durationSec) {
    LogLine("BLE Watcher: starting (" + std::to_string(durationSec) + "s)...");
    try {
        BluetoothLEAdvertisementWatcher watcher;
        watcher.ScanningMode(BluetoothLEScanningMode::Active);

        std::atomic<int> totalAdv{0};
        std::atomic<int> watchAdv{0};
        std::atomic<int> lastRssi{-127};
        std::atomic<uint64_t> lastWatchBleAddr{0};

        auto revoker = watcher.Received(auto_revoke, [&](auto const&, BluetoothLEAdvertisementReceivedEventArgs const& args) {
            totalAdv.fetch_add(1, std::memory_order_relaxed);
            auto uuids = args.Advertisement().ServiceUuids();
            for (auto const& u : uuids) {
                if (u == kBleServiceUuid) {
                    int count = watchAdv.fetch_add(1, std::memory_order_relaxed) + 1;
                    int rssi = args.RawSignalStrengthInDBm();
                    lastRssi.store(rssi, std::memory_order_relaxed);
                    lastWatchBleAddr.store(args.BluetoothAddress(), std::memory_order_relaxed);
                    if (count <= 3) {
                        LogLine("BLE Watcher: MATCH #" + std::to_string(count) +
                                " bleAddr=" + FormatBtAddr(args.BluetoothAddress()) +
                                " rssi=" + std::to_string(rssi) + " dBm");
                    }
                    break;
                }
            }
        });

        auto stopRevoker = watcher.Stopped(auto_revoke, [&](auto const&, BluetoothLEAdvertisementWatcherStoppedEventArgs const& args) {
            LogLine("BLE Watcher: Stopped event error=" + std::to_string(static_cast<int>(args.Error())));
        });

        watcher.Start();
        LogLine("BLE Watcher: Start() returned, status=" + std::to_string(static_cast<int>(watcher.Status())));

        for (int i = 0; i < durationSec * 10; ++i) {
            if (g_stopEvent && WaitForSingleObject(g_stopEvent, 100) == WAIT_OBJECT_0) {
                break;
            }
            if (!g_stopEvent) {
                Sleep(100);
            }
        }

        watcher.Stop();
        std::ostringstream oss;
        oss << "BLE Watcher: DONE totalAdv=" << totalAdv.load()
            << " watchMatches=" << watchAdv.load()
            << " lastRssi=" << lastRssi.load() << " dBm"
            << " lastBleAddr=" << FormatBtAddr(lastWatchBleAddr.load());
        LogLine(oss.str());
    } catch (hresult_error const& ex) {
        std::ostringstream oss;
        oss << "BLE Watcher: EXCEPTION hr=0x" << std::hex << static_cast<uint32_t>(ex.code())
            << " msg=" << WideToUtf8(ex.message().c_str());
        LogLine(oss.str());
    } catch (std::exception const& ex) {
        LogLine(std::string("BLE Watcher: std::exception ") + ex.what());
    }
}

bool RecvExact(SOCKET s, uint8_t* buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = recv(s, reinterpret_cast<char*>(buf + got), static_cast<int>(len - got), 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

void ProbeWinsockRfcomm(uint64_t btAddr) {
    LogLine("Winsock AF_BTH RFCOMM: connecting to " + FormatBtAddr(btAddr) + "...");
    WSADATA wsa{};
    int wsaErr = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (wsaErr != 0) {
        LogLine("Winsock AF_BTH RFCOMM: WSAStartup FAILED err=" + std::to_string(wsaErr));
        return;
    }

    SOCKET s = socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
    if (s == INVALID_SOCKET) {
        LogLine("Winsock AF_BTH RFCOMM: socket() FAILED wsaErr=" + std::to_string(WSAGetLastError()));
        WSACleanup();
        return;
    }

    DWORD timeoutMs = 8000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    SOCKADDR_BTH sa{};
    sa.addressFamily = AF_BTH;
    sa.btAddr = btAddr;
    sa.serviceClassId = kRfcommServiceGuid;
    sa.port = BT_PORT_ANY;

    auto t0 = std::chrono::steady_clock::now();
    int rc = connect(s, reinterpret_cast<SOCKADDR*>(&sa), sizeof(sa));
    auto tConn = std::chrono::steady_clock::now();
    auto connMs = std::chrono::duration_cast<std::chrono::milliseconds>(tConn - t0).count();

    if (rc != 0) {
        LogLine("Winsock AF_BTH RFCOMM: connect() FAILED wsaErr=" + std::to_string(WSAGetLastError()) +
                " elapsed=" + std::to_string(connMs) + "ms");
        closesocket(s);
        WSACleanup();
        return;
    }

    // Send op=0x02 (VAULTPUB): [0x00, 0x01, 0x02]
    const uint8_t req[3] = {0x00, 0x01, 0x02};
    auto tReq = std::chrono::steady_clock::now();
    int sent = send(s, reinterpret_cast<const char*>(req), sizeof(req), 0);
    if (sent != static_cast<int>(sizeof(req))) {
        LogLine("Winsock AF_BTH RFCOMM: send() FAILED wsaErr=" + std::to_string(WSAGetLastError()));
        closesocket(s);
        WSACleanup();
        return;
    }

    uint8_t hdr[2]{};
    if (!RecvExact(s, hdr, 2)) {
        LogLine("Winsock AF_BTH RFCOMM: recv header FAILED wsaErr=" + std::to_string(WSAGetLastError()));
        closesocket(s);
        WSACleanup();
        return;
    }

    uint16_t respLen = static_cast<uint16_t>((hdr[0] << 8) | hdr[1]);
    std::vector<uint8_t> body(respLen);
    if (respLen == 0 || !RecvExact(s, body.data(), respLen)) {
        LogLine("Winsock AF_BTH RFCOMM: recv body FAILED respLen=" + std::to_string(respLen) +
                " wsaErr=" + std::to_string(WSAGetLastError()));
        closesocket(s);
        WSACleanup();
        return;
    }

    auto tDone = std::chrono::steady_clock::now();
    auto rttMs = std::chrono::duration_cast<std::chrono::milliseconds>(tDone - tReq).count();
    uint8_t status = body[0];

    std::ostringstream oss;
    oss << "Winsock AF_BTH RFCOMM: SUCCESS connect_ms=" << connMs
        << " rtt_ms=" << rttMs
        << " status=" << static_cast<int>(status)
        << " payload_bytes=" << (respLen - 1);
    LogLine(oss.str());

    closesocket(s);
    WSACleanup();
}

void ProbeWinrtRfcomm(uint64_t btAddr) {
    LogLine("WinRT RFCOMM: connecting to " + FormatBtAddr(btAddr) + "...");
    try {
        auto t0 = std::chrono::steady_clock::now();
        auto device = BluetoothDevice::FromBluetoothAddressAsync(btAddr).get();
        if (!device) {
            LogLine("WinRT RFCOMM: FromBluetoothAddressAsync returned null");
            return;
        }

        auto svcId = RfcommServiceId::FromUuid(kRfcommServiceWinrtGuid);
        auto res = device.GetRfcommServicesForIdAsync(svcId, BluetoothCacheMode::Cached).get();
        if (res.Error() != BluetoothError::Success || res.Services().Size() == 0) {
            res = device.GetRfcommServicesForIdAsync(svcId, BluetoothCacheMode::Uncached).get();
        }
        if (res.Error() != BluetoothError::Success || res.Services().Size() == 0) {
            LogLine("WinRT RFCOMM: GetRfcommServicesForIdAsync FAILED err=" +
                    std::to_string(static_cast<int>(res.Error())) +
                    " count=" + std::to_string(res.Services().Size()));
            device.Close();
            return;
        }

        auto svc = res.Services().GetAt(0);
        StreamSocket socket;
        socket.ConnectAsync(
            svc.ConnectionHostName(),
            svc.ConnectionServiceName(),
            SocketProtectionLevel::BluetoothEncryptionAllowNullAuthentication
        ).get();
        auto tConn = std::chrono::steady_clock::now();
        auto connMs = std::chrono::duration_cast<std::chrono::milliseconds>(tConn - t0).count();

        auto tReq = std::chrono::steady_clock::now();
        DataWriter writer(socket.OutputStream());
        DataReader reader(socket.InputStream());
        writer.ByteOrder(ByteOrder::BigEndian);
        reader.ByteOrder(ByteOrder::BigEndian);

        writer.WriteUInt16(1);
        writer.WriteByte(0x02);
        writer.StoreAsync().get();

        uint32_t loadedHdr = reader.LoadAsync(2).get();
        if (loadedHdr < 2) {
            LogLine("WinRT RFCOMM: truncated header");
            socket.Close();
            svc.Close();
            device.Close();
            return;
        }
        uint16_t respLen = reader.ReadUInt16();
        uint32_t loadedBody = reader.LoadAsync(respLen).get();
        if (loadedBody < respLen || respLen == 0) {
            LogLine("WinRT RFCOMM: truncated body respLen=" + std::to_string(respLen));
            socket.Close();
            svc.Close();
            device.Close();
            return;
        }

        uint8_t status = reader.ReadByte();
        std::vector<uint8_t> payload(respLen - 1);
        if (!payload.empty()) {
            reader.ReadBytes(payload);
        }
        auto tDone = std::chrono::steady_clock::now();
        auto rttMs = std::chrono::duration_cast<std::chrono::milliseconds>(tDone - tReq).count();

        std::ostringstream oss;
        oss << "WinRT RFCOMM: SUCCESS total_connect_ms=" << connMs
            << " rtt_ms=" << rttMs
            << " status=" << static_cast<int>(status)
            << " payload_bytes=" << payload.size();
        LogLine(oss.str());

        socket.Close();
        svc.Close();
        device.Close();
    } catch (hresult_error const& ex) {
        std::ostringstream oss;
        oss << "WinRT RFCOMM: EXCEPTION hr=0x" << std::hex << static_cast<uint32_t>(ex.code())
            << " msg=" << WideToUtf8(ex.message().c_str());
        LogLine(oss.str());
    } catch (std::exception const& ex) {
        LogLine(std::string("WinRT RFCOMM: std::exception ") + ex.what());
    }
}

void RunAllProbes(uint64_t btAddr) {
    LogLine("========== WatchKey Session 0 BT Probe START ==========");
    LogProcessIdentity();
    ProbeDpapiLocalMachine();

    init_apartment(apartment_type::multi_threaded);
    ProbeBleWatcher(5);
    ProbeWinsockRfcomm(btAddr);
    Sleep(500);
    ProbeWinrtRfcomm(btAddr);
    uninit_apartment();

    LogLine("========== WatchKey Session 0 BT Probe END ==========");
}

void SetSvcStatus(DWORD state, DWORD win32ExitCode = NO_ERROR) {
    if (!g_statusHandle) return;
    g_serviceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_serviceStatus.dwCurrentState = state;
    g_serviceStatus.dwControlsAccepted = (state == SERVICE_RUNNING)
        ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE)
        : 0;
    g_serviceStatus.dwWin32ExitCode = win32ExitCode;
    g_serviceStatus.dwWaitHint = 3000;
    SetServiceStatus(g_statusHandle, &g_serviceStatus);
}

DWORD WINAPI ServiceCtrlHandler(DWORD control, DWORD eventType, LPVOID, LPVOID) {
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        SetSvcStatus(SERVICE_STOP_PENDING);
        if (g_stopEvent) SetEvent(g_stopEvent);
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_SESSIONCHANGE) {
        LogLine("ServiceCtrlHandler: SESSIONCHANGE eventType=" + std::to_string(eventType));
        return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI ServiceMain(DWORD, LPWSTR*) {
    g_statusHandle = RegisterServiceCtrlHandlerExW(kServiceName, ServiceCtrlHandler, nullptr);
    if (!g_statusHandle) return;

    g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetSvcStatus(SERVICE_RUNNING);

    RunAllProbes(kDefaultWatchBtAddr);

    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = nullptr;
    }
    SetSvcStatus(SERVICE_STOPPED);
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    uint64_t btAddr = kDefaultWatchBtAddr;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--console") == 0) {
            g_consoleMode = true;
        }
    }

    if (g_consoleMode) {
        RunAllProbes(btAddr);
        return 0;
    }

    SERVICE_TABLE_ENTRYW table[] = {
        {const_cast<LPWSTR>(kServiceName), ServiceMain},
        {nullptr, nullptr}
    };
    if (!StartServiceCtrlDispatcherW(table)) {
        LogLine("StartServiceCtrlDispatcherW failed gle=" + std::to_string(GetLastError()));
        return 1;
    }
    return 0;
}
