#pragma once

#include "../../common/laser_types.hpp"
#include <vector>
#include <array>
#include <cmath>
#include <algorithm>

namespace laserbridge {

class SpotlightMode {
public:
    static constexpr int kMaxTrail = 16;

    struct TrailSample {
        float x = 0.0f;
        float y = 0.0f;
        float radius = 0.25f;
        double spawn_time = 0.0;
        float age_sec = 0.0f;
    };

    // Stateful live spotlight position & phosphor afterglow history for synchronized video shaders
    struct State {
        float center_x = 0.0f;
        float center_y = 0.0f;
        float radius = 0.25f;
        float rim_glow = 0.6f;
        float afterglow = 0.5f;
        uint8_t color[3] = {255, 255, 255};

        std::array<TrailSample, kMaxTrail> trail{};
        int trail_count = 0;
        double last_sample_time = -1.0;

        void reset() {
            trail_count = 0;
            last_sample_time = -1.0;
        }
    };

    // Compute spotlight center for a given time, speed, range, and smoothness/chaos blend
    static void computePosition(double current_time_sec,
                                const LaserBridgeConfig& config,
                                bool use_beat_sync,
                                float& out_x, float& out_y, float& out_radius) {
        const float radius = std::clamp(config.spot_size, 0.05f, 0.9f);
        const float max_range = std::max(0.0f, 1.0f - radius);
        const float range = std::clamp(config.spot_move_range, 0.0f, 1.0f) * max_range;
        const float chaos = std::clamp(config.spot_randomness, 0.0f, 1.0f);

        // When beat-synced, 1 wander cycle = 2*pi per beat division
        const double phase = use_beat_sync
            ? (current_time_sec * 6.283185307179586)
            : (current_time_sec * static_cast<double>(std::max(0.0f, config.spot_move_speed)) * 0.85);

        // Smooth circular/elliptical orbit (chaos == 0)
        const float orbit_x = static_cast<float>(std::cos(phase));
        const float orbit_y = static_cast<float>(std::sin(phase));

        // Organic multi-harmonic chaotic wander (chaos == 1), bounded in [-1, 1]
        const float chaotic_x = static_cast<float>(
            0.52 * std::sin(phase * 1.73 + 0.4) +
            0.31 * std::cos(phase * 0.61 - 1.1) +
            0.17 * std::sin(phase * 2.91 + 2.0));
        const float chaotic_y = static_cast<float>(
            0.52 * std::cos(phase * 1.37 - 0.7) +
            0.31 * std::sin(phase * 0.79 + 0.9) +
            0.17 * std::cos(phase * 2.47 - 1.5));

        out_x = std::clamp(range * ((1.0f - chaos) * orbit_x + chaos * chaotic_x), -max_range, max_range);
        out_y = std::clamp(range * ((1.0f - chaos) * orbit_y + chaos * chaotic_y), -max_range, max_range);
        out_radius = radius;
    }

