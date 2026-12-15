#pragma once

#include "../common/laser_types.hpp"
#include "mask_extractor.hpp"
#include <vector>
#include <utility>
#include <cmath>
#include <algorithm>
#include <cstring>

namespace laserbridge {

class Vectorizer {
public:
    struct ShapeMetric {
        LaserPath path;
        float perimeter = 0.0f;
    };

    // Reusable scratch buffers to eliminate per-frame heap allocations
    struct ScratchBuffers {
        std::vector<uint8_t> visited_bg; // 8-bit bitmask of traced background neighbor directions per pixel
        std::vector<LaserPath> raw_contours;
        std::vector<std::pair<size_t, size_t>> rdp_stack;
        std::vector<uint8_t> rdp_keep;
        std::vector<LaserPoint> simplified_pts;
        std::vector<ShapeMetric> valid_shapes;
    };

    // Squared perpendicular distance from point P to line segment AB (avoids sqrt in inner loop)
    static inline float perpendicularDistanceSq(const LaserPoint& p, const LaserPoint& a, const LaserPoint& b) {
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float mag_sq = dx * dx + dy * dy;
        if (mag_sq < 1e-12f) {
            const float px = p.x - a.x;
            const float py = p.y - a.y;
            return px * px + py * py;
        }
        const float cross = dy * p.x - dx * p.y + b.x * a.y - b.y * a.x;
        return (cross * cross) / mag_sq;
    }

    // Perpendicular distance from point P to line segment AB
    static float perpendicularDistance(const LaserPoint& p, const LaserPoint& a, const LaserPoint& b) {
        return std::sqrt(perpendicularDistanceSq(p, a, b));
    }

    // Iterative stack-based Ramer-Douglas-Peucker polygon simplification using reusable buffers
    static void rdpSimplify(const std::vector<LaserPoint>& points,
                            float epsilon,
                            std::vector<LaserPoint>& out_points,
                            std::vector<std::pair<size_t, size_t>>& stack_scratch,
                            std::vector<uint8_t>& keep_scratch,
                            bool closed = false) {
        out_points.clear();
        const size_t n = points.size();
        if (n < 3) {
            out_points = points;
            return;
        }

        const float eps_sq = epsilon * epsilon;
        keep_scratch.assign(n, 0);
        stack_scratch.clear();

        if (closed) {
            // For closed loops, split at the vertex farthest from points[0]
            // so both halves simplify symmetrically without collapsing near the seam.
            size_t far_idx = 0;
            float max_d2 = -1.0f;
            for (size_t i = 1; i < n; ++i) {
                const float dx = points[i].x - points[0].x;
                const float dy = points[i].y - points[0].y;
                const float d2 = dx * dx + dy * dy;
                if (d2 > max_d2) {
                    max_d2 = d2;
                    far_idx = i;
                }
            }

            keep_scratch[0] = 1;
            if (far_idx > 0 && far_idx < n) {
                keep_scratch[far_idx] = 1;
                if (far_idx > 1) {
                    stack_scratch.emplace_back(0, far_idx);
                }
                if (far_idx + 1 < n) {
                    stack_scratch.emplace_back(far_idx, n); // Index n represents wrap back to 0
                }
            }
        } else {
            keep_scratch[0] = 1;
            keep_scratch[n - 1] = 1;
            stack_scratch.emplace_back(0, n - 1);
        }

        while (!stack_scratch.empty()) {
            const auto [start_i, end_i] = stack_scratch.back();
            stack_scratch.pop_back();

            if (end_i <= start_i + 1) continue;

            const LaserPoint& a = points[start_i];
            const LaserPoint& b = points[(end_i < n) ? end_i : 0];

            float max_dist_sq = -1.0f;
            size_t best_idx = start_i;

            for (size_t i = start_i + 1; i < end_i; ++i) {
                const float d2 = perpendicularDistanceSq(points[i], a, b);
                if (d2 > max_dist_sq) {
                    max_dist_sq = d2;
                    best_idx = i;
                }
            }

            if (max_dist_sq > eps_sq && best_idx > start_i && best_idx < end_i) {
                keep_scratch[best_idx] = 1;
                if (end_i > best_idx + 1) {
                    stack_scratch.emplace_back(best_idx, end_i);
                }
                if (best_idx > start_i + 1) {
                    stack_scratch.emplace_back(start_i, best_idx);
                }
            }
        }

        out_points.reserve(n / 2 + 4);
        for (size_t i = 0; i < n; ++i) {
            if (keep_scratch[i]) {
                out_points.push_back(points[i]);
            }
        }
    }

