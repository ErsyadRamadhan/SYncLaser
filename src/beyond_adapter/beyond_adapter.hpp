#pragma once

#include "../common/laser_types.hpp"
#include "../common/safety.hpp"
#include "../common/logger.hpp"
#include "beyond_protocol.hpp"

#include <string>
#include <memory>
#include <atomic>
#include <chrono>
#include <vector>
#include <array>
#include <mutex>
#include <cstring>
#include <cmath>
#include <algorithm>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

namespace laserbridge {

enum class BeyondConnectionState : uint8_t {
    Disconnected = 0,
    Connecting   = 1,
    Connected    = 2,
    Recovering   = 3,
    Error        = 4
};

inline const char* beyondConnectionStateName(BeyondConnectionState state) {
    switch (state) {
        case BeyondConnectionState::Disconnected: return "Disconnected";
        case BeyondConnectionState::Connecting:   return "Connecting";
        case BeyondConnectionState::Connected:    return "Connected";
        case BeyondConnectionState::Recovering:   return "Recovering";
        case BeyondConnectionState::Error:        return "Error";
    }
    return "Unknown";
}

#ifdef _WIN32
// Reference-counted Winsock initializer so multiple sockets/adapters coexist safely.
class WinsockSession {
public:
    WinsockSession() {
        std::lock_guard<std::mutex> lock(mutex());
        if (refCount()++ == 0) {
            WSADATA wsa{};
            initialized() = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        }
    }

    ~WinsockSession() {
        std::lock_guard<std::mutex> lock(mutex());
        if (--refCount() == 0 && initialized()) {
            WSACleanup();
            initialized() = false;
        }
    }

    WinsockSession(const WinsockSession&) = delete;
    WinsockSession& operator=(const WinsockSession&) = delete;

private:
    static std::mutex& mutex() { static std::mutex m; return m; }
    static int& refCount() { static int c = 0; return c; }
    static bool& initialized() { static bool ok = false; return ok; }
};
#endif

class IBeyondAdapter {
public:
    virtual ~IBeyondAdapter() = default;
    virtual bool open(const std::string& host, uint16_t port) = 0;
    virtual bool sendFrame(const LaserFrame& frame) = 0;
    virtual void close() = 0;
    virtual bool isConnected() const = 0;

    virtual uint64_t getSentFrames() const = 0;
    virtual uint64_t getDroppedFrames() const = 0;
    virtual double getAverageLatencyMs() const = 0;
};

// ============================================================================
// 1. In-Process / Simulated Adapter for offline testing & hardware-free mode
// ============================================================================
class BeyondSimAdapter : public IBeyondAdapter {
public:
    BeyondSimAdapter() : connected_(false), sent_frames_(0), dropped_frames_(0) {}

    bool open(const std::string& host, uint16_t port) override {
        std::lock_guard<std::mutex> lock(mutex_);
        connected_ = true;
        target_host_ = host;
        target_port_ = port;
        return true;
    }

    bool sendFrame(const LaserFrame& frame) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            dropped_frames_++;
            return false;
        }

        const uint64_t now_us = monotonicNowUs();
        if (frame.timestamp_us > 0 && now_us >= frame.timestamp_us) {
            const double latency_ms = static_cast<double>(now_us - frame.timestamp_us) / 1000.0;
            if (latency_ms < 10000.0) {
                accum_latency_ms_ += latency_ms;
                latency_samples_++;
            }
        }

        last_received_frame_ = frame;
        sent_frames_++;
        return true;
    }

    void close() override {
        std::lock_guard<std::mutex> lock(mutex_);
        connected_ = false;
    }

    bool isConnected() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return connected_;
    }

    uint64_t getSentFrames() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return sent_frames_;
    }

    uint64_t getDroppedFrames() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return dropped_frames_;
    }

    double getAverageLatencyMs() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return (latency_samples_ > 0) ? (accum_latency_ms_ / static_cast<double>(latency_samples_)) : 0.0;
    }

    LaserFrame getLastFrame() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_received_frame_;
    }

private:
    mutable std::mutex mutex_;
    bool connected_;
    std::string target_host_;
    uint16_t target_port_ = 0;
    uint64_t sent_frames_;
    uint64_t dropped_frames_;
    double accum_latency_ms_ = 0.0;
    uint64_t latency_samples_ = 0;
    LaserFrame last_received_frame_;
};

// ============================================================================
// 2. Network UDP Adapter (Protocol v2: Frames, Preview, Control, Heartbeat)
// ============================================================================
class BeyondNetAdapter : public IBeyondAdapter {
public:
    static constexpr size_t kMaxUdpPoints = MAX_POINTS_PER_PACKET; // 64 + 4096*8 = 32,832 B (< 65,507 B UDP cap)

    BeyondNetAdapter()
#ifdef _WIN32
        : sock_(INVALID_SOCKET)
        , connected_(false)
#else
        : connected_(false)
#endif
        , sent_frames_(0)
        , dropped_frames_(0) {
        frame_buf_.reserve(sizeof(LaserPacketHeader) + kMaxUdpPoints * sizeof(PangolinWirePoint));
        preview_buf_.reserve(sizeof(PreviewFrameHeader) + 160 * 90 * 3);
    }

    ~BeyondNetAdapter() override {
        close();
    }

    bool open(const std::string& host, uint16_t port) override {
        std::lock_guard<std::mutex> lock(mutex_);
        closeLocked();
        host_ = host.empty() ? std::string("127.0.0.1") : host;
        port_ = (port == 0) ? LASERBRIDGE_DEFAULT_DATA_PORT : port;

#ifdef _WIN32
        sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock_ == INVALID_SOCKET) {
            return false;
        }

        int buf_size = 1024 * 1024;
        setsockopt(sock_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&buf_size), sizeof(buf_size));

        std::memset(&dest_addr_, 0, sizeof(dest_addr_));
        dest_addr_.sin_family = AF_INET;
        dest_addr_.sin_port = htons(port_);
        if (inet_pton(AF_INET, host_.c_str(), &dest_addr_.sin_addr) != 1) {
            inet_pton(AF_INET, "127.0.0.1", &dest_addr_.sin_addr);
        }

        connected_ = true;
        return true;
#else
        return false;
