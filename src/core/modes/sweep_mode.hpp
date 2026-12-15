#pragma once

#include "../../common/laser_types.hpp"
#include <vector>
#include <cmath>
#include <algorithm>
#include <array>

namespace laserbridge {

class SweepMode {
public:
    struct VisualInfo {
        bool active = false;
        float progress = 0.0f;       // 0.0 .. 1.0
        float angle_deg = 0.0f;      // 0 .. 360
        int action = 0;              // 0=Erase, 1=Reveal
        int style = 0;               // 0=Bar, 1=Trace
        float bar_glow = 1.0f;
        float trail_length = 0.2f;
    };

    // Stateful trigger & progress tracker owned by LaserBridgeEngine
    struct State {
        double trigger_start_time = 0.0;
        bool prev_manual_trigger = false;
        bool triggered_once = false;
        bool manual_active = false;
        VisualInfo last_visual{};

        void trigger(double now_sec) {
            trigger_start_time = now_sec;
            triggered_once = true;
            manual_active = true;
        }

        void onClipTrigger(double now_sec, bool auto_sweep) {
            if (auto_sweep) {
                trigger(now_sec);
            }
        }

        void reset(double now_sec) {
            trigger_start_time = now_sec;
            triggered_once = false;
            manual_active = false;
        }
    };

    // Exact intersection of line `nx * x + ny * y = d` with the unit box [-1, 1] x [-1, 1].
    // Eliminates endpoint clamping angle distortion across all 0..360 degree sweep angles.
    static bool intersectLineWithBox(float nx, float ny, float d,
                                     float& out_x1, float& out_y1,
                                     float& out_x2, float& out_y2) {
        constexpr float kEps = 1e-5f;
        std::array<std::pair<float, float>, 4> hits{};
        int hit_count = 0;

        auto addHit = [&](float x, float y) {
            if (x < -1.0f - kEps || x > 1.0f + kEps || y < -1.0f - kEps || y > 1.0f + kEps) return;
            x = std::clamp(x, -1.0f, 1.0f);
            y = std::clamp(y, -1.0f, 1.0f);
            for (int i = 0; i < hit_count; ++i) {
                const float dx = hits[i].first - x;
                const float dy = hits[i].second - y;
                if (dx * dx + dy * dy < 1e-6f) return;
            }
            if (hit_count < 4) {
                hits[hit_count++] = {x, y};
            }
        };

        // Intersect with x = -1 and x = +1
        if (std::fabs(ny) > 1e-6f) {
            addHit(-1.0f, (d + nx) / ny);
            addHit( 1.0f, (d - nx) / ny);
        }
        // Intersect with y = -1 and y = +1
        if (std::fabs(nx) > 1e-6f) {
            addHit((d + ny) / nx, -1.0f);
            addHit((d - ny) / nx,  1.0f);
        }

        if (hit_count < 2) {
            if (hit_count == 1) {
                out_x1 = out_x2 = hits[0].first;
                out_y1 = out_y2 = hits[0].second;
                return true;
            }
            return false;
        }

        // Order consistently along tangent (-ny, nx)
        const float tx = -ny;
        const float ty = nx;
        int idx_min = 0, idx_max = 0;
        float t_min = hits[0].first * tx + hits[0].second * ty;
        float t_max = t_min;
        for (int i = 1; i < hit_count; ++i) {
            const float t = hits[i].first * tx + hits[i].second * ty;
            if (t < t_min) { t_min = t; idx_min = i; }
            if (t > t_max) { t_max = t; idx_max = i; }
        }

        out_x1 = hits[idx_min].first;
        out_y1 = hits[idx_min].second;
        out_x2 = hits[idx_max].first;
        out_y2 = hits[idx_max].second;
        return true;
    }

