#pragma once

#include "../../common/laser_types.hpp"
#include <vector>
#include <array>
#include <cmath>
#include <algorithm>

namespace laserbridge {

class LaserCannonMode {
public:
    static constexpr int kMaxHoles = 32;

    struct BlastHole {
        float x = 0.0f;
        float y = 0.0f;
        float radius = 0.25f;
        double spawn_time_sec = 0.0;
        float age_sec = 0.0f;
    };

    // Stateful persistent blast-hole & ripple tracker owned by LaserBridgeEngine
    struct State {
        std::array<BlastHole, kMaxHoles> holes{};
        int hole_count = 0;
        int target_hits = 16;
        uint32_t shots_fired = 0;
        double start_time_sec = 0.0;
        double start_sync_units = 0.0;
        uint32_t seed_salt = 1;
        bool initialized = false;

        void reset(double now_sec, double sync_units = 0.0) {
            hole_count = 0;
            shots_fired = 0;
            start_time_sec = now_sec;
            start_sync_units = sync_units;
            seed_salt += 97u;
            initialized = true;
        }
    };

    static inline float hash01(uint32_t v) {
        v ^= v >> 16;
        v *= 0x7feb352du;
        v ^= v >> 15;
        v *= 0x846ca68bu;
        v ^= v >> 16;
        return static_cast<float>(v & 0x00FFFFFFu) * (1.0f / 16777216.0f);
    }

    // Low-discrepancy 2D R2 quasi-random distribution so blast holes cover the entire canvas evenly
    static void computeHolePosition(uint32_t shot_idx, uint32_t salt, float chaos,
                                    float& out_x, float& out_y) {
        // Generalized golden ratio constants for 2D quasi-random coverage
        constexpr double g = 1.32471795724474602596;
        constexpr double a1 = 1.0 / g;
        constexpr double a2 = 1.0 / (g * g);

        const double u = std::fmod(0.5 + static_cast<double>(shot_idx + 1) * a1 + 0.13 * (salt % 17), 1.0);
        const double v = std::fmod(0.5 + static_cast<double>(shot_idx + 1) * a2 + 0.19 * (salt % 13), 1.0);

        float qx = static_cast<float>(u * 1.64 - 0.82);
        float qy = static_cast<float>(v * 1.64 - 0.82);

        if (chaos > 0.001f) {
            const float jx = (hash01(shot_idx * 2654435761u + salt * 7919u + 3u) - 0.5f) * 0.5f * chaos;
            const float jy = (hash01(shot_idx * 2246822519u + salt * 3571u + 11u) - 0.5f) * 0.5f * chaos;
            qx = std::clamp(qx + jx, -0.88f, 0.88f);
            qy = std::clamp(qy + jy, -0.88f, 0.88f);
        }

        out_x = qx;
        out_y = qy;
    }

