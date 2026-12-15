#pragma once

#include "../common/laser_types.hpp"
#include <vector>
#include <cmath>
#include <cstdint>
#include <algorithm>

namespace laserbridge::studio {

enum class TestPatternType : int {
    GeometricLogo = 0,
    Rings = 1,
    Star = 2,
    MovingBars = 3,
    CalibrationGrid = 4,
    Off = 5
};

inline const char* testPatternName(TestPatternType t) {
    switch (t) {
        case TestPatternType::GeometricLogo:   return "Geo Logo";
        case TestPatternType::Rings:           return "Rings";
        case TestPatternType::Star:            return "Star";
        case TestPatternType::MovingBars:      return "Bars";
        case TestPatternType::CalibrationGrid: return "Calib Grid";
        case TestPatternType::Off:             return "Off";
    }
    return "Geo Logo";
}

// Reusable zero-allocation RGBA test pattern generator for immediate mapping & calibration
class TestPatternGenerator {
public:
    static constexpr int kWidth  = 192;
    static constexpr int kHeight = 108;

    TestPatternGenerator() {
        rgba_.resize(static_cast<size_t>(kWidth) * kHeight * 4, 0);
    }

    int width() const { return kWidth; }
    int height() const { return kHeight; }
    const uint8_t* rgbaData() const { return rgba_.data(); }
    const std::vector<uint8_t>& rgbaBuffer() const { return rgba_; }

