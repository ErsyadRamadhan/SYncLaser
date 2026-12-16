#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "../common/laser_types.hpp"
#include "../common/safety.hpp"
#include "../common/logger.hpp"
#include "../common/ring_buffer.hpp"
#include "../common/preset_manager.hpp"
#include "../core/engine.hpp"
#include "../core/geometry_transform.hpp"
#include "../beyond_adapter/beyond_protocol.hpp"
#include "../beyond_adapter/beyond_adapter.hpp"
#include "../simulator/laser_simulator.hpp"
#include "test_pattern.hpp"
#include "mapping_canvas.hpp"

#include <thread>
#include <atomic>
#include <mutex>
#include <vector>
#include <string>
#include <cmath>
#include <chrono>
#include <algorithm>
#include <cstring>

namespace laserbridge::studio {

enum class InputSourceMode : int {
    Auto = 0,         // Resolume UDP when active, else Built-in Test Pattern
    ResolumeLive = 1, // Resolume Live UDP:9022 only
    TestPattern = 2   // Built-in Test Pattern Generator only
};

enum class OutputMode : int {
    Preview = 0,    // Canvas preview only (no hardware laser output)
    BeyondLive = 1, // Pangolin BEYOND via BEYONDIO.dll IPC
    Sim = 2         // Software Galvo Simulator adapter
};

// Direct helpers for BeyondIpcAdapter (Phase 5 SDK API)
namespace detail {

inline void adapterSetArmed(BeyondIpcAdapter& a, bool armed) {
    a.setLaserOutputEnabled(armed);
}

inline void adapterBlackout(BeyondIpcAdapter& a) {
    a.blackout();
}

inline void adapterReconnect(BeyondIpcAdapter& a) {
    a.reconnect();
}

inline void adapterQueryStatus(const BeyondIpcAdapter& a, TelemetrySnapshot& snap) {
    a.populateTelemetry(snap);
}

inline void applyGeometryToFrame(const GeometryTransform& xf, LaserFrame& frame) {
    if (xf.isIdentity()) return;
    GeometryTransformer::applyTransform(frame, xf);
}

// Safe saturating unsigned microsecond difference (prevents uint64_t underflow)
constexpr uint64_t elapsedUs(uint64_t now_us, uint64_t earlier_us) {
    return (now_us >= earlier_us) ? (now_us - earlier_us) : 0ULL;
}

} // namespace detail

class StudioBackend {
public:
    StudioBackend() {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);

        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        num_processors_ = std::max<DWORD>(1, si.dwNumberOfProcessors);
        initCpuCounters();
    }

    ~StudioBackend() {
        stop();
        WSACleanup();
    }

    void start(const LaserBridgeConfig& initial_cfg, uint16_t udp_port) {
        if (running_.load()) return;

        LaserBridgeConfig safe_cfg = initial_cfg;
        safe_cfg.clampAndSanitize();
        safe_cfg.arm_laser = false; // Strict fail-closed on launch
        config_snap_.store(safe_cfg);
        udp_port_.store(udp_port ? udp_port : LASERBRIDGE_DEFAULT_DATA_PORT);

        running_.store(true);
        worker_ = std::thread(&StudioBackend::workerLoop, this);
    }

    void stop() {
        if (!running_.exchange(false)) return;
        if (worker_.joinable()) {
            worker_.join();
        }
        closeSockets();
    }

    // UI -> Worker state updates (thread-safe, lock-minimal)
    void updateConfig(const LaserBridgeConfig& cfg, bool sync_to_resolume = true) {
        LaserBridgeConfig clean = cfg;
        clean.clampAndSanitize();
        config_snap_.store(clean);
        if (sync_to_resolume) {
            pending_config_sync_.store(true, std::memory_order_release);
        }
    }

    void setInputSource(InputSourceMode m) { input_source_.store(static_cast<int>(m)); }
    InputSourceMode getInputSource() const { return static_cast<InputSourceMode>(input_source_.load()); }

    void setTestPattern(TestPatternType p) { test_pattern_.store(static_cast<int>(p)); }
    TestPatternType getTestPattern() const { return static_cast<TestPatternType>(test_pattern_.load()); }

    void setOutputMode(OutputMode m) { output_mode_.store(static_cast<int>(m)); }
    OutputMode getOutputMode() const { return static_cast<OutputMode>(output_mode_.load()); }

    void setActiveCalibZone(int z) { active_calib_zone_.store(std::clamp(z, 0, 16)); }
    int getActiveCalibZone() const { return active_calib_zone_.load(); }

    void requestReconnectBeyond() { reconnect_beyond_req_.store(true, std::memory_order_release); }
    void requestFireSweep() {
        fire_sweep_req_.store(true, std::memory_order_release);
        queueControlCommand(ControlCommandType::FIRE_SWEEP, 0, 0, 1.0f);
    }

