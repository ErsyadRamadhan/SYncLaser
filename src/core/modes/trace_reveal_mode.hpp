#pragma once

#include "../../common/laser_types.hpp"
#include <vector>
#include <cmath>
#include <algorithm>

namespace laserbridge {

class TraceRevealMode {
public:
    // Stateful reveal progress & pen position for synchronized video reveal shaders
    struct State {
        double start_time_sec = 0.0;
        double start_sync_units = 0.0;
        bool initialized = false;

        float reveal_progress = 0.0f; // 0.0 .. 1.0
        float pen_x = 0.0f;
        float pen_y = 0.0f;
        bool pen_active = false;
        int completed_shapes = 0;
        int total_shapes = 0;
        int draw_order = 0;

        void reset(double now_sec, double sync_units = 0.0) {
            start_time_sec = now_sec;
            start_sync_units = sync_units;
            reveal_progress = 0.0f;
            pen_active = false;
            completed_shapes = 0;
            total_shapes = 0;
            initialized = true;
        }
    };

    struct OrderedPath {
        size_t path_idx = 0;
        float sort_key = 0.0f;
        float length = 0.0f;
        std::vector<float> cum_dist; // Size = seg_count + 1 (includes closed wrap segment!)
    };

    // Sample a point along a contour at arc-length distance `d` in [0, op.length]
    static LaserPoint sampleContourAt(const LaserPath& path, const OrderedPath& op, float d) {
        const auto& pts = path.points;
        const size_t n = pts.size();
        if (n == 0) return LaserPoint{};
        if (n == 1 || op.length < 1e-6f) return pts[0];

        d = std::clamp(d, 0.0f, op.length);
        const size_t seg_count = path.closed ? n : (n - 1);

        auto it = std::upper_bound(op.cum_dist.begin(), op.cum_dist.begin() + seg_count + 1, d);
        size_t seg_idx = 0;
        if (it != op.cum_dist.begin()) {
            seg_idx = static_cast<size_t>((it - op.cum_dist.begin()) - 1);
        }
        if (seg_idx >= seg_count) seg_idx = seg_count - 1;

        const float d0 = op.cum_dist[seg_idx];
        const float d1 = op.cum_dist[seg_idx + 1];
        const float seg_len = d1 - d0;
        const float t = (seg_len > 1e-6f) ? std::clamp((d - d0) / seg_len, 0.0f, 1.0f) : 0.0f;

        const LaserPoint& a = pts[seg_idx];
        const LaserPoint& b = pts[(seg_idx + 1) % n];
        LaserPoint out{};
        out.x = a.x + t * (b.x - a.x);
        out.y = a.y + t * (b.y - a.y);
        out.r = static_cast<uint8_t>(a.r + t * (static_cast<float>(b.r) - static_cast<float>(a.r)));
        out.g = static_cast<uint8_t>(a.g + t * (static_cast<float>(b.g) - static_cast<float>(a.g)));
        out.b = static_cast<uint8_t>(a.b + t * (static_cast<float>(b.b) - static_cast<float>(a.b)));
        out.flags = 0;
        return out;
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
        state.draw_order = static_cast<int>(config.reveal_draw_order);

        if (input_paths.empty()) {
            state.total_shapes = 0;
            state.completed_shapes = 0;
            state.pen_active = false;
            return;
        }

        // 1. Order contours according to DrawOrder (L->R, R->L, T->B, B->T)
        std::vector<OrderedPath> ordered;
        ordered.reserve(input_paths.size());
        float total_length = 0.0f;

        for (size_t idx = 0; idx < input_paths.size(); ++idx) {
            const auto& p = input_paths[idx];
            const size_t n = p.points.size();
            if (n < 2) continue;

            float avg_x = 0.0f, avg_y = 0.0f;
            for (const auto& pt : p.points) {
                avg_x += pt.x;
                avg_y += pt.y;
            }
            avg_x /= static_cast<float>(n);
            avg_y /= static_cast<float>(n);

            float key = 0.0f;
            switch (config.reveal_draw_order) {
                case DrawOrder::Left:   key = avg_x; break;
                case DrawOrder::Right:  key = -avg_x; break;
                case DrawOrder::Bottom: key = avg_y; break;
                case DrawOrder::Top:    key = -avg_y; break;
            }

            OrderedPath op;
            op.path_idx = idx;
            op.sort_key = key;
            const size_t seg_count = p.closed ? n : (n - 1);
            op.cum_dist.resize(seg_count + 1, 0.0f);

            float len = 0.0f;
            for (size_t i = 0; i < seg_count; ++i) {
                len += p.points[i].distanceTo(p.points[(i + 1) % n]);
                op.cum_dist[i + 1] = len;
            }
            if (len < 1e-4f) continue;

            op.length = len;
            total_length += len;
            ordered.push_back(std::move(op));
        }

        if (ordered.empty() || total_length < 1e-4f) {
            state.total_shapes = 0;
            state.completed_shapes = 0;
            state.pen_active = false;
            return;
        }

        std::sort(ordered.begin(), ordered.end(), [](const OrderedPath& a, const OrderedPath& b) {
            return a.sort_key < b.sort_key;
        });

        // 2. Compute total pen travel since clip trigger
        const float pen_speed = std::max(0.05f, config.reveal_pen_speed);
        float total_travel = 0.0f;
        if (use_beat_sync) {
            // 1 screen width (2.0 normalized units) per beat division
            total_travel = static_cast<float>(std::max(0.0, sync_units - state.start_sync_units) * 2.0);
        } else {
            const double elapsed = std::max(0.0, now_sec - state.start_time_sec);
            total_travel = static_cast<float>(elapsed * static_cast<double>(pen_speed) * 1.5);
        }

        // Ensure frame 0 (elapsed == 0) starts with a tiny visible pen head at the first shape
        if (total_travel < 0.02f) {
            total_travel = 0.02f;
        }

        state.total_shapes = static_cast<int>(ordered.size());
        state.reveal_progress = std::clamp(total_travel / total_length, 0.0f, 1.0f);
        state.completed_shapes = 0;
        state.pen_active = false;

        const float tail_frac = std::clamp(config.reveal_tail_length, 0.02f, 1.0f);

        float accumulated_dist = 0.0f;

        for (const auto& op : ordered) {
            const LaserPath& src_path = input_paths[op.path_idx];

            if (total_travel >= accumulated_dist + op.length) {
                // Completed shape: stays permanently revealed on Resolume VIDEO only.
                // Do NOT re-trace completed shapes on the laser so the laser stays a single hot reveal pen.
                state.completed_shapes++;
            } else if (total_travel > accumulated_dist) {
                // Active shape being traced by single hot pen with fading tail
                const float local_progress = total_travel - accumulated_dist;
                const float tail_len = std::max(0.03f, tail_frac * op.length);
                const float tail_start = std::max(0.0f, local_progress - tail_len);
                const float actual_tail = local_progress - tail_start;

                const int tail_samples = std::clamp(static_cast<int>(actual_tail / 0.025f) + 4, 4, 48);

                LaserPath pen_trace;
                pen_trace.closed = false;
                pen_trace.points.reserve(static_cast<size_t>(tail_samples + 4));

                for (int s = 0; s < tail_samples; ++s) {
                    const float u = static_cast<float>(s) / static_cast<float>(tail_samples); // 0=rear, 1=near tip
                    const float d = tail_start + u * actual_tail;
                    LaserPoint pt = sampleContourAt(src_path, op, d);

                    // Fading comet tail brightness behind the hot pen tip
                    const float lum = 0.12f + 0.88f * u * u;
                    pt.r = static_cast<uint8_t>(static_cast<float>(pt.r) * lum);
                    pt.g = static_cast<uint8_t>(static_cast<float>(pt.g) * lum);
                    pt.b = static_cast<uint8_t>(static_cast<float>(pt.b) * lum);
                    pt.flags = 0;
                    pen_trace.addPoint(pt);
                }

                // Hot pen tip at exact current progress
                LaserPoint tip = sampleContourAt(src_path, op, local_progress);
                tip.r = 255; tip.g = 255; tip.b = 255;
                tip.flags = POINT_DWELL;
                pen_trace.addPoint(tip);
                pen_trace.addPoint(tip);

                state.pen_x = tip.x;
                state.pen_y = tip.y;
                state.pen_active = true;

                out_paths.push_back(std::move(pen_trace));
                break; // Single pen traces one shape at a time
            }

            accumulated_dist += op.length;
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
