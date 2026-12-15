#pragma once

#include "../common/laser_types.hpp"
#include "../beyond_adapter/beyond_protocol.hpp"
#include <vector>
#include <string>
#include <cmath>
#include <chrono>
#include <sstream>
#include <iomanip>
#include <algorithm>

namespace laserbridge {

struct SimulatorStats {
    double fps = 0.0;
    uint32_t point_count = 0;
    uint32_t lit_points = 0;
    uint32_t blanked_points = 0;
    uint32_t dwell_points = 0;
    uint32_t corner_points = 0;
    uint32_t spark_points = 0;
    uint32_t lit_segments = 0;
    uint32_t blanking_jumps = 0;
    float bounds_min_x = 0.0f;
    float bounds_max_x = 0.0f;
    float bounds_min_y = 0.0f;
    float bounds_max_y = 0.0f;
    float scanner_utilization_pct = 0.0f; // Against target kpps
    double latency_ms = 0.0;
    bool armed = false;
    bool blackout = false;
    bool hotspot_alert = false;
    uint8_t active_zone_count = 1;
};

class LaserSimulator {
public:
    LaserSimulator(int canvas_width = 80, int canvas_height = 40)
        : width_(canvas_width), height_(canvas_height), frame_count_(0) {
        last_frame_time_ = std::chrono::steady_clock::now();
        canvas_.resize(static_cast<size_t>(width_) * static_cast<size_t>(height_), ' ');
    }

    // Compute pure frame statistics without mutating ASCII canvas (fast path for GUI/telemetry)
    static SimulatorStats analyzeFrame(const LaserFrame& frame, double dt_sec = 0.016667, bool hotspot_alert = false) {
        SimulatorStats st{};
        st.point_count = static_cast<uint32_t>(frame.points.size());
        st.armed = frame.armed;
        st.blackout = frame.blackout;
        st.hotspot_alert = hotspot_alert;
        st.active_zone_count = std::max<uint8_t>(1, frame.active_zone_count);

        if (dt_sec > 0.0001) {
            st.fps = 1.0 / dt_sec;
        }

        if (frame.scan_rate_kpps > 0) {
            double scan_time_sec = static_cast<double>(frame.points.size()) / (frame.scan_rate_kpps * 1000.0);
            st.scanner_utilization_pct = static_cast<float>(
                std::min(200.0, (scan_time_sec / std::max(0.0166, dt_sec)) * 100.0));
        }

        float min_x = 1e9f, max_x = -1e9f, min_y = 1e9f, max_y = -1e9f;
        bool prev_lit = false;
        for (const auto& pt : frame.points) {
            if (pt.isBlanked()) {
                st.blanked_points++;
                if (prev_lit) st.blanking_jumps++;
                prev_lit = false;
                continue;
            }
            st.lit_points++;
            if (prev_lit) st.lit_segments++;
            prev_lit = true;

            if (pt.isDwell()) st.dwell_points++;
            if (pt.isCorner()) st.corner_points++;
            if (pt.isSpark()) st.spark_points++;

            min_x = std::min(min_x, pt.x);
            max_x = std::max(max_x, pt.x);
            min_y = std::min(min_y, pt.y);
            max_y = std::max(max_y, pt.y);
        }

        if (st.lit_points > 0) {
            st.bounds_min_x = min_x;
            st.bounds_max_x = max_x;
            st.bounds_min_y = min_y;
            st.bounds_max_y = max_y;
        }

        const uint64_t now_us = monotonicNowUs();
        if (frame.timestamp_us > 0 && now_us >= frame.timestamp_us) {
            double lat = static_cast<double>(now_us - frame.timestamp_us) / 1000.0;
            if (lat < 5000.0) {
                st.latency_ms = lat;
            }
        }
        return st;
    }

    void renderFrame(const LaserFrame& frame, bool hotspot_alert = false) {
        auto now = std::chrono::steady_clock::now();
        double dt_sec = std::chrono::duration<double>(now - last_frame_time_).count();
        last_frame_time_ = now;

        frame_count_++;
        double prev_fps = stats_.fps;
        stats_ = analyzeFrame(frame, dt_sec, hotspot_alert);
        if (dt_sec > 0.0001) {
            double inst_fps = std::min(1000.0, 1.0 / dt_sec);
            stats_.fps = (frame_count_ <= 1) ? inst_fps : (0.85 * prev_fps + 0.15 * inst_fps);
        } else {
            stats_.fps = prev_fps;
        }

        // Clear canvas
        std::fill(canvas_.begin(), canvas_.end(), ' ');

        // Draw boundary box
        for (int x = 0; x < width_; ++x) {
            canvas_[x] = '-';
            canvas_[(height_ - 1) * width_ + x] = '-';
        }
        for (int y = 0; y < height_; ++y) {
            canvas_[y * width_] = '|';
            canvas_[y * width_ + (width_ - 1)] = '|';
        }
        canvas_[0] = '+';
        canvas_[width_ - 1] = '+';
        canvas_[(height_ - 1) * width_] = '+';
        canvas_[(height_ - 1) * width_ + (width_ - 1)] = '+';

        // Plot laser points
        for (const auto& pt : frame.points) {
            if (pt.isBlanked()) {
                continue;
            }

            // Map [-1.0, 1.0] to canvas [1, width-2] x [1, height-2]
            int cx = static_cast<int>((pt.x * 0.5f + 0.5f) * (width_ - 2)) + 1;
            int cy = static_cast<int>((-pt.y * 0.5f + 0.5f) * (height_ - 2)) + 1;

            cx = std::clamp(cx, 1, width_ - 2);
            cy = std::clamp(cy, 1, height_ - 2);

            char marker = '*';
            if (pt.isDwell() || pt.isCorner()) marker = '#';
            else if (pt.isSpark()) marker = '.';

            canvas_[cy * width_ + cx] = marker;
        }
    }

    std::string getAsciiView() const {
        std::stringstream ss;
        for (int y = 0; y < height_; ++y) {
            ss.write(&canvas_[y * width_], width_);
            ss << '\n';
        }

        ss << "\n[LaserBridge Zone Simulator Diagnostics]\n";
        ss << "  FPS: " << std::fixed << std::setprecision(1) << stats_.fps
           << " | Total Points: " << stats_.point_count
           << " (Lit: " << stats_.lit_points
           << ", Blank: " << stats_.blanked_points
           << ", Dwell: " << stats_.dwell_points << ")\n";
        ss << "  Scanner Load: " << std::fixed << std::setprecision(1) << stats_.scanner_utilization_pct << " %"
           << " | Armed: " << (stats_.armed ? "YES" : "NO (BLANKED)")
           << " | Hotspot Alert: " << (stats_.hotspot_alert ? "ACTIVE (SUPPRESSED)" : "CLEAR") << "\n";

        return ss.str();
    }

    const SimulatorStats& getStats() const { return stats_; }

private:
    int width_;
    int height_;
    std::vector<char> canvas_;
    SimulatorStats stats_;
    std::chrono::steady_clock::time_point last_frame_time_;
    uint64_t frame_count_;
};

} // namespace laserbridge
