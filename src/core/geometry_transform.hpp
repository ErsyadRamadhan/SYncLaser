#pragma once

#include "../common/laser_types.hpp"
#include <vector>
#include <cmath>
#include <algorithm>
#include <array>

namespace laserbridge {

// Applies 2D affine transforms (Flip X/Y, Aspect Ratio, Scale X/Y or Uniform, Rotation, Position X/Y),
// exact 4-corner perspective homography (3x3 projective matrix solved via Gaussian elimination),
// and per-zone ZoneCalibration lookup & intensity trim.
class GeometryTransformer {
public:
    struct PreparedTransform {
        bool is_identity = true;
        bool has_affine = false;
        bool has_homography = false;

        bool flip_x = false;
        bool flip_y = false;
        float sx = 1.0f;
        float sy = 1.0f;
        float cos_r = 1.0f;
        float sin_r = 0.0f;
        float pos_x = 0.0f;
        float pos_y = 0.0f;

        // 3x3 row-major projective matrix H (H[8] = 1.0)
        double H[9] = {
            1.0, 0.0, 0.0,
            0.0, 1.0, 0.0,
            0.0, 0.0, 1.0
        };

        // Fallback corners for bilinear warp if homography matrix is degenerate
        float corners[4][2] = {
            {-1.0f, -1.0f},
            { 1.0f, -1.0f},
            { 1.0f,  1.0f},
            {-1.0f,  1.0f}
        };
        bool use_bilinear_fallback = false;
    };

    // Solve exact 3x3 homography mapping unit square corners:
    //   (-1, -1) -> corner_pin[0] (TL)
    //   ( 1, -1) -> corner_pin[1] (TR)
    //   ( 1,  1) -> corner_pin[2] (BR)
    //   (-1,  1) -> corner_pin[3] (BL)
    // Uses double-precision 8x8 Gaussian elimination with partial pivoting.
    // Returns false if the target quad is singular/degenerate.
    static bool computeHomography(const float corner_pin[4][2], double out_H[9]) {
        constexpr double src[4][2] = {
            {-1.0, -1.0},
            { 1.0, -1.0},
            { 1.0,  1.0},
            {-1.0,  1.0}
        };

        // Augmented 8x9 linear system A * h = b where h = [h00, h01, h02, h10, h11, h12, h20, h21]^T, h22 = 1
        double A[8][9] = {};
        for (int i = 0; i < 4; ++i) {
            const double u = src[i][0];
            const double v = src[i][1];
            const double X = static_cast<double>(corner_pin[i][0]);
            const double Y = static_cast<double>(corner_pin[i][1]);

            const int r0 = i * 2;
            const int r1 = i * 2 + 1;

            // h00*u + h01*v + h02 - h20*u*X - h21*v*X = X
            A[r0][0] = u;
            A[r0][1] = v;
            A[r0][2] = 1.0;
            A[r0][3] = 0.0;
            A[r0][4] = 0.0;
            A[r0][5] = 0.0;
            A[r0][6] = -u * X;
            A[r0][7] = -v * X;
            A[r0][8] = X;

            // h10*u + h11*v + h12 - h20*u*Y - h21*v*Y = Y
            A[r1][0] = 0.0;
            A[r1][1] = 0.0;
            A[r1][2] = 0.0;
            A[r1][3] = u;
            A[r1][4] = v;
            A[r1][5] = 1.0;
            A[r1][6] = -u * Y;
            A[r1][7] = -v * Y;
            A[r1][8] = Y;
        }

        // Gaussian elimination with partial pivoting
        for (int col = 0; col < 8; ++col) {
            int pivot_row = col;
            double max_abs = std::fabs(A[col][col]);
            for (int r = col + 1; r < 8; ++r) {
                const double val = std::fabs(A[r][col]);
                if (val > max_abs) {
                    max_abs = val;
                    pivot_row = r;
                }
            }

            if (max_abs < 1e-10) {
                // Degenerate/collinear corner configuration
                out_H[0] = 1.0; out_H[1] = 0.0; out_H[2] = 0.0;
                out_H[3] = 0.0; out_H[4] = 1.0; out_H[5] = 0.0;
                out_H[6] = 0.0; out_H[7] = 0.0; out_H[8] = 1.0;
                return false;
            }

            if (pivot_row != col) {
                for (int k = col; k < 9; ++k) {
                    std::swap(A[col][k], A[pivot_row][k]);
                }
            }

            const double inv_pivot = 1.0 / A[col][col];
            for (int k = col; k < 9; ++k) {
                A[col][k] *= inv_pivot;
            }

            for (int r = 0; r < 8; ++r) {
                if (r == col) continue;
                const double factor = A[r][col];
                if (std::fabs(factor) < 1e-15) continue;
                for (int k = col; k < 9; ++k) {
                    A[r][k] -= factor * A[col][k];
                }
            }
        }

        for (int i = 0; i < 8; ++i) {
            if (!std::isfinite(A[i][8])) {
                out_H[0] = 1.0; out_H[1] = 0.0; out_H[2] = 0.0;
                out_H[3] = 0.0; out_H[4] = 1.0; out_H[5] = 0.0;
                out_H[6] = 0.0; out_H[7] = 0.0; out_H[8] = 1.0;
                return false;
            }
            out_H[i] = A[i][8];
        }
        out_H[8] = 1.0;
        return true;
    }

