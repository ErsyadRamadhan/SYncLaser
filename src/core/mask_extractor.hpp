#pragma once

#include "../common/laser_types.hpp"
#include <vector>
#include <array>
#include <cmath>
#include <algorithm>
#include <cstring>

namespace laserbridge {

class MaskExtractor {
public:
    struct ImageBuffer {
        const uint8_t* data = nullptr;
        int width = 0;
        int height = 0;
        int channels = 4; // 3=RGB, 4=RGBA
        int stride = 0;   // bytes per row
    };

    struct PixelRect {
        int x0 = 0;
        int y0 = 0;
        int x1 = 0;
        int y1 = 0;
        uint16_t target_zone = 0;
    };

    // Reusable scratch state to avoid per-frame heap allocations
    struct ScratchBuffers {
        std::vector<uint8_t> luma_plane;
        std::vector<PixelRect> active_rects;
    };

    // Apply brightness (-1..+1) and contrast (0..3) conditioning to a single channel
    static inline uint8_t conditionChannel(uint8_t c, float brightness, float contrast) {
        float v = static_cast<float>(c) * (1.0f / 255.0f);
        v = (v - 0.5f) * contrast + 0.5f + brightness;
        v = std::clamp(v, 0.0f, 1.0f);
        return static_cast<uint8_t>(v * 255.0f + 0.5f);
    }

    static inline void applyConditioning(uint8_t r, uint8_t g, uint8_t b,
                                         float brightness, float contrast,
                                         uint8_t& out_r, uint8_t& out_g, uint8_t& out_b) {
        if (std::fabs(brightness) < 1e-5f && std::fabs(contrast - 1.0f) < 1e-5f) {
            out_r = r;
            out_g = g;
            out_b = b;
            return;
        }
        out_r = conditionChannel(r, brightness, contrast);
        out_g = conditionChannel(g, brightness, contrast);
        out_b = conditionChannel(b, brightness, contrast);
    }

    static inline void rgbToHsv(uint8_t r, uint8_t g, uint8_t b,
                                float& out_h, float& out_s, float& out_v) {
        const float rf = static_cast<float>(r) * (1.0f / 255.0f);
        const float gf = static_cast<float>(g) * (1.0f / 255.0f);
        const float bf = static_cast<float>(b) * (1.0f / 255.0f);
        const float max_v = std::max({rf, gf, bf});
        const float min_v = std::min({rf, gf, bf});
        const float delta = max_v - min_v;

        out_v = max_v;
        out_s = (max_v > 1e-5f) ? (delta / max_v) : 0.0f;

        if (delta < 1e-5f) {
            out_h = 0.0f;
            return;
        }

        float hue = 0.0f;
        if (max_v == rf) {
            hue = 60.0f * std::fmod(((gf - bf) / delta), 6.0f);
        } else if (max_v == gf) {
            hue = 60.0f * (((bf - rf) / delta) + 2.0f);
        } else {
            hue = 60.0f * (((rf - gf) / delta) + 4.0f);
        }
        if (hue < 0.0f) hue += 360.0f;
        out_h = hue;
    }

    static float rgbToHue(uint8_t r, uint8_t g, uint8_t b) {
        float h = 0.0f, s = 0.0f, v = 0.0f;
        rgbToHsv(r, g, b, h, s, v);
        return h;
    }

    static float hueDistance(float h1, float h2) {
        float d = std::fabs(h1 - h2);
        return (d > 180.0f) ? (360.0f - d) : d;
    }

    // Lookup target zone override for a normalized coordinate [0..1] based on enabled regions.
    // Returns 0 if no enabled region specifies a custom target_zone.
    static uint16_t resolveRegionTargetZone(float norm_x, float norm_y, const LaserBridgeConfig& config) {
        for (const auto& reg : config.regions) {
            if (!reg.enabled) continue;
            if (norm_x >= reg.x && norm_x <= (reg.x + reg.w) &&
                norm_y >= reg.y && norm_y <= (reg.y + reg.h)) {
                if (reg.target_zone >= 1 && reg.target_zone <= 32) {
                    return reg.target_zone;
                }
            }
        }
        return 0;
    }

    // Backward-compatible static API (uses thread-local scratch to avoid heap churn)
    static void extractMask(const ImageBuffer& src,
                            const LaserBridgeConfig& config,
                            std::vector<uint8_t>& out_mask) {
        thread_local ScratchBuffers tl_scratch;
        extractMask(src, config, out_mask, tl_scratch);
    }

