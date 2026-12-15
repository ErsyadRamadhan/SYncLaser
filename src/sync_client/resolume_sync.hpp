#pragma once

#include "../common/laser_types.hpp"
#include "../common/ring_buffer.hpp"

#include <string>
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <functional>
#include <cstdlib>
#include <cctype>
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
#include <winhttp.h>
#endif

namespace laserbridge {

struct ResolumeSyncState {
    float bpm = 120.0f;
    float phase = 0.0f;
    bool webserver_online = false;
    uint32_t active_clip_id = 0;
    bool clip_triggered = false;
    uint64_t last_poll_time_ms = 0;
};

class ResolumeSyncClient {
public:
    using StateCallback = std::function<void(const ResolumeSyncState&)>;

    ResolumeSyncClient() : running_(false), poll_interval_ms_(250) {
        start_time_us_ = monotonicNowUs();
    }

    ~ResolumeSyncClient() {
        stop();
    }

    ResolumeSyncClient(const ResolumeSyncClient&) = delete;
    ResolumeSyncClient& operator=(const ResolumeSyncClient&) = delete;

    void start(uint16_t port = 8080, StateCallback cb = nullptr) {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (running_.load(std::memory_order_acquire)) return;
        port_.store(port == 0 ? 8080 : port, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> cb_lock(cb_mutex_);
            callback_ = std::move(cb);
        }
        running_.store(true, std::memory_order_release);
        worker_thread_ = std::thread(&ResolumeSyncClient::pollLoop, this);
    }

    void stop() {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (!running_.exchange(false, std::memory_order_acq_rel)) {
            if (worker_thread_.joinable()) {
                worker_thread_.join();
            }
            return;
        }
        wake_cv_.notify_all();
        if (worker_thread_.joinable()) {
            worker_thread_.join();
        }
        closeHttpHandles();
    }

    void setPort(uint16_t port) {
        if (port == 0) return;
        port_.store(port, std::memory_order_relaxed);
        wake_cv_.notify_all();
    }

    // Allows FFGL native SetBeatInfo(bpm, barPhase) to feed tempo directly without HTTP
    void setExternalBeatInfo(float bpm, float phase) {
        if (bpm > 10.0f && bpm < 400.0f) {
            state_snapshot_.modify([&](ResolumeSyncState& s) {
                s.bpm = bpm;
                s.phase = std::clamp(phase, 0.0f, 1.0f);
            });
        }
    }

    ResolumeSyncState getState() const {
        return state_snapshot_.load();
    }

    bool isOnline() const {
        return state_snapshot_.load().webserver_online;
    }

    void setPollInterval(uint32_t ms) {
        poll_interval_ms_.store(std::clamp<uint32_t>(ms, 50, 5000), std::memory_order_relaxed);
        wake_cv_.notify_all();
    }

