#pragma once

#include "../../common/laser_types.hpp"
#include <vector>
#include <cmath>
#include <algorithm>

namespace laserbridge {

class TraceBarsMode {
public:
    // True Euclidean positive modulo in [0, period) — eliminates the std::abs() mirror glitch at 0
    static inline float positiveMod(float val, float period) {
        float m = std::fmod(val, period);
        if (m < 0.0f) m += period;
        return m;
    }

    static void process(const std::vector<LaserPath>& input_paths,
                        const LaserBridgeConfig& config,
                        double current_time_sec,
                        std::vector<LaserPath>& out_paths,
                        bool use_beat_sync = false) {
        out_paths.clear();
        if (input_paths.empty()) return;

        const float width = std::clamp(config.bar_width, 0.02f, 1.0f);
        const float gap = std::clamp(config.bar_gap, 0.02f, 1.0f);
        const float period = width + gap;
        const float speed = std::max(0.0f, config.bar_speed);

        // When beat-synced, current_time_sec is in beat-division units:
        // advance exactly 1 slot (width + gap) per division.
        const float offset = use_beat_sync
            ? static_cast<float>(current_time_sec * static_cast<double>(period))
            : static_cast<float>(current_time_sec * static_cast<double>(speed));

        const BarsDirection dir = config.bars_direction;

        auto isInsideBars = [&](float x, float y) -> bool {
            bool in_v = false;
            bool in_h = false;

            if (dir == BarsDirection::Left ||
                dir == BarsDirection::Right ||
                dir == BarsDirection::GridBoth) {
                // Left scrolls bands toward -X (phase increases with +offset); Right scrolls toward +X (-offset)
                const float pos_x = (dir == BarsDirection::Right) ? (x - offset) : (x + offset);
                const float mod_x = positiveMod(pos_x, period);
                in_v = (mod_x <= width);
            }

            if (dir == BarsDirection::Top ||
                dir == BarsDirection::Bottom ||
                dir == BarsDirection::GridBoth) {
                // Top scrolls toward -Y/+Y consistently with NDC; Bottom scrolls opposite
                const float pos_y = (dir == BarsDirection::Bottom) ? (y + offset) : (y - offset);
                const float mod_y = positiveMod(pos_y, period);
                in_h = (mod_y <= width);
            }

            if (dir == BarsDirection::GridBoth) {
                return in_h || in_v;
            }
            if (dir == BarsDirection::Top || dir == BarsDirection::Bottom) {
                return in_h;
            }
            return in_v;
        };

        // Subdivide long edges so contours whose vertices fall in gaps still slice cleanly across bars
        const float sample_step = std::max(0.01f, std::min(width, gap) * 0.45f);

        for (const auto& path : input_paths) {
            const auto& pts = path.points;
            const size_t n = pts.size();
            if (n < 2) continue;

            const size_t seg_count = path.closed ? n : (n - 1);
            LaserPath current_segment;
            current_segment.closed = false;

            auto flushSegment = [&]() {
                if (current_segment.size() >= 2) {
                    out_paths.push_back(std::move(current_segment));
                }
                current_segment = LaserPath();
                current_segment.closed = false;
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

                    if (isInsideBars(p.x, p.y)) {
                        current_segment.addPoint(p);
                    } else if (!current_segment.empty()) {
                        flushSegment();
                    }
                }
            }

            // Evaluate terminal vertex on open paths (or wrap vertex on closed paths)
            const LaserPoint& end_pt = path.closed ? pts.front() : pts.back();
            if (isInsideBars(end_pt.x, end_pt.y)) {
                current_segment.addPoint(end_pt);
            }
            flushSegment();
        }
    }
};

} // namespace laserbridge