    // Zero-allocation overload with explicit reusable luma buffer
    static void extractMask(const ImageBuffer& src,
                            const LaserBridgeConfig& config,
                            std::vector<uint8_t>& out_mask,
                            std::vector<uint8_t>& scratch_luma) {
        ScratchBuffers tmp_wrap;
        tmp_wrap.luma_plane.swap(scratch_luma);
        extractMask(src, config, out_mask, tmp_wrap);
        tmp_wrap.luma_plane.swap(scratch_luma);
    }

    // Zero-allocation overload with full ScratchBuffers
    static void extractMask(const ImageBuffer& src,
                            const LaserBridgeConfig& config,
                            std::vector<uint8_t>& out_mask,
                            ScratchBuffers& scratch) {
        if (!src.data || src.width <= 0 || src.height <= 0) {
            out_mask.clear();
            return;
        }

        const int w = src.width;
        const int h = src.height;
        const int ch = src.channels;
        const int stride = (src.stride > 0) ? src.stride : (w * ch);
        const size_t total_px = static_cast<size_t>(w) * static_cast<size_t>(h);

        out_mask.resize(total_px);
        std::memset(out_mask.data(), 0, total_px);

        if (w < 3 || h < 3) {
            return;
        }

        // 1. Resolve active ROI rectangles from config.regions
        // If regions is empty: full interior [1, w-1) x [1, h-1).
        // If regions is non-empty: only pixels inside enabled regions are processed.
        scratch.active_rects.clear();
        bool use_roi = false;
        int ux0 = 1, uy0 = 1, ux1 = w - 1, uy1 = h - 1;

        if (!config.regions.empty()) {
            use_roi = true;
            ux0 = w; uy0 = h; ux1 = 0; uy1 = 0;
            for (const auto& reg : config.regions) {
                if (!reg.enabled) continue;
                int rx0 = std::clamp(static_cast<int>(std::floor(reg.x * static_cast<float>(w))), 1, w - 1);
                int ry0 = std::clamp(static_cast<int>(std::floor(reg.y * static_cast<float>(h))), 1, h - 1);
                int rx1 = std::clamp(static_cast<int>(std::ceil((reg.x + reg.w) * static_cast<float>(w))), 1, w - 1);
                int ry1 = std::clamp(static_cast<int>(std::ceil((reg.y + reg.h) * static_cast<float>(h))), 1, h - 1);
                if (rx1 > rx0 && ry1 > ry0) {
                    scratch.active_rects.push_back({rx0, ry0, rx1, ry1, reg.target_zone});
                    ux0 = std::min(ux0, rx0);
                    uy0 = std::min(uy0, ry0);
                    ux1 = std::max(ux1, rx1);
                    uy1 = std::max(uy1, ry1);
                }
            }
            // All defined regions disabled -> muted mask (all zeros)
            if (scratch.active_rects.empty()) {
                return;
            }
        }

        auto isInsideROI = [&](int x, int y) -> bool {
            if (!use_roi) return true;
            for (const auto& rc : scratch.active_rects) {
                if (x >= rc.x0 && x < rc.x1 && y >= rc.y0 && y < rc.y1) {
                    return true;
                }
            }
            return false;
        };

        // 2. Build 256-entry lookup table for O(1) brightness/contrast conditioning
        const float brightness = std::clamp(config.brightness, -1.0f, 1.0f);
        const float contrast = std::clamp(config.contrast, 0.0f, 3.0f);
        const bool need_conditioning = (std::fabs(brightness) > 1e-5f || std::fabs(contrast - 1.0f) > 1e-5f);
        std::array<uint8_t, 256> cond_lut{};
        if (need_conditioning) {
            for (int i = 0; i < 256; ++i) {
                cond_lut[i] = conditionChannel(static_cast<uint8_t>(i), brightness, contrast);
            }
        }

        const float thresh_255 = config.threshold * 255.0f;
        const bool invert = config.invert_mask;

        // 3. Edges mode (Sobel 3x3 on conditioned luminance plane)
        if (config.extract_from == ExtractionMode::Edges && !config.color_key && !config.key_white) {
            scratch.luma_plane.resize(total_px);

            const int ly0 = std::max(0, uy0 - 1);
            const int ly1 = std::min(h, uy1 + 1);
            const int lx0 = std::max(0, ux0 - 1);
            const int lx1 = std::min(w, ux1 + 1);

            for (int y = ly0; y < ly1; ++y) {
                const uint8_t* row = src.data + y * stride;
                uint8_t* lrow = scratch.luma_plane.data() + y * w;
                for (int x = lx0; x < lx1; ++x) {
                    const uint8_t* px = row + x * ch;
                    uint8_t r = need_conditioning ? cond_lut[px[0]] : px[0];
                    uint8_t g = need_conditioning ? cond_lut[px[1]] : px[1];
                    uint8_t b = need_conditioning ? cond_lut[px[2]] : px[2];
                    lrow[x] = static_cast<uint8_t>(0.299f * r + 0.587f * g + 0.114f * b);
                }
            }

            const float thresh_sq = thresh_255 * thresh_255;
            const uint8_t* lp = scratch.luma_plane.data();

            for (int y = uy0; y < uy1; ++y) {
                uint8_t* mask_row = out_mask.data() + y * w;
                const int ym1 = (y - 1) * w;
                const int y0  = y * w;
                const int yp1 = (y + 1) * w;

                for (int x = ux0; x < ux1; ++x) {
                    if (use_roi && !isInsideROI(x, y)) continue;

                    const int gx = -static_cast<int>(lp[ym1 + x - 1]) + static_cast<int>(lp[ym1 + x + 1])
                                   - 2 * static_cast<int>(lp[y0 + x - 1]) + 2 * static_cast<int>(lp[y0 + x + 1])
                                   - static_cast<int>(lp[yp1 + x - 1]) + static_cast<int>(lp[yp1 + x + 1]);

                    const int gy = -static_cast<int>(lp[ym1 + x - 1]) - 2 * static_cast<int>(lp[ym1 + x]) - static_cast<int>(lp[ym1 + x + 1])
                                   + static_cast<int>(lp[yp1 + x - 1]) + 2 * static_cast<int>(lp[yp1 + x]) + static_cast<int>(lp[yp1 + x + 1]);

                    const float mag_sq = static_cast<float>(gx * gx + gy * gy);
                    bool passes = (mag_sq >= thresh_sq);
                    if (invert) passes = !passes;
                    mask_row[x] = passes ? 255 : 0;
                }
            }
            return;
        }

        // 4. Luma, Alpha, Color Key, or Key White extraction
        float target_hue = 0.0f, target_sat = 0.0f, target_val = 0.0f;
        if (config.color_key) {
            rgbToHsv(config.key_color[0], config.key_color[1], config.key_color[2],
                     target_hue, target_sat, target_val);
        }

        // Saturation & value guards for chromatic Color Key so near-black / gray pixels
        // never false-match Hue 0 (red).
        constexpr float kMinKeySaturation = 0.15f;
        constexpr float kMinKeyValue = 0.12f;

        for (int y = uy0; y < uy1; ++y) {
            const uint8_t* row = src.data + y * stride;
            uint8_t* mask_row = out_mask.data() + y * w;

            for (int x = ux0; x < ux1; ++x) {
                if (use_roi && !isInsideROI(x, y)) continue;

                const uint8_t* px = row + x * ch;
                const uint8_t r = need_conditioning ? cond_lut[px[0]] : px[0];
                const uint8_t g = need_conditioning ? cond_lut[px[1]] : px[1];
                const uint8_t b = need_conditioning ? cond_lut[px[2]] : px[2];
                const uint8_t a = (ch >= 4) ? px[3] : 255;

                bool passes = false;

                if (config.color_key) {
                    float h_px = 0.0f, s_px = 0.0f, v_px = 0.0f;
                    rgbToHsv(r, g, b, h_px, s_px, v_px);

                    if (target_sat < 0.10f) {
                        // Target key color itself is achromatic (gray/white/black)
                        const float v_tol = std::clamp(config.key_tolerance_deg / 180.0f, 0.02f, 1.0f);
                        passes = (s_px <= 0.20f) && (std::fabs(v_px - target_val) <= v_tol);
                    } else {
                        // Chromatic color key with strict saturation & brightness guards
                        if (s_px >= kMinKeySaturation && v_px >= kMinKeyValue) {
                            const float d_hue = hueDistance(h_px, target_hue);
                            passes = (d_hue <= config.key_tolerance_deg);
                        }
                    }
                } else if (config.key_white) {
                    const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
                    const int max_c = std::max({r, g, b});
                    const int min_c = std::min({r, g, b});
                    passes = (luma >= thresh_255) && ((max_c - min_c) <= 35);
                } else if (config.extract_from == ExtractionMode::Alpha) {
                    passes = (static_cast<float>(a) >= thresh_255);
                } else {
                    // Luma
                    const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
                    passes = (luma >= thresh_255);
                }

                if (invert) passes = !passes;
                mask_row[x] = passes ? 255 : 0;
            }
        }
    }
};

} // namespace laserbridge