#endif
    }

    void setStaticGuardFlag(bool enabled) {
        static_guard_flag_.store(enabled, std::memory_order_relaxed);
    }

    bool sendFrame(const LaserFrame& frame) override {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        if (!connected_ || sock_ == INVALID_SOCKET) {
            dropped_frames_++;
            return false;
        }

        const uint64_t now_us = monotonicNowUs();
        const size_t src_count = frame.points.size();
        const size_t count = std::min(src_count, kMaxUdpPoints);
        const size_t packet_size = sizeof(LaserPacketHeader) + count * sizeof(PangolinWirePoint);

        frame_buf_.resize(packet_size);
        LaserPacketHeader* hdr = reinterpret_cast<LaserPacketHeader*>(frame_buf_.data());
        std::memset(hdr, 0, sizeof(LaserPacketHeader));

        hdr->magic = LASERBRIDGE_MAGIC;
        hdr->version = LASERBRIDGE_PROTOCOL_VERSION;
        hdr->packet_type = static_cast<uint8_t>(PacketType::FRAME);
        hdr->zone_index = frame.zone_index;
        hdr->active_zone_count = std::clamp<uint8_t>(frame.active_zone_count, 1, 16);
        std::memcpy(hdr->active_zones, frame.active_zones, sizeof(hdr->active_zones));
        if (hdr->active_zones[0] == 0) {
            hdr->active_zones[0] = static_cast<uint8_t>(std::clamp<uint16_t>(frame.zone_index, 1, 32));
            hdr->active_zone_count = 1;
        }
        hdr->frame_index = frame.frame_index;
        hdr->timestamp_us = (frame.timestamp_us > 0) ? frame.timestamp_us : now_us;
        hdr->point_count = static_cast<uint16_t>(count);
        hdr->scan_rate_kpps = frame.scan_rate_kpps;
        hdr->intensity = frame.intensity;
        hdr->flags = 0;
        if (frame.armed && !frame.blackout) hdr->flags |= PACKET_FLAG_ARMED;
        if (frame.blackout) hdr->flags |= PACKET_FLAG_BLACKOUT;
        if (static_guard_flag_.load(std::memory_order_relaxed)) hdr->flags |= PACKET_FLAG_STATIC_GUARD;
        hdr->mode = static_cast<uint8_t>(frame.mode);
        hdr->source_width = frame.source_width;
        hdr->source_height = frame.source_height;

        PangolinWirePoint* wire_pts = reinterpret_cast<PangolinWirePoint*>(
            frame_buf_.data() + sizeof(LaserPacketHeader));

        if (src_count <= kMaxUdpPoints) {
            for (size_t i = 0; i < count; ++i) {
                encodePoint(frame.points[i], wire_pts[i]);
            }
        } else {
            // Blanking-safe fallback when exceeding single-datagram cap:
            // If ANY skipped point between prev_idx + 1 and idx was blanked, force blanking
            // so UDP downsampling can never bridge disconnected contours with a lit line.
            const double stride = static_cast<double>(src_count - 1) / static_cast<double>(count - 1);
            size_t prev_idx = 0;
            for (size_t i = 0; i < count; ++i) {
                size_t idx = std::min<size_t>(static_cast<size_t>(std::llround(i * stride)), src_count - 1);
                bool span_blanked = false;
                if (i > 0) {
                    const size_t scan_start = std::min(prev_idx + 1, idx);
                    for (size_t k = scan_start; k <= idx; ++k) {
                        const auto& sp = frame.points[k];
                        if (sp.isBlanked() || (sp.r == 0 && sp.g == 0 && sp.b == 0)) {
                            span_blanked = true;
                            break;
                        }
                    }
                }
                encodePoint(frame.points[idx], wire_pts[i]);
                if (span_blanked) {
                    wire_pts[i].r = wire_pts[i].g = wire_pts[i].b = 0;
                    wire_pts[i].flags = 0; // Clear WIRE_PT_LIT so transition stays blanked
                }
                prev_idx = idx;
            }
        }

        const int sent = sendto(sock_,
                                reinterpret_cast<const char*>(frame_buf_.data()),
                                static_cast<int>(packet_size),
                                0,
                                reinterpret_cast<const sockaddr*>(&dest_addr_),
                                sizeof(dest_addr_));

        if (sent == SOCKET_ERROR || sent < static_cast<int>(sizeof(LaserPacketHeader))) {
            dropped_frames_++;
            return false;
        }

        const uint64_t end_us = monotonicNowUs();
        const double sample_ms = static_cast<double>(end_us - now_us) / 1000.0;
        avg_latency_ms_ = (sent_frames_ == 0) ? sample_ms : (avg_latency_ms_ * 0.9 + sample_ms * 0.1);
        sent_frames_++;
        return true;
#else
        dropped_frames_++;
        return false;
#endif
    }

    // Downsample RGBA32 source frame to 120x68 RGB24 (~24.5 KB single UDP datagram)
    bool sendPreviewFrame(const uint8_t* rgba, int src_w, int src_h,
                          uint32_t frame_index = 0, int dst_w = 120, int dst_h = 68,
                          bool flip_vertical = true) {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        if (!connected_ || sock_ == INVALID_SOCKET || !rgba || src_w <= 0 || src_h <= 0) {
            return false;
        }

        dst_w = std::clamp(dst_w, 16, 160);
        dst_h = std::clamp(dst_h, 16, 90);
        const size_t payload_bytes = static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 3;
        const size_t packet_size = sizeof(PreviewFrameHeader) + payload_bytes;
        if (packet_size > 60000) return false;

        preview_buf_.resize(packet_size);
        PreviewFrameHeader* hdr = reinterpret_cast<PreviewFrameHeader*>(preview_buf_.data());
        std::memset(hdr, 0, sizeof(PreviewFrameHeader));
        hdr->magic = LASERBRIDGE_MAGIC;
        hdr->version = LASERBRIDGE_PROTOCOL_VERSION;
        hdr->packet_type = static_cast<uint8_t>(PacketType::PREVIEW_FRAME);
        hdr->pixel_format = static_cast<uint8_t>(PreviewPixelFormat::RGB24);
        hdr->frame_index = frame_index;
        hdr->timestamp_us = monotonicNowUs();
        hdr->width = static_cast<uint16_t>(dst_w);
        hdr->height = static_cast<uint16_t>(dst_h);
        hdr->payload_bytes = static_cast<uint32_t>(payload_bytes);

        uint8_t* dst = preview_buf_.data() + sizeof(PreviewFrameHeader);
        for (int y = 0; y < dst_h; ++y) {
            int sy = (y * src_h) / dst_h;
            if (flip_vertical) sy = (src_h - 1) - sy;
            sy = std::clamp(sy, 0, src_h - 1);
            const uint8_t* src_row = rgba + static_cast<size_t>(sy) * static_cast<size_t>(src_w) * 4;
            uint8_t* dst_row = dst + static_cast<size_t>(y) * static_cast<size_t>(dst_w) * 3;
            for (int x = 0; x < dst_w; ++x) {
                int sx = std::clamp((x * src_w) / dst_w, 0, src_w - 1);
                const uint8_t* sp = src_row + static_cast<size_t>(sx) * 4;
                dst_row[x * 3 + 0] = sp[0];
                dst_row[x * 3 + 1] = sp[1];
                dst_row[x * 3 + 2] = sp[2];
            }
        }

        const int sent = sendto(sock_,
                                reinterpret_cast<const char*>(preview_buf_.data()),
                                static_cast<int>(packet_size),
                                0,
                                reinterpret_cast<const sockaddr*>(&dest_addr_),
                                sizeof(dest_addr_));
        return sent == static_cast<int>(packet_size);
#else
        return false;
#endif
    }

    bool sendControlCommand(const ControlCommandPacket& cmd,
                            const std::string& override_host = "",
                            uint16_t override_port = 0) {
        ControlCommandPacket pkt = cmd;
        pkt.magic = LASERBRIDGE_MAGIC;
        pkt.version = LASERBRIDGE_PROTOCOL_VERSION;
        pkt.packet_type = static_cast<uint8_t>(PacketType::CONTROL_CMD);
        if (pkt.timestamp_us == 0) pkt.timestamp_us = monotonicNowUs();
        return sendRawPacket(&pkt, sizeof(pkt), override_host, override_port);
    }

    bool sendHeartbeat(uint8_t sender_role, uint16_t reply_port, uint16_t flags = 0,
                       const std::string& override_host = "", uint16_t override_port = 0) {
        HeartbeatPacket hb{};
        hb.magic = LASERBRIDGE_MAGIC;
        hb.version = LASERBRIDGE_PROTOCOL_VERSION;
        hb.packet_type = static_cast<uint8_t>(PacketType::HEARTBEAT);
        hb.sender_role = sender_role;
        hb.seq = ++heartbeat_seq_;
        hb.timestamp_us = monotonicNowUs();
        hb.reply_port = reply_port;
        hb.flags = flags;
        return sendRawPacket(&hb, sizeof(hb), override_host, override_port);
    }

    bool sendConfigSyncJson(const std::string& json_payload, uint32_t seq = 0,
                            const std::string& override_host = "", uint16_t override_port = 0) {
        if (json_payload.size() > 60000) return false;
        std::vector<uint8_t> buf(sizeof(ConfigSyncHeader) + json_payload.size());
        ConfigSyncHeader* hdr = reinterpret_cast<ConfigSyncHeader*>(buf.data());
        hdr->magic = LASERBRIDGE_MAGIC;
        hdr->version = LASERBRIDGE_PROTOCOL_VERSION;
        hdr->packet_type = static_cast<uint8_t>(PacketType::CONFIG_SYNC);
        hdr->encoding = 1;
        hdr->seq = seq;
        hdr->timestamp_us = monotonicNowUs();
        hdr->payload_bytes = static_cast<uint32_t>(json_payload.size());
        if (!json_payload.empty()) {
            std::memcpy(buf.data() + sizeof(ConfigSyncHeader), json_payload.data(), json_payload.size());
        }
        return sendRawPacket(buf.data(), buf.size(), override_host, override_port);
    }

    bool sendTelemetry(const TelemetrySnapshot& snap, uint32_t seq = 0,
                       const std::string& override_host = "", uint16_t override_port = 0) {
        std::array<uint8_t, sizeof(TelemetryPacketHeader) + sizeof(TelemetrySnapshot)> buf{};
        TelemetryPacketHeader* hdr = reinterpret_cast<TelemetryPacketHeader*>(buf.data());
        hdr->magic = LASERBRIDGE_MAGIC;
        hdr->version = LASERBRIDGE_PROTOCOL_VERSION;
        hdr->packet_type = static_cast<uint8_t>(PacketType::TELEMETRY);
        hdr->reserved0 = 0;
        hdr->seq = seq;
        hdr->timestamp_us = monotonicNowUs();
        hdr->payload_bytes = static_cast<uint32_t>(sizeof(TelemetrySnapshot));
        std::memcpy(buf.data() + sizeof(TelemetryPacketHeader), &snap, sizeof(TelemetrySnapshot));
        return sendRawPacket(buf.data(), buf.size(), override_host, override_port);
    }

    void close() override {
        std::lock_guard<std::mutex> lock(mutex_);
        closeLocked();
    }

    bool isConnected() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return connected_;
    }

    uint64_t getSentFrames() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return sent_frames_;
    }

    uint64_t getDroppedFrames() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return dropped_frames_;
    }

    double getAverageLatencyMs() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return avg_latency_ms_;
    }