    // Stateful engine entry point
    static void process(const std::vector<LaserPath>& input_paths,
                        const LaserBridgeConfig& config,
                        double now_sec,
                        double sync_units,
                        bool use_beat_sync,
                        State& state,
                        std::vector<LaserPath>& out_paths) {
        out_paths.clear();

        if (!state.initialized) {
            state.reset(now_sec, sync_units);
        }

        const int target_hits = std::clamp<int>(config.cannon_hit_count, 1, kMaxHoles);
        state.target_hits = target_hits;
        const float rate = std::max(0.25f, config.cannon_shots_per_sec);
        const float chaos = std::clamp(config.cannon_fire_chaos, 0.0f, 1.0f);

        // Auto-scale hole radius so `target_hits` hits nicely reveal the full frame
        const float hole_radius = std::clamp(1.25f / std::sqrt(static_cast<float>(target_hits)), 0.14f, 0.55f);

        // Determine how many shots should have fired by now (shot 0 fires immediately at t = 0)
        uint32_t desired_shots = 1;
        if (use_beat_sync) {
            const double ds = std::max(0.0, sync_units - state.start_sync_units);
            desired_shots = 1u + static_cast<uint32_t>(std::floor(ds));
        } else {
            const double elapsed = std::max(0.0, now_sec - state.start_time_sec);
            // Advance while next shot's jittered fire time <= elapsed
            uint32_t s = state.shots_fired;
            while (s < static_cast<uint32_t>(target_hits)) {
                double fire_t = 0.0;
                if (s > 0) {
                    const float jitter = (hash01(s * 9973u + state.seed_salt) - 0.5f) * 0.6f * chaos;
                    fire_t = std::max(0.0, (static_cast<double>(s) + static_cast<double>(jitter)) / static_cast<double>(rate));
                }
                if (elapsed >= fire_t) {
                    ++s;
                } else {
                    break;
                }
            }
            desired_shots = std::max<uint32_t>(1u, s);
        }

        const uint32_t clamped_desired = std::min<uint32_t>(desired_shots, static_cast<uint32_t>(target_hits));

        // Spawn any new persistent blast holes
        while (state.shots_fired < clamped_desired && state.hole_count < kMaxHoles) {
            const uint32_t idx = state.shots_fired++;
            float hx = 0.0f, hy = 0.0f;
            computeHolePosition(idx, state.seed_salt, chaos, hx, hy);

            BlastHole hole{};
            hole.x = hx;
            hole.y = hy;
            hole.radius = hole_radius;
            hole.spawn_time_sec = now_sec;
            hole.age_sec = 0.0f;
            state.holes[state.hole_count++] = hole;
        }

        // If user lowered cannon_hit_count dynamically, cap hole_count cleanly
        if (state.hole_count > target_hits) {
            state.hole_count = target_hits;
        }

        // Update ages of all persistent holes
        for (int i = 0; i < state.hole_count; ++i) {
            state.holes[i].age_sec = static_cast<float>(std::max(0.0, now_sec - state.holes[i].spawn_time_sec));
        }

        if (state.hole_count == 0) return;

        // 1. Pulsed laser bolt targeting the most recent blast hole
        const BlastHole& newest = state.holes[state.hole_count - 1];
        const float bolt_life = std::clamp(0.85f / rate, 0.10f, 0.45f);
        const float bolt_phase = std::clamp(newest.age_sec / bolt_life, 0.0f, 1.0f);

        if (bolt_phase < 1.0f || input_paths.empty()) {
            const float bolt_lum = (bolt_phase < 1.0f) ? (1.0f - 0.6f * bolt_phase) : 0.35f;
            const float bolt_radius = 0.03f + 0.025f * (1.0f - bolt_phase);
            const int bolt_pts = 12;

            LaserPath bolt_path;
            bolt_path.closed = true;
            bolt_path.points.reserve(bolt_pts);

            const uint8_t br = static_cast<uint8_t>(255.0f * bolt_lum);
            for (int i = 0; i < bolt_pts; ++i) {
                const float a = static_cast<float>(i) * (6.283185307179586f / static_cast<float>(bolt_pts));
                LaserPoint pt{};
                pt.x = newest.x + bolt_radius * std::cos(a);
                pt.y = newest.y + bolt_radius * std::sin(a);
                pt.r = br; pt.g = br; pt.b = br;
                pt.flags = (i == 0) ? POINT_DWELL : 0;
                bolt_path.addPoint(pt);
            }
            out_paths.push_back(std::move(bolt_path));
        }

        // 2. Expanding Energy Ripple Rings around recent impacts (tinted with cannon_ripple_tint)
        if (config.cannon_ripple_intensity > 0.01f) {
            const float ripple_duration = 0.65f;
            // Limit simultaneous laser ripple rings to 3 newest active impacts to stay crisp within point budget
            int ripples_emitted = 0;
            for (int i = state.hole_count - 1; i >= 0 && ripples_emitted < 3; --i) {
                const BlastHole& h = state.holes[i];
                if (h.age_sec > ripple_duration) continue;

                const float rp = std::clamp(h.age_sec / ripple_duration, 0.0f, 1.0f);
                const float ripple_radius = 0.04f + rp * (h.radius * 1.45f);
                const float fade = (1.0f - rp) * std::clamp(config.cannon_ripple_intensity, 0.0f, 2.0f);
                if (fade < 0.05f) continue;

                const uint8_t rr = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(config.cannon_ripple_tint[0]) * fade));
                const uint8_t rg = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(config.cannon_ripple_tint[1]) * fade));
                const uint8_t rb = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(config.cannon_ripple_tint[2]) * fade));

                const int ripple_pts = 20;
                LaserPath ripple_path;
                ripple_path.closed = true;
                ripple_path.points.reserve(ripple_pts);

                for (int k = 0; k < ripple_pts; ++k) {
                    const float a = static_cast<float>(k) * (6.283185307179586f / static_cast<float>(ripple_pts));
                    LaserPoint pt{};
                    pt.x = h.x + ripple_radius * std::cos(a);
                    pt.y = h.y + ripple_radius * std::sin(a);
                    pt.r = rr; pt.g = rg; pt.b = rb;
                    pt.flags = 0;
                    ripple_path.addPoint(pt);
                }
                out_paths.push_back(std::move(ripple_path));
                ripples_emitted++;
            }
        }

        // 3. Reveal underlying clip contours inside the UNION of all persistent blast holes
        if (state.hole_count >= target_hits) {
            // Fully revealed: draw all contours cleanly
            for (const auto& p : input_paths) {
                if (!p.points.empty()) out_paths.push_back(p);
            }
            return;
        }

        auto isInsideAnyHole = [&](float x, float y) -> bool {
            for (int i = 0; i < state.hole_count; ++i) {
                const float dx = x - state.holes[i].x;
                const float dy = y - state.holes[i].y;
                const float r = state.holes[i].radius;
                if (dx * dx + dy * dy <= r * r) return true;
            }
            return false;
        };

        const float sample_step = std::max(0.015f, hole_radius * 0.25f);
        for (const auto& path : input_paths) {
            const auto& pts = path.points;
            const size_t n = pts.size();
            if (n < 2) continue;

            const size_t seg_count = path.closed ? n : (n - 1);
            LaserPath revealed_segment;
            revealed_segment.closed = false;

            auto flushSeg = [&]() {
                if (revealed_segment.size() >= 2) {
                    out_paths.push_back(std::move(revealed_segment));
                }
                revealed_segment = LaserPath();
                revealed_segment.closed = false;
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

                    if (isInsideAnyHole(p.x, p.y)) {
                        revealed_segment.addPoint(p);
                    } else if (!revealed_segment.empty()) {
                        flushSeg();
                    }
                }
            }

            const LaserPoint& end_pt = path.closed ? pts.front() : pts.back();
            if (isInsideAnyHole(end_pt.x, end_pt.y)) {
                revealed_segment.addPoint(end_pt);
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
        tmp.reset(0.0, 0.0);
        process(input_paths, config, current_time_sec, current_time_sec, false, tmp, out_paths);
    }
};

} // namespace laserbridge
