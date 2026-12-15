#pragma once

#include "../../common/laser_types.hpp"
#include <vector>
#include <cmath>
#include <algorithm>

namespace laserbridge {

class BeamRunnersMode {
public:
    struct PathMetric {
        size_t path_idx = 0;
        float length = 0.0f;
        float sort_key = 0.0f;
        bool reverse_dir = false;
        std::vector<float> cum_dist; // Size = n + (closed ? 1 : 0) to include closing wrap segment!
    };

    // Sample a point along a single contour at arc-length distance `local_dist` in [0, metric.length].
    // Properly handles the closing wrap segment pts.back() -> pts.front() when path.closed is true.
    static LaserPoint sampleContourAt(const LaserPath& path,
                                      const PathMetric& metric,
                                      float local_dist) {
        const auto& pts = path.points;
        const size_t n = pts.size();
        if (n == 0) return LaserPoint{};
        if (n == 1 || metric.length < 1e-6f) return pts[0];

        float d = local_dist;
        if (path.closed) {
            d = std::fmod(d, metric.length);
            if (d < 0.0f) d += metric.length;
        } else {
            d = std::clamp(d, 0.0f, metric.length);
        }

        if (metric.reverse_dir) {
            d = metric.length - d;
        }

        const size_t seg_count = path.closed ? n : (n - 1);
        // Binary search on cum_dist[0..seg_count]
        auto it = std::upper_bound(metric.cum_dist.begin(), metric.cum_dist.begin() + seg_count + 1, d);
        size_t seg_idx = 0;
        if (it != metric.cum_dist.begin()) {
            seg_idx = static_cast<size_t>((it - metric.cum_dist.begin()) - 1);
        }
        if (seg_idx >= seg_count) seg_idx = seg_count - 1;

        const float d0 = metric.cum_dist[seg_idx];
        const float d1 = metric.cum_dist[seg_idx + 1];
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

    static void process(const std::vector<LaserPath>& input_paths,
                        const LaserBridgeConfig& config,
                        double current_time_sec,
                        std::vector<LaserPath>& out_paths) {
        out_paths.clear();
        if (input_paths.empty() || config.runner_count == 0) return;

        const RunnerDirection dir = static_cast<RunnerDirection>(
            std::min<uint8_t>(config.runner_direction, 4));

        // 1. Compute per-contour arc lengths (including closing wrap segment!) and direction sort keys
        std::vector<PathMetric> metrics;
        metrics.reserve(input_paths.size());
        float total_perimeter = 0.0f;

        for (size_t i = 0; i < input_paths.size(); ++i) {
            const auto& path = input_paths[i];
            const auto& pts = path.points;
            const size_t n = pts.size();
            if (n < 2) continue;

            PathMetric m;
            m.path_idx = i;
            const size_t seg_count = path.closed ? n : (n - 1);
            m.cum_dist.resize(seg_count + 1, 0.0f);

            float p_len = 0.0f;
            float cx = 0.0f, cy = 0.0f;
            for (size_t j = 0; j < seg_count; ++j) {
                const LaserPoint& a = pts[j];
                const LaserPoint& b = pts[(j + 1) % n];
                p_len += a.distanceTo(b);
                m.cum_dist[j + 1] = p_len;
                cx += a.x;
                cy += a.y;
            }
            if (p_len < 1e-4f) continue;

            cx /= static_cast<float>(seg_count);
            cy /= static_cast<float>(seg_count);
            m.length = p_len;

            // Sort key & traversal orientation by RunnerDirection
            switch (dir) {
                case RunnerDirection::LeftToRight:
                    m.sort_key = cx;
                    m.reverse_dir = (pts.front().x > pts[n / 2].x);
                    break;
                case RunnerDirection::TopToBottom:
                    m.sort_key = cy;
                    m.reverse_dir = (pts.front().y > pts[n / 2].y);
                    break;
                case RunnerDirection::CenterOut:
                    m.sort_key = std::sqrt(cx * cx + cy * cy);
                    m.reverse_dir = (pts.front().x * pts.front().x + pts.front().y * pts.front().y) >
                                    (pts[n / 2].x * pts[n / 2].x + pts[n / 2].y * pts[n / 2].y);
                    break;
                case RunnerDirection::CenterIn:
                    m.sort_key = -std::sqrt(cx * cx + cy * cy);
                    m.reverse_dir = (pts.front().x * pts.front().x + pts.front().y * pts.front().y) <
                                    (pts[n / 2].x * pts[n / 2].x + pts[n / 2].y * pts[n / 2].y);
                    break;
                case RunnerDirection::FreeRun:
                default:
                    m.sort_key = static_cast<float>(i);
                    m.reverse_dir = false;
                    break;
            }

            total_perimeter += p_len;
            metrics.push_back(std::move(m));
        }

        if (metrics.empty() || total_perimeter < 1e-4f) return;

        if (dir != RunnerDirection::FreeRun) {
            std::sort(metrics.begin(), metrics.end(), [](const PathMetric& a, const PathMetric& b) {
                return a.sort_key < b.sort_key;
            });
        }

        // Helper: sample across the concatenated ordered perimeter at global distance `global_dist`
        auto sampleGlobal = [&](float global_dist) -> LaserPoint {
            float d = std::fmod(global_dist, total_perimeter);
            if (d < 0.0f) d += total_perimeter;

            float accum = 0.0f;
            for (size_t i = 0; i < metrics.size(); ++i) {
                const float len = metrics[i].length;
                if (d <= accum + len || i + 1 == metrics.size()) {
                    return sampleContourAt(input_paths[metrics[i].path_idx], metrics[i], d - accum);
                }
                accum += len;
            }
            return sampleContourAt(input_paths[metrics.back().path_idx], metrics.back(), 0.0f);
        };

        // 2. Runner count, comet tail, spread, and safe point budget allocation (no 500-point static stack!)
        const uint16_t num_beams = std::clamp<uint16_t>(config.runner_count, 1, 32);
        const float tail_amount = std::clamp(config.runner_tail, 0.0f, 1.0f);
        const float spread = std::clamp(config.runner_spread, 0.0f, 1.0f);
        const float base_speed = std::max(0.0f, config.runner_speed);

        // Allocate tail segments and modest head dwell within budget (never stacking 500 static points)
        const uint32_t pts_per_beam = std::max<uint32_t>(8, config.maximum_points / num_beams);
        const int tail_samples = (tail_amount > 0.01f)
            ? std::clamp<int>(static_cast<int>(pts_per_beam / 5), 6, 36)
            : 4;
        const int head_dwells = (tail_amount <= 0.01f)
            ? std::clamp<int>(static_cast<int>(pts_per_beam / 16), 3, 10)
            : std::clamp<int>(static_cast<int>(pts_per_beam / 32), 2, 5);

        // Max comet tail arc-length is up to 80% of per-beam share of perimeter
        const float max_tail_arc = std::min(total_perimeter * 0.45f,
                                            (total_perimeter / static_cast<float>(num_beams)) * 0.85f);
        const float tail_arc = (tail_amount > 0.01f)
            ? std::max(0.02f, tail_amount * max_tail_arc)
            : std::min(0.03f, total_perimeter * 0.02f);

        out_paths.reserve(num_beams);

        for (uint16_t b = 0; b < num_beams; ++b) {
            // Deterministic per-beam speed spread using golden-ratio fractional hash
            const float hash_b = std::fmod(static_cast<float>(b + 1) * 0.61803398875f, 1.0f);
            const float speed_mult = 1.0f + spread * (hash_b * 1.1f - 0.55f);
            const float beam_speed = base_speed * std::max(0.2f, speed_mult);

            // Normalized progress along perimeter [0, 1)
            const double raw_prog = current_time_sec * static_cast<double>(beam_speed) * 0.5 +
                                    static_cast<double>(b) / static_cast<double>(num_beams);
            float progress = static_cast<float>(std::fmod(raw_prog, 1.0));
            if (progress < 0.0f) progress += 1.0f;

            const float head_dist = progress * total_perimeter;

            LaserPath beam_path;
            beam_path.closed = false;
            beam_path.points.reserve(static_cast<size_t>(tail_samples + head_dwells + 1));

            // Draw fading comet tail from dim rear -> bright head
            for (int s = 0; s < tail_samples; ++s) {
                const float frac = static_cast<float>(s) / static_cast<float>(tail_samples); // 0=tail end, 1=near head
                const float sample_dist = head_dist - (1.0f - frac) * tail_arc;
                LaserPoint pt = sampleGlobal(sample_dist);

                // Smooth quadratic brightness falloff along tail (0.08 at tail end -> 1.0 at head)
                const float brightness = (tail_amount > 0.01f)
                    ? (0.08f + 0.92f * frac * frac)
                    : (0.75f + 0.25f * frac);
                pt.r = static_cast<uint8_t>(static_cast<float>(pt.r) * brightness);
                pt.g = static_cast<uint8_t>(static_cast<float>(pt.g) * brightness);
                pt.b = static_cast<uint8_t>(static_cast<float>(pt.b) * brightness);
                pt.flags = 0;
                beam_path.addPoint(pt);
            }

            // Bright hot beam head with controlled dwell (never exceeding safe hotspot budget)
            LaserPoint head_pt = sampleGlobal(head_dist);
            // Slightly boost head luminance toward hot white core
            head_pt.r = static_cast<uint8_t>(std::min(255, static_cast<int>(head_pt.r) + 60));
            head_pt.g = static_cast<uint8_t>(std::min(255, static_cast<int>(head_pt.g) + 60));
            head_pt.b = static_cast<uint8_t>(std::min(255, static_cast<int>(head_pt.b) + 60));
            head_pt.flags = POINT_DWELL;

            for (int d = 0; d < head_dwells; ++d) {
                beam_path.addPoint(head_pt);
            }

            out_paths.push_back(std::move(beam_path));
        }
    }
};

} // namespace laserbridge