    void requestUdpPort(uint16_t new_port) {
        if (new_port >= 1024 && new_port != udp_port_.load()) {
            udp_port_.store(new_port);
            rebind_udp_req_.store(true, std::memory_order_release);
        }
    }
    uint16_t getUdpPort() const { return udp_port_.load(); }

    void queueControlCommand(ControlCommandType cmd, uint16_t zone = 0, uint16_t param_id = 0, float val = 0.0f) {
        ControlCommandPacket pkt{};
        pkt.magic = LASERBRIDGE_MAGIC;
        pkt.version = LASERBRIDGE_PROTOCOL_VERSION;
        pkt.packet_type = static_cast<uint8_t>(PacketType::CONTROL_CMD);
        pkt.command = static_cast<uint8_t>(cmd);
        pkt.seq = ++ctrl_seq_;
        pkt.timestamp_us = monotonicNowUs();
        pkt.target_zone = zone;
        pkt.param_id = param_id;
        pkt.param_value = val;

        auto cfg = config_snap_.load();
        pkt.zone_count = std::min<uint8_t>(cfg.target_zone_count, 16);
        std::memcpy(pkt.zones, cfg.target_zones, pkt.zone_count);

        std::lock_guard<std::mutex> lock(ctrl_mutex_);
        pending_cmds_.push_back(pkt);
    }

    // Worker -> UI snapshots
    TelemetrySnapshot getTelemetry() const { return telemetry_snap_.load(); }
    LaserFrame getPreviewFrame() const { return preview_frame_snap_.load(); }
    PreviewImageSnapshot getVideoPreview() const { return video_preview_snap_.load(); }
    PreviewImageSnapshot getMaskPreview() const { return mask_preview_snap_.load(); }
    std::string getResolumePeerText() const {
        std::lock_guard<std::mutex> lock(peer_mutex_);
        return resolume_peer_str_;
    }

private:
    void openSockets(uint16_t port) {
        closeSockets();

        recv_sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (recv_sock_ != INVALID_SOCKET) {
            u_long nonblock = 1;
            ioctlsocket(recv_sock_, FIONBIO, &nonblock);
            int reuse = 1;
            setsockopt(recv_sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
            int rcvbuf = 1024 * 1024;
            setsockopt(recv_sock_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));

            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(port);
            addr.sin_addr.s_addr = INADDR_ANY;

            if (bind(recv_sock_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
                Logger::instance().warn("net", "UDP port " + std::to_string(port) + " busy (bind failed). Running local engine only.");
                closesocket(recv_sock_);
                recv_sock_ = INVALID_SOCKET;
            } else {
                Logger::instance().info("net", "Studio UDP listener bound on 0.0.0.0:" + std::to_string(port));
            }
        }

        ctrl_sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    }

    void closeSockets() {
        if (recv_sock_ != INVALID_SOCKET) { closesocket(recv_sock_); recv_sock_ = INVALID_SOCKET; }
        if (ctrl_sock_ != INVALID_SOCKET) { closesocket(ctrl_sock_); ctrl_sock_ = INVALID_SOCKET; }
    }

    void sendUdpToResolume(const void* data, size_t len) {
        if (ctrl_sock_ == INVALID_SOCKET || !data || len == 0) return;
        sockaddr_in dst{};
        {
            std::lock_guard<std::mutex> lock(peer_mutex_);
            dst = resolume_ctrl_addr_;
        }
        if (dst.sin_family != AF_INET) {
            dst.sin_family = AF_INET;
            dst.sin_port = htons(LASERBRIDGE_DEFAULT_CONTROL_PORT);
            inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
        }
        sendto(ctrl_sock_, reinterpret_cast<const char*>(data), static_cast<int>(len), 0,
               reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));
    }

    void flushOutgoingControl(const LaserBridgeConfig& cfg) {
        std::vector<ControlCommandPacket> cmds;
        {
            std::lock_guard<std::mutex> lock(ctrl_mutex_);
            cmds.swap(pending_cmds_);
        }
        for (const auto& c : cmds) {
            sendUdpToResolume(&c, sizeof(c));
        }

        if (pending_config_sync_.exchange(false, std::memory_order_acq_rel)) {
            PresetEntry tmp;
            tmp.name = "live_sync";
            tmp.config = cfg;
            std::string json = PresetManager::serializePresetJson(tmp);
            if (json.size() < 60000) {
                std::vector<uint8_t> buf(sizeof(ConfigSyncHeader) + json.size());
                auto* hdr = reinterpret_cast<ConfigSyncHeader*>(buf.data());
                hdr->magic = LASERBRIDGE_MAGIC;
                hdr->version = LASERBRIDGE_PROTOCOL_VERSION;
                hdr->packet_type = static_cast<uint8_t>(PacketType::CONFIG_SYNC);
                hdr->encoding = 1;
                hdr->seq = ++ctrl_seq_;
                hdr->timestamp_us = monotonicNowUs();
                hdr->payload_bytes = static_cast<uint32_t>(json.size());
                std::memcpy(buf.data() + sizeof(ConfigSyncHeader), json.data(), json.size());
                sendUdpToResolume(buf.data(), buf.size());
            }
        }
    }