    // Stateful engine entry point
    static void process(const std::vector<LaserPath>& input_paths,
                        const LaserBridgeConfig& config,
                        double now_sec,
                        double anim_time,
                        bool use_beat_sync,
                        State& state,
                        std::vector<LaserPath>& out_paths) {
        out_paths.clear();

        float center_x = 0.0f, center_y = 0.0f, radius = 0.25f;
        computePosition(anim_time, config, use_beat_sync, center_x, center_y, radius);

        const uint8_t r = config.spot_white ? 255 : config.spot_color[0];
        const uint8_t g = config.spot_white ? 255 : config.spot_color[1];
        const uint8_t b = config.spot_white ? 255 : config.spot_color[2];

        // Update live visual state & afterglow trail ring
        state.center_x = center_x;
        state.center_y = center_y;
        state.radius = radius;
        state.rim_glow = config.spot_rim_glow;
        state.afterglow = config.spot_afterglow;
        state.color[0] = r;
        state.color[1] = g;
        state.color[2] = b;

        const float max_age = std::max(0.05f, config.spot_afterglow);
        const double sample_interval = std::clamp(static_cast<double>(max_age) / static_cast<double>(kMaxTrail), 0.016, 0.25);

        if (config.spot_afterglow > 0.01f &&
            (state.last_sample_time < 0.0 || (now_sec - state.last_sample_time) >= sample_interval)) {
            state.last_sample_time = now_sec;
            // Shift trail newest-first at index 0
            const int move_n = std::min(state.trail_count, kMaxTrail - 1);
            for (int i = move_n; i > 0; --i) {
                state.trail[i] = state.trail[i - 1];
            }
            state.trail[0] = {center_x, center_y, radius, now_sec, 0.0f};
            state.trail_count = std::min(state.trail_count + 1, kMaxTrail);
        }

        // Update ages & prune expired trail samples
        int live_count = 0;
        for (int i = 0; i < state.trail_count; ++i) {
            const float age = static_cast<float>(std::max(0.0, now_sec - state.trail[i].spawn_time));
            if (age <= max_age) {
                state.trail[live_count] = state.trail[i];
                state.trail[live_count].age_sec = age;
                live_count++;
            }
        }
        state.trail_count = live_count;

        // 1. Draw circular spotlight perimeter laser ring
        const int circle_segments = std::clamp(static_cast<int>(radius * 96.0f), 20, 48);
        LaserPath spot_ring;
        spot_ring.closed = true;
        spot_ring.points.reserve(static_cast<size_t>(circle_segments));

        for (int i = 0; i < circle_segments; ++i) {
            const float angle = static_cast<float>(i) * (6.283185307179586f / static_cast<float>(circle_segments));
            LaserPoint pt{};
            pt.x = center_x + radius * std::cos(angle);
            pt.y = center_y + radius * std::sin(angle);
            pt.r = r;
            pt.g = g;
            pt.b = b;
            pt.flags = 0;
            spot_ring.addPoint(pt);
        }
        out_paths.push_back(std::move(spot_ring));

        // 2. Clip input contours cleanly to inside the spotlight circle (including closing segments & boundary crossings)
        const float r_sq = radius * radius;
        const float sample_step = std::max(0.01f, radius * 0.2f);

        for (const auto& path : input_paths) {
            const auto& pts = path.points;
            const size_t n = pts.size();
            if (n < 2) continue;

            const size_t seg_count = path.closed ? n : (n - 1);
            LaserPath inside_segment;
            inside_segment.closed = false;

            auto flushSeg = [&]() {
                if (inside_segment.size() >= 2) {
                    out_paths.push_back(std::move(inside_segment));
                }
                inside_segment = LaserPath();
                inside_segment.closed = false;
            };

            for (size_t i = 0; i < seg_count; ++i) {
                const LaserPoint& a = pts[i];
                const LaserPoint& b = pts[(i + 1) % n];
                const float dist = a.distanceTo(b);
                const int steps = std::max(1, static_cast<int>(std::ceil(dist / sample_step)));

                for (int s = 0; s < steps; ++s) {
                    const float t = static_cast<float>(s) / static_cast<float>(steps);
                    LaserPoint p{};
                    p.x = a.x + t * (b.x - a.x);
                    p.y = a.y + t * (b.y - a.y);
                    p.r = static_cast<uint8_t>(a.r + t * (static_cast<float>(b.r) - static_cast<float>(a.r)));
                    p.g = static_cast<uint8_t>(a.g + t * (static_cast<float>(b.g) - static_cast<float>(a.g)));
                    p.b = static_cast<uint8_t>(a.b + t * (static_cast<float>(b.b) - static_cast<float>(a.b)));
                    p.flags = 0;

                    const float dx = p.x - center_x;
                    const float dy = p.y - center_y;
                    if (dx * dx + dy * dy <= r_sq) {
                        inside_segment.addPoint(p);
                    } else if (!inside_segment.empty()) {
                        flushSeg();
                    }
                }
            }

            const LaserPoint& end_pt = path.closed ? pts.front() : pts.back();
            const float ex = end_pt.x - center_x;
            const float ey = end_pt.y - center_y;
            if (ex * ex + ey * ey <= r_sq) {
                inside_segment.addPoint(end_pt);
            }
            flushSeg();
        }
    }

    // Backward-compatible stateless static overload
    static void process(const std::vector<LaserPath>& input_paths,
                        const LaserBridgeConfig& config,
                        double current_time_sec,
                        std::vector<LaserPath>& out_paths) {
        State tmp;
        process(input_paths, config, current_time_sec, current_time_sec, false, tmp, out_paths);
    }
};

} // namespace laserbridge