private:
    static void encodePoint(const LaserPoint& pt, PangolinWirePoint& out) {
        out.x = static_cast<int16_t>(std::clamp(pt.x * 32767.0f, -32768.0f, 32767.0f));
        out.y = static_cast<int16_t>(std::clamp(pt.y * 32767.0f, -32768.0f, 32767.0f));
        if (pt.isBlanked()) {
            out.r = out.g = out.b = 0;
        } else {
            out.r = pt.r;
            out.g = pt.g;
            out.b = pt.b;
        }
        out.flags = encodeWirePointFlags(pt.flags);
    }

    bool sendRawPacket(const void* data, size_t len,
                       const std::string& override_host, uint16_t override_port) {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        if (!connected_ || sock_ == INVALID_SOCKET || !data || len == 0) return false;

        sockaddr_in target = dest_addr_;
        if (!override_host.empty()) {
            inet_pton(AF_INET, override_host.c_str(), &target.sin_addr);
        }
        if (override_port != 0) {
            target.sin_port = htons(override_port);
        }

        const int sent = sendto(sock_,
                                reinterpret_cast<const char*>(data),
                                static_cast<int>(len),
                                0,
                                reinterpret_cast<const sockaddr*>(&target),
                                sizeof(target));
        return sent == static_cast<int>(len);
#else
        return false;
#endif
    }

    void closeLocked() {
#ifdef _WIN32
        if (sock_ != INVALID_SOCKET) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
#endif
        connected_ = false;
    }

#ifdef _WIN32
    WinsockSession wsa_;
    SOCKET sock_;
    sockaddr_in dest_addr_{};