    void pollIncomingUdp(std::vector<uint8_t>& recv_buf,
                         bool& got_resolume_frame,
                         LaserFrame& resolume_frame,
                         double& transport_lat_ms,
                         uint16_t& src_w, uint16_t& src_h, float& bpm) {
        if (recv_sock_ == INVALID_SOCKET) return;

        for (int iter = 0; iter < 32; ++iter) {
            sockaddr_in client_addr{};
            int client_addr_len = sizeof(client_addr); // ALWAYS reset before recvfrom!
            int bytes = recvfrom(recv_sock_, reinterpret_cast<char*>(recv_buf.data()),
                                 static_cast<int>(recv_buf.size()), 0,
                                 reinterpret_cast<sockaddr*>(&client_addr), &client_addr_len);
            if (bytes <= 0) break;

            if (bytes < 8) continue;
            uint32_t magic = 0;
            uint16_t ver = 0;
            std::memcpy(&magic, recv_buf.data(), 4);
            std::memcpy(&ver, recv_buf.data() + 4, 2);
            if (magic != LASERBRIDGE_MAGIC) continue;

            const uint64_t now_us = monotonicNowUs();
            last_resolume_rx_us_ = now_us;

            // Update peer address for bidirectional control
            {
                char ip_str[INET_ADDRSTRLEN] = {};
                inet_ntop(AF_INET, &client_addr.sin_addr, ip_str, INET_ADDRSTRLEN);
                std::lock_guard<std::mutex> lock(peer_mutex_);
                resolume_peer_str_ = std::string(ip_str) + ":" + std::to_string(ntohs(client_addr.sin_port));
                resolume_ctrl_addr_.sin_family = AF_INET;
                resolume_ctrl_addr_.sin_addr = client_addr.sin_addr;
                if (resolume_ctrl_addr_.sin_port == 0) {
                    resolume_ctrl_addr_.sin_port = htons(LASERBRIDGE_DEFAULT_CONTROL_PORT);
                }
            }

            // Legacy v1 FRAME
            if (ver == LASERBRIDGE_PROTOCOL_VERSION_V1 && bytes >= static_cast<int>(sizeof(LaserPacketHeaderV1))) {
                const auto* h1 = reinterpret_cast<const LaserPacketHeaderV1*>(recv_buf.data());
                size_t avail = (static_cast<size_t>(bytes) - sizeof(LaserPacketHeaderV1)) / sizeof(PangolinWirePoint);
                size_t cnt = std::min<size_t>(h1->point_count, avail);
                const auto* wpts = reinterpret_cast<const PangolinWirePoint*>(recv_buf.data() + sizeof(LaserPacketHeaderV1));

                resolume_frame.frame_index = h1->frame_index;
                resolume_frame.timestamp_us = h1->timestamp_us;
                resolume_frame.setSingleZone(h1->zone_index);
                resolume_frame.scan_rate_kpps = h1->scan_rate_kpps;
                resolume_frame.intensity = h1->intensity;
                resolume_frame.armed = (h1->flags & 0x01) != 0;
                resolume_frame.blackout = false;
                resolume_frame.points.resize(cnt);
                for (size_t i = 0; i < cnt; ++i) {
                    resolume_frame.points[i].x = wpts[i].x / 32767.0f;
                    resolume_frame.points[i].y = wpts[i].y / 32767.0f;
                    resolume_frame.points[i].r = wpts[i].r;
                    resolume_frame.points[i].g = wpts[i].g;
                    resolume_frame.points[i].b = wpts[i].b;
                    resolume_frame.points[i].flags = decodeWirePointFlags(wpts[i].flags);
                }
                got_resolume_frame = true;
                in_frame_counter_++;
                continue;
            }

            if (ver != LASERBRIDGE_PROTOCOL_VERSION) continue;
            uint8_t ptype = recv_buf[6];

            if (ptype == static_cast<uint8_t>(PacketType::FRAME) &&
                bytes >= static_cast<int>(sizeof(LaserPacketHeader))) {
                const auto* h2 = reinterpret_cast<const LaserPacketHeader*>(recv_buf.data());
                size_t avail = (static_cast<size_t>(bytes) - sizeof(LaserPacketHeader)) / sizeof(PangolinWirePoint);
                size_t cnt = std::min<size_t>(h2->point_count, avail);
                const auto* wpts = reinterpret_cast<const PangolinWirePoint*>(recv_buf.data() + sizeof(LaserPacketHeader));

                resolume_frame.frame_index = h2->frame_index;
                resolume_frame.timestamp_us = h2->timestamp_us;
                resolume_frame.zone_index = h2->zone_index;
                resolume_frame.setZones(h2->active_zones, h2->active_zone_count);
                resolume_frame.scan_rate_kpps = h2->scan_rate_kpps;
                resolume_frame.intensity = h2->intensity;
                resolume_frame.armed = (h2->flags & PACKET_FLAG_ARMED) != 0;
                resolume_frame.blackout = (h2->flags & PACKET_FLAG_BLACKOUT) != 0;
                resolume_frame.mode = static_cast<OperationalMode>(std::clamp<int>(h2->mode, 0, 7));
                resolume_frame.source_width = h2->source_width;
                resolume_frame.source_height = h2->source_height;
                if (h2->source_width > 0) src_w = h2->source_width;
                if (h2->source_height > 0) src_h = h2->source_height;

                resolume_frame.points.resize(cnt);
                for (size_t i = 0; i < cnt; ++i) {
                    resolume_frame.points[i].x = wpts[i].x / 32767.0f;
                    resolume_frame.points[i].y = wpts[i].y / 32767.0f;
                    resolume_frame.points[i].r = wpts[i].r;
                    resolume_frame.points[i].g = wpts[i].g;
                    resolume_frame.points[i].b = wpts[i].b;
                    resolume_frame.points[i].flags = decodeWirePointFlags(wpts[i].flags);
                }

                if (h2->timestamp_us > 0 && now_us >= h2->timestamp_us) {
                    double lat = static_cast<double>(now_us - h2->timestamp_us) / 1000.0;
                    if (lat < 5000.0) transport_lat_ms = 0.8 * transport_lat_ms + 0.2 * lat;
                }
                got_resolume_frame = true;
                in_frame_counter_++;
            } else if (ptype == static_cast<uint8_t>(PacketType::PREVIEW_FRAME) &&
                       bytes >= static_cast<int>(sizeof(PreviewFrameHeader))) {
                const auto* ph = reinterpret_cast<const PreviewFrameHeader*>(recv_buf.data());
                const size_t payload_avail = static_cast<size_t>(bytes) - sizeof(PreviewFrameHeader);
                const uint8_t* pixels = recv_buf.data() + sizeof(PreviewFrameHeader);
                int ch = (ph->pixel_format == static_cast<uint8_t>(PreviewPixelFormat::RGBA32)) ? 4 :
                         (ph->pixel_format == static_cast<uint8_t>(PreviewPixelFormat::RGB24) ? 3 : 1);
                size_t needed = static_cast<size_t>(ph->width) * static_cast<size_t>(ph->height) * static_cast<size_t>(ch);
                if (ph->width > 0 && ph->height > 0 && ph->width <= 640 && ph->height <= 480 && payload_avail >= needed) {
                    PreviewImageSnapshot snap;
                    snap.width = ph->width;
                    snap.height = ph->height;
                    snap.version = ++preview_ver_;
                    convertRgbaToBgra(pixels, ph->width, ph->height, ch, snap.bgra);
                    if (ch == 1) {
                        mask_preview_snap_.store(std::move(snap));
                    } else {
                        video_preview_snap_.store(std::move(snap));
                    }
                    last_resolume_preview_us_ = now_us;
                }
            } else if (ptype == static_cast<uint8_t>(PacketType::TELEMETRY) &&
                       bytes >= static_cast<int>(sizeof(TelemetryPacketHeader) + sizeof(TelemetrySnapshot))) {
                TelemetrySnapshot remote{};
                std::memcpy(&remote, recv_buf.data() + sizeof(TelemetryPacketHeader), sizeof(TelemetrySnapshot));
                if (remote.resolume_bpm > 20.0f && remote.resolume_bpm < 300.0f) {
                    bpm = remote.resolume_bpm;
                }
                if (remote.resolume_source_w > 0) src_w = remote.resolume_source_w;
                if (remote.resolume_source_h > 0) src_h = remote.resolume_source_h;
            } else if (ptype == static_cast<uint8_t>(PacketType::HEARTBEAT) &&
                       bytes >= static_cast<int>(sizeof(HeartbeatPacket))) {
                const auto* hb = reinterpret_cast<const HeartbeatPacket*>(recv_buf.data());
                if (hb->reply_port > 0) {
                    std::lock_guard<std::mutex> lock(peer_mutex_);
                    resolume_ctrl_addr_.sin_port = htons(hb->reply_port);
                }
            }
        }
    }