    // Exposed static deterministic JSON parser for unit testing and reuse (zero std::regex)
    static bool parseResolumeJson(const std::string& json, ResolumeSyncState& in_out_state) {
        if (json.empty()) return false;

        // 1. Parse BPM: look inside "tempocontroller" -> "tempo" -> "bpm" -> "value" (fallback to first "bpm")
        size_t search_base = json.find("\"tempocontroller\"");
        if (search_base == std::string::npos) search_base = 0;

        float parsed_bpm = 0.0f;
        if (extractNestedNumber(json, search_base, "\"bpm\"", "\"value\"", parsed_bpm)) {
            if (parsed_bpm > 10.0f && parsed_bpm < 400.0f) {
                in_out_state.bpm = parsed_bpm;
            }
        }

        // 2. Parse Beat Phase: "phase" -> "value"
        float parsed_phase = 0.0f;
        if (extractNestedNumber(json, search_base, "\"phase\"", "\"value\"", parsed_phase)) {
            if (parsed_phase >= 0.0f && parsed_phase <= 1.0f) {
                in_out_state.phase = parsed_phase;
            }
        }

        // 3. Parse active connected clip IDs without regex backtracking.
        // Scan for "connected" : { ... "value" : true } and locate the nearest preceding "id" : <num>
        // inside the same clip object (bounded backward search <= 512 bytes, ignoring "selected": true).
        uint32_t active_hash = 0;
        uint32_t first_clip_id = 0;
        size_t pos = 0;
        while ((pos = json.find("\"connected\"", pos)) != std::string::npos) {
            size_t colon = json.find(':', pos + 11);
            if (colon == std::string::npos) break;

            size_t p_after_colon = skipWs(json, colon + 1, json.size());
            size_t window_end = std::min(json.size(), p_after_colon + 160);
            if (p_after_colon < json.size() && json[p_after_colon] == '{') {
                size_t close_brace = json.find('}', p_after_colon + 1);
                if (close_brace != std::string::npos && close_brace < window_end) {
                    window_end = close_brace + 1;
                }
            }
            bool is_connected = false;

            size_t val_key = json.find("\"value\"", colon);
            if (val_key != std::string::npos && val_key < window_end) {
                size_t vc = json.find(':', val_key + 7);
                if (vc != std::string::npos && vc < window_end) {
                    size_t p = skipWs(json, vc + 1, window_end);
                    if (p + 4 <= window_end && json.compare(p, 4, "true") == 0) {
                        is_connected = true;
                    } else if (p + 11 <= window_end && json.compare(p, 11, "\"Connected\"") == 0) {
                        is_connected = true;
                    }
                }
            } else {
                size_t p = p_after_colon;
                if (p + 4 <= window_end && json.compare(p, 4, "true") == 0) {
                    is_connected = true;
                }
            }

            if (is_connected) {
                // Walk backward up to 512 chars to find this clip object's "id": <uint>
                size_t back_start = (pos > 512) ? (pos - 512) : 0;
                size_t id_pos = json.rfind("\"id\"", pos);
                if (id_pos != std::string::npos && id_pos >= back_start) {
                    float id_f = 0.0f;
                    if (extractNumberAfterColon(json, id_pos + 4, pos, id_f) && id_f >= 0.0f) {
                        uint32_t cid = static_cast<uint32_t>(id_f);
                        if (first_clip_id == 0) first_clip_id = cid;
                        active_hash = (active_hash * 16777619u) ^ cid;
                    }
                }
            }

            pos = (window_end > pos + 11) ? window_end : (pos + 11);
        }

        const uint32_t effective_id = (active_hash != 0) ? active_hash : first_clip_id;
        if (effective_id != 0 && effective_id != in_out_state.active_clip_id) {
            in_out_state.active_clip_id = effective_id;
            in_out_state.clip_triggered = true;
        } else {
            in_out_state.clip_triggered = false;
        }

        in_out_state.last_poll_time_ms = monotonicNowUs() / 1000ULL;
        return true;
    }

private:
    static size_t skipWs(const std::string& s, size_t pos, size_t limit) {
        while (pos < limit && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
            pos++;
        }
        return pos;
    }

    static bool extractNumberAfterColon(const std::string& s, size_t from, size_t limit, float& out_val) {
        size_t colon = s.find(':', from);
        if (colon == std::string::npos || colon >= limit) return false;
        size_t p = skipWs(s, colon + 1, limit);
        if (p >= limit) return false;
        if (s[p] != '-' && !std::isdigit(static_cast<unsigned char>(s[p]))) return false;
        const char* start_ptr = s.c_str() + p;
        char* end_ptr = nullptr;
        double v = std::strtod(start_ptr, &end_ptr);
        if (!end_ptr || end_ptr == start_ptr || std::isnan(v) || std::isinf(v)) return false;
        out_val = static_cast<float>(v);
        return true;
    }

    static bool extractNestedNumber(const std::string& s, size_t base,
                                    const char* outer_key, const char* inner_key, float& out_val) {
        size_t p = s.find(outer_key, base);
        if (p == std::string::npos && base > 0) p = s.find(outer_key);
        if (p == std::string::npos) return false;

        size_t window_end = std::min(s.size(), p + 192);
        size_t inner = s.find(inner_key, p + std::strlen(outer_key));
        if (inner != std::string::npos && inner < window_end) {
            return extractNumberAfterColon(s, inner + std::strlen(inner_key), window_end, out_val);
        }
        return extractNumberAfterColon(s, p + std::strlen(outer_key), window_end, out_val);
    }

    void pollLoop() {
#ifdef _WIN32
        WSADATA wsa{};
        bool wsa_ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
        std::string response_buf;
        response_buf.reserve(65536);

        while (running_.load(std::memory_order_acquire)) {
            ResolumeSyncState next = state_snapshot_.load();
            const bool ok = queryResolumeWebserver(response_buf, next);
            next.webserver_online = ok;

            if (!ok) {
                // Fail-open: advance beat phase locally from monotonic clock using last known BPM
                const double elapsed_sec = static_cast<double>(monotonicNowUs() - start_time_us_) / 1000000.0;
                const double beats = elapsed_sec * (static_cast<double>(next.bpm) / 60.0);
                next.phase = static_cast<float>(std::fmod(beats, 1.0));
                if (next.phase < 0.0f) next.phase += 1.0f;
                next.clip_triggered = false;
            }

            state_snapshot_.store(next);

            StateCallback cb_copy;
            {
                std::lock_guard<std::mutex> cb_lock(cb_mutex_);
                cb_copy = callback_;
            }
            if (cb_copy) {
                cb_copy(next);
            }

            // Back off to 1000ms when Resolume webserver is offline to save CPU
            const uint32_t wait_ms = ok ? poll_interval_ms_.load(std::memory_order_relaxed) : 1000u;
            std::unique_lock<std::mutex> lk(wake_mutex_);
            wake_cv_.wait_for(lk, std::chrono::milliseconds(wait_ms), [this]() {
                return !running_.load(std::memory_order_acquire);
            });
        }
#ifdef _WIN32
        if (wsa_ok) WSACleanup();
#endif
    }

#ifdef _WIN32
    // Fast non-blocking loopback TCP probe (max ~40ms, aborts immediately if stop() called)
    // Prevents WinHTTP's 2-second synchronous TCP SYN retry from stalling plugin unload!
    bool isLocalPortReachable(uint16_t port, int max_wait_ms = 40) const {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) return false;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

