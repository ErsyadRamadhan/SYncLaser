#pragma once

#include "../common/laser_types.hpp"
#include <vector>
#include <cmath>
#include <algorithm>
#include <limits>

namespace laserbridge {

class GalvoOptimizer {
public:
    struct OrderedPathRef {
        size_t path_index = 0;
        size_t start_vertex = 0; // For closed loops, rotates loop start to closest vertex
        bool reversed = false;   // For open polylines, reverses traversal when end is closer
    };

    // Reusable scratch buffers to eliminate per-frame heap allocations
    struct ScratchBuffers {
        std::vector<uint8_t> used;
        std::vector<OrderedPathRef> order;
        std::vector<LaserPoint> raw_points;
    };

    static float computeAngleDeg(const LaserPoint& p0, const LaserPoint& p1, const LaserPoint& p2) {
        const float v1x = p1.x - p0.x;
        const float v1y = p1.y - p0.y;
        const float v2x = p2.x - p1.x;
        const float v2y = p2.y - p1.y;

        const float len1 = std::sqrt(v1x * v1x + v1y * v1y);
        const float len2 = std::sqrt(v2x * v2x + v2y * v2y);

        if (len1 < 1e-6f || len2 < 1e-6f) return 0.0f;

        float dot = (v1x * v2x + v1y * v2y) / (len1 * len2);
        dot = std::clamp(dot, -1.0f, 1.0f);

        // 0 degrees = straight ahead, 180 degrees = complete reversal
        const float rad = std::acos(dot);
        return rad * (180.0f / 3.14159265358979323846f);
    }

    // Greedy nearest-neighbor contour path ordering to minimize blanking jump distance & flicker.
    // Reverses open polylines when the tail is closer; rotates closed loops to start at closest vertex.
    static void computeNearestNeighborOrder(const std::vector<LaserPath>& paths,
                                            std::vector<uint8_t>& used_scratch,
                                            std::vector<OrderedPathRef>& out_order) {
        out_order.clear();
        const size_t count = paths.size();
        if (count == 0) return;

        used_scratch.assign(count, 0);
        out_order.reserve(count);

        float cur_x = 0.0f;
        float cur_y = 0.0f;
        bool has_cur = false;

        for (size_t step = 0; step < count; ++step) {
            size_t best_idx = count;
            size_t best_start_v = 0;
            bool best_rev = false;
            float best_d2 = std::numeric_limits<float>::max();

            for (size_t i = 0; i < count; ++i) {
                if (used_scratch[i] || paths[i].points.empty()) continue;

                const auto& pts = paths[i].points;
                const size_t n = pts.size();

                if (!has_cur) {
                    // Pick path closest to origin (0,0) as initial path
                    const float dx = pts[0].x;
                    const float dy = pts[0].y;
                    const float d2 = dx * dx + dy * dy;
                    if (d2 < best_d2) {
                        best_d2 = d2;
                        best_idx = i;
                        best_start_v = 0;
                        best_rev = false;
                    }
                    continue;
                }

                if (paths[i].closed && n > 1) {
                    // Find closest vertex on closed loop
                    for (size_t v = 0; v < n; ++v) {
                        const float dx = pts[v].x - cur_x;
                        const float dy = pts[v].y - cur_y;
                        const float d2 = dx * dx + dy * dy;
                        if (d2 < best_d2) {
                            best_d2 = d2;
                            best_idx = i;
                            best_start_v = v;
                            best_rev = false;
                        }
                    }
                } else {
                    // Open polyline or single point: check front and back
                    const float dx0 = pts.front().x - cur_x;
                    const float dy0 = pts.front().y - cur_y;
                    const float d2_front = dx0 * dx0 + dy0 * dy0;
                    if (d2_front < best_d2) {
                        best_d2 = d2_front;
                        best_idx = i;
                        best_start_v = 0;
                        best_rev = false;
                    }

                    if (n > 1) {
                        const float dx1 = pts.back().x - cur_x;
                        const float dy1 = pts.back().y - cur_y;
                        const float d2_back = dx1 * dx1 + dy1 * dy1;
                        if (d2_back < best_d2) {
                            best_d2 = d2_back;
                            best_idx = i;
                            best_start_v = n - 1;
                            best_rev = true;
                        }
                    }
                }
            }

            if (best_idx == count) break;

            used_scratch[best_idx] = 1;
            out_order.push_back({best_idx, best_start_v, best_rev});

            const auto& chosen_pts = paths[best_idx].points;
            if (paths[best_idx].closed) {
                cur_x = chosen_pts[best_start_v].x;
                cur_y = chosen_pts[best_start_v].y;
            } else {
                const LaserPoint& end_pt = best_rev ? chosen_pts.front() : chosen_pts.back();
                cur_x = end_pt.x;
                cur_y = end_pt.y;
            }
            has_cur = true;
        }
    }