    void initCpuCounters() {
        FILETIME ft_create{}, ft_exit{}, ft_kern{}, ft_user{};
        GetProcessTimes(GetCurrentProcess(), &ft_create, &ft_exit, &ft_kern, &ft_user);
        prev_cpu_kernel_ = fileTimeToU64(ft_kern);
        prev_cpu_user_ = fileTimeToU64(ft_user);
        prev_cpu_wall_us_ = monotonicNowUs();
    }

    float sampleCpuPct() {
        const uint64_t now_us = monotonicNowUs();
        const uint64_t wall_us = (now_us > prev_cpu_wall_us_) ? (now_us - prev_cpu_wall_us_) : 0;
        if (wall_us < 250000ULL) return last_cpu_pct_;

        FILETIME ft_create{}, ft_exit{}, ft_kern{}, ft_user{};
        GetProcessTimes(GetCurrentProcess(), &ft_create, &ft_exit, &ft_kern, &ft_user);
        uint64_t k = fileTimeToU64(ft_kern);
        uint64_t u = fileTimeToU64(ft_user);

        // FILETIME is in 100-ns units; divide by 10 to get microseconds
        double proc_us = static_cast<double>((k - prev_cpu_kernel_) + (u - prev_cpu_user_)) * 0.1;
        double pct = (proc_us / (static_cast<double>(wall_us) * static_cast<double>(num_processors_))) * 100.0;

        prev_cpu_kernel_ = k;
        prev_cpu_user_ = u;
        prev_cpu_wall_us_ = now_us;
        last_cpu_pct_ = static_cast<float>(std::clamp(pct, 0.0, 100.0));
        return last_cpu_pct_;
    }