    // Precompute affine trig and homography matrix once per frame
    static PreparedTransform prepare(const GeometryTransform& t) {
        PreparedTransform p;
        p.is_identity = t.isIdentity();
        if (p.is_identity) {
            return p;
        }

        p.flip_x = t.flip_x;
        p.flip_y = t.flip_y;

        const float aspect = std::clamp(t.aspect_ratio, 0.25f, 4.0f);
        float base_sx = std::clamp(t.scale_x, 0.05f, 3.0f);
        float base_sy = t.uniform_scale ? base_sx : std::clamp(t.scale_y, 0.05f, 3.0f);

        // Preserve target aspect ratio inside [-1, 1] without clipping
        if (aspect > 1.0f + 1e-5f) {
            base_sy /= aspect;
        } else if (aspect < 1.0f - 1e-5f) {
            base_sx *= aspect;
        }

        p.sx = base_sx;
        p.sy = base_sy;

        const float rad = t.rotation_deg * (3.14159265358979323846f / 180.0f);
        p.cos_r = std::cos(rad);
        p.sin_r = std::sin(rad);
        p.pos_x = t.pos_x;
        p.pos_y = t.pos_y;

        p.has_affine = p.flip_x || p.flip_y ||
                       std::fabs(p.sx - 1.0f) > 1e-5f ||
                       std::fabs(p.sy - 1.0f) > 1e-5f ||
                       std::fabs(t.rotation_deg) > 1e-5f ||
                       std::fabs(p.pos_x) > 1e-5f ||
                       std::fabs(p.pos_y) > 1e-5f;

        if (!t.isCornerPinIdentity()) {
            p.has_homography = true;
            for (int i = 0; i < 4; ++i) {
                p.corners[i][0] = t.corner_pin[i][0];
                p.corners[i][1] = t.corner_pin[i][1];
            }
            if (!computeHomography(t.corner_pin, p.H)) {
                p.use_bilinear_fallback = true;
            }
        }
        return p;
    }