    // Backward-compatible static API (uses thread-local scratch to avoid heap churn)
    static void optimizePaths(const std::vector<LaserPath>& paths,
                              const LaserBridgeConfig& config,
                              LaserFrame& out_frame) {
        thread_local ScratchBuffers tl_scratch;
        optimizePaths(paths, config, out_frame, tl_scratch);
    }

    // Zero-allocation overload with explicit reusable scratch buffers
    static void optimizePaths(const std::vector<LaserPath>& paths,
                              const LaserBridgeConfig& config,
                              LaserFrame& out_frame,
                              ScratchBuffers& scratch) {
        out_frame.points.clear();
        out_frame.setZones(config.target_zones, config.target_zone_count);
        out_frame.zone_index = config.zone;
        out_frame.scan_rate_kpps = config.scan_rate_kpps;
        out_frame.intensity = config.intensity;
        out_frame.armed = config.arm_laser;
        out_frame.blackout = config.blackout;
        out_frame.mode = config.mode;

        if (paths.empty() || !config.arm_laser || config.blackout) {
            return;
        }

        // 1. Order contours via nearest-neighbor to minimize blanking jump distance
        computeNearestNeighborOrder(paths, scratch.used, scratch.order);
        if (scratch.order.empty()) return;

        scratch.raw_points.clear();
        const size_t est_pts = std::max<size_t>(scratch.order.size() * 32, config.maximum_points);
        if (scratch.raw_points.capacity() < est_pts) {
            scratch.raw_points.reserve(est_pts);
        }

        const float spacing = std::max(0.005f, config.point_spacing);
        // Blanking transit step length scales cleanly with configured spacing (galvos move faster blanked)
        const float blank_step_dist = std::max(0.08f, spacing * 3.5f);

        auto pushBlankedPoint = [&](float x, float y) {
            LaserPoint bp{};
            bp.x = x;
            bp.y = y;
            bp.r = 0;
            bp.g = 0;
            bp.b = 0;
            bp.flags = POINT_BLANKED;
            scratch.raw_points.push_back(bp);
        };

        const size_t total_ordered = scratch.order.size();

        for (size_t o_idx = 0; o_idx < total_ordered; ++o_idx) {
            const OrderedPathRef& ref = scratch.order[o_idx];
            const LaserPath& path = paths[ref.path_index];
            const auto& pts = path.points;
            const size_t n = pts.size();
            if (n == 0) continue;

            // Helper to index vertices according to rotation / reversal
            auto getVertex = [&](size_t idx) -> const LaserPoint& {
                if (path.closed) {
                    return pts[(ref.start_vertex + idx) % n];
                }
                return ref.reversed ? pts[n - 1 - idx] : pts[idx];
            };

            const LaserPoint& first_pt = getVertex(0);

            // 2. Distance-scaled blanking transit jump between contours
            if (!scratch.raw_points.empty()) {
                const LaserPoint jump_start = scratch.raw_points.back();

                // Dwell with laser blanked at departure point to ensure beam extinguishes before jump
                for (uint16_t b = 0; b < config.blank_dwell; ++b) {
                    pushBlankedPoint(jump_start.x, jump_start.y);
                }

                // Distance-scaled blanking transit points to prevent galvo overshoot on long jumps
                const float jump_dist = jump_start.distanceTo(first_pt);
                const int transit_steps = (jump_dist < 1e-4f)
                    ? 1
                    : std::clamp(static_cast<int>(std::ceil(jump_dist / blank_step_dist)), 1, 24);

                for (int s = 1; s <= transit_steps; ++s) {
                    const float t = static_cast<float>(s) / static_cast<float>(transit_steps + 1);
                    pushBlankedPoint(jump_start.x + t * (first_pt.x - jump_start.x),
                                     jump_start.y + t * (first_pt.y - jump_start.y));
                }

                // Dwell with laser blanked at landing point so mirrors settle before firing
                for (uint16_t b = 0; b < config.blank_dwell; ++b) {
                    pushBlankedPoint(first_pt.x, first_pt.y);
                }
            } else {
                // Initial lead-in blanked dwell
                for (uint16_t b = 0; b < config.blank_dwell; ++b) {
                    pushBlankedPoint(first_pt.x, first_pt.y);
                }
            }

            // 3. Emit single-point paths (e.g., discrete POINT_SPARK embers or pinpoint pulses)
            if (n == 1) {
                LaserPoint pt = first_pt;
                pt.setBlanked(false);
                scratch.raw_points.push_back(pt);
                if (pt.isSpark()) {
                    // Brief extra visibility pulse on discrete spark dot without linking to next spark
                    scratch.raw_points.push_back(pt);
                }
            } else {
                // 4. Interpolate along segments and insert sharp corner dwells
                const size_t segments = path.closed ? n : (n - 1);

                for (size_t i = 0; i < segments; ++i) {
                    const LaserPoint& p_curr = getVertex(i);
                    const LaserPoint& p_next = path.closed ? getVertex((i + 1) % n) : getVertex(i + 1);

                    // Corner detection & dwell insertion
                    bool is_sharp_corner = false;
                    if (i > 0 || path.closed) {
                        const LaserPoint& p_prev = (i > 0) ? getVertex(i - 1) : getVertex(n - 1);
                        const float turn_angle = computeAngleDeg(p_prev, p_curr, p_next);

                        if (turn_angle >= config.corner_angle_deg) {
                            is_sharp_corner = true;
                            LaserPoint corner_pt = p_curr;
                            corner_pt.setBlanked(false);
                            corner_pt.setCorner(true);
                            corner_pt.setDwell(true);
                            for (uint16_t d = 0; d < config.corner_dwell; ++d) {
                                scratch.raw_points.push_back(corner_pt);
                            }
                        }
                    }

                    const float dist = p_curr.distanceTo(p_next);
                    if (dist < 1e-6f) {
                        // Coincident vertex (e.g. deliberate mode dwell point)
                        LaserPoint dup = p_curr;
                        dup.setBlanked(false);
                        if (is_sharp_corner) dup.setCorner(true);
                        scratch.raw_points.push_back(dup);
                        continue;
                    }

                    const int steps = std::max(1, static_cast<int>(std::ceil(dist / spacing)));
                    const uint8_t seg_flags = (p_curr.isSpark() && p_next.isSpark()) ? POINT_SPARK : 0;

                    for (int s = 0; s < steps; ++s) {
                        const float t = static_cast<float>(s) / static_cast<float>(steps);
                        LaserPoint interp{};
                        interp.x = p_curr.x + t * (p_next.x - p_curr.x);
                        interp.y = p_curr.y + t * (p_next.y - p_curr.y);
                        interp.r = static_cast<uint8_t>(p_curr.r + t * (static_cast<float>(p_next.r) - static_cast<float>(p_curr.r)));
                        interp.g = static_cast<uint8_t>(p_curr.g + t * (static_cast<float>(p_next.g) - static_cast<float>(p_curr.g)));
                        interp.b = static_cast<uint8_t>(p_curr.b + t * (static_cast<float>(p_next.b) - static_cast<float>(p_curr.b)));
                        if (s == 0) {
                            interp.flags = p_curr.flags & static_cast<uint8_t>(~POINT_BLANKED);
                            if (is_sharp_corner) interp.setCorner(true);
                        } else {
                            interp.flags = seg_flags;
                        }
                        scratch.raw_points.push_back(interp);
                    }
                }

                // Closing or terminal endpoint
                if (path.closed) {
                    LaserPoint close_pt = first_pt;
                    close_pt.setBlanked(false);
                    scratch.raw_points.push_back(close_pt);
                } else {
                    LaserPoint end_pt = getVertex(n - 1);
                    end_pt.setBlanked(false);
                    scratch.raw_points.push_back(end_pt);
                }
            }

            // Final lead-out blanked dwell after last contour
            if (o_idx == total_ordered - 1 && !scratch.raw_points.empty()) {
                const LaserPoint lead_out = scratch.raw_points.back();
                for (uint16_t b = 0; b < config.blank_dwell; ++b) {
                    pushBlankedPoint(lead_out.x, lead_out.y);
                }
            }
        }

        // 5. Point Budget Enforcement with Sharp Corner & Blanking Preservation
        const size_t raw_n = scratch.raw_points.size();
        if (raw_n > config.maximum_points && config.maximum_points >= 50) {
            const uint32_t target = config.maximum_points;
            const float ratio = static_cast<float>(raw_n - 1) / static_cast<float>(target - 1);
            out_frame.points.reserve(target);

            for (uint32_t i = 0; i < target; ++i) {
                const float sample_idx = static_cast<float>(i) * ratio;
                const size_t idx0 = static_cast<size_t>(sample_idx);
                const size_t idx1 = std::min(idx0 + 1, raw_n - 1);
                const size_t win_end = std::min(
                    static_cast<size_t>(std::ceil((static_cast<float>(i) + 0.5f) * ratio)),
                    raw_n - 1);
                const float frac = sample_idx - static_cast<float>(idx0);

                // Safety priority: preserve blanking if sampling spans a blanked transit
                if (scratch.raw_points[idx0].isBlanked() || scratch.raw_points[idx1].isBlanked()) {
                    LaserPoint pt = scratch.raw_points[(frac < 0.5f) ? idx0 : idx1];
                    pt.setBlanked(true);
                    pt.r = pt.g = pt.b = 0;
                    out_frame.points.push_back(pt);
                    continue;
                }

                // Corner / spark priority: snap to exact corner or spark vertex inside local window
                size_t pick_idx = (frac < 0.5f) ? idx0 : idx1;
                for (size_t k = idx0; k <= win_end; ++k) {
                    if (scratch.raw_points[k].isBlanked()) break;
                    if (scratch.raw_points[k].isCorner() || scratch.raw_points[k].isSpark()) {
                        pick_idx = k;
                        break;
                    }
                }
                out_frame.points.push_back(scratch.raw_points[pick_idx]);
            }
        } else {
            out_frame.points.assign(scratch.raw_points.begin(), scratch.raw_points.end());
        }

        // 6. Master Intensity Scaling
        if (config.intensity < 0.999f) {
            const float scale = std::clamp(config.intensity, 0.0f, 1.0f);
            for (auto& pt : out_frame.points) {
                if (!pt.isBlanked()) {
                    pt.r = static_cast<uint8_t>(static_cast<float>(pt.r) * scale);
                    pt.g = static_cast<uint8_t>(static_cast<float>(pt.g) * scale);
                    pt.b = static_cast<uint8_t>(static_cast<float>(pt.b) * scale);
                }
            }
        }
    }
};

} // namespace laserbridge
