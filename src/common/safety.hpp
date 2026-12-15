#pragma once

#include "laser_types.hpp"
#include <array>
#include <chrono>
#include <cmath>
#include <algorithm>
#include <cstdint>

namespace laserbridge {

enum class HotspotAction {
    Attenuate = 0,  // Reduce brightness to 15%
    Blank = 1       // Completely shut off laser
};

class SafetyWatchdog {
public:
    static constexpr int kGridSize = 32;
    static constexpr int kGridCells = kGridSize * kGridSize;

    SafetyWatchdog() {
        last_frame_time_us_ = monotonicNowUs();
        cell_stationary_frames_.fill(0);
        cell_point_counts_.fill(0);
        cell_hot_.fill(0);
    }

    void setWatchdogTimeoutMs(uint32_t ms) { timeout_ms_ = ms; }
    uint32_t getWatchdogTimeoutMs() const { return timeout_ms_; }

    void setHotspotThreshold(float min_radius) { hotspot_min_radius_ = min_radius; }
    void setHotspotAction(HotspotAction action) { hotspot_action_ = action; }
    void setStationaryMaxFrames(uint32_t frames) { stationary_max_frames_ = std::max<uint32_t>(1, frames); }

    // Fail-closed arming, blackout, and static guard controls
    void setArmed(bool armed) { armed_ = armed; }
    bool isArmed() const { return armed_; }

    void setBlackout(bool blackout) { blackout_ = blackout; }
    bool isBlackout() const { return blackout_; }

    void setStaticGuardEnabled(bool enabled) {
        static_guard_enabled_ = enabled;
        if (!enabled) {
            stationary_frame_count_ = 0;
            cell_stationary_frames_.fill(0);
            cell_hot_.fill(0);
            hotspot_detected_ = false;
        }
    }
    bool isStaticGuardEnabled() const { return static_guard_enabled_; }

    // Explicit silence timeout check for active watchdog threads (does not mutate state)
    bool isTimedOut(uint64_t now_us, uint64_t timeout_ms) const {
        if (frame_count_ == 0) return false;
        if (now_us <= last_frame_time_us_) return false;
        uint64_t elapsed_ms = (now_us - last_frame_time_us_) / 1000ULL;
        return elapsed_ms > timeout_ms;
    }

    // Convenience: returns true if output MUST be blanked right now
    bool shouldOutputBeBlanked(uint64_t now_us) const {
        return !armed_ || blackout_ || isTimedOut(now_us, timeout_ms_);
    }

    uint64_t getLastFrameTimeUs() const { return last_frame_time_us_; }

    // Overload taking full LaserBridgeConfig
    bool filterAndValidateFrame(LaserFrame& frame, const LaserBridgeConfig& config) {
        setArmed(config.arm_laser);
        setBlackout(config.blackout || frame.blackout);
        setStaticGuardEnabled(config.static_guard);
        return filterAndValidateFrame(frame, config.arm_laser);
    }