    void generate(TestPatternType type, double time_sec) {
        std::fill(rgba_.begin(), rgba_.end(), 0);
        // Set opaque black alpha
        for (size_t i = 3; i < rgba_.size(); i += 4) rgba_[i] = 255;

        if (type == TestPatternType::Off) return;

        const float t = static_cast<float>(time_sec);
        const float cx = kWidth * 0.5f;
        const float cy = kHeight * 0.5f;
        const float scale = kHeight * 0.45f;

        switch (type) {
            case TestPatternType::GeometricLogo: {
                // Crisp rotating diamond + nested hexagon + dual orbit dots (vivid cyan/magenta/gold)
                const float ang = t * 0.45f;
                const float ca = std::cos(ang), sa = std::sin(ang);
                const float ang2 = -t * 0.30f;
                const float ca2 = std::cos(ang2), sa2 = std::sin(ang2);

                for (int y = 0; y < kHeight; ++y) {
                    for (int x = 0; x < kWidth; ++x) {
                        float nx = (x - cx) / scale;
                        float ny = (y - cy) / scale;

                        // Rotated outer diamond frame
                        float rx = nx * ca - ny * sa;
                        float ry = nx * sa + ny * ca;
                        float d_diamond = std::fabs(rx) + std::fabs(ry);

                        // Inner circle ring
                        float r = std::sqrt(nx * nx + ny * ny);

                        // Inner counter-rotating square
                        float sx = nx * ca2 - ny * sa2;
                        float sy = nx * sa2 + ny * ca2;
                        float d_sq = std::max(std::fabs(sx), std::fabs(sy));

                        uint8_t pr = 0, pg = 0, pb = 0;
                        if (d_diamond > 0.72f && d_diamond < 0.92f) {
                            pr = 34; pg = 211; pb = 238; // Electric cyan
                        } else if (d_sq > 0.30f && d_sq < 0.44f) {
                            pr = 245; pg = 158; pb = 11; // Amber gold
                        } else if (r > 0.52f && r < 0.62f) {
                            pr = 232; pg = 121; pb = 249; // Neon violet-magenta
                        }

                        // Twin orbiting accent discs on left/right
                        float ox1 = -1.18f, oy1 = std::sin(t * 1.4f) * 0.45f;
                        float ox2 =  1.18f, oy2 = -oy1;
                        float d1 = std::hypot(nx - ox1, ny - oy1);
                        float d2 = std::hypot(nx - ox2, ny - oy2);
                        if (d1 < 0.16f) { pr = 16; pg = 220; pb = 140; }
                        if (d2 < 0.16f) { pr = 14; pg = 165; pb = 233; }

                        if (pr || pg || pb) {
                            size_t idx = (static_cast<size_t>(y) * kWidth + x) * 4;
                            rgba_[idx + 0] = pr;
                            rgba_[idx + 1] = pg;
                            rgba_[idx + 2] = pb;
                            rgba_[idx + 3] = 255;
                        }
                    }
                }
                break;
            }

            case TestPatternType::Rings: {
                const float pulse = 0.08f * std::sin(t * 2.0f);
                for (int y = 0; y < kHeight; ++y) {
                    for (int x = 0; x < kWidth; ++x) {
                        float nx = (x - cx) / scale;
                        float ny = (y - cy) / scale;
                        float r = std::hypot(nx, ny);

                        uint8_t pr = 0, pg = 0, pb = 0;
                        if (std::fabs(r - (0.30f + pulse * 0.5f)) < 0.07f) {
                            pr = 34; pg = 211; pb = 238;
                        } else if (std::fabs(r - (0.62f - pulse * 0.5f)) < 0.07f) {
                            pr = 16; pg = 230; pb = 150;
                        } else if (std::fabs(r - (0.90f + pulse * 0.4f)) < 0.06f) {
                            pr = 255; pg = 90; pb = 110;
                        }
                        if (pr || pg || pb) {
                            size_t idx = (static_cast<size_t>(y) * kWidth + x) * 4;
                            rgba_[idx + 0] = pr;
                            rgba_[idx + 1] = pg;
                            rgba_[idx + 2] = pb;
                        }
                    }
                }
                break;
            }

            case TestPatternType::Star: {
                const float rot = t * 0.6f;
                for (int y = 0; y < kHeight; ++y) {
                    for (int x = 0; x < kWidth; ++x) {
                        float nx = (x - cx) / scale;
                        float ny = (y - cy) / scale;
                        float r = std::hypot(nx, ny);
                        float theta = std::atan2(ny, nx) + rot;
                        float star_r = 0.62f + 0.30f * std::cos(5.0f * theta);
                        if (r < star_r && r > star_r - 0.14f) {
                            size_t idx = (static_cast<size_t>(y) * kWidth + x) * 4;
                            rgba_[idx + 0] = 255;
                            rgba_[idx + 1] = 200;
                            rgba_[idx + 2] = 48;
                        }
                    }
                }
                break;
            }

            case TestPatternType::MovingBars: {
                float shift = std::fmod(t * 0.45f, 1.0f);
                for (int y = 0; y < kHeight; ++y) {
                    for (int x = 0; x < kWidth; ++x) {
                        float u = static_cast<float>(x) / kWidth;
                        float v = static_cast<float>(y) / kHeight;
                        float phase = std::fmod(u * 4.0f + shift, 1.0f);
                        if (phase < 0.28f && v > 0.12f && v < 0.88f) {
                            size_t idx = (static_cast<size_t>(y) * kWidth + x) * 4;
                            int band = static_cast<int>(u * 4.0f) % 3;
                            rgba_[idx + 0] = (band == 0) ? 34  : (band == 1 ? 16  : 245);
                            rgba_[idx + 1] = (band == 0) ? 211 : (band == 1 ? 225 : 158);
                            rgba_[idx + 2] = (band == 0) ? 238 : (band == 1 ? 140 : 40);
                        }
                    }
                }
                break;
            }

            case TestPatternType::CalibrationGrid: {
                for (int y = 0; y < kHeight; ++y) {
                    for (int x = 0; x < kWidth; ++x) {
                        bool border = (x >= 8 && x <= kWidth - 9 && y >= 6 && y <= kHeight - 7) &&
                                      (x <= 10 || x >= kWidth - 11 || y <= 8 || y >= kHeight - 9);
                        bool cross_v = std::abs(x - kWidth / 2) <= 1 && y >= 6 && y <= kHeight - 7;
                        bool cross_h = std::abs(y - kHeight / 2) <= 1 && x >= 8 && x <= kWidth - 9;
                        float nx = (x - cx) / scale;
                        float ny = (y - cy) / scale;
                        bool circle = std::fabs(std::hypot(nx, ny) - 0.75f) < 0.04f;
                        if (border || cross_v || cross_h || circle) {
                            size_t idx = (static_cast<size_t>(y) * kWidth + x) * 4;
                            rgba_[idx + 0] = circle ? 34 : 230;
                            rgba_[idx + 1] = circle ? 211 : 235;
                            rgba_[idx + 2] = circle ? 238 : 240;
                        }
                    }
                }
                break;
            }

            case TestPatternType::Off:
                break;
        }
    }

private:
    std::vector<uint8_t> rgba_;
};

// Utility: convert RGBA or RGB24 or MASK8 into Direct2D premultiplied BGRA32
inline void convertRgbaToBgra(const uint8_t* src, int w, int h, int channels, std::vector<uint8_t>& out_bgra, bool flip_vertical = false) {
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    out_bgra.resize(n * 4);
    if (!src || n == 0) {
        std::fill(out_bgra.begin(), out_bgra.end(), 0);
        return;
    }
    for (int y = 0; y < h; ++y) {
        int sy = flip_vertical ? (h - 1 - y) : y;
        const uint8_t* srow = src + static_cast<size_t>(sy) * static_cast<size_t>(w) * static_cast<size_t>(channels);
        uint8_t* drow = out_bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
        if (channels == 4) {
            for (int x = 0; x < w; ++x) {
                drow[x * 4 + 0] = srow[x * 4 + 2];
                drow[x * 4 + 1] = srow[x * 4 + 1];
                drow[x * 4 + 2] = srow[x * 4 + 0];
                drow[x * 4 + 3] = 255;
            }
        } else if (channels == 3) {
            for (int x = 0; x < w; ++x) {
                drow[x * 4 + 0] = srow[x * 3 + 2];
                drow[x * 4 + 1] = srow[x * 3 + 1];
                drow[x * 4 + 2] = srow[x * 3 + 0];
                drow[x * 4 + 3] = 255;
            }
        } else {
            for (int x = 0; x < w; ++x) {
                uint8_t v = srow[x];
                drow[x * 4 + 0] = v;
                drow[x * 4 + 1] = v;
                drow[x * 4 + 2] = v;
                drow[x * 4 + 3] = 255;
            }
        }
    }
}

} // namespace laserbridge::studio
