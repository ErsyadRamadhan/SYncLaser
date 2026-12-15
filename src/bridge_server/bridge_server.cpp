#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "../common/laser_types.hpp"
#include "../common/safety.hpp"
#include "../common/logger.hpp"
#include "../beyond_adapter/beyond_protocol.hpp"
#include "../beyond_adapter/beyond_adapter.hpp"
#include "../simulator/laser_simulator.hpp"

#include <iostream>
#include <iomanip>
#include <vector>
#include <string>
#include <chrono>
#include <thread>
#include <atomic>
#include <fstream>
#include <filesystem>
#include <cstring>
#include <algorithm>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <conio.h>
#endif

using namespace laserbridge;

namespace {

inline void bridgeAdapterSetArmed(BeyondIpcAdapter& a, bool armed) {
    a.setLaserOutputEnabled(armed);
}

inline void bridgeAdapterBlackout(BeyondIpcAdapter& a) {
    a.blackout();
}

inline std::string bridgeAdapterVersion(const BeyondIpcAdapter& a) {
    auto v = a.getBeyondVersion();
    return v.empty() ? (a.isConnected() ? "BEYOND IPC" : "OFFLINE") : v;
}

} // namespace

class LaserBridgeDeviceServer {
public:
    explicit LaserBridgeDeviceServer(uint16_t port = LASERBRIDGE_DEFAULT_DATA_PORT)
        : port_(port), running_(false), sock_(INVALID_SOCKET),
          packets_received_(0), simulator_(70, 24)
    {
#ifdef _WIN32
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        safety_.setWatchdogTimeoutMs(250);
        safety_.setArmed(false);
        safety_.setBlackout(false);

        beyond_ipc_ = std::make_unique<BeyondIpcAdapter>();
        bool ipc_ok = beyond_ipc_->open("BEYOND", 0);
        if (ipc_ok) {
            Logger::instance().info("bridge", "Local Pangolin BEYOND detected via IPC (fail-closed DISARMED).");
        } else {
            Logger::instance().warn("bridge", "Local BEYOND not detected yet. Operating with Simulator + auto-retry.");
        }
    }

    ~LaserBridgeDeviceServer() {
        stop();
#ifdef _WIN32
        WSACleanup();
#endif
    }

    bool start() {
        sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock_ == INVALID_SOCKET) {
            Logger::instance().error("bridge", "Failed to create UDP socket.");
            return false;
        }

        DWORD timeout = 25; // 25ms recv timeout so silence watchdog stays responsive
        setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