#endif
    mutable std::mutex mutex_;
    bool connected_;
    std::string host_;
    uint16_t port_ = 0;
    uint64_t sent_frames_;
    uint64_t dropped_frames_;
    double avg_latency_ms_ = 0.0;
    uint32_t heartbeat_seq_ = 0;
    std::atomic<bool> static_guard_flag_{true};

    std::vector<uint8_t> frame_buf_;
    std::vector<uint8_t> preview_buf_;
};

// ============================================================================
// 2B. Non-Blocking UDP Control / Config / Heartbeat Receiver (Port 9023)
// ============================================================================
class ControlReceiver {
public:
    struct ReceivedMessage {
        PacketType type = PacketType::HEARTBEAT;
        ControlCommandPacket cmd{};
        HeartbeatPacket heartbeat{};
        TelemetrySnapshot telemetry{};
        std::string config_json;
        uint32_t sender_ip_nbo = 0;
        uint16_t sender_port = 0;
    };

    ControlReceiver()
#ifdef _WIN32
        : sock_(INVALID_SOCKET)
#endif
    {
        recv_buf_.resize(65536);
    }

    ~ControlReceiver() {
        close();
    }

    bool open(uint16_t bind_port = LASERBRIDGE_DEFAULT_CONTROL_PORT) {
        std::lock_guard<std::mutex> lock(mutex_);
        closeLocked();
#ifdef _WIN32
        sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock_ == INVALID_SOCKET) return false;

        int reuse = 1;
        setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        u_long non_blocking = 1;
        ioctlsocket(sock_, FIONBIO, &non_blocking);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(bind_port);
        addr.sin_addr.s_addr = INADDR_ANY;

        if (bind(sock_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
            return false;
        }

        port_ = bind_port;
        open_ = true;
        return true;
#else
        return false;
#endif
    }

    void close() {
        std::lock_guard<std::mutex> lock(mutex_);
        closeLocked();
    }

    bool isOpen() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return open_;
    }

    uint16_t getPort() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return port_;
    }

    bool pollMessage(ReceivedMessage& out) {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        if (!open_ || sock_ == INVALID_SOCKET) return false;

        sockaddr_in from{};
        int from_len = sizeof(from); // Always reset before every recvfrom!
        const int n = recvfrom(sock_,
                               reinterpret_cast<char*>(recv_buf_.data()),
                               static_cast<int>(recv_buf_.size()),
                               0,
                               reinterpret_cast<sockaddr*>(&from),
                               &from_len);
        if (n < 8) return false;

        uint32_t magic = 0;
        uint16_t version = 0;
        std::memcpy(&magic, recv_buf_.data(), 4);
        std::memcpy(&version, recv_buf_.data() + 4, 2);
        if (magic != LASERBRIDGE_MAGIC || version != LASERBRIDGE_PROTOCOL_VERSION) {
            return false;
        }

        const PacketType ptype = static_cast<PacketType>(recv_buf_[6]);
        out = ReceivedMessage{};
        out.type = ptype;
        out.sender_ip_nbo = from.sin_addr.s_addr;
        out.sender_port = ntohs(from.sin_port);

        switch (ptype) {
            case PacketType::CONTROL_CMD:
                if (n < static_cast<int>(sizeof(ControlCommandPacket))) return false;
                std::memcpy(&out.cmd, recv_buf_.data(), sizeof(ControlCommandPacket));
                return true;

            case PacketType::HEARTBEAT:
                if (n < static_cast<int>(sizeof(HeartbeatPacket))) return false;
                std::memcpy(&out.heartbeat, recv_buf_.data(), sizeof(HeartbeatPacket));
                return true;

            case PacketType::CONFIG_SYNC: {
                if (n < static_cast<int>(sizeof(ConfigSyncHeader))) return false;
                ConfigSyncHeader hdr{};
                std::memcpy(&hdr, recv_buf_.data(), sizeof(ConfigSyncHeader));
                if (static_cast<size_t>(n) < sizeof(ConfigSyncHeader) + hdr.payload_bytes) return false;
                out.config_json.assign(
                    reinterpret_cast<const char*>(recv_buf_.data() + sizeof(ConfigSyncHeader)),
                    hdr.payload_bytes);
                return true;
            }

            case PacketType::TELEMETRY: {
                if (n < static_cast<int>(sizeof(TelemetryPacketHeader) + sizeof(TelemetrySnapshot))) return false;
                std::memcpy(&out.telemetry,
                            recv_buf_.data() + sizeof(TelemetryPacketHeader),
                            sizeof(TelemetrySnapshot));
                return true;
            }

            default:
                return false;
        }
#else
        return false;
#endif
    }

    bool pollControlCommand(ControlCommandPacket& out_cmd) {
        ReceivedMessage msg;
        while (pollMessage(msg)) {
            if (msg.type == PacketType::CONTROL_CMD) {
                out_cmd = msg.cmd;
                return true;
            }
        }
        return false;
    }

private:
    void closeLocked() {
#ifdef _WIN32
        if (sock_ != INVALID_SOCKET) {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
#endif
        open_ = false;
        port_ = 0;
    }

#ifdef _WIN32
    WinsockSession wsa_;
    SOCKET sock_;
#endif
    mutable std::mutex mutex_;
    bool open_ = false;
    uint16_t port_ = 0;
    std::vector<uint8_t> recv_buf_;
};

// ============================================================================
// 3. Official Pangolin BEYOND SDK Adapter (Documented BEYONDIO.dll Zone Image API)
// ============================================================================
#pragma pack(push, 1)
struct BeyondPoint20 {
    float x;           // -32768.0f to +32767.0f
    float y;           // -32768.0f to +32767.0f
    float z;           // 0.0f
    int32_t color;     // Windows COLORREF 0x00BBGGRR: r | (g << 8) | (b << 16); 0 = blank
    uint8_t rep_count; // Repeat counter (0 = no repeats)
    uint8_t focus;     // Reserved (0)
    uint8_t status;    // Reserved (0)
    uint8_t zero;      // Always 0
};
#pragma pack(pop)

static_assert(sizeof(BeyondPoint20) == 20, "TSdkImagePoint / BeyondPoint20 must be 20 bytes");