        int rc = connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
        if (rc == 0) {
            closesocket(s);
            return true;
        }
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
            closesocket(s);
            return false;
        }

        int waited = 0;
        while (waited < max_wait_ms && running_.load(std::memory_order_acquire)) {
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(s, &wfds);
            FD_SET(s, &efds);
            timeval tv{};
            tv.tv_sec = 0;
            tv.tv_usec = 10000; // 10ms slice
            int sel = select(0, nullptr, &wfds, &efds, &tv);
            if (sel > 0) {
                if (FD_ISSET(s, &efds)) {
                    closesocket(s);
                    return false;
                }
                if (FD_ISSET(s, &wfds)) {
                    int so_err = 0;
                    int so_len = sizeof(so_err);
                    getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len);
                    closesocket(s);
                    return so_err == 0;
                }
            }
            waited += 10;
        }
        closesocket(s);
        return false;
    }
#endif

    void closeHttpHandles() {
#ifdef _WIN32
        if (hConnect_) {
            WinHttpCloseHandle(hConnect_);
            hConnect_ = nullptr;
        }
        if (hSession_) {
            WinHttpCloseHandle(hSession_);
            hSession_ = nullptr;
        }
        connected_port_ = 0;
#endif
    }

    bool queryResolumeWebserver(std::string& json_resp, ResolumeSyncState& in_out_state) {
#ifdef _WIN32
        const uint16_t target_port = port_.load(std::memory_order_relaxed);
        if (!isLocalPortReachable(target_port, 40)) {
            return false;
        }

        if (!hSession_) {
            hSession_ = WinHttpOpen(L"LaserBridge-Sync/2.0",
                                    WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
            if (!hSession_) return false;
            WinHttpSetTimeouts(hSession_, 150, 150, 200, 200);
            DWORD zero_retries = 0;
            WinHttpSetOption(hSession_, WINHTTP_OPTION_CONNECT_RETRIES, &zero_retries, sizeof(zero_retries));
        }

        if (!hConnect_ || connected_port_ != target_port) {
            if (hConnect_) {
                WinHttpCloseHandle(hConnect_);
                hConnect_ = nullptr;
            }
            hConnect_ = WinHttpConnect(hSession_, L"127.0.0.1", target_port, 0);
            if (!hConnect_) return false;
            connected_port_ = target_port;
        }

        HINTERNET hRequest = WinHttpOpenRequest(hConnect_, L"GET", L"/api/v1/composition",
                                                nullptr, nullptr,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        if (!hRequest) {
            closeHttpHandles();
            return false;
        }

        BOOL sent = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        if (!sent || !WinHttpReceiveResponse(hRequest, nullptr)) {
            WinHttpCloseHandle(hRequest);
            return false;
        }

        json_resp.clear();
        char chunk[4096];
        DWORD bytes_avail = 0;
        while (WinHttpQueryDataAvailable(hRequest, &bytes_avail) && bytes_avail > 0) {
            DWORD to_read = std::min<DWORD>(bytes_avail, static_cast<DWORD>(sizeof(chunk)));
            DWORD bytes_read = 0;
            if (!WinHttpReadData(hRequest, chunk, to_read, &bytes_read) || bytes_read == 0) {
                break;
            }
            json_resp.append(chunk, bytes_read);
            if (json_resp.size() > 512000) break;
        }

        WinHttpCloseHandle(hRequest);
        return parseResolumeJson(json_resp, in_out_state);
#else
        return false;
#endif
    }

    std::atomic<bool> running_;
    std::atomic<uint16_t> port_{8080};
    std::atomic<uint32_t> poll_interval_ms_{250};
    uint64_t start_time_us_ = 0;

    std::mutex lifecycle_mutex_;
    std::mutex cb_mutex_;
    std::mutex wake_mutex_;
    std::condition_variable wake_cv_;
    StateCallback callback_;
    std::thread worker_thread_;

    ThreadSafeSnapshot<ResolumeSyncState> state_snapshot_;

#ifdef _WIN32
    HINTERNET hSession_ = nullptr;
    HINTERNET hConnect_ = nullptr;
    uint16_t connected_port_ = 0;
#endif
};

} // namespace laserbridge