    // Inspects and sanitizes a frame in-place according to strict fail-closed safety rules
    bool filterAndValidateFrame(LaserFrame& frame, bool arm_laser) {
        const uint64_t now_us = monotonicNowUs();
        const uint64_t elapsed_ms = (now_us >= last_frame_time_us_)
            ? ((now_us - last_frame_time_us_) / 1000ULL)
            : 0ULL;
        last_frame_time_us_ = now_us;

        // 1. Fail-Closed Operator Arming & Blackout Check
        if (blackout_ || frame.blackout || !arm_laser || !frame.armed) {
            blankEntireFrame(frame);
            stationary_frame_count_ = 0;
            cell_stationary_frames_.fill(0);
            cell_hot_.fill(0);
            hotspot_detected_ = false;
            return true;
        }

        // 2. Inter-Frame Timeout Check: If frame took too long to arrive, blank
        if (elapsed_ms > timeout_ms_ && frame_count_ > 0) {
            timed_out_ = true;
            blankEntireFrame(frame);
            return false;
        }
        timed_out_ = false;
        frame_count_++;

        if (frame.points.empty()) {
            stationary_frame_count_ = 0;
            cell_stationary_frames_.fill(0);
            hotspot_detected_ = false;
            return true;
        }

        // 3. Coordinate bounds, NaN/Inf sanitization, and 32x32 spatial density binning
        cell_point_counts_.fill(0);
        cell_hot_.fill(0);

        float min_x = 1e9f, max_x = -1e9f;
        float min_y = 1e9f, max_y = -1e9f;
        size_t lit_count = 0;
        float sum_x = 0.0f, sum_y = 0.0f;

        for (auto& pt : frame.points) {
            if (std::isnan(pt.x) || std::isinf(pt.x) || std::isnan(pt.y) || std::isinf(pt.y)) {
                pt.x = 0.0f;
                pt.y = 0.0f;
                pt.setBlanked(true);
                pt.r = pt.g = pt.b = 0;
                continue;
            }

            // Strict clamp to normalized projection zone range [-1.0f, 1.0f]
            pt.x = std::clamp(pt.x, -1.0f, 1.0f);
            pt.y = std::clamp(pt.y, -1.0f, 1.0f);

            if (!pt.isBlanked()) {
                lit_count++;
                min_x = std::min(min_x, pt.x);
                max_x = std::max(max_x, pt.x);
                min_y = std::min(min_y, pt.y);
                max_y = std::max(max_y, pt.y);
                sum_x += pt.x;
                sum_y += pt.y;

                const int idx = coordToCellIndex(pt.x, pt.y);
                if (cell_point_counts_[idx] < 65535) {
                    cell_point_counts_[idx]++;
                }
            }
        }

        if (lit_count == 0) {
            stationary_frame_count_ = 0;
            cell_stationary_frames_.fill(0);
            hotspot_detected_ = false;
            return true;
        }

        if (!static_guard_enabled_) {
            hotspot_detected_ = false;
            return true;
        }

        // 4A. Global Stationary Hotspot Detection (tight bounding field)
        float span_x = max_x - min_x;
        float span_y = max_y - min_y;
        float center_x = sum_x / static_cast<float>(lit_count);
        float center_y = sum_y / static_cast<float>(lit_count);
        float radius = std::sqrt(span_x * span_x + span_y * span_y);

        float center_shift = std::sqrt((center_x - prev_center_x_) * (center_x - prev_center_x_) +
                                       (center_y - prev_center_y_) * (center_y - prev_center_y_));

        if (radius < hotspot_min_radius_ && center_shift < (hotspot_min_radius_ * 0.5f)) {
            stationary_frame_count_++;
        } else {
            if (stationary_frame_count_ > 0) stationary_frame_count_--;
        }

        prev_center_x_ = center_x;
        prev_center_y_ = center_y;

        const bool global_hotspot = (stationary_frame_count_ >= stationary_max_frames_);

        // 4B. Per-Cell Localized Spatial Density Hotspot Detection (32x32 grid over [-1,1]^2)
        // Catches a stationary burning beam even when other shapes are moving elsewhere.
        bool localized_hotspot = false;
        const uint16_t dense_ratio_thresh = static_cast<uint16_t>(
            std::max<size_t>(1, (lit_count * 18) / 100)); // >= 18% of all lit points in one cell
        const uint16_t dense_abs_thresh = 32;             // or >= 32 concentrated points in a single cell

        for (int i = 0; i < kGridCells; ++i) {
            const uint16_t cnt = cell_point_counts_[i];
            const bool is_concentrated =
                (lit_count <= 4 && cnt > 0) ||
                (cnt >= dense_abs_thresh) ||
                (lit_count > 4 && cnt >= 8 && cnt >= dense_ratio_thresh);

            if (is_concentrated) {
                if (cell_stationary_frames_[i] < 65535) {
                    cell_stationary_frames_[i]++;
                }
                if (cell_stationary_frames_[i] >= stationary_max_frames_) {
                    cell_hot_[i] = 1;
                    localized_hotspot = true;
                }
            } else if (cell_stationary_frames_[i] > 0) {
                cell_stationary_frames_[i]--;
            }
        }

        // 5. Apply Protective Action
        if (global_hotspot) {
            hotspot_detected_ = true;
            if (hotspot_action_ == HotspotAction::Blank) {
                blankEntireFrame(frame);
            } else {
                for (auto& pt : frame.points) {
                    if (!pt.isBlanked()) {
                        pt.r = static_cast<uint8_t>(pt.r * 0.15f);
                        pt.g = static_cast<uint8_t>(pt.g * 0.15f);
                        pt.b = static_cast<uint8_t>(pt.b * 0.15f);
                    }
                }
            }
        } else if (localized_hotspot) {
            hotspot_detected_ = true;
            for (auto& pt : frame.points) {
                if (pt.isBlanked()) continue;
                const int idx = coordToCellIndex(pt.x, pt.y);
                if (cell_hot_[idx]) {
                    if (hotspot_action_ == HotspotAction::Blank) {
                        pt.setBlanked(true);
                        pt.r = pt.g = pt.b = 0;
                    } else {
                        pt.r = static_cast<uint8_t>(pt.r * 0.15f);
                        pt.g = static_cast<uint8_t>(pt.g * 0.15f);
                        pt.b = static_cast<uint8_t>(pt.b * 0.15f);
                    }
                }
            }
        } else {
            hotspot_detected_ = false;
        }

        return true;
    }