        int reuse = 1;
        setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        int rcvbuf = 1024 * 1024;
        setsockopt(sock_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));

        sockaddr_in bind_addr{};
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_port = htons(port_);
        bind_addr.sin_addr.s_addr = INADDR_ANY;

        if (bind(sock_, reinterpret_cast<const sockaddr*>(&bind_addr), sizeof(bind_addr)) == SOCKET_ERROR) {
            Logger::instance().error("bridge", "Failed to bind UDP socket to port " + std::to_string(port_));
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
            return false;
        }

        running_ = true;
        Logger::instance().info("bridge", "LaserBridge Headless Device Server listening on UDP:" + std::to_string(port_));
        return true;
    }

    void stop() {
        running_ = false;
        if (beyond_ipc_) {
            bridgeAdapterBlackout(*beyond_ipc_);
            bridgeAdapterSetArmed(*beyond_ipc_, false);
            beyond_ipc_->sendFrame(SafetyWatchdog::makeBlankFrame(1, 30));
            beyond_ipc_->close();
        }
        if (sock_ != INVALID_SOCKET) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

    void runConsoleLoop() {
        std::vector<uint8_t> recv_buf(65536);
        sockaddr_in last_client_addr{};
        bool has_client = false;

        LaserFrame current_frame;
        uint64_t last_rx_us = 0;
        uint64_t last_ui_us = monotonicNowUs();
        bool silence_blanked = false;

        std::cout << "\n======================================================\n";
        std::cout << "  LaserBridge Beyond Device Bridge (--headless CLI)   \n";
        std::cout << "  Listening on 0.0.0.0:" << port_ << " (Protocol v1/v2)\n";
        std::cout << "  Safety: FAIL-CLOSED (starts DISARMED)               \n";
        std::cout << "  [A] Arm/Disarm | [Space] Blackout | [L] Log | [Q] Quit\n";
        std::cout << "======================================================\n";

        while (running_) {
#ifdef _WIN32
            if (_kbhit()) {
                char ch = static_cast<char>(_getch());
                if (ch == 'q' || ch == 'Q') {
                    std::cout << "\nShutting down LaserBridge Device Server safely...\n";
                    break;
                } else if (ch == 'a' || ch == 'A') {
                    master_armed_ = !master_armed_;
                    if (master_armed_) blackout_ = false;
                    bridgeAdapterSetArmed(*beyond_ipc_, master_armed_);
                    if (!master_armed_) {
                        beyond_ipc_->sendFrame(SafetyWatchdog::makeBlankFrame(current_frame.zone_index, current_frame.scan_rate_kpps));
                    }
                    Logger::instance().info("bridge", master_armed_ ? "Operator ARMED bridge." : "Operator DISARMED bridge.");
                } else if (ch == ' ' || ch == 'b' || ch == 'B') {
                    blackout_ = !blackout_;
                    if (blackout_) {
                        master_armed_ = false;
                        bridgeAdapterBlackout(*beyond_ipc_);
                        bridgeAdapterSetArmed(*beyond_ipc_, false);
                        beyond_ipc_->sendFrame(SafetyWatchdog::makeBlankFrame(current_frame.zone_index, current_frame.scan_rate_kpps));
                        Logger::instance().warn("bridge", "BLACKOUT PANIC engaged.");
                    } else {
                        Logger::instance().info("bridge", "Blackout cleared (still DISARMED).");
                    }
                } else if (ch == 'l' || ch == 'L') {
                    Logger::instance().exportLogsToFile("laserbridge_diagnostics.log");
                    std::cout << "\n>>> Diagnostic report saved to laserbridge_diagnostics.log <<<\n";
                }
            }
#endif

            // ALWAYS reset client_addr_len before recvfrom()!
            sockaddr_in client_addr{};
            int client_addr_len = sizeof(client_addr);
            int bytes_read = recvfrom(sock_, reinterpret_cast<char*>(recv_buf.data()),
                                      static_cast<int>(recv_buf.size()), 0,
                                      reinterpret_cast<sockaddr*>(&client_addr), &client_addr_len);

            const uint64_t now_us = monotonicNowUs();

            if (bytes_read >= 8) {
                uint32_t magic = 0;
                uint16_t ver = 0;
                std::memcpy(&magic, recv_buf.data(), 4);
                std::memcpy(&ver, recv_buf.data() + 4, 2);

                if (magic == LASERBRIDGE_MAGIC) {
                    last_client_addr = client_addr;
                    has_client = true;

                    bool decoded_frame = false;

                    // Protocol v2 FRAME
                    if (ver == LASERBRIDGE_PROTOCOL_VERSION &&
                        bytes_read >= static_cast<int>(sizeof(LaserPacketHeader)) &&
                        recv_buf[6] == static_cast<uint8_t>(PacketType::FRAME)) {
                        const auto* hdr = reinterpret_cast<const LaserPacketHeader*>(recv_buf.data());
                        current_frame.zone_index = hdr->zone_index;
                        current_frame.setZones(hdr->active_zones, hdr->active_zone_count);
                        current_frame.frame_index = hdr->frame_index;
                        current_frame.timestamp_us = hdr->timestamp_us;
                        current_frame.scan_rate_kpps = hdr->scan_rate_kpps;
                        current_frame.intensity = hdr->intensity;
                        current_frame.armed = ((hdr->flags & PACKET_FLAG_ARMED) != 0) && master_armed_ && !blackout_;
                        current_frame.blackout = ((hdr->flags & PACKET_FLAG_BLACKOUT) != 0) || blackout_;
                        current_frame.mode = static_cast<OperationalMode>(std::clamp<int>(hdr->mode, 0, 7));

                        size_t avail = (static_cast<size_t>(bytes_read) - sizeof(LaserPacketHeader)) / sizeof(PangolinWirePoint);
                        size_t pt_count = std::min<size_t>(hdr->point_count, avail);
                        const auto* wire_pts = reinterpret_cast<const PangolinWirePoint*>(recv_buf.data() + sizeof(LaserPacketHeader));

                        current_frame.points.resize(pt_count);
                        for (size_t i = 0; i < pt_count; ++i) {
                            current_frame.points[i].x = wire_pts[i].x / 32767.0f;
                            current_frame.points[i].y = wire_pts[i].y / 32767.0f;
                            current_frame.points[i].r = wire_pts[i].r;
                            current_frame.points[i].g = wire_pts[i].g;
                            current_frame.points[i].b = wire_pts[i].b;
                            current_frame.points[i].flags = decodeWirePointFlags(wire_pts[i].flags);
                        }
                        decoded_frame = true;
                    }
                    // Legacy Protocol v1 FRAME
                    else if (ver == LASERBRIDGE_PROTOCOL_VERSION_V1 &&
                             bytes_read >= static_cast<int>(sizeof(LaserPacketHeaderV1))) {
                        const auto* hdr = reinterpret_cast<const LaserPacketHeaderV1*>(recv_buf.data());
                        current_frame.setSingleZone(hdr->zone_index);
                        current_frame.frame_index = hdr->frame_index;
                        current_frame.timestamp_us = hdr->timestamp_us;
                        current_frame.scan_rate_kpps = hdr->scan_rate_kpps;
                        current_frame.intensity = hdr->intensity;
                        current_frame.armed = ((hdr->flags & 0x01) != 0) && master_armed_ && !blackout_;
                        current_frame.blackout = blackout_;

                        size_t avail = (static_cast<size_t>(bytes_read) - sizeof(LaserPacketHeaderV1)) / sizeof(PangolinWirePoint);
                        size_t pt_count = std::min<size_t>(hdr->point_count, avail);
                        const auto* wire_pts = reinterpret_cast<const PangolinWirePoint*>(recv_buf.data() + sizeof(LaserPacketHeaderV1));

                        current_frame.points.resize(pt_count);
                        for (size_t i = 0; i < pt_count; ++i) {
                            current_frame.points[i].x = wire_pts[i].x / 32767.0f;
                            current_frame.points[i].y = wire_pts[i].y / 32767.0f;
                            current_frame.points[i].r = wire_pts[i].r;
                            current_frame.points[i].g = wire_pts[i].g;
                            current_frame.points[i].b = wire_pts[i].b;
                            current_frame.points[i].flags = decodeWirePointFlags(wire_pts[i].flags);
                        }
                        decoded_frame = true;
                    }

                    if (decoded_frame) {
                        packets_received_++;
                        last_rx_us = now_us;
                        silence_blanked = false;

                        safety_.setArmed(current_frame.armed);
                        safety_.setBlackout(current_frame.blackout);
                        safety_.filterAndValidateFrame(current_frame, current_frame.armed);

                        if (current_frame.armed && !current_frame.blackout) {
                            beyond_ipc_->sendFrame(current_frame);
                        }
                        simulator_.renderFrame(current_frame, safety_.isHotspotDetected());

                        // Shared steady_clock monotonic latency
                        if (current_frame.timestamp_us > 0 && now_us >= current_frame.timestamp_us) {
                            double lat = static_cast<double>(now_us - current_frame.timestamp_us) / 1000.0;
                            if (lat < 5000.0) {
                                measured_latency_ms_ = 0.8 * measured_latency_ms_ + 0.2 * lat;
                            }
                        }
                    }
                }
            }

            // Fail-closed active silence timeout watchdog (>250ms without frame -> blank BEYOND)
            if (last_rx_us > 0 && (now_us - last_rx_us) > 250000ULL && !silence_blanked) {
                silence_blanked = true;
                auto blank = SafetyWatchdog::makeBlankFrame(current_frame.zone_index, current_frame.scan_rate_kpps);
                bridgeAdapterBlackout(*beyond_ipc_);
                beyond_ipc_->sendFrame(blank);
                simulator_.renderFrame(blank, false);
                if (master_armed_) {
                    Logger::instance().warn("safety", "UDP stream silence timeout (>250ms) — fail-closed blanked.");
                }
            }

            // Periodic console refresh (~2 Hz)
            if (now_us - last_ui_us >= 500000ULL) {
                last_ui_us = now_us;

                char ip_str[INET_ADDRSTRLEN] = "Waiting for client...";
                uint16_t src_port = 0;
                if (has_client) {
                    inet_ntop(AF_INET, &last_client_addr.sin_addr, ip_str, INET_ADDRSTRLEN);
                    src_port = ntohs(last_client_addr.sin_port);
                }

                std::cout << "\x1B[2J\x1B[H";
                std::cout << "======================================================\n";
                std::cout << "  LASERBRIDGE DEVICE BRIDGE & BEYOND ADAPTER (CLI)    \n";
                std::cout << "======================================================\n";
                std::cout << "  Listening Port:    " << port_ << " (UDP v1/v2)\n";
                std::cout << "  Source Resolume:   " << ip_str << ":" << src_port << "\n";
                std::cout << "  Packets Received:  " << packets_received_ << "\n";
                std::cout << "  BEYOND Direct IPC: " << (beyond_ipc_->isConnected() ? "ONLINE (" + bridgeAdapterVersion(*beyond_ipc_) + ")" : "OFFLINE (Simulator)") << "\n";
                std::cout << "  Zone Routing:      Zone " << current_frame.zone_index << " (" << static_cast<int>(current_frame.active_zone_count) << " active)\n";
                std::cout << "  Network Latency:   " << std::fixed << std::setprecision(2) << measured_latency_ms_ << " ms\n";
                std::cout << "  Safety Gate:       " << (blackout_ ? "BLACKOUT PANIC" : (master_armed_ ? "ARMED (LIVE)" : "DISARMED (FAIL-CLOSED)"))
                          << " | Guard: " << (safety_.isHotspotDetected() ? "HOTSPOT" : (silence_blanked ? "SILENCE BLANK" : "OK")) << "\n";
                std::cout << "------------------------------------------------------\n";
                std::cout << simulator_.getAsciiView();
                std::cout << "------------------------------------------------------\n";
                std::cout << "  [A] Arm/Disarm | [Space] Blackout | [L] Log | [Q] Quit\n";
            }
        }
    }

private:
    uint16_t port_;
    std::atomic<bool> running_;
    SOCKET sock_;
    uint64_t packets_received_;
    bool master_armed_ = false; // Strict fail-closed default
    bool blackout_ = false;
    double measured_latency_ms_ = 0.0;

    SafetyWatchdog safety_;
    LaserSimulator simulator_;
    std::unique_ptr<BeyondIpcAdapter> beyond_ipc_;
};