class BeyondIpcAdapter : public IBeyondAdapter {
public:
    static constexpr size_t kMaxBeyondPoints = 8192;
    static constexpr int kMaxZones = 32;

#ifdef _WIN32
    typedef int32_t (__stdcall *pfn_ldbCreate)(void);
    typedef int32_t (__stdcall *pfn_ldbDestroy)(void);
    typedef int32_t (__stdcall *pfn_ldbGetDllVersion)(void);
    typedef int32_t (__stdcall *pfn_ldbBeyondExeStarted)(void);
    typedef int32_t (__stdcall *pfn_ldbBeyondExeReady)(void);
    typedef int32_t (__stdcall *pfn_ldbGetBeyondVersion)(void);
    typedef int32_t (__stdcall *pfn_ldbGetZoneCount)(void);
    typedef int32_t (__stdcall *pfn_ldbGetProjectorCount)(void);
    typedef int32_t (__stdcall *pfn_ldbEnableLaserOutput)(void);
    typedef int32_t (__stdcall *pfn_ldbDisableLaserOutput)(void);
    typedef int32_t (__stdcall *pfn_ldbBlackout)(void);
    typedef int32_t (__stdcall *pfn_ldbCreateZoneImage)(int32_t AZoneIndex, const char* AImageName);
    typedef int32_t (__stdcall *pfn_ldbDeleteZoneImage)(const char* AImageName);
    typedef int32_t (__stdcall *pfn_ldbSendFrameToImage)(const char* AImageName,
                                                         int32_t ACount,
                                                         const void* AFrame,
                                                         const void* AZones,
                                                         int32_t ARate);
#endif

    BeyondIpcAdapter() {
        bpts_.reserve(kMaxBeyondPoints);
        zones_buf_.fill(0);
        zone_image_created_.fill(false);
    }

    ~BeyondIpcAdapter() override {
        close();
    }

    BeyondIpcAdapter(const BeyondIpcAdapter&) = delete;
    BeyondIpcAdapter& operator=(const BeyondIpcAdapter&) = delete;

    // Loads BEYONDIO.dll and checks BEYOND.exe readiness.
    // STRICT FAIL-CLOSED: NEVER calls ldbEnableLaserOutput() here.
    bool open(const std::string& /*host_or_title*/, uint16_t /*port*/) override {
        std::lock_guard<std::mutex> lock(mutex_);
        return openLocked();
    }

    bool reconnect() {
        std::lock_guard<std::mutex> lock(mutex_);
        zone_image_created_.fill(false);
        if (!dll_loaded_) {
            return openLocked();
        }
        return pollBeyondStatusLocked(true);
    }

    bool sendFrame(const LaserFrame& frame) override {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        const uint64_t now_us = monotonicNowUs();

        if (!dll_loaded_) {
            // Lazy retry every 2 seconds if DLL wasn't available at startup
            if (now_us - last_dll_retry_us_ > 2000000ULL) {
                last_dll_retry_us_ = now_us;
                openLocked();
            }
            if (!dll_loaded_) {
                dropped_frames_++;
                return false;
            }
        }

        if (!ensureBeyondReadyLocked(now_us)) {
            dropped_frames_++;
            return false;
        }

        // Fail-closed: if disarmed or blacked out, push explicit blank frame to clear BEYOND buffer
        if (!frame.armed || frame.blackout) {
            return sendBlankFrameLocked(frame.zone_index, frame.active_zones, frame.active_zone_count);
        }

        // Convert normalized [-1, +1] points to BEYOND TSdkImagePoint [-32768, +32767]
        const size_t count = std::min(frame.points.size(), kMaxBeyondPoints);
        if (count == 0) {
            return sendBlankFrameLocked(frame.zone_index, frame.active_zones, frame.active_zone_count);
        }

        bpts_.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const auto& pt = frame.points[i];
            auto& dst = bpts_[i];
            dst.x = std::clamp(pt.x * 32767.0f, -32768.0f, 32767.0f);
            dst.y = std::clamp(pt.y * 32767.0f, -32768.0f, 32767.0f);
            dst.z = 0.0f;
            dst.rep_count = 0;
            dst.focus = 0;
            dst.status = 0;
            dst.zero = 0;
            if (pt.isBlanked() || (pt.r == 0 && pt.g == 0 && pt.b == 0)) {
                dst.color = 0; // Documented BEYOND TSdkImagePoint blanking (Color=0, Status=0)
            } else {
                dst.color = static_cast<int32_t>(
                    static_cast<uint32_t>(pt.r) |
                    (static_cast<uint32_t>(pt.g) << 8) |
                    (static_cast<uint32_t>(pt.b) << 16));
            }
        }

        const int32_t pps = std::clamp<int32_t>(
            (frame.scan_rate_kpps > 0) ? static_cast<int32_t>(frame.scan_rate_kpps) * 1000 : 30000,
            8000, 60000);
        const int32_t neg_sample_rate = -pps; // Documented: negative ARate = exact points/sec

        // Collect 1-based target zones (supports single or multi-zone routing)
        uint8_t targets[16] = {};
        uint8_t target_count = collectTargetZones(frame.zone_index, frame.active_zones, frame.active_zone_count, targets);

        // Blank & retire any previously active zone images no longer targeted
        retireUnusedZonesLocked(targets, target_count);

        bool any_ok = false;
        for (uint8_t zi = 0; zi < target_count; ++zi) {
            const uint8_t z1 = targets[zi]; // 1-based
            if (!ensureZoneImageLocked(z1)) {
                continue;
            }

            // Full 256-byte zero-initialized AZones array with 1-based zone index + 0 terminator
            zones_buf_.fill(0);
            zones_buf_[0] = z1;
            zones_buf_[1] = 0;

            const std::string img_name = makeZoneImageName(z1);
            const int32_t ret = fn_ldbSendFrameToImage_(
                img_name.c_str(),
                static_cast<int32_t>(count),
                bpts_.data(),
                zones_buf_.data(),
                neg_sample_rate);

            if (ret >= 0) {
                any_ok = true;
            } else {
                // Force recreation of zone image on next frame & enter Recovering
                zone_image_created_[z1 - 1] = false;
                state_ = BeyondConnectionState::Recovering;
                last_error_ = "ldbSendFrameToImage failed (code " + std::to_string(ret) + ")";
            }
        }

        if (any_ok) {
            const uint64_t end_us = monotonicNowUs();
            const double lat_ms = static_cast<double>(end_us - now_us) / 1000.0;
            avg_latency_ms_ = (sent_frames_ == 0) ? lat_ms : (avg_latency_ms_ * 0.9 + lat_ms * 0.1);
            sent_frames_++;
            state_ = BeyondConnectionState::Connected;
            return true;
        }