    // Backward-compatible static RDP overload
    static void rdpSimplify(const std::vector<LaserPoint>& points,
                            float epsilon,
                            std::vector<LaserPoint>& out_points) {
        thread_local std::vector<std::pair<size_t, size_t>> tl_stack;
        thread_local std::vector<uint8_t> tl_keep;
        rdpSimplify(points, epsilon, out_points, tl_stack, tl_keep, false);
    }

    // Backward-compatible static contour extraction (uses thread-local scratch)
    static void extractContours(const std::vector<uint8_t>& mask, int width, int height,
                                const MaskExtractor::ImageBuffer* src_img,
                                const LaserBridgeConfig& config,
                                std::vector<LaserPath>& out_paths) {
        thread_local ScratchBuffers tl_scratch;
        extractContours(mask, width, height, src_img, config, out_paths, tl_scratch);
    }

    // Enhanced Moore-Neighbor boundary tracer supporting outer boundaries, inner holes,
    // concave re-entries, safe high step cap, reusable scratch buffers, and accurate RGB sampling.
    static void extractContours(const std::vector<uint8_t>& mask, int width, int height,
                                const MaskExtractor::ImageBuffer* src_img,
                                const LaserBridgeConfig& config,
                                std::vector<LaserPath>& out_paths,
                                ScratchBuffers& scratch) {
        out_paths.clear();
        if (mask.empty() || width < 3 || height < 3) return;
        if (static_cast<int>(mask.size()) < width * height) return;

        // 8-connected clockwise neighbor offsets:
        // 0: N, 1: NE, 2: E, 3: SE, 4: S, 5: SW, 6: W, 7: NW
        constexpr int dx[8] = { 0,  1,  1,  1,  0, -1, -1, -1};
        constexpr int dy[8] = {-1, -1,  0,  1,  1,  1,  0, -1};

        const size_t total_px = static_cast<size_t>(width) * static_cast<size_t>(height);
        scratch.visited_bg.resize(total_px);
        std::memset(scratch.visited_bg.data(), 0, total_px);
        scratch.raw_contours.clear();

        const uint8_t* mask_ptr = mask.data();
        auto isForeground = [&](int x, int y) -> bool {
            if (x < 0 || x >= width || y < 0 || y >= height) return false;
            return mask_ptr[y * width + x] > 0;
        };

        const float inv_w = 2.0f / static_cast<float>(width);
        const float inv_h = 2.0f / static_cast<float>(height);

        const int src_stride = (src_img && src_img->data)
            ? ((src_img->stride > 0) ? src_img->stride : (src_img->width * src_img->channels))
            : 0;
        const bool same_dims = (src_img && src_img->data && src_img->width == width && src_img->height == height);
        const float brightness = std::clamp(config.brightness, -1.0f, 1.0f);
        const float contrast = std::clamp(config.contrast, 0.0f, 3.0f);

        auto makeLaserPoint = [&](int cx, int cy) -> LaserPoint {
            LaserPoint pt;
            pt.x = (static_cast<float>(cx) + 0.5f) * inv_w - 1.0f;
            pt.y = (static_cast<float>(cy) + 0.5f) * inv_h - 1.0f;
            pt.flags = 0;

            if (config.color_mode == ColorMode::FixedWhite) {
                pt.r = 255; pt.g = 255; pt.b = 255;
            } else if (config.color_mode == ColorMode::FixedColor) {
                pt.r = config.fixed_color[0];
                pt.g = config.fixed_color[1];
                pt.b = config.fixed_color[2];
            } else if (src_img && src_img->data && src_img->width > 0 && src_img->height > 0) {
                int ix = same_dims ? cx : static_cast<int>((static_cast<float>(cx) * src_img->width) / static_cast<float>(width));
                int iy = same_dims ? cy : static_cast<int>((static_cast<float>(cy) * src_img->height) / static_cast<float>(height));
                ix = std::clamp(ix, 0, src_img->width - 1);
                iy = std::clamp(iy, 0, src_img->height - 1);
                const uint8_t* pcol = src_img->data + iy * src_stride + ix * src_img->channels;
                MaskExtractor::applyConditioning(pcol[0], pcol[1], pcol[2],
                                                 brightness, contrast,
                                                 pt.r, pt.g, pt.b);
            } else {
                pt.r = 255; pt.g = 255; pt.b = 255;
            }
            return pt;
        };

        // Safe high step cap so complex 320x180+ contours never truncate prematurely
        const int max_steps = std::clamp(width * height * 2, 4096, 262144);

        auto traceBoundary = [&](int start_x, int start_y, int init_b_dir) {
            int cx = start_x;
            int cy = start_y;
            int b_dir = init_b_dir;
            int first_ndir = -1;

            LaserPath path;
            path.closed = false;
            path.points.reserve(128);

            for (int step = 0; step < max_steps; ++step) {
                const int cur_idx = cy * width + cx;

                // Sweep clockwise starting at known background neighbor b_dir
                int found_ndir = -1;
                for (int i = 0; i < 8; ++i) {
                    const int dir = (b_dir + i) & 7;
                    const int nx = cx + dx[dir];
                    const int ny = cy + dy[dir];

                    if (isForeground(nx, ny)) {
                        found_ndir = dir;
                        break;
                    } else {
                        // Record this background-adjacent direction as traced
                        scratch.visited_bg[cur_idx] |= static_cast<uint8_t>(1u << dir);
                    }
                }

                if (found_ndir < 0) {
                    // Isolated 1-pixel foreground dot
                    break;
                }

                if (step == 0) {
                    first_ndir = found_ndir;
                } else if (cx == start_x && cy == start_y && found_ndir == first_ndir) {
                    // Jacob's stopping criterion: returned to start pixel along exact initial move
                    path.closed = true;
                    break;
                }

                // Append current boundary pixel (avoiding immediate consecutive duplicates)
                if (path.points.empty() ||
                    std::fabs(path.points.back().x - ((static_cast<float>(cx) + 0.5f) * inv_w - 1.0f)) > 1e-6f ||
                    std::fabs(path.points.back().y - ((static_cast<float>(cy) + 0.5f) * inv_h - 1.0f)) > 1e-6f) {
                    path.addPoint(makeLaserPoint(cx, cy));
                }

                // Advance to next foreground pixel and compute guaranteed background backtrack dir
                cx += dx[found_ndir];
                cy += dy[found_ndir];
                // Cardinal move (even): last bg checked from prev was (found_ndir + 7) -> from new px it is (found_ndir + 6)
                // Diagonal move (odd):  last bg checked from prev was (found_ndir + 7) -> from new px it is (found_ndir + 5)
                b_dir = ((found_ndir & 1) == 0) ? ((found_ndir + 6) & 7) : ((found_ndir + 5) & 7);
            }

            if (path.size() >= 4) {
                scratch.raw_contours.push_back(std::move(path));
            }
        };

        // Raster scan for BOTH outer boundaries (0->1 on West) and inner hole boundaries (1->0 on East)
        for (int y = 0; y < height; ++y) {
            const int row_off = y * width;
            for (int x = 0; x < width; ++x) {
                if (mask_ptr[row_off + x] == 0) continue;

                // A. Outer boundary start: West neighbor is background & West edge not yet traced
                const bool west_is_bg = (x == 0 || mask_ptr[row_off + x - 1] == 0);
                if (west_is_bg && !(scratch.visited_bg[row_off + x] & (1u << 6))) {
                    traceBoundary(x, y, 6);
                }

                // B. Inner hole boundary start: East neighbor is background & East edge not yet traced
                const bool east_is_bg = (x + 1 < width && mask_ptr[row_off + x + 1] == 0);
                if (east_is_bg && !(scratch.visited_bg[row_off + x] & (1u << 2))) {
                    traceBoundary(x, y, 2);
                }
            }
        }

        // Simplify contours with iterative RDP and filter by minimum perimeter
        scratch.valid_shapes.clear();
        scratch.valid_shapes.reserve(scratch.raw_contours.size());

        for (auto& raw_path : scratch.raw_contours) {
            rdpSimplify(raw_path.points, config.smoothing, scratch.simplified_pts,
                        scratch.rdp_stack, scratch.rdp_keep, raw_path.closed);

            if (scratch.simplified_pts.size() < 3) continue;

            float perim = 0.0f;
            for (size_t i = 0; i + 1 < scratch.simplified_pts.size(); ++i) {
                perim += scratch.simplified_pts[i].distanceTo(scratch.simplified_pts[i + 1]);
            }
            if (raw_path.closed) {
                perim += scratch.simplified_pts.back().distanceTo(scratch.simplified_pts.front());
            }

            if (perim >= config.min_shape_size) {
                LaserPath lp;
                lp.points = scratch.simplified_pts;
                lp.closed = raw_path.closed;
                scratch.valid_shapes.push_back({std::move(lp), perim});
            }
        }

        // Prioritize largest contours up to max_shapes
        std::sort(scratch.valid_shapes.begin(), scratch.valid_shapes.end(),
                  [](const ShapeMetric& a, const ShapeMetric& b) {
                      return a.perimeter > b.perimeter;
                  });

        const size_t count = std::min(scratch.valid_shapes.size(), static_cast<size_t>(config.max_shapes));
        out_paths.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            out_paths.push_back(std::move(scratch.valid_shapes[i].path));
        }
    }
};

} // namespace laserbridge