    // Fast deterministic hash in [0, 1)
    static inline float hash01(uint32_t v) {
        v ^= v >> 16;
        v *= 0x7feb352du;
        v ^= v >> 15;
        v *= 0x846ca68bu;
        v ^= v >> 16;
        return static_cast<float>(v & 0x00FFFFFFu) * (1.0f / 16777216.0f);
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

        // Detect rising edge of manual fire_sweep_trigger
        if (config.fire_sweep_trigger && !state.prev_manual_trigger) {
            state.trigger(now_sec);
        }
        state.prev_manual_trigger = config.fire_sweep_trigger;

        // Compute normalized sweep progress in [0, 1]
        float progress = 0.0f;
        bool active = true;

        if (use_beat_sync) {
            progress = static_cast<float>(std::fmod(sync_units, 1.0));
            if (progress < 0.0f) progress += 1.0f;
        } else {
            const float duration = std::max(0.1f, config.sweep_time_sec);
            if (state.manual_active) {
                const double elapsed = now_sec - state.trigger_start_time;
                if (elapsed >= static_cast<double>(duration)) {
                    progress = 1.0f;
                    state.manual_active = false;
                    // If auto_sweep is disabled, sweep completes and rests at end
                    active = config.auto_sweep;
                } else {
                    progress = std::clamp(static_cast<float>(elapsed / static_cast<double>(duration)), 0.0f, 1.0f);
                }
            } else if (config.auto_sweep) {
                const double elapsed = std::max(0.0, now_sec - state.trigger_start_time);
                progress = static_cast<float>(std::fmod(elapsed / static_cast<double>(duration), 1.0));
                if (progress < 0.0f) progress += 1.0f;
            } else {
                // Idle waiting for manual trigger: hold completed state
                progress = state.triggered_once ? 1.0f : 0.0f;
                active = false;
            }
        }

        // Update visual state for synchronized FFGL shaders & Desktop UI
        state.last_visual.active = true;
        state.last_visual.progress = progress;
        state.last_visual.angle_deg = config.sweep_angle_deg;
        state.last_visual.action = static_cast<int>(config.sweep_action);
        state.last_visual.style = static_cast<int>(config.sweep_style);
        state.last_visual.bar_glow = config.sweep_bar_glow;
        state.last_visual.trail_length = config.sweep_trail_length;

        // Sweep plane normal (nx, ny)
        const float rad = config.sweep_angle_deg * (3.14159265358979323846f / 180.0f);
        const float nx = std::cos(rad);
        const float ny = std::sin(rad);

        // Exact half-extent of [-1, 1]^2 projected onto (nx, ny)
        const float half_extent = std::fabs(nx) + std::fabs(ny);
        const float d_raw = -half_extent + 2.0f * half_extent * progress;
        // Nudge slightly inside extreme corners so bar chord stays well-defined at progress 0 or 1
        const float d = std::clamp(d_raw, -half_extent + 0.002f, half_extent - 0.002f);

        float x1 = -1.0f, y1 = -1.0f, x2 = 1.0f, y2 = 1.0f;
        const bool has_bar_chord = intersectLineWithBox(nx, ny, d, x1, y1, x2, y2);

        if (config.sweep_style == SweepStyle::Bar) {
            if (has_bar_chord && (active || config.sweep_action == SweepAction::Reveal)) {
                uint8_t br = 255, bg = 255, bb = 255;
                if (config.color_mode == ColorMode::FixedColor) {
                    br = config.fixed_color[0];
                    bg = config.fixed_color[1];
                    bb = config.fixed_color[2];
                }
                const float glow = std::clamp(config.sweep_bar_glow, 0.1f, 2.0f);
                const uint8_t cr = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(br) * glow));
                const uint8_t cg = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(bg) * glow));
                const uint8_t cb = static_cast<uint8_t>(std::min(255.0f, static_cast<float>(bb) * glow));

                LaserPath bar_path;
                bar_path.closed = false;
                LaserPoint p1{x1, y1, cr, cg, cb, 0};
                LaserPoint p2{x2, y2, cr, cg, cb, 0};
                bar_path.addPoint(p1);
                bar_path.addPoint(p2);
                out_paths.push_back(std::move(bar_path));