    static void blankEntireFrame(LaserFrame& frame) {
        for (auto& pt : frame.points) {
            pt.setBlanked(true);
            pt.r = 0;
            pt.g = 0;
            pt.b = 0;
        }
    }

    // Build a minimal safe blanked frame (useful for silence timeout or blackout pushes to BEYOND)
    static LaserFrame makeBlankFrame(uint16_t zone_index = 1, uint16_t scan_rate_kpps = 30) {
        LaserFrame f;
        f.timestamp_us = monotonicNowUs();
        f.setSingleZone(zone_index);
        f.scan_rate_kpps = scan_rate_kpps;
        f.intensity = 0.0f;
        f.armed = false;
        f.blackout = true;
        LaserPoint p{};
        p.x = 0.0f;
        p.y = 0.0f;
        p.r = p.g = p.b = 0;
        p.setBlanked(true);
        f.points.assign(4, p);
        return f;
    }

    bool isHotspotDetected() const { return hotspot_detected_; }
    bool isTimedOut() const { return timed_out_; }
    uint32_t getStationaryFrames() const { return stationary_frame_count_; }

    void reset() {
        stationary_frame_count_ = 0;
        cell_stationary_frames_.fill(0);
        cell_point_counts_.fill(0);
        cell_hot_.fill(0);
        hotspot_detected_ = false;
        timed_out_ = false;
        frame_count_ = 0;
        last_frame_time_us_ = monotonicNowUs();
    }

private:
    static int coordToCellIndex(float x, float y) {
        int gx = static_cast<int>((x * 0.5f + 0.5f) * static_cast<float>(kGridSize));
        int gy = static_cast<int>((y * 0.5f + 0.5f) * static_cast<float>(kGridSize));
        gx = std::clamp(gx, 0, kGridSize - 1);
        gy = std::clamp(gy, 0, kGridSize - 1);
        return gy * kGridSize + gx;
    }

    uint64_t last_frame_time_us_ = 0;
    uint32_t timeout_ms_ = 100;
    float hotspot_min_radius_ = 0.04f; // 4% of projection field
    uint32_t stationary_max_frames_ = 6;
    HotspotAction hotspot_action_ = HotspotAction::Blank;

    bool armed_ = false;                // Fail-closed default
    bool blackout_ = false;             // Operator blackout gate
    bool static_guard_enabled_ = true;  // Anti-hotspot enabled by default

    uint32_t stationary_frame_count_ = 0;
    float prev_center_x_ = 0.0f;
    float prev_center_y_ = 0.0f;
    bool hotspot_detected_ = false;
    bool timed_out_ = false;
    uint64_t frame_count_ = 0;

    std::array<uint16_t, kGridCells> cell_stationary_frames_{};
    std::array<uint16_t, kGridCells> cell_point_counts_{};
    std::array<uint8_t, kGridCells> cell_hot_{};
};

} // namespace laserbridge