        dropped_frames_++;
        return false;
#else
        dropped_frames_++;
        return false;
#endif
    }

    // Explicit operator laser output enable/disable (NEVER auto-called in open)
    bool setLaserOutputEnabled(bool enable) {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        if (!dll_loaded_ || !pollBeyondStatusLocked(true)) {
            if (!enable) {
                output_enabled_ = false;
            }
            return false;
        }

        if (enable) {
            if (!fn_ldbEnableLaserOutput_) return false;
            int32_t ret = fn_ldbEnableLaserOutput_();
            if (ret == 1) {
                output_enabled_ = true;
                Logger::instance().info("beyond", "BEYOND laser output ENABLED by operator.");
                return true;
            }
            last_error_ = "ldbEnableLaserOutput returned " + std::to_string(ret);
            return false;
        } else {
            sendBlankToAllActiveLocked();
            output_enabled_ = false;
            if (fn_ldbDisableLaserOutput_) {
                int32_t ret = fn_ldbDisableLaserOutput_();
                Logger::instance().info("beyond", "BEYOND laser output DISABLED.");
                return ret == 1;
            }
            return true;
        }
#else
        return false;
#endif
    }

    // Immediate emergency/operator blackout: blanks all zone images + disables laser + triggers BEYOND blackout
    bool blackout() {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        output_enabled_ = false;
        if (!dll_loaded_) return false;
        if (!pollBeyondStatusLocked(true)) return false;

        sendBlankToAllActiveLocked();
        if (fn_ldbDisableLaserOutput_) {
            fn_ldbDisableLaserOutput_();
        }
        bool ok = true;
        if (fn_ldbBlackout_) {
            ok = (fn_ldbBlackout_() >= 0);
        }
        Logger::instance().warn("beyond", "BEYOND BLACKOUT engaged.");
        return ok;
#else
        return false;
#endif
    }

    bool sendBlankFrame(uint16_t zone_index = 1) {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        if (!dll_loaded_ || !ensureBeyondReadyLocked(monotonicNowUs())) return false;
        uint8_t z_arr[16] = { static_cast<uint8_t>(std::clamp<uint16_t>(zone_index, 1, kMaxZones)), 0 };
        return sendBlankFrameLocked(zone_index, z_arr, 1);
#else
        return false;
#endif
    }

    void close() override {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        if (dll_loaded_) {
            if (state_ == BeyondConnectionState::Connected) {
                sendBlankToAllActiveLocked();
                deleteAllZoneImagesLocked();
            }
            if (ldb_created_ && fn_ldbDestroy_) {
                fn_ldbDestroy_();
                ldb_created_ = false;
            }
            if (hBeyondDll_) {
                FreeLibrary(hBeyondDll_);
                hBeyondDll_ = nullptr;
            }
        }
        resetFunctionPointersLocked();
        dll_loaded_ = false;
        output_enabled_ = false;
        zone_image_created_.fill(false);
        zone_count_ = 0;
        projector_count_ = 0;
        beyond_version_.clear();
        state_ = BeyondConnectionState::Disconnected;
#endif
    }

    bool isConnected() const override {
        std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
        if (!dll_loaded_) return false;
        // Refresh readiness at most every 250ms when queried
        const uint64_t now_us = monotonicNowUs();
        if (now_us - last_status_poll_us_ >= 250000ULL) {
            const_cast<BeyondIpcAdapter*>(this)->pollBeyondStatusLocked(false);
        }
        return state_ == BeyondConnectionState::Connected;
#else
        return false;
#endif
    }

    BeyondConnectionState getConnectionState() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

    uint16_t getZoneCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return zone_count_;
    }

    uint16_t getProjectorCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return projector_count_;
    }

    std::string getBeyondVersion() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return beyond_version_;
    }

    int32_t getDllVersion() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return dll_version_;
    }

    std::string getLastError() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_error_;
    }

    bool isLaserOutputEnabled() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return output_enabled_;
    }

    void populateTelemetry(TelemetrySnapshot& out) const {
        std::lock_guard<std::mutex> lock(mutex_);
        out.beyond_connected = (state_ == BeyondConnectionState::Connected);
        out.setBeyondVersion(beyond_version_.c_str());
        out.beyond_zone_count = zone_count_;
        out.beyond_projector_count = projector_count_;
        if (!last_error_.empty() && out.last_error[0] == '\0') {
            out.setLastError(last_error_.c_str());
        }
    }

    uint64_t getSentFrames() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return sent_frames_;
    }

    uint64_t getDroppedFrames() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return dropped_frames_;
    }

    double getAverageLatencyMs() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return avg_latency_ms_;
    }

private:
    static std::string makeZoneImageName(uint8_t zone_1based) {
        return "LaserBridge_Zone" + std::to_string(static_cast<int>(zone_1based));
    }

    static uint8_t collectTargetZones(uint16_t primary_zone, const uint8_t* active_zones,
                                      uint8_t active_zone_count, uint8_t out_targets[16]) {
        uint8_t n = 0;
        if (active_zones && active_zone_count > 0) {
            const uint8_t lim = std::min<uint8_t>(active_zone_count, 16);
            for (uint8_t i = 0; i < lim; ++i) {
                uint8_t z = active_zones[i];
                if (z >= 1 && z <= kMaxZones) {
                    bool dup = false;
                    for (uint8_t j = 0; j < n; ++j) {
                        if (out_targets[j] == z) { dup = true; break; }
                    }
                    if (!dup) out_targets[n++] = z;
                }
            }
        }
        if (n == 0) {
            out_targets[0] = static_cast<uint8_t>(std::clamp<uint16_t>(primary_zone, 1, kMaxZones));
            n = 1;
        }
        return n;
    }