    // Transform a single normalized 2D point in-place
    static inline void transformPoint(float& x, float& y, const PreparedTransform& p) {
        if (p.is_identity) return;

        float tx = x;
        float ty = y;

        if (p.has_affine) {
            // 1. Flip X / Y
            if (p.flip_x) tx = -tx;
            if (p.flip_y) ty = -ty;

            // 2. Aspect + Scale
            tx *= p.sx;
            ty *= p.sy;

            // 3. Rotation
            const float rx = tx * p.cos_r - ty * p.sin_r;
            const float ry = tx * p.sin_r + ty * p.cos_r;

            // 4. Translation
            tx = rx + p.pos_x;
            ty = ry + p.pos_y;
        }

        if (p.has_homography) {
            if (!p.use_bilinear_fallback) {
                const double dx = static_cast<double>(tx);
                const double dy = static_cast<double>(ty);
                double w = p.H[6] * dx + p.H[7] * dy + p.H[8];
                if (std::fabs(w) < 1e-6) {
                    w = (w >= 0.0) ? 1e-6 : -1e-6;
                }
                tx = static_cast<float>((p.H[0] * dx + p.H[1] * dy + p.H[2]) / w);
                ty = static_cast<float>((p.H[3] * dx + p.H[4] * dy + p.H[5]) / w);
            } else {
                // Safe bilinear fallback for degenerate quads
                const float u = std::clamp(tx * 0.5f + 0.5f, 0.0f, 1.0f);
                const float v = std::clamp(ty * 0.5f + 0.5f, 0.0f, 1.0f);
                const float top_x = p.corners[0][0] * (1.0f - u) + p.corners[1][0] * u;
                const float top_y = p.corners[0][1] * (1.0f - u) + p.corners[1][1] * u;
                const float bot_x = p.corners[3][0] * (1.0f - u) + p.corners[2][0] * u;
                const float bot_y = p.corners[3][1] * (1.0f - u) + p.corners[2][1] * u;
                tx = top_x * (1.0f - v) + bot_x * v;
                ty = top_y * (1.0f - v) + bot_y * v;
            }
        }

        x = std::isfinite(tx) ? tx : 0.0f;
        y = std::isfinite(ty) ? ty : 0.0f;
    }

    static void applyTransform(LaserPath& path, const PreparedTransform& p) {
        if (p.is_identity) return;
        for (auto& pt : path.points) {
            transformPoint(pt.x, pt.y, p);
        }
    }

    static void applyTransform(std::vector<LaserPath>& paths, const GeometryTransform& t) {
        if (t.isIdentity() || paths.empty()) return;
        const PreparedTransform p = prepare(t);
        for (auto& path : paths) {
            applyTransform(path, p);
        }
    }

    static void applyTransform(LaserFrame& frame, const GeometryTransform& t) {
        if (t.isIdentity() || frame.points.empty()) return;
        const PreparedTransform p = prepare(t);
        for (auto& pt : frame.points) {
            transformPoint(pt.x, pt.y, p);
        }
    }

    // Lookup enabled ZoneCalibration for a specific zone (returns nullptr if none found)
    static const ZoneCalibration* findZoneCalibration(const LaserBridgeConfig& cfg, uint16_t zone_index) {
        for (const auto& zc : cfg.zone_calibrations) {
            if (zc.enabled && zc.zone_index == zone_index) {
                return &zc;
            }
        }
        return nullptr;
    }

    // Apply per-zone transform to paths (before galvo optimization for uniform scanner spacing)
    static void applyZoneTransform(std::vector<LaserPath>& paths,
                                   const LaserBridgeConfig& cfg,
                                   uint16_t zone_index) {
        const ZoneCalibration* zc = findZoneCalibration(cfg, zone_index);
        if (!zc || zc->transform.isIdentity()) return;
        applyTransform(paths, zc->transform);
    }

    // Apply per-zone intensity trim to a frame
    static void applyZoneIntensity(LaserFrame& frame,
                                   const LaserBridgeConfig& cfg,
                                   uint16_t zone_index) {
        const ZoneCalibration* zc = findZoneCalibration(cfg, zone_index);
        if (!zc) return;
        const float scale = std::clamp(zc->intensity_scale, 0.0f, 1.0f);
        if (scale >= 0.999f) return;
        for (auto& pt : frame.points) {
            if (!pt.isBlanked()) {
                pt.r = static_cast<uint8_t>(static_cast<float>(pt.r) * scale);
                pt.g = static_cast<uint8_t>(static_cast<float>(pt.g) * scale);
                pt.b = static_cast<uint8_t>(static_cast<float>(pt.b) * scale);
            }
        }
    }

    // Apply both per-zone geometric transform and intensity scale directly to a LaserFrame
    static void applyZoneCalibration(LaserFrame& frame, const LaserBridgeConfig& cfg) {
        const ZoneCalibration* zc = findZoneCalibration(cfg, frame.zone_index);
        if (!zc) return;
        if (!zc->transform.isIdentity()) {
            applyTransform(frame, zc->transform);
        }
        const float scale = std::clamp(zc->intensity_scale, 0.0f, 1.0f);
        if (scale < 0.999f) {
            for (auto& pt : frame.points) {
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