                // Optional secondary trail bar lagging slightly behind the sweep front
                if (config.sweep_trail_length > 0.08f) {
                    const float trail_d = d - config.sweep_trail_length * 0.25f;
                    float tx1 = 0.0f, ty1 = 0.0f, tx2 = 0.0f, ty2 = 0.0f;
                    if (intersectLineWithBox(nx, ny, trail_d, tx1, ty1, tx2, ty2)) {
                        const float dim = 0.35f * std::clamp(config.sweep_bar_glow, 0.2f, 1.0f);
                        LaserPath trail_bar;
                        trail_bar.closed = false;
                        trail_bar.addPoint({tx1, ty1,
                                            static_cast<uint8_t>(config.trail_color[0] * dim),
                                            static_cast<uint8_t>(config.trail_color[1] * dim),
                                            static_cast<uint8_t>(config.trail_color[2] * dim), 0});
                        trail_bar.addPoint({tx2, ty2,
                                            static_cast<uint8_t>(config.trail_color[0] * dim),
                                            static_cast<uint8_t>(config.trail_color[1] * dim),
                                            static_cast<uint8_t>(config.trail_color[2] * dim), 0});
                        out_paths.push_back(std::move(trail_bar));
                    }
                }
            }
        } else {
            // Trace Style: Clip contour segments cleanly against sweep half-plane (including exact crossings)
            const float edge_band = std::max(0.05f, config.sweep_trail_length * 0.6f);

            auto isVisible = [&](float proj) -> bool {
                return (config.sweep_action == SweepAction::Reveal) ? (proj <= d) : (proj >= d);
            };

            auto highlightEdge = [&](LaserPoint pt, float proj) -> LaserPoint {
                const float dist_to_front = std::fabs(proj - d);
                if (dist_to_front < edge_band) {
                    const float boost = (1.0f - dist_to_front / edge_band) * std::clamp(config.sweep_bar_glow, 0.0f, 1.0f);
                    pt.r = static_cast<uint8_t>(std::min(255.0f, pt.r + boost * (255.0f - pt.r)));
                    pt.g = static_cast<uint8_t>(std::min(255.0f, pt.g + boost * (255.0f - pt.g)));
                    pt.b = static_cast<uint8_t>(std::min(255.0f, pt.b + boost * (255.0f - pt.b)));
                }
                return pt;
            };

            for (const auto& path : input_paths) {
                const auto& pts = path.points;
                const size_t n = pts.size();
                if (n < 2) continue;

                const size_t seg_count = path.closed ? n : (n - 1);
                LaserPath active_path;
                active_path.closed = false;

                for (size_t i = 0; i < seg_count; ++i) {
                    const LaserPoint& a = pts[i];
                    const LaserPoint& b = pts[(i + 1) % n];
                    const float pa = a.x * nx + a.y * ny;
                    const float pb = b.x * nx + b.y * ny;
                    const bool va = isVisible(pa);
                    const bool vb = isVisible(pb);

                    if (va && vb) {
                        if (active_path.empty()) active_path.addPoint(highlightEdge(a, pa));
                        active_path.addPoint(highlightEdge(b, pb));
                    } else if (va && !vb) {
                        const float denom = pb - pa;
                        const float t = (std::fabs(denom) > 1e-6f) ? std::clamp((d - pa) / denom, 0.0f, 1.0f) : 0.0f;
                        LaserPoint cross{};
                        cross.x = a.x + t * (b.x - a.x);
                        cross.y = a.y + t * (b.y - a.y);
                        cross.r = 255; cross.g = 255; cross.b = 255;
                        cross.flags = 0;
                        if (active_path.empty()) active_path.addPoint(highlightEdge(a, pa));
                        active_path.addPoint(cross);
                        if (active_path.size() >= 2) out_paths.push_back(std::move(active_path));
                        active_path = LaserPath();
                        active_path.closed = false;
                    } else if (!va && vb) {
                        const float denom = pb - pa;
                        const float t = (std::fabs(denom) > 1e-6f) ? std::clamp((d - pa) / denom, 0.0f, 1.0f) : 0.0f;
                        LaserPoint cross{};
                        cross.x = a.x + t * (b.x - a.x);
                        cross.y = a.y + t * (b.y - a.y);
                        cross.r = 255; cross.g = 255; cross.b = 255;
                        cross.flags = 0;
                        active_path.addPoint(cross);
                        active_path.addPoint(highlightEdge(b, pb));
                    }
                }

                if (active_path.size() >= 2) {
                    out_paths.push_back(std::move(active_path));
                }
            }
        }

        // Discrete real laser sparks tumbling off the sweep edge:
        // Each spark is emitted as its own 1-point LaserPath with POINT_SPARK so GalvoOptimizer
        // blanks between every spark — NEVER linking sparks with lit lines!
        if (config.sweep_laser_sparks > 0 && has_bar_chord && active) {
            const uint16_t spark_count = std::min<uint16_t>(config.sweep_laser_sparks, 64);
            const float trail_spread = std::max(0.06f, config.sweep_trail_length * 0.45f);
            const float gravity = std::clamp(config.spark_gravity, 0.0f, 3.0f);
            const float fade_rate = std::clamp(config.spark_fade, 0.1f, 2.0f);

            for (uint16_t s = 0; s < spark_count; ++s) {
                // Continuous particle age cycling smoothly per spark
                const float life_period = 0.25f + 0.45f * hash01(s * 7919u + 13u);
                const float phase_offset = hash01(s * 3571u + 97u);
                const double cycle = now_sec / static_cast<double>(life_period) + static_cast<double>(phase_offset);
                const uint32_t gen = static_cast<uint32_t>(std::floor(cycle));
                const float age = static_cast<float>(cycle - std::floor(cycle)); // 0..1

                // Anchor along exact clipped bar chord (x1,y1) -> (x2,y2)
                const float u = hash01(s * 104729u + gen * 2654435761u + 7u);
                const float bx = x1 + u * (x2 - x1);
                const float by = y1 + u * (y2 - y1);

                // Tumble backwards off sweep edge + gravity pull
                const float drift_back = age * trail_spread * (0.4f + 0.9f * hash01(s * 613u + gen * 997u));
                const float jitter_t = (hash01(s * 1543u + gen * 4099u) - 0.5f) * 0.08f * age;
                const float sx = bx - nx * drift_back + (-ny) * jitter_t;
                const float sy = by - ny * drift_back + ( nx) * jitter_t - 0.12f * gravity * age * age;

                if (sx < -1.0f || sx > 1.0f || sy < -1.0f || sy > 1.0f) continue;

                const float lum = std::clamp(1.0f - age * fade_rate, 0.15f, 1.0f);
                LaserPoint spark{};
                spark.x = sx;
                spark.y = sy;
                spark.r = static_cast<uint8_t>(static_cast<float>(config.trail_color[0]) * lum);
                spark.g = static_cast<uint8_t>(static_cast<float>(config.trail_color[1]) * lum);
                spark.b = static_cast<uint8_t>(static_cast<float>(config.trail_color[2]) * lum);
                spark.flags = POINT_SPARK;

                LaserPath spark_dot;
                spark_dot.closed = false;
                spark_dot.addPoint(spark);
                out_paths.push_back(std::move(spark_dot));
            }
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
