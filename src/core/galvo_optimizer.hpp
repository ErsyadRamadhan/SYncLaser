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

    // Zero-allocation overload with explicit reusable scratch buffers.
    // Guarantees blanking-safe galvo optimization:
    //  - Minimum 2 blanked departure/arrival dwell points whenever blank_dwell > 0
    //  - Distance-scaled blanked transit points between contours AND on frame wrap-around
    //  - Budget-aware spacing & per-contour vertex thinning so maximum_points preserves blanking
    //  - Final blanking-safe fallback guard that NEVER bridges two lit points across a blanked gap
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

        const float base_spacing = std::max(0.005f, config.point_spacing);
        // Blanking transit step length scales cleanly with configured spacing (galvos move faster blanked)
        const float blank_step_dist = std::max(0.08f, base_spacing * 3.5f);

        // Enforce >= 2 blanked departure/arrival points whenever blank_dwell > 0
        // so BEYOND/ILDA DACs never color-ramp across the start or end of a jump.
        const uint16_t effective_blank_dwell = (config.blank_dwell > 0)
            ? std::max<uint16_t>(config.blank_dwell, static_cast<uint16_t>(2))
            : static_cast<uint16_t>(0);

        auto calcTransitSteps = [&](float jump_dist) -> int {
            if (jump_dist < 1e-4f) return 1;
            return std::clamp(static_cast<int>(std::ceil(jump_dist / blank_step_dist)), 1, 24);
        };

        auto getOrderedVertex = [&](const OrderedPathRef& ref, size_t idx) -> const LaserPoint& {
            const LaserPath& path = paths[ref.path_index];
            const size_t n = path.points.size();
            if (path.closed) {
                return path.points[(ref.start_vertex + idx) % n];
            }
            return ref.reversed ? path.points[n - 1 - idx] : path.points[idx];
        };

        const size_t total_ordered = scratch.order.size();

        // 2. Budget-Aware Pre-Pass: estimate exact blanking overhead, corner dwells, and lit length
        //    so we adapt spacing BEFORE generating points rather than striding over blanking jumps.
        size_t est_blank_pts = 0;
        size_t est_corner_count = 0;
        size_t est_single_pts = 0;
        size_t est_endpoint_pts = 0;
        size_t est_lit_base_pts = 0;
        float total_lit_length = 0.0f;

        bool have_first_frame_pt = false;
        LaserPoint first_frame_pt{};
        bool have_prev_end = false;
        LaserPoint prev_end_pt{};

        for (size_t o_idx = 0; o_idx < total_ordered; ++o_idx) {
            const OrderedPathRef& ref = scratch.order[o_idx];
            const LaserPath& path = paths[ref.path_index];
            const size_t n = path.points.size();
            if (n == 0) continue;

            const LaserPoint& first_pt = getOrderedVertex(ref, 0);
            if (!have_first_frame_pt) {
                first_frame_pt = first_pt;
                have_first_frame_pt = true;
                est_blank_pts += effective_blank_dwell; // Initial lead-in dwell
            } else {
                const float jump_dist = prev_end_pt.distanceTo(first_pt);
                est_blank_pts += static_cast<size_t>(effective_blank_dwell) * 2u +
                                 static_cast<size_t>(calcTransitSteps(jump_dist));
            }

            if (n == 1) {
                est_single_pts += first_pt.isSpark() ? 2u : 1u;
                prev_end_pt = first_pt;
                have_prev_end = true;
            } else {
                const size_t segments = path.closed ? n : (n - 1);
                for (size_t i = 0; i < segments; ++i) {
                    const LaserPoint& p_curr = getOrderedVertex(ref, i);
                    const LaserPoint& p_next = path.closed ? getOrderedVertex(ref, (i + 1) % n)
                                                           : getOrderedVertex(ref, i + 1);
                    if (i > 0 || path.closed) {
                        const LaserPoint& p_prev = (i > 0) ? getOrderedVertex(ref, i - 1)
                                                           : getOrderedVertex(ref, n - 1);
                        if (computeAngleDeg(p_prev, p_curr, p_next) >= config.corner_angle_deg) {
                            est_corner_count++;
                        }
                    }
                    const float dist = p_curr.distanceTo(p_next);
                    if (dist < 1e-6f) {
                        est_lit_base_pts += 1u;
                    } else {
                        total_lit_length += dist;
                        est_lit_base_pts += static_cast<size_t>(
                            std::max(1, static_cast<int>(std::ceil(dist / base_spacing))));
                    }
                }
                est_endpoint_pts += 1u;
                prev_end_pt = path.closed ? first_pt : getOrderedVertex(ref, n - 1);
                have_prev_end = true;
            }
        }

        if (!have_first_frame_pt || !have_prev_end) return;

        // Account for final lead-out dwell + frame-wrap return blanking transit back to first_frame_pt
        est_blank_pts += effective_blank_dwell;
        const float wrap_dist_est = prev_end_pt.distanceTo(first_frame_pt);
        if (wrap_dist_est >= 1e-4f) {
            est_blank_pts += static_cast<size_t>(calcTransitSteps(wrap_dist_est));
        }

        float effective_spacing = base_spacing;
        uint16_t effective_corner_dwell = config.corner_dwell;
        bool thin_dense_vertices = false;

        if (config.maximum_points >= 50) {
            const size_t max_pts = static_cast<size_t>(config.maximum_points);
            const size_t total_base_est = est_blank_pts +
                                          est_corner_count * static_cast<size_t>(config.corner_dwell) +
                                          est_single_pts + est_endpoint_pts + est_lit_base_pts;

            if (total_base_est > max_pts) {
                const size_t fixed_non_corner = est_blank_pts + est_single_pts + est_endpoint_pts;
                if (max_pts > fixed_non_corner + 8u) {
                    size_t avail = max_pts - fixed_non_corner;

                    // Keep corners crisp while ensuring they don't starve lit segments under tight budgets
                    if (est_corner_count > 0 && effective_corner_dwell > 0) {
                        const size_t max_corner_budget = avail / 3u;
                        if (est_corner_count * static_cast<size_t>(effective_corner_dwell) > max_corner_budget) {
                            effective_corner_dwell = static_cast<uint16_t>(
                                std::min<size_t>(effective_corner_dwell, max_corner_budget / est_corner_count));
                        }
                    }

                    const size_t corner_budget_used = est_corner_count * static_cast<size_t>(effective_corner_dwell);
                    const size_t lit_budget = (avail > corner_budget_used + 4u) ? (avail - corner_budget_used) : 4u;

                    if (total_lit_length > 1e-4f) {
                        effective_spacing = std::max(
                            base_spacing,
                            (total_lit_length / static_cast<float>(lit_budget)) * 1.08f);
                    }
                    thin_dense_vertices = true;
                } else {
                    // Extremely tight budget relative to contour count: thin maximally
                    effective_corner_dwell = 0;
                    effective_spacing = std::max(base_spacing, total_lit_length * 0.25f);
                    thin_dense_vertices = true;
                }
            }
        }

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

        // 3. Emit Ordered Contours with Distance-Scaled Blanking Jumps & Budget-Aware Interpolation
        for (size_t o_idx = 0; o_idx < total_ordered; ++o_idx) {
            const OrderedPathRef& ref = scratch.order[o_idx];
            const LaserPath& path = paths[ref.path_index];
            const size_t n = path.points.size();
            if (n == 0) continue;

            const LaserPoint& first_pt = getOrderedVertex(ref, 0);

            // 3A. Distance-scaled blanking transit jump between contours
            if (!scratch.raw_points.empty()) {
                const LaserPoint jump_start = scratch.raw_points.back();

                // Dwell blanked at exact departure point (>= 2 points when blank_dwell > 0)
                for (uint16_t b = 0; b < effective_blank_dwell; ++b) {
                    pushBlankedPoint(jump_start.x, jump_start.y);
                }

                // Distance-scaled blanked transit points to prevent galvo overshoot on long jumps
                const float jump_dist = jump_start.distanceTo(first_pt);
                const int transit_steps = calcTransitSteps(jump_dist);

                for (int s = 1; s <= transit_steps; ++s) {
                    const float t = static_cast<float>(s) / static_cast<float>(transit_steps + 1);
                    pushBlankedPoint(jump_start.x + t * (first_pt.x - jump_start.x),
                                     jump_start.y + t * (first_pt.y - jump_start.y));
                }

                // Dwell blanked at exact landing point so mirrors settle before firing
                for (uint16_t b = 0; b < effective_blank_dwell; ++b) {
                    pushBlankedPoint(first_pt.x, first_pt.y);
                }
            } else {
                // Initial lead-in blanked dwell at exact start point of frame
                for (uint16_t b = 0; b < effective_blank_dwell; ++b) {
                    pushBlankedPoint(first_pt.x, first_pt.y);
                }
            }

            // 3B. Emit single-point paths (e.g., discrete POINT_SPARK embers or pinpoint pulses)
            if (n == 1) {
                LaserPoint pt = first_pt;
                pt.setBlanked(false);
                scratch.raw_points.push_back(pt);
                if (pt.isSpark()) {
                    // Brief extra visibility pulse on discrete spark dot without linking to next spark
                    scratch.raw_points.push_back(pt);
                }
            } else {
                // 3C. Interpolate along segments and insert sharp corner dwells
                const size_t segments = path.closed ? n : (n - 1);
                const float min_thin_step = effective_spacing * 0.85f;
                LaserPoint anchor_pt = first_pt;
                bool has_emitted_in_path = false;

                auto emitInterpolatedSegment = [&](const LaserPoint& from_pt,
                                                   const LaserPoint& to_pt,
                                                   bool start_is_corner) {
                    const float dist = from_pt.distanceTo(to_pt);
                    if (dist < 1e-6f) {
                        LaserPoint dup = from_pt;
                        dup.setBlanked(false);
                        if (start_is_corner) dup.setCorner(true);
                        scratch.raw_points.push_back(dup);
                        return;
                    }

                    const int steps = std::max(1, static_cast<int>(std::ceil(dist / effective_spacing)));
                    const uint8_t seg_flags = (from_pt.isSpark() && to_pt.isSpark()) ? POINT_SPARK : 0;

                    for (int s = 0; s < steps; ++s) {
                        const float t = static_cast<float>(s) / static_cast<float>(steps);
                        LaserPoint interp{};
                        interp.x = from_pt.x + t * (to_pt.x - from_pt.x);
                        interp.y = from_pt.y + t * (to_pt.y - from_pt.y);
                        interp.r = static_cast<uint8_t>(from_pt.r + t * (static_cast<float>(to_pt.r) - static_cast<float>(from_pt.r)));
                        interp.g = static_cast<uint8_t>(from_pt.g + t * (static_cast<float>(to_pt.g) - static_cast<float>(from_pt.g)));
                        interp.b = static_cast<uint8_t>(from_pt.b + t * (static_cast<float>(to_pt.b) - static_cast<float>(from_pt.b)));
                        if (s == 0) {
                            interp.flags = from_pt.flags & static_cast<uint8_t>(~POINT_BLANKED);
                            if (start_is_corner) interp.setCorner(true);
                        } else {
                            interp.flags = seg_flags;
                        }
                        scratch.raw_points.push_back(interp);
                    }
                };

                for (size_t i = 0; i < segments; ++i) {
                    const LaserPoint& p_curr = getOrderedVertex(ref, i);
                    const LaserPoint& p_next = path.closed ? getOrderedVertex(ref, (i + 1) % n)
                                                           : getOrderedVertex(ref, i + 1);

                    // Corner detection & dwell insertion
                    bool is_sharp_corner = false;
                    if (i > 0 || path.closed) {
                        const LaserPoint& p_prev = (i > 0) ? getOrderedVertex(ref, i - 1)
                                                           : getOrderedVertex(ref, n - 1);
                        const float turn_angle = computeAngleDeg(p_prev, p_curr, p_next);

                        if (turn_angle >= config.corner_angle_deg) {
                            is_sharp_corner = true;
                        }
                    }

                    if (thin_dense_vertices) {
                        // Under tight point budgets, thin dense intermediate non-corner vertices
                        // while preserving start vertex, sharp corners, and exact endpoints.
                        const bool is_first = (i == 0);
                        const bool is_last_seg = (i == segments - 1);
                        if (!is_first && !is_sharp_corner && !is_last_seg &&
                            !p_curr.isDwell() && !p_curr.isSpark()) {
                            if (anchor_pt.distanceTo(p_curr) < min_thin_step) {
                                continue;
                            }
                        }

                        if (has_emitted_in_path) {
                            emitInterpolatedSegment(anchor_pt, p_curr, false);
                        }

                        if (is_sharp_corner && effective_corner_dwell > 0) {
                            LaserPoint corner_pt = p_curr;
                            corner_pt.setBlanked(false);
                            corner_pt.setCorner(true);
                            corner_pt.setDwell(true);
                            for (uint16_t d = 0; d < effective_corner_dwell; ++d) {
                                scratch.raw_points.push_back(corner_pt);
                            }
                        }

                        anchor_pt = p_curr;
                        has_emitted_in_path = true;

                        if (is_last_seg) {
                            emitInterpolatedSegment(anchor_pt, p_next, is_sharp_corner);
                        }
                    } else {
                        if (is_sharp_corner && effective_corner_dwell > 0) {
                            LaserPoint corner_pt = p_curr;
                            corner_pt.setBlanked(false);
                            corner_pt.setCorner(true);
                            corner_pt.setDwell(true);
                            for (uint16_t d = 0; d < effective_corner_dwell; ++d) {
                                scratch.raw_points.push_back(corner_pt);
                            }
                        }
                        emitInterpolatedSegment(p_curr, p_next, is_sharp_corner);
                    }
                }

                // Closing or terminal endpoint
                if (path.closed) {
                    LaserPoint close_pt = first_pt;
                    close_pt.setBlanked(false);
                    scratch.raw_points.push_back(close_pt);
                } else {
                    LaserPoint end_pt = getOrderedVertex(ref, n - 1);
                    end_pt.setBlanked(false);
                    scratch.raw_points.push_back(end_pt);
                }
            }
        }

        // 4. Final Lead-Out Blanked Dwell + Distance-Scaled Frame-Wrap Return Transit
        //    Laser projectors & BEYOND loop continuously from points.back() -> points.front().
        //    Stepping blanked back toward first_frame_pt eliminates sweeping cursive return tails!
        if (!scratch.raw_points.empty()) {
            const LaserPoint lead_out = scratch.raw_points.back();
            for (uint16_t b = 0; b < effective_blank_dwell; ++b) {
                pushBlankedPoint(lead_out.x, lead_out.y);
            }

            const float wrap_dist = lead_out.distanceTo(first_frame_pt);
            if (wrap_dist >= 1e-4f) {
                const int wrap_steps = calcTransitSteps(wrap_dist);
                for (int s = 1; s <= wrap_steps; ++s) {
                    const float t = static_cast<float>(s) / static_cast<float>(wrap_steps + 1);
                    pushBlankedPoint(lead_out.x + t * (first_frame_pt.x - lead_out.x),
                                     lead_out.y + t * (first_frame_pt.y - lead_out.y));
                }
            }
        }

        // 5. Blanking-Safe Final Point Budget Safety Guard
        //    Only triggers on extreme inputs where blanking/contour overhead alone exceeds maximum_points.
        //    Guarantees: NEVER emits two consecutive LIT points if ANY skipped raw point between them was blanked!
        const size_t raw_n = scratch.raw_points.size();
        if (raw_n > config.maximum_points && config.maximum_points >= 50) {
            const uint32_t target = config.maximum_points;
            const float ratio = static_cast<float>(raw_n - 1) / static_cast<float>(target - 1);
            out_frame.points.reserve(target);

            size_t prev_raw_idx = 0;

            for (uint32_t i = 0; i < target; ++i) {
                const float sample_idx = static_cast<float>(i) * ratio;
                const size_t cur_raw_idx = (i == target - 1)
                    ? (raw_n - 1)
                    : std::min<size_t>(static_cast<size_t>(std::round(sample_idx)), raw_n - 1);
                const size_t win_end = std::min<size_t>(
                    static_cast<size_t>(std::ceil((static_cast<float>(i) + 0.5f) * ratio)),
                    raw_n - 1);

                // Scan the ENTIRE skipped span (prev_raw_idx .. cur_raw_idx] for any blanked point
                bool any_blank_in_span = false;
                size_t last_blank_idx = cur_raw_idx;
                if (i > 0 && cur_raw_idx > prev_raw_idx) {
                    for (size_t k = prev_raw_idx + 1; k <= cur_raw_idx; ++k) {
                        if (scratch.raw_points[k].isBlanked()) {
                            any_blank_in_span = true;
                            last_blank_idx = k;
                        }
                    }
                }

                const bool cur_is_blank = scratch.raw_points[cur_raw_idx].isBlanked();
                const bool prev_emitted_lit = (!out_frame.points.empty() && !out_frame.points.back().isBlanked());

                if (cur_is_blank) {
                    LaserPoint bp = scratch.raw_points[cur_raw_idx];
                    bp.setBlanked(true);
                    bp.r = bp.g = bp.b = 0;
                    out_frame.points.push_back(bp);
                } else if (prev_emitted_lit && any_blank_in_span) {
                    // Critical blanking-preservation invariant: force a blanked point so two
                    // disconnected contours can NEVER be connected by a lit cursive jump!
                    LaserPoint bp = scratch.raw_points[last_blank_idx];
                    bp.setBlanked(true);
                    bp.r = bp.g = bp.b = 0;
                    out_frame.points.push_back(bp);
                } else {
                    // Safe to emit lit point: snap to corner/spark inside local window without crossing blanking
                    size_t pick_idx = cur_raw_idx;
                    for (size_t k = cur_raw_idx; k <= win_end; ++k) {
                        if (scratch.raw_points[k].isBlanked()) break;
                        if (scratch.raw_points[k].isCorner() || scratch.raw_points[k].isSpark()) {
                            pick_idx = k;
                            break;
                        }
                    }
                    out_frame.points.push_back(scratch.raw_points[pick_idx]);
                }

                prev_raw_idx = cur_raw_idx;
            }

            // Guarantee frame-wrap safety if raw frame ended blanked
            if (scratch.raw_points.back().isBlanked() && !out_frame.points.empty() &&
                !out_frame.points.back().isBlanked()) {
                out_frame.points.back().setBlanked(true);
                out_frame.points.back().r = 0;
                out_frame.points.back().g = 0;
                out_frame.points.back().b = 0;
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