#ifdef _WIN32
static bool launchStudioGuiBesideSelf() {
    wchar_t exe_path[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    std::filesystem::path studio_exe = std::filesystem::path(exe_path).parent_path() / L"LaserBridge_Studio.exe";
    if (!std::filesystem::exists(studio_exe)) {
        return false;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + studio_exe.wstring() + L"\"";
    BOOL ok = CreateProcessW(studio_exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                             studio_exe.parent_path().c_str(), &si, &pi);
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }
    return false;
}
#endif

int main(int argc, char* argv[]) {
    try {
        bool headless = false;
        bool force_gui = false;
        uint16_t port = LASERBRIDGE_DEFAULT_DATA_PORT;

        for (int i = 1; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--headless" || arg == "--cli" || arg == "-c") {
                headless = true;
            } else if (arg == "--gui") {
                force_gui = true;
            } else if (arg == "--port" && i + 1 < argc) {
                port = static_cast<uint16_t>(std::stoi(argv[++i]));
                headless = true;
            } else if (!arg.empty() && std::isdigit(static_cast<unsigned char>(arg[0]))) {
                port = static_cast<uint16_t>(std::stoi(arg));
                headless = true;
            } else if (arg == "--help" || arg == "-h") {
                std::cout << "LaserBridge_BeyondDevice.exe\n"
                          << "  (no args) / --gui   Launch unified LaserBridge_Studio.exe GUI\n"
                          << "  --headless          Run headless CLI UDP-to-BEYOND bridge server\n"
                          << "  --port <N>          Bind headless bridge to UDP port N (default 9022)\n";
                return 0;
            }
        }

#ifdef _WIN32
        if (!headless) {
            if (launchStudioGuiBesideSelf()) {
                return 0;
            }
            if (force_gui) {
                std::cerr << "[ERROR] LaserBridge_Studio.exe not found next to LaserBridge_BeyondDevice.exe.\n";
                return 1;
            }
        }
#endif

        LaserBridgeDeviceServer server(port);
        if (!server.start()) {
            std::cerr << "\n[ERROR] Could not bind UDP port " << port << ".\n";
            std::cerr << "Make sure no other instance of LaserBridge is running.\n";
            return 1;
        }

        server.runConsoleLoop();
    } catch (const std::exception& ex) {
        std::cerr << "\n[CRITICAL ERROR] " << ex.what() << "\n";
        return 1;
    }
    return 0;
}