    static uint64_t fileTimeToU64(const FILETIME& ft) {
        return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
    }

    void workerLoop() {
        openSockets(udp_port_.load());

        LaserBridgeEngine engine;
        SafetyWatchdog out_safety;
        BeyondIpcAdapter beyond_ipc;
        BeyondSimAdapter beyond_sim;
        TestPatternGenerator pattern_gen;
        LaserSimulator sim_analyzer(60, 24);

        beyond_sim.open("127.0.0.1", 9022);
        beyond_ipc.open("BEYOND", 0);

        std::vector<uint8_t> recv_buf(65536);
        LaserFrame latest_resolume_frame;
        bool has_resolume_frame = false;
        double transport_lat_ms = 0.0;
        double proc_lat_ms = 0.0;
        uint16_t src_w = TestPatternGenerator::kWidth;
        uint16_t src_h = TestPatternGenerator::kHeight;
        float resolume_bpm = 120.0f;

        uint64_t fps_window_start_us = monotonicNowUs();
        uint64_t last_heartbeat_us = 0;
        uint32_t proc_frames_in_win = 0;
        uint32_t out_frames_in_win = 0;
        uint32_t in_frames_prev = 0;
        float meas_in_fps = 0.0f;
        float meas_proc_fps = 0.0f;
        float meas_out_fps = 0.0f;
        bool was_armed = false;
        bool silence_blanked = false;

        // High-resolution waitable timer (Windows 10 1803+) for accurate 60Hz pacing with <1% CPU
        constexpr DWORD kHighResFlag = 0x00000002; // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
        HANDLE h_timer = CreateWaitableTimerExW(nullptr, nullptr, kHighResFlag, TIMER_ALL_ACCESS);
        if (!h_timer) {
            h_timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
        }

        Logger::instance().info("studio", "Desktop Studio processing worker started (fail-closed DISARMED).");

        while (running_.load()) {
            const uint64_t loop_start_us = monotonicNowUs();

            if (rebind_udp_req_.exchange(false, std::memory_order_acq_rel)) {
                openSockets(udp_port_.load());
            }
            if (reconnect_beyond_req_.exchange(false, std::memory_order_acq_rel)) {
                Logger::instance().info("beyond", "Reconnecting to Pangolin BEYOND IPC...");
                detail::adapterReconnect(beyond_ipc);
            }

            LaserBridgeConfig cfg = config_snap_.load();
            if (fire_sweep_req_.exchange(false, std::memory_order_acq_rel)) {
                cfg.fire_sweep_trigger = true;
                engine.triggerSweep();
            }

            // Send periodic HeartbeatPacket (every 1s) so FFGL knows Desktop Studio is alive
            if (last_heartbeat_us == 0 || detail::elapsedUs(loop_start_us, last_heartbeat_us) >= 1000000ULL) {
                last_heartbeat_us = loop_start_us;
                HeartbeatPacket hb{};
                hb.magic = LASERBRIDGE_MAGIC;
                hb.version = LASERBRIDGE_PROTOCOL_VERSION;
                hb.packet_type = static_cast<uint8_t>(PacketType::HEARTBEAT);
                hb.sender_role = 2; // Desktop Studio
                hb.seq = ++ctrl_seq_;
                hb.timestamp_us = loop_start_us;
                hb.reply_port = udp_port_.load();
                hb.flags = (cfg.arm_laser ? 0x01 : 0x00) | (cfg.blackout ? 0x02 : 0x00);
                sendUdpToResolume(&hb, sizeof(hb));
            }

            // Send any pending control commands / config sync to Resolume
            flushOutgoingControl(cfg);

            // Poll incoming Resolume UDP packets
            bool got_new_udp = false;
            pollIncomingUdp(recv_buf, got_new_udp, latest_resolume_frame, transport_lat_ms, src_w, src_h, resolume_bpm);
            if (got_new_udp) has_resolume_frame = true;

            // Capture post-poll monotonic timestamp & use saturating subtraction so uint64_t can NEVER underflow
            const uint64_t post_poll_us = monotonicNowUs();
            const bool resolume_online = (last_resolume_rx_us_ > 0) &&
                                         (detail::elapsedUs(post_poll_us, last_resolume_rx_us_) < 1500000ULL);
            const InputSourceMode src_mode = getInputSource();
            const bool use_resolume = (src_mode == InputSourceMode::ResolumeLive) ||
                                      (src_mode == InputSourceMode::Auto && resolume_online && has_resolume_frame);

            LaserFrame preview_frame;
            LaserFrame output_frame;
            bool source_stalled = false;

            if (use_resolume) {
                if (!resolume_online) {
                    // Fail-closed silence timeout on Resolume Live mode!
                    source_stalled = true;
                    preview_frame = SafetyWatchdog::makeBlankFrame(cfg.zone, cfg.scan_rate_kpps);
                    output_frame = preview_frame;
                } else {
                    preview_frame = latest_resolume_frame;
                    preview_frame.scan_rate_kpps = cfg.scan_rate_kpps;
                    preview_frame.intensity = cfg.intensity;
                    preview_frame.setZones(cfg.target_zones, cfg.target_zone_count);
                    preview_frame.blackout = cfg.blackout;
                    // Apply Studio mapping geometry transform (and active zone calibration if selected)
                    detail::applyGeometryToFrame(cfg.geometry, preview_frame);
                    int cz = active_calib_zone_.load();
                    if (cz > 0) {
                        for (const auto& zc : cfg.zone_calibrations) {
                            if (zc.zone_index == static_cast<uint16_t>(cz) && zc.enabled) {
                                detail::applyGeometryToFrame(zc.transform, preview_frame);
                                preview_frame.intensity *= zc.intensity_scale;
                                break;
                            }
                        }
                    }
                    output_frame = preview_frame;
                }
            } else {
                // Local Engine driven by Built-in Test Pattern Generator
                const double t_sec = engine.getElapsedSeconds();
                TestPatternType pat = getTestPattern();
                pattern_gen.generate(pat, t_sec);

                src_w = static_cast<uint16_t>(pattern_gen.width());
                src_h = static_cast<uint16_t>(pattern_gen.height());

                // Update canvas video preview (flip vertical to match bottom-up Vectorizer coords)
                if (!resolume_online || detail::elapsedUs(post_poll_us, last_resolume_preview_us_) > 1000000ULL) {
                    PreviewImageSnapshot vs;
                    vs.width = pattern_gen.width();
                    vs.height = pattern_gen.height();
                    vs.version = ++preview_ver_;
                    convertRgbaToBgra(pattern_gen.rgbaData(), vs.width, vs.height, 4, vs.bgra, true);
                    video_preview_snap_.store(std::move(vs));
                }

                // Process frame for PREVIEW (LaserBridgeEngine already applies cfg.geometry + zone_calibrations!)
                LaserBridgeConfig preview_cfg = cfg;
                preview_cfg.arm_laser = !cfg.blackout;
                int cz = active_calib_zone_.load();
                if (cz > 0) {
                    preview_cfg.zone = static_cast<uint16_t>(cz);
                }
                engine.setConfig(preview_cfg);
                engine.updateTempoAndClip(resolume_bpm, 0.0f, false);

                MaskExtractor::ImageBuffer img{
                    pattern_gen.rgbaData(),
                    pattern_gen.width(),
                    pattern_gen.height(),
                    4,
                    pattern_gen.width() * 4
                };

                const uint64_t t0 = monotonicNowUs();
                engine.processFrame(&img, preview_frame);
                const uint64_t t1 = monotonicNowUs();
                proc_lat_ms = 0.8 * proc_lat_ms + 0.2 * (static_cast<double>(t1 - t0) / 1000.0);

                // Ensure timestamp uses shared monotonic clock & multi-zone list
                preview_frame.timestamp_us = t1;
                preview_frame.setZones(cfg.target_zones, cfg.target_zone_count);
                preview_frame.intensity = cfg.intensity;
                preview_frame.blackout = cfg.blackout;

                // Publish live mask preview (flipped vertically to match canvas Y-up display)
                const auto& mask = engine.getCachedMask();
                if (mask.size() == static_cast<size_t>(pattern_gen.width()) * pattern_gen.height()) {
                    PreviewImageSnapshot ms;
                    ms.width = pattern_gen.width();
                    ms.height = pattern_gen.height();
                    ms.version = ++preview_ver_;
                    convertRgbaToBgra(mask.data(), ms.width, ms.height, 1, ms.bgra, true);
                    mask_preview_snap_.store(std::move(ms));
                }

                output_frame = preview_frame;
                proc_frames_in_win++;
            }

            // Strict Fail-Closed Hardware Safety Gate on output_frame
            output_frame.armed = cfg.arm_laser && !cfg.blackout && !source_stalled;
            output_frame.blackout = cfg.blackout || source_stalled;
            out_safety.setArmed(output_frame.armed);
            out_safety.setBlackout(output_frame.blackout);
            out_safety.setStaticGuardEnabled(cfg.static_guard);
            out_safety.filterAndValidateFrame(output_frame, output_frame.armed);

            // Publish preview frame to Direct2D Canvas
            preview_frame.armed = output_frame.armed;
            preview_frame.blackout = cfg.blackout;
            preview_frame_snap_.store(preview_frame);

            // Dispatch to selected Output Mode
            const OutputMode out_mode = getOutputMode();
            if (out_mode == OutputMode::BeyondLive) {
                if (cfg.blackout || source_stalled) {
                    if (!silence_blanked) {
                        detail::adapterBlackout(beyond_ipc);
                        beyond_ipc.sendFrame(SafetyWatchdog::makeBlankFrame(cfg.zone, cfg.scan_rate_kpps));
                        silence_blanked = true;
                        if (source_stalled && cfg.arm_laser) {
                            Logger::instance().warn("safety", "Resolume stream silence timeout — BEYOND output blanked (fail-closed).");
                        }
                    }
                } else {
                    silence_blanked = false;
                    if (cfg.arm_laser != was_armed) {
                        detail::adapterSetArmed(beyond_ipc, cfg.arm_laser);
                        if (!cfg.arm_laser) {
                            beyond_ipc.sendFrame(SafetyWatchdog::makeBlankFrame(cfg.zone, cfg.scan_rate_kpps));
                        }
                        was_armed = cfg.arm_laser;
                    }
                    if (cfg.arm_laser) {
                        if (beyond_ipc.sendFrame(output_frame)) {
                            out_frames_in_win++;
                        }
                    }
                }
            } else if (out_mode == OutputMode::Sim) {
                if (was_armed) {
                    detail::adapterSetArmed(beyond_ipc, false);
                    was_armed = false;
                }
                beyond_sim.sendFrame(output_frame);
                sim_analyzer.renderFrame(output_frame, out_safety.isHotspotDetected());
                out_frames_in_win++;
            } else {
                // Preview Only
                if (was_armed) {
                    detail::adapterSetArmed(beyond_ipc, false);
                    was_armed = false;
                }
            }

            // Compute FPS window every 500ms
            const uint64_t now_us = monotonicNowUs();
            const uint64_t fps_elapsed_us = detail::elapsedUs(now_us, fps_window_start_us);
            if (fps_elapsed_us >= 500000ULL) {
                double dt = static_cast<double>(fps_elapsed_us) / 1000000.0;
                uint32_t in_now = in_frame_counter_;
                meas_in_fps = static_cast<float>((in_now - in_frames_prev) / dt);
                meas_proc_fps = static_cast<float>(proc_frames_in_win / dt);
                meas_out_fps = static_cast<float>(out_frames_in_win / dt);
                in_frames_prev = in_now;
                proc_frames_in_win = 0;
                out_frames_in_win = 0;
                fps_window_start_us = now_us;
            }

            // Build & publish TelemetrySnapshot (nominal 30Hz laser frame budget for scanner load %)
            const auto stats = LaserSimulator::analyzeFrame(preview_frame, 1.0 / 30.0, out_safety.isHotspotDetected());
            TelemetrySnapshot tele{};
            tele.input_fps = resolume_online ? meas_in_fps : meas_proc_fps;
            tele.processing_fps = use_resolume ? meas_in_fps : meas_proc_fps;
            tele.output_fps = (out_mode == OutputMode::Preview) ? tele.processing_fps : meas_out_fps;
            tele.processing_latency_ms = static_cast<float>(proc_lat_ms);
            tele.transport_latency_ms = static_cast<float>(transport_lat_ms);
            tele.point_count = stats.point_count;
            tele.lit_points = stats.lit_points;
            tele.blank_points = stats.blanked_points;
            tele.dwell_points = stats.dwell_points;
            tele.max_points = cfg.maximum_points;
            tele.scanner_load_pct = stats.scanner_utilization_pct;
            tele.cpu_usage_pct = sampleCpuPct();
            tele.dropped_frames = (out_mode == OutputMode::BeyondLive) ? beyond_ipc.getDroppedFrames() : beyond_sim.getDroppedFrames();

            detail::adapterQueryStatus(beyond_ipc, tele);

            tele.resolume_connected = resolume_online;
            tele.resolume_bpm = resolume_bpm;
            tele.resolume_source_w = src_w;
            tele.resolume_source_h = src_h;
            tele.armed = cfg.arm_laser && !cfg.blackout;
            tele.blackout_active = cfg.blackout;
            tele.static_guard_active = out_safety.isHotspotDetected();

            if (source_stalled) {
                tele.setLastError("Resolume stream timeout (fail-closed blank)");
            } else if (recv_sock_ == INVALID_SOCKET) {
                tele.setLastError("UDP port bind busy");
            }

            telemetry_snap_.store(tele);

            // Accurate ~60 Hz pacing with near-zero CPU idle overhead
            const uint64_t elapsed_us = detail::elapsedUs(monotonicNowUs(), loop_start_us);
            constexpr uint64_t kTargetPeriodUs = 16666ULL;
            if (elapsed_us < kTargetPeriodUs) {
                const uint64_t wait_us = kTargetPeriodUs - elapsed_us;
                if (h_timer) {
                    LARGE_INTEGER due{};
                    due.QuadPart = -static_cast<LONGLONG>(wait_us * 10ULL); // 100ns relative units
                    SetWaitableTimer(h_timer, &due, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject(h_timer, 30);
                } else {
                    std::this_thread::sleep_for(std::chrono::microseconds(wait_us));
                }
            }
        }

        if (h_timer) CloseHandle(h_timer);

        // Fail-closed safe teardown
        detail::adapterBlackout(beyond_ipc);
        detail::adapterSetArmed(beyond_ipc, false);
        beyond_ipc.sendFrame(SafetyWatchdog::makeBlankFrame(1, 30));
        beyond_ipc.close();
        beyond_sim.close();
        closeSockets();
    }

    std::atomic<bool> running_{false};
    std::thread worker_;

    ThreadSafeSnapshot<LaserBridgeConfig> config_snap_;
    ThreadSafeSnapshot<TelemetrySnapshot> telemetry_snap_;
    ThreadSafeSnapshot<LaserFrame> preview_frame_snap_;
    ThreadSafeSnapshot<PreviewImageSnapshot> video_preview_snap_;
    ThreadSafeSnapshot<PreviewImageSnapshot> mask_preview_snap_;

    std::atomic<int> input_source_{static_cast<int>(InputSourceMode::Auto)};
    std::atomic<int> test_pattern_{static_cast<int>(TestPatternType::GeometricLogo)};
    std::atomic<int> output_mode_{static_cast<int>(OutputMode::Preview)};
    std::atomic<int> active_calib_zone_{0};
    std::atomic<uint16_t> udp_port_{LASERBRIDGE_DEFAULT_DATA_PORT};

    std::atomic<bool> pending_config_sync_{false};
    std::atomic<bool> reconnect_beyond_req_{false};
    std::atomic<bool> rebind_udp_req_{false};
    std::atomic<bool> fire_sweep_req_{false};

    SOCKET recv_sock_ = INVALID_SOCKET;
    SOCKET ctrl_sock_ = INVALID_SOCKET;
    uint32_t ctrl_seq_ = 0;
    uint64_t preview_ver_ = 0;
    uint64_t last_resolume_rx_us_ = 0;
    uint64_t last_resolume_preview_us_ = 0;
    uint32_t in_frame_counter_ = 0;

    mutable std::mutex ctrl_mutex_;
    std::vector<ControlCommandPacket> pending_cmds_;

    mutable std::mutex peer_mutex_;
    sockaddr_in resolume_ctrl_addr_{};
    std::string resolume_peer_str_ = "Waiting (UDP:9022)";

    // Real CPU tracking
    DWORD num_processors_ = 1;
    uint64_t prev_cpu_kernel_ = 0;
    uint64_t prev_cpu_user_ = 0;
    uint64_t prev_cpu_wall_us_ = 0;
    float last_cpu_pct_ = 0.0f;
};

} // namespace laserbridge::studio