#ifdef _WIN32
    void resetFunctionPointersLocked() {
        fn_ldbCreate_ = nullptr;
        fn_ldbDestroy_ = nullptr;
        fn_ldbGetDllVersion_ = nullptr;
        fn_ldbBeyondExeStarted_ = nullptr;
        fn_ldbBeyondExeReady_ = nullptr;
        fn_ldbGetBeyondVersion_ = nullptr;
        fn_ldbGetZoneCount_ = nullptr;
        fn_ldbGetProjectorCount_ = nullptr;
        fn_ldbEnableLaserOutput_ = nullptr;
        fn_ldbDisableLaserOutput_ = nullptr;
        fn_ldbBlackout_ = nullptr;
        fn_ldbCreateZoneImage_ = nullptr;
        fn_ldbDeleteZoneImage_ = nullptr;
        fn_ldbSendFrameToImage_ = nullptr;
    }

    bool openLocked() {
        if (!dll_loaded_) {
            state_ = BeyondConnectionState::Connecting;
            const char* candidates[] = {
                "C:\\BEYOND5.5\\BEYONDIO.dll",
                "C:\\BEYOND\\BEYONDIO.dll",
                "BEYONDIO.dll",
                "build\\BEYONDIO.dll"
            };

            for (const char* path : candidates) {
                HMODULE mod = LoadLibraryA(path);
                if (!mod) continue;

                auto f_create = reinterpret_cast<pfn_ldbCreate>(GetProcAddress(mod, "ldbCreate"));
                auto f_destroy = reinterpret_cast<pfn_ldbDestroy>(GetProcAddress(mod, "ldbDestroy"));
                auto f_ready = reinterpret_cast<pfn_ldbBeyondExeReady>(GetProcAddress(mod, "ldbBeyondExeReady"));
                auto f_create_img = reinterpret_cast<pfn_ldbCreateZoneImage>(GetProcAddress(mod, "ldbCreateZoneImage"));
                auto f_del_img = reinterpret_cast<pfn_ldbDeleteZoneImage>(GetProcAddress(mod, "ldbDeleteZoneImage"));
                auto f_send_img = reinterpret_cast<pfn_ldbSendFrameToImage>(GetProcAddress(mod, "ldbSendFrameToImage"));

                if (!f_create || !f_destroy || !f_ready || !f_create_img || !f_del_img || !f_send_img) {
                    // Never leak HMODULE if required SDK exports are missing
                    FreeLibrary(mod);
                    continue;
                }

                hBeyondDll_ = mod;
                fn_ldbCreate_ = f_create;
                fn_ldbDestroy_ = f_destroy;
                fn_ldbBeyondExeReady_ = f_ready;
                fn_ldbCreateZoneImage_ = f_create_img;
                fn_ldbDeleteZoneImage_ = f_del_img;
                fn_ldbSendFrameToImage_ = f_send_img;

                fn_ldbGetDllVersion_ = reinterpret_cast<pfn_ldbGetDllVersion>(GetProcAddress(mod, "ldbGetDllVersion"));
                fn_ldbBeyondExeStarted_ = reinterpret_cast<pfn_ldbBeyondExeStarted>(GetProcAddress(mod, "ldbBeyondExeStarted"));
                fn_ldbGetBeyondVersion_ = reinterpret_cast<pfn_ldbGetBeyondVersion>(GetProcAddress(mod, "ldbGetBeyondVersion"));
                fn_ldbGetZoneCount_ = reinterpret_cast<pfn_ldbGetZoneCount>(GetProcAddress(mod, "ldbGetZoneCount"));
                fn_ldbGetProjectorCount_ = reinterpret_cast<pfn_ldbGetProjectorCount>(GetProcAddress(mod, "ldbGetProjectorCount"));
                fn_ldbEnableLaserOutput_ = reinterpret_cast<pfn_ldbEnableLaserOutput>(GetProcAddress(mod, "ldbEnableLaserOutput"));
                fn_ldbDisableLaserOutput_ = reinterpret_cast<pfn_ldbDisableLaserOutput>(GetProcAddress(mod, "ldbDisableLaserOutput"));
                fn_ldbBlackout_ = reinterpret_cast<pfn_ldbBlackout>(GetProcAddress(mod, "ldbBlackout"));

                if (fn_ldbCreate_() != 1) {
                    FreeLibrary(hBeyondDll_);
                    hBeyondDll_ = nullptr;
                    resetFunctionPointersLocked();
                    state_ = BeyondConnectionState::Error;
                    last_error_ = "BEYONDIO.dll ldbCreate() failed";
                    Logger::instance().error("beyond", last_error_);
                    return false;
                }

                ldb_created_ = true;
                dll_loaded_ = true;
                if (fn_ldbGetDllVersion_) {
                    dll_version_ = fn_ldbGetDllVersion_();
                }
                Logger::instance().info("beyond", std::string("Loaded ") + path +
                                        " (DLL v" + std::to_string(dll_version_) + ").");
                break;
            }

            if (!dll_loaded_) {
                state_ = BeyondConnectionState::Error;
                last_error_ = "BEYONDIO.dll not found or missing Zone Image SDK exports";
                return false;
            }
        }

        // Check BEYOND.exe readiness (never auto-enables laser output!)
        return pollBeyondStatusLocked(true);
    }

    bool pollBeyondStatusLocked(bool force) {
        if (!dll_loaded_ || !fn_ldbBeyondExeReady_) return false;
        const uint64_t now_us = monotonicNowUs();
        if (!force && (now_us - last_status_poll_us_) < 250000ULL) {
            return state_ == BeyondConnectionState::Connected;
        }
        last_status_poll_us_ = now_us;

        const bool was_connected = (state_ == BeyondConnectionState::Connected);
        const int32_t ready = fn_ldbBeyondExeReady_();

        if (ready == 1) {
            if (!was_connected) {
                // Fresh connection or BEYOND restart: clear cached zone-image handles so they recreate
                zone_image_created_.fill(false);

                int32_t ver = fn_ldbGetBeyondVersion_ ? fn_ldbGetBeyondVersion_() : -1;
                int32_t zc = fn_ldbGetZoneCount_ ? fn_ldbGetZoneCount_() : -1;
                int32_t pc = fn_ldbGetProjectorCount_ ? fn_ldbGetProjectorCount_() : -1;

                beyond_version_ = (ver > 0) ? ("Build " + std::to_string(ver)) : "Connected";
                zone_count_ = (zc > 0) ? static_cast<uint16_t>(std::min<int32_t>(zc, 255)) : 0;
                projector_count_ = (pc > 0) ? static_cast<uint16_t>(std::min<int32_t>(pc, 255)) : 0;
                last_error_.clear();
                state_ = BeyondConnectionState::Connected;

                Logger::instance().info("beyond", "Connected to Pangolin BEYOND (" + beyond_version_ +
                                        ", zones=" + std::to_string(zone_count_) +
                                        ", projectors=" + std::to_string(projector_count_) + ").");
            }
            return true;
        }

        // Not ready
        if (was_connected) {
            zone_image_created_.fill(false);
            output_enabled_ = false;
            state_ = BeyondConnectionState::Recovering;
            last_error_ = "BEYOND.exe connection lost; waiting for recovery";
            Logger::instance().warn("beyond", last_error_);
        } else {
            const bool started = fn_ldbBeyondExeStarted_ && (fn_ldbBeyondExeStarted_() == 1);
            state_ = BeyondConnectionState::Connecting;
            last_error_ = started ? "BEYOND.exe starting up (waiting for SDK ready)"
                                  : "BEYOND.exe not running";
        }
        zone_count_ = 0;
        projector_count_ = 0;
        beyond_version_.clear();
        return false;
    }

    bool ensureBeyondReadyLocked(uint64_t now_us) {
        if (state_ == BeyondConnectionState::Connected) {
            // Periodically verify BEYOND is still alive (every 500ms)
            if (now_us - last_status_poll_us_ >= 500000ULL) {
                return pollBeyondStatusLocked(true);
            }
            return true;
        }
        return pollBeyondStatusLocked(false);
    }

    bool ensureZoneImageLocked(uint8_t zone_1based) {
        if (zone_1based < 1 || zone_1based > kMaxZones) return false;
        if (zone_image_created_[zone_1based - 1]) return true;

        const std::string img_name = makeZoneImageName(zone_1based);
        // Documented API: AZoneIndex is 0-based!
        const int32_t ret = fn_ldbCreateZoneImage_(static_cast<int32_t>(zone_1based - 1), img_name.c_str());
        if (ret >= 0) {
            zone_image_created_[zone_1based - 1] = true;
            return true;
        }
        last_error_ = "ldbCreateZoneImage(" + std::to_string(zone_1based - 1) + ") failed (" + std::to_string(ret) + ")";
        return false;
    }

    void retireUnusedZonesLocked(const uint8_t* targets, uint8_t target_count) {
        for (int z0 = 0; z0 < kMaxZones; ++z0) {
            if (!zone_image_created_[z0]) continue;
            const uint8_t z1 = static_cast<uint8_t>(z0 + 1);
            bool still_used = false;
            for (uint8_t i = 0; i < target_count; ++i) {
                if (targets[i] == z1) { still_used = true; break; }
            }
            if (!still_used) {
                // Blank first, then delete zone image so no stale beam remains
                sendSingleZoneBlankLocked(z1);
                const std::string img_name = makeZoneImageName(z1);
                if (fn_ldbDeleteZoneImage_) {
                    fn_ldbDeleteZoneImage_(img_name.c_str());
                }
                zone_image_created_[z0] = false;
            }
        }
    }

    bool sendSingleZoneBlankLocked(uint8_t zone_1based) {
        if (!fn_ldbSendFrameToImage_ || zone_1based < 1 || zone_1based > kMaxZones) return false;
        if (!ensureZoneImageLocked(zone_1based)) return false;

        bpts_.resize(4);
        for (size_t i = 0; i < 4; ++i) {
            bpts_[i] = BeyondPoint20{0.0f, 0.0f, 0.0f, 0, 0, 0, 0, 0};
        }
        zones_buf_.fill(0);
        zones_buf_[0] = zone_1based;
        zones_buf_[1] = 0;

        const std::string img_name = makeZoneImageName(zone_1based);
        return fn_ldbSendFrameToImage_(img_name.c_str(), 4, bpts_.data(), zones_buf_.data(), -30000) >= 0;
    }

    bool sendBlankFrameLocked(uint16_t primary_zone, const uint8_t* active_zones, uint8_t active_zone_count) {
        uint8_t targets[16] = {};
        uint8_t count = collectTargetZones(primary_zone, active_zones, active_zone_count, targets);
        bool ok = false;
        for (uint8_t i = 0; i < count; ++i) {
            if (sendSingleZoneBlankLocked(targets[i])) ok = true;
        }
        // Also blank any other previously created zone images
        for (int z0 = 0; z0 < kMaxZones; ++z0) {
            if (zone_image_created_[z0]) {
                sendSingleZoneBlankLocked(static_cast<uint8_t>(z0 + 1));
            }
        }
        return ok;
    }

    void sendBlankToAllActiveLocked() {
        for (int z0 = 0; z0 < kMaxZones; ++z0) {
            if (zone_image_created_[z0]) {
                sendSingleZoneBlankLocked(static_cast<uint8_t>(z0 + 1));
            }
        }
    }

    void deleteAllZoneImagesLocked() {
        if (!fn_ldbDeleteZoneImage_) return;
        for (int z0 = 0; z0 < kMaxZones; ++z0) {
            if (zone_image_created_[z0]) {
                const std::string img_name = makeZoneImageName(static_cast<uint8_t>(z0 + 1));
                fn_ldbDeleteZoneImage_(img_name.c_str());
                zone_image_created_[z0] = false;
            }
        }
    }

    HMODULE hBeyondDll_ = nullptr;
    pfn_ldbCreate fn_ldbCreate_ = nullptr;
    pfn_ldbDestroy fn_ldbDestroy_ = nullptr;
    pfn_ldbGetDllVersion fn_ldbGetDllVersion_ = nullptr;
    pfn_ldbBeyondExeStarted fn_ldbBeyondExeStarted_ = nullptr;
    pfn_ldbBeyondExeReady fn_ldbBeyondExeReady_ = nullptr;
    pfn_ldbGetBeyondVersion fn_ldbGetBeyondVersion_ = nullptr;
    pfn_ldbGetZoneCount fn_ldbGetZoneCount_ = nullptr;
    pfn_ldbGetProjectorCount fn_ldbGetProjectorCount_ = nullptr;
    pfn_ldbEnableLaserOutput fn_ldbEnableLaserOutput_ = nullptr;
    pfn_ldbDisableLaserOutput fn_ldbDisableLaserOutput_ = nullptr;
    pfn_ldbBlackout fn_ldbBlackout_ = nullptr;
    pfn_ldbCreateZoneImage fn_ldbCreateZoneImage_ = nullptr;
    pfn_ldbDeleteZoneImage fn_ldbDeleteZoneImage_ = nullptr;
    pfn_ldbSendFrameToImage fn_ldbSendFrameToImage_ = nullptr;
#endif

    mutable std::mutex mutex_;
    bool dll_loaded_ = false;
    bool ldb_created_ = false;
    bool output_enabled_ = false;
    BeyondConnectionState state_ = BeyondConnectionState::Disconnected;

    int32_t dll_version_ = 0;
    uint16_t zone_count_ = 0;
    uint16_t projector_count_ = 0;
    std::string beyond_version_;
    std::string last_error_;

    uint64_t last_status_poll_us_ = 0;
    uint64_t last_dll_retry_us_ = 0;
    uint64_t sent_frames_ = 0;
    uint64_t dropped_frames_ = 0;
    double avg_latency_ms_ = 0.0;

    std::vector<BeyondPoint20> bpts_;
    std::array<uint8_t, 256> zones_buf_{};
    std::array<bool, kMaxZones> zone_image_created_{};
};

} // namespace laserbridge
