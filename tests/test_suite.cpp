// LaserBridge Comprehensive Automated Verification & QA Test Suite
// Built with explicit runtime CHECK() assertions (never stripped by -O3 / NDEBUG).

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif

#include "../src/common/laser_types.hpp"
#include "../src/common/safety.hpp"
#include "../src/common/ring_buffer.hpp"
#include "../src/common/logger.hpp"
#include "../src/common/preset_manager.hpp"
#include "../src/core/engine.hpp"
#include "../src/beyond_adapter/beyond_protocol.hpp"
#include "../src/beyond_adapter/beyond_adapter.hpp"
#include "../src/sync_client/resolume_sync.hpp"
#include "../src/simulator/laser_simulator.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace laserbridge;

namespace {

// ============================================================================
// Explicit Non-Strippable Assertion Harness (Immune to -O3 / NDEBUG)
// ============================================================================
struct TestMetrics {
    int checks_passed = 0;
    int checks_failed = 0;
    int stages_passed = 0;
    int stages_failed = 0;
    bool stage_failed_flag = false;
    bool strict_mode = false;
};

TestMetrics g_metrics;

#define CHECK(cond, msg)                                                                  \
    do {                                                                                  \
        if (cond) {                                                                       \
            g_metrics.checks_passed++;                                                    \
        } else {                                                                          \
            g_metrics.checks_failed++;                                                    \
            g_metrics.stage_failed_flag = true;                                           \
            std::cerr << "\n  [FAIL] " << __FILE__ << ":" << __LINE__                     \
                      << " | expr: (" << #cond << ") | " << (msg) << std::endl;           \
        }                                                                                 \
    } while (0)

#define CHECK_NEAR(actual, expected, tol, msg)                                            \
    do {                                                                                  \
        const double _a = static_cast<double>(actual);                                    \
        const double _e = static_cast<double>(expected);                                  \
        const double _t = static_cast<double>(tol);                                       \
        if (std::isfinite(_a) && std::fabs(_a - _e) <= _t) {                              \
            g_metrics.checks_passed++;                                                    \
        } else {                                                                          \
            g_metrics.checks_failed++;                                                    \
            g_metrics.stage_failed_flag = true;                                           \
            std::cerr << "\n  [FAIL] " << __FILE__ << ":" << __LINE__                     \
                      << " | actual=" << _a << " expected=" << _e << " tol=" << _t        \
                      << " | " << (msg) << std::endl;                                     \
        }                                                                                 \
    } while (0)

void beginStage(int num, const char* name) {
    g_metrics.stage_failed_flag = false;
    std::cout << "[TEST " << std::setw(2) << num << "] " << name << "... " << std::flush;
}

void endStage(const std::string& detail = "") {
    if (!g_metrics.stage_failed_flag) {
        g_metrics.stages_passed++;
        std::cout << "PASSED";
        if (!detail.empty()) std::cout << " (" << detail << ")";
        std::cout << std::endl;
    } else {
        g_metrics.stages_failed++;
        std::cout << "FAILED";
        if (!detail.empty()) std::cout << " (" << detail << ")";
        std::cout << std::endl;
    }
}

// ============================================================================
// Synthetic Image Generators & Helpers
// ============================================================================
void generateSyntheticCircle(int width, int height, std::vector<uint8_t>& out_pixels,
                             uint8_t r = 255, uint8_t g = 200, uint8_t b = 50,
                             float radius_frac = 0.35f, float cx_frac = 0.5f, float cy_frac = 0.5f) {
    out_pixels.assign(static_cast<size_t>(width) * height * 4, 0);
    const float cx = width * cx_frac;
    const float cy = height * cy_frac;
    const float rad = std::min(width, height) * radius_frac;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float dx = x - cx;
            const float dy = y - cy;
            const size_t idx = (static_cast<size_t>(y) * width + x) * 4;
            if (dx * dx + dy * dy <= rad * rad) {
                out_pixels[idx + 0] = r;
                out_pixels[idx + 1] = g;
                out_pixels[idx + 2] = b;
                out_pixels[idx + 3] = 255;
            } else {
                out_pixels[idx + 3] = 0;
            }
        }
    }
}

void generateSyntheticSquare(int width, int height, std::vector<uint8_t>& out_pixels,
                             uint8_t r = 0, uint8_t g = 255, uint8_t b = 128) {
    out_pixels.assign(static_cast<size_t>(width) * height * 4, 0);
    const int x0 = width / 4;
    const int x1 = 3 * width / 4;
    const int y0 = height / 4;
    const int y1 = 3 * height / 4;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t idx = (static_cast<size_t>(y) * width + x) * 4;
            if (x >= x0 && x <= x1 && y >= y0 && y <= y1) {
                out_pixels[idx + 0] = r;
                out_pixels[idx + 1] = g;
                out_pixels[idx + 2] = b;
                out_pixels[idx + 3] = 255;
            } else {
                out_pixels[idx + 3] = 0;
            }
        }
    }
}

void generateHollowRing(int width, int height, std::vector<uint8_t>& out_pixels) {
    out_pixels.assign(static_cast<size_t>(width) * height * 4, 0);
    const float cx = width * 0.5f;
    const float cy = height * 0.5f;
    const float r_outer = std::min(width, height) * 0.38f;
    const float r_inner = std::min(width, height) * 0.18f;

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const float dx = x - cx;
            const float dy = y - cy;
            const float d = std::sqrt(dx * dx + dy * dy);
            const size_t idx = (static_cast<size_t>(y) * width + x) * 4;
            if (d <= r_outer && d >= r_inner) {
                out_pixels[idx + 0] = 240;
                out_pixels[idx + 1] = 80;
                out_pixels[idx + 2] = 220;
                out_pixels[idx + 3] = 255;
            } else {
                out_pixels[idx + 3] = 255;
            }
        }
    }
}

size_t countLitPoints(const LaserFrame& frame) {
    size_t lit = 0;
    for (const auto& pt : frame.points) {
        if (!pt.isBlanked()) lit++;
    }
    return lit;
}

#ifdef _WIN32
struct WinProcessMemoryCounters {
    DWORD cb;
    DWORD PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
};

bool queryProcessWorkingSetBytes(size_t& out_bytes) {
    using PfnGetMemInfo = BOOL(WINAPI*)(HANDLE, WinProcessMemoryCounters*, DWORD);
    static PfnGetMemInfo fn = nullptr;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        if (k32) {
            fn = reinterpret_cast<PfnGetMemInfo>(GetProcAddress(k32, "K32GetProcessMemoryInfo"));
        }
        if (!fn) {
            HMODULE psapi = LoadLibraryA("psapi.dll");
            if (psapi) {
                fn = reinterpret_cast<PfnGetMemInfo>(GetProcAddress(psapi, "GetProcessMemoryInfo"));
            }
        }
    }
    if (!fn) return false;
    WinProcessMemoryCounters pmc{};
    pmc.cb = sizeof(pmc);
    if (!fn(GetCurrentProcess(), &pmc, sizeof(pmc))) return false;
    out_bytes = static_cast<size_t>(pmc.WorkingSetSize);
    return true;
}
#else
bool queryProcessWorkingSetBytes(size_t& out_bytes) {
    out_bytes = 0;
    return false;
}
#endif

// ============================================================================
// TEST 1: Image Conditioning & Mask Extraction
// ============================================================================
void test1_ImageConditioningAndMaskExtraction() {
    beginStage(1, "Image Conditioning & Mask Extraction");

    const int w = 64, h = 64;
    std::vector<uint8_t> pixels;
    generateSyntheticSquare(w, h, pixels, 0, 255, 128);
    MaskExtractor::ImageBuffer img{pixels.data(), w, h, 4, w * 4};
    std::vector<uint8_t> mask;
    MaskExtractor::ScratchBuffers scratch;

    // 1A. Luma mode
    LaserBridgeConfig cfg;
    cfg.extract_from = ExtractionMode::Luma;
    cfg.threshold = 0.25f;
    MaskExtractor::extractMask(img, cfg, mask, scratch);
    CHECK(mask.size() == static_cast<size_t>(w * h), "Luma mask size mismatch");
    CHECK(mask[(h / 2) * w + (w / 2)] == 255, "Luma center of square should be active");
    CHECK(mask[2 * w + 2] == 0, "Luma background should be inactive");

    // 1B. Alpha mode
    cfg.extract_from = ExtractionMode::Alpha;
    cfg.threshold = 0.5f;
    MaskExtractor::extractMask(img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (w / 2)] == 255, "Alpha center of square should be active");
    CHECK(mask[2 * w + 2] == 0, "Alpha transparent background should be inactive");

    // 1C. Sobel Edges mode
    cfg.extract_from = ExtractionMode::Edges;
    cfg.threshold = 0.1f;
    MaskExtractor::extractMask(img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (w / 2)] == 0, "Sobel flat interior should be 0");
    CHECK(mask[(h / 2) * w + (w / 4)] == 255, "Sobel vertical edge should be 255");

    // 1D. Brightness (-1..+1) & Contrast (0..3) conditioning
    std::vector<uint8_t> mid_gray(static_cast<size_t>(w) * h * 4, 100); // Luma ~100/255 = 0.39
    MaskExtractor::ImageBuffer gray_img{mid_gray.data(), w, h, 4, w * 4};
    cfg = LaserBridgeConfig{};
    cfg.extract_from = ExtractionMode::Luma;
    cfg.threshold = 0.55f;
    MaskExtractor::extractMask(gray_img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (w / 2)] == 0, "Unconditioned gray (0.39) must be below 0.55 threshold");

    cfg.brightness = 0.35f; // pushes luma to ~0.74
    MaskExtractor::extractMask(gray_img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (w / 2)] == 255, "Positive brightness must lift pixel above threshold");

    cfg.brightness = -0.30f;
    cfg.threshold = 0.20f;
    MaskExtractor::extractMask(gray_img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (w / 2)] == 0, "Negative brightness must suppress pixel below threshold");

    // Contrast boost on 0.65 luma pixel vs 0.35 luma pixel
    std::vector<uint8_t> split_px(static_cast<size_t>(w) * h * 4, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t v = (x < w / 2) ? 95 : 165; // ~0.37 vs ~0.65
            const size_t i = (static_cast<size_t>(y) * w + x) * 4;
            split_px[i] = split_px[i + 1] = split_px[i + 2] = v;
            split_px[i + 3] = 255;
        }
    }
    MaskExtractor::ImageBuffer split_img{split_px.data(), w, h, 4, w * 4};
    cfg = LaserBridgeConfig{};
    cfg.extract_from = ExtractionMode::Luma;
    cfg.threshold = 0.80f;
    cfg.contrast = 1.0f;
    MaskExtractor::extractMask(split_img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (3 * w / 4)] == 0, "Without contrast boost 0.65 < 0.80");
    cfg.contrast = 2.5f; // (0.65 - 0.5)*2.5 + 0.5 = 0.875 > 0.80; (0.37 - 0.5)*2.5 + 0.5 = 0.175
    MaskExtractor::extractMask(split_img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (3 * w / 4)] == 255, "Contrast 2.5x must lift bright half above 0.80");
    CHECK(mask[(h / 2) * w + (w / 4)] == 0, "Contrast 2.5x must keep dark half below 0.80");

    // 1E. Invert Mask (and 1-pixel border stays 0)
    cfg = LaserBridgeConfig{};
    cfg.extract_from = ExtractionMode::Luma;
    cfg.threshold = 0.25f;
    cfg.invert_mask = true;
    MaskExtractor::extractMask(img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (w / 2)] == 0, "Invert mask must invert interior square to 0");
    CHECK(mask[2 * w + 2] == 255, "Invert mask must invert background interior to 255");
    CHECK(mask[0] == 0 && mask[w - 1] == 0 && mask[(h - 1) * w] == 0, "Invert mask must keep 1-px border 0");

    // 1F. HSV Color Key Saturation/Value Guard (black & gray must NOT false-match red!)
    std::vector<uint8_t> ck_px(static_cast<size_t>(w) * h * 4, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 4;
            ck_px[i + 3] = 255;
            if (x < w / 3) {
                // Pure black (0, 0, 0) -> hue 0, sat 0, val 0
                ck_px[i] = 0; ck_px[i + 1] = 0; ck_px[i + 2] = 0;
            } else if (x < 2 * w / 3) {
                // Mid gray (128, 128, 128) -> hue 0, sat 0, val 0.5
                ck_px[i] = 128; ck_px[i + 1] = 128; ck_px[i + 2] = 128;
            } else {
                // Saturated red (240, 20, 15) -> hue ~2 deg, high sat & val
                ck_px[i] = 240; ck_px[i + 1] = 20; ck_px[i + 2] = 15;
            }
        }
    }
    MaskExtractor::ImageBuffer ck_img{ck_px.data(), w, h, 4, w * 4};
    cfg = LaserBridgeConfig{};
    cfg.color_key = true;
    cfg.key_color[0] = 255; cfg.key_color[1] = 0; cfg.key_color[2] = 0; // Red (Hue 0)
    cfg.key_tolerance_deg = 25.0f;
    MaskExtractor::extractMask(ck_img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (w / 6)] == 0, "Black pixel MUST NOT false-match Red Color Key");
    CHECK(mask[(h / 2) * w + (w / 2)] == 0, "Gray pixel MUST NOT false-match Red Color Key");
    CHECK(mask[(h / 2) * w + (5 * w / 6)] == 255, "Saturated red pixel MUST match Red Color Key");

    // 1G. Key White mode (white matches, bright chromatic yellow does NOT)
    std::vector<uint8_t> kw_px(static_cast<size_t>(w) * h * 4, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 4;
            kw_px[i + 3] = 255;
            if (x < w / 2) {
                kw_px[i] = 250; kw_px[i + 1] = 250; kw_px[i + 2] = 250; // Pure white
            } else {
                kw_px[i] = 255; kw_px[i + 1] = 255; kw_px[i + 2] = 0;   // Bright yellow (high luma, not white)
            }
        }
    }
    MaskExtractor::ImageBuffer kw_img{kw_px.data(), w, h, 4, w * 4};
    cfg = LaserBridgeConfig{};
    cfg.key_white = true;
    cfg.threshold = 0.7f;
    MaskExtractor::extractMask(kw_img, cfg, mask, scratch);
    CHECK(mask[(h / 2) * w + (w / 4)] == 255, "Key White must match white pixel");
    CHECK(mask[(h / 2) * w + (3 * w / 4)] == 0, "Key White must reject bright chromatic yellow");

    // 1H. Mapping Regions ROI filtering & target zone resolution
    std::vector<uint8_t> white_px(static_cast<size_t>(w) * h * 4, 255);
    MaskExtractor::ImageBuffer white_img{white_px.data(), w, h, 4, w * 4};
    cfg = LaserBridgeConfig{};
    cfg.extract_from = ExtractionMode::Luma;
    cfg.threshold = 0.5f;
    MappingRegion roi;
    roi.id = 1;
    roi.setName("LeftBox");
    roi.enabled = true;
    roi.x = 0.0f; roi.y = 0.0f; roi.w = 0.5f; roi.h = 0.5f;
    roi.target_zone = 4;
    cfg.regions.push_back(roi);
    MaskExtractor::extractMask(white_img, cfg, mask, scratch);
    CHECK(mask[(h / 4) * w + (w / 4)] == 255, "Pixel inside enabled ROI must pass");
    CHECK(mask[(3 * h / 4) * w + (3 * w / 4)] == 0, "Pixel outside enabled ROI must be masked out");
    CHECK(MaskExtractor::resolveRegionTargetZone(0.25f, 0.25f, cfg) == 4, "ROI target zone lookup inside box");
    CHECK(MaskExtractor::resolveRegionTargetZone(0.75f, 0.75f, cfg) == 0, "ROI target zone lookup outside box");

    cfg.regions[0].enabled = false;
    MaskExtractor::extractMask(white_img, cfg, mask, scratch);
    CHECK(mask[(h / 4) * w + (w / 4)] == 0, "All disabled ROIs must mute mask");

    endStage("Luma, Alpha, Sobel, B/C, Invert, HSV Guard, KeyWhite, ROI");
}

// ============================================================================
// TEST 2: Vectorizer (Outer + Inner Holes, Iterative RDP, Bounds, Color Modes)
// ============================================================================
void test2_Vectorizer() {
    beginStage(2, "Vectorizer (Holes, Iterative RDP, Bounds, Color Modes)");

    const int w = 160, h = 160;
    std::vector<uint8_t> ring_px;
    generateHollowRing(w, h, ring_px);
    MaskExtractor::ImageBuffer ring_img{ring_px.data(), w, h, 4, w * 4};

    LaserBridgeConfig cfg;
    cfg.extract_from = ExtractionMode::Luma;
    cfg.threshold = 0.25f;
    cfg.smoothing = 0.005f;
    cfg.min_shape_size = 0.05f;
    cfg.max_shapes = 16;
    cfg.color_mode = ColorMode::ClipColor;

    std::vector<uint8_t> mask;
    MaskExtractor::extractMask(ring_img, cfg, mask);

    std::vector<LaserPath> paths_fine;
    Vectorizer::ScratchBuffers vscratch;
    Vectorizer::extractContours(mask, w, h, &ring_img, cfg, paths_fine, vscratch);

    CHECK(paths_fine.size() >= 2, "Hollow ring must extract BOTH outer contour and inner hole");

    // Verify outer and inner radial extents exist and all coordinates are within [-1, +1]
    float min_max_r = 1e9f, max_max_r = 0.0f;
    bool all_in_bounds = true;
    for (const auto& p : paths_fine) {
        float path_max_r = 0.0f;
        for (const auto& pt : p.points) {
            if (pt.x < -1.001f || pt.x > 1.001f || pt.y < -1.001f || pt.y > 1.001f) {
                all_in_bounds = false;
            }
            path_max_r = std::max(path_max_r, std::sqrt(pt.x * pt.x + pt.y * pt.y));
        }
        min_max_r = std::min(min_max_r, path_max_r);
        max_max_r = std::max(max_max_r, path_max_r);
    }
    CHECK(all_in_bounds, "All vectorized points must lie inside [-1, +1]");
    CHECK(max_max_r > 0.65f, "Outer ring contour radius should exceed 0.65");
    CHECK(min_max_r < 0.45f, "Inner hole contour radius should be below 0.45");

    // Verify iterative RDP simplification reduces vertex count with larger smoothing epsilon
    size_t fine_pts = 0;
    for (const auto& p : paths_fine) fine_pts += p.size();

    cfg.smoothing = 0.04f;
    std::vector<LaserPath> paths_coarse;
    Vectorizer::extractContours(mask, w, h, &ring_img, cfg, paths_coarse, vscratch);
    size_t coarse_pts = 0;
    for (const auto& p : paths_coarse) coarse_pts += p.size();
    CHECK(coarse_pts > 0 && coarse_pts < fine_pts, "Higher RDP smoothing must simplify vertex count");

    // Verify Color Modes: ClipColor, FixedWhite, FixedColor
    CHECK(!paths_fine[0].points.empty(), "ClipColor path non-empty");
    const LaserPoint& clip_pt = paths_fine[0].points[0];
    CHECK(clip_pt.r > 150 && clip_pt.b > 120, "ClipColor should sample purple ring color");

    cfg.smoothing = 0.01f;
    cfg.color_mode = ColorMode::FixedWhite;
    std::vector<LaserPath> paths_white;
    Vectorizer::extractContours(mask, w, h, &ring_img, cfg, paths_white, vscratch);
    CHECK(!paths_white.empty() && paths_white[0].points[0].r == 255 &&
          paths_white[0].points[0].g == 255 && paths_white[0].points[0].b == 255,
          "FixedWhite color mode must emit (255,255,255)");

    cfg.color_mode = ColorMode::FixedColor;
    cfg.fixed_color[0] = 12; cfg.fixed_color[1] = 234; cfg.fixed_color[2] = 56;
    std::vector<LaserPath> paths_fixed;
    Vectorizer::extractContours(mask, w, h, &ring_img, cfg, paths_fixed, vscratch);
    CHECK(!paths_fixed.empty() && paths_fixed[0].points[0].r == 12 &&
          paths_fixed[0].points[0].g == 234 && paths_fixed[0].points[0].b == 56,
          "FixedColor mode must emit exact fixed_color RGB");

    endStage("Contours=" + std::to_string(paths_fine.size()) +
             ", FinePts=" + std::to_string(fine_pts) +
             ", CoarsePts=" + std::to_string(coarse_pts));
}

// ============================================================================
// TEST 3: Geometry Transform & 4-Corner Perspective Homography
// ============================================================================
void test3_GeometryTransformAndHomography() {
    beginStage(3, "Geometry Transform, 4-Corner Homography & ZoneCalibration");

    // 3A. Identity fast-path
    GeometryTransform id;
    CHECK(id.isIdentity(), "Default GeometryTransform must be identity");
    auto pid = GeometryTransformer::prepare(id);
    CHECK(pid.is_identity, "Prepared identity must set is_identity");
    float x = 0.37f, y = -0.62f;
    GeometryTransformer::transformPoint(x, y, pid);
    CHECK_NEAR(x, 0.37f, 1e-6, "Identity X unchanged");
    CHECK_NEAR(y, -0.62f, 1e-6, "Identity Y unchanged");

    // 3B. Translation + Scale + Aspect + Rotation + Flip X/Y
    GeometryTransform aff;
    aff.flip_x = true;
    aff.flip_y = false;
    aff.uniform_scale = false;
    aff.scale_x = 0.5f;
    aff.scale_y = 2.0f;
    aff.aspect_lock = false;
    aff.aspect_ratio = 2.0f; // divides base_sy by 2.0 -> sy becomes 1.0
    aff.rotation_deg = 90.0f;
    aff.pos_x = 0.25f;
    aff.pos_y = -0.15f;
    auto paff = GeometryTransformer::prepare(aff);
    CHECK(!paff.is_identity && paff.has_affine && !paff.has_homography, "Affine flags set");
    // Input (0.4, 0.2): flip_x -> (-0.4, 0.2); scale (0.5, 1.0) -> (-0.2, 0.2);
    // rot +90 deg -> (-0.2, -0.2); translate (+0.25, -0.15) -> (0.05, -0.35)
    float ax = 0.4f, ay = 0.2f;
    GeometryTransformer::transformPoint(ax, ay, paff);
    CHECK_NEAR(ax, 0.05f, 1e-4, "Affine combined X transform");
    CHECK_NEAR(ay, -0.35f, 1e-4, "Affine combined Y transform");

    // 3C. Non-trivial 4-corner trapezoid homography exact corner mapping
    GeometryTransform trap;
    trap.corner_pin[0][0] = -0.70f; trap.corner_pin[0][1] = -0.85f; // TL
    trap.corner_pin[1][0] =  0.60f; trap.corner_pin[1][1] = -0.90f; // TR
    trap.corner_pin[2][0] =  0.95f; trap.corner_pin[2][1] =  0.80f; // BR
    trap.corner_pin[3][0] = -0.90f; trap.corner_pin[3][1] =  0.75f; // BL

    double H[9]{};
    CHECK(GeometryTransformer::computeHomography(trap.corner_pin, H), "Homography solve succeeds for trapezoid");
    auto ptrap = GeometryTransformer::prepare(trap);
    CHECK(ptrap.has_homography && !ptrap.use_bilinear_fallback, "Trapezoid uses exact projective matrix");

    const float src_corners[4][2] = { {-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f} };
    for (int i = 0; i < 4; ++i) {
        float cx = src_corners[i][0];
        float cy = src_corners[i][1];
        GeometryTransformer::transformPoint(cx, cy, ptrap);
        CHECK_NEAR(cx, trap.corner_pin[i][0], 1e-4, "Trapezoid corner X exact mapping");
        CHECK_NEAR(cy, trap.corner_pin[i][1], 1e-4, "Trapezoid corner Y exact mapping");
    }

    // 3D. Per-zone ZoneCalibration override (transform + intensity trim)
    LaserBridgeConfig cfg;
    cfg.setSingleZone(3);
    ZoneCalibration zc;
    zc.zone_index = 3;
    zc.enabled = true;
    zc.intensity_scale = 0.5f;
    zc.transform.pos_x = 0.2f;
    zc.transform.pos_y = -0.3f;
    cfg.zone_calibrations.push_back(zc);

    CHECK(GeometryTransformer::findZoneCalibration(cfg, 3) != nullptr, "Find ZoneCalibration for zone 3");
    CHECK(GeometryTransformer::findZoneCalibration(cfg, 2) == nullptr, "No ZoneCalibration for zone 2");

    LaserFrame zframe;
    zframe.setSingleZone(3);
    zframe.points.push_back({0.0f, 0.0f, 200, 100, 50, 0});
    GeometryTransformer::applyZoneCalibration(zframe, cfg);
    CHECK_NEAR(zframe.points[0].x, 0.2f, 1e-4, "ZoneCalibration pos_x applied");
    CHECK_NEAR(zframe.points[0].y, -0.3f, 1e-4, "ZoneCalibration pos_y applied");
    CHECK(zframe.points[0].r == 100 && zframe.points[0].g == 50 && zframe.points[0].b == 25,
          "ZoneCalibration intensity_scale 0.5 applied");

    endStage("Identity, Affine, 4-Corner Homography, ZoneCalibration");
}

// ============================================================================
// TEST 4: Galvo Optimizer (NN Ordering, Scaled Blanking, Dwells, Sparks, Budget)
// ============================================================================
void test4_GalvoOptimizer() {
    beginStage(4, "Galvo Optimizer (NN Order, Scaled Blanking, Dwells, Sparks, Budget)");

    // 4A. Nearest-neighbor ordering reduces total inter-contour jump distance vs unsorted zigzag
    std::vector<LaserPath> zigzag;
    const float coords[6][2] = {
        {-0.9f, -0.9f}, { 0.9f,  0.9f}, {-0.8f, -0.8f},
        { 0.8f,  0.8f}, {-0.7f, -0.7f}, { 0.7f,  0.7f}
    };
    for (int i = 0; i < 6; ++i) {
        LaserPath p;
        p.closed = false;
        p.addPoint({coords[i][0], coords[i][1], 255, 255, 255, 0});
        p.addPoint({coords[i][0] + 0.05f, coords[i][1], 255, 255, 255, 0});
        zigzag.push_back(p);
    }

    auto calcUnsortedJump = [&](const std::vector<LaserPath>& ps) {
        float total = 0.0f;
        for (size_t i = 1; i < ps.size(); ++i) {
            total += ps[i - 1].points.back().distanceTo(ps[i].points.front());
        }
        return total;
    };

    std::vector<uint8_t> used;
    std::vector<GalvoOptimizer::OrderedPathRef> order;
    GalvoOptimizer::computeNearestNeighborOrder(zigzag, used, order);
    CHECK(order.size() == zigzag.size(), "NN order includes all contours");

    float ordered_jump = 0.0f;
    for (size_t i = 1; i < order.size(); ++i) {
        const auto& prev_p = zigzag[order[i - 1].path_index];
        const auto& cur_p = zigzag[order[i].path_index];
        const LaserPoint& prev_end = order[i - 1].reversed ? prev_p.points.front() : prev_p.points.back();
        const LaserPoint& cur_start = order[i].reversed ? cur_p.points.back() : cur_p.points.front();
        ordered_jump += prev_end.distanceTo(cur_start);
    }
    const float unsorted_jump = calcUnsortedJump(zigzag);
    CHECK(ordered_jump < unsorted_jump * 0.45f, "NN ordering must dramatically reduce blanking jump distance");

    // 4B. Distance-scaled blanking transit points
    LaserBridgeConfig cfg;
    cfg.arm_laser = true;
    cfg.point_spacing = 0.05f;
    cfg.blank_dwell = 2;
    cfg.corner_dwell = 4;
    cfg.corner_angle_deg = 45.0f;
    cfg.maximum_points = 4000;

    auto makeTwoDots = [](float x1, float y1, float x2, float y2) {
        std::vector<LaserPath> ps(2);
        ps[0].closed = false; ps[0].addPoint({x1, y1, 255, 255, 255, 0});
        ps[1].closed = false; ps[1].addPoint({x2, y2, 255, 255, 255, 0});
        return ps;
    };

    LaserFrame f_short, f_long;
    GalvoOptimizer::optimizePaths(makeTwoDots(0.0f, 0.0f, 0.05f, 0.0f), cfg, f_short);
    GalvoOptimizer::optimizePaths(makeTwoDots(-0.9f, -0.9f, 0.9f, 0.9f), cfg, f_long);
    const size_t short_blanks = f_short.points.size() - countLitPoints(f_short);
    const size_t long_blanks = f_long.points.size() - countLitPoints(f_long);
    CHECK(long_blanks > short_blanks + 5, "Longer jump must insert more distance-scaled blanking transit points");

    // 4C. Corner dwell & blank dwell insertion
    LaserPath sq;
    sq.closed = true;
    sq.addPoint({-0.5f, -0.5f, 255, 255, 255, 0});
    sq.addPoint({ 0.5f, -0.5f, 255, 255, 255, 0});
    sq.addPoint({ 0.5f,  0.5f, 255, 255, 255, 0});
    sq.addPoint({-0.5f,  0.5f, 255, 255, 255, 0});
    LaserFrame f_sq;
    GalvoOptimizer::optimizePaths({sq}, cfg, f_sq);
    size_t corner_pts = 0, dwell_pts = 0, blank_pts = 0;
    for (const auto& pt : f_sq.points) {
        if (pt.isCorner()) corner_pts++;
        if (pt.isDwell()) dwell_pts++;
        if (pt.isBlanked()) blank_pts++;
    }
    CHECK(corner_pts >= 16, "Sharp square corners must be flagged POINT_CORNER");
    CHECK(dwell_pts >= 16, "Sharp square corners must have POINT_DWELL inserted");
    CHECK(blank_pts >= 4, "Lead-in and lead-out blank dwells must be present");

    // 4D. POINT_SPARK preservation (with blanking between discrete sparks)
    std::vector<LaserPath> sparks;
    for (int i = 0; i < 4; ++i) {
        LaserPath sp;
        sp.closed = false;
        sp.addPoint({-0.6f + i * 0.4f, 0.2f, 255, 160, 40, POINT_SPARK});
        sparks.push_back(sp);
    }
    LaserFrame f_sparks;
    GalvoOptimizer::optimizePaths(sparks, cfg, f_sparks);
    size_t spark_lit = 0;
    bool separated_by_blank = true;
    for (size_t i = 1; i < f_sparks.points.size(); ++i) {
        if (f_sparks.points[i].isSpark() && !f_sparks.points[i].isBlanked()) {
            spark_lit++;
            // If previous point is also a spark at a different position, there MUST have been a blank between
            const auto& prev = f_sparks.points[i - 1];
            if (!prev.isBlanked() && prev.distanceTo(f_sparks.points[i]) > 0.05f) {
                separated_by_blank = false;
            }
        }
    }
    CHECK(spark_lit >= 4, "POINT_SPARK flag must be preserved through GalvoOptimizer");
    CHECK(separated_by_blank, "Discrete sparks must always be separated by blanked transit moves");

    // 4E. maximum_points hard cap enforcement
    LaserPath huge;
    huge.closed = false;
    for (int i = 0; i < 3000; ++i) {
        float t = static_cast<float>(i) / 3000.0f;
        huge.addPoint({t * 2.0f - 1.0f, std::sin(t * 20.0f) * 0.5f, 255, 255, 255, 0});
    }
    cfg.maximum_points = 400;
    cfg.point_spacing = 0.01f;
    LaserFrame f_cap;
    GalvoOptimizer::optimizePaths({huge}, cfg, f_cap);
    CHECK(f_cap.points.size() <= 400 && f_cap.points.size() >= 50, "maximum_points budget cap enforced");

    endStage("NNJump " + std::to_string(unsorted_jump).substr(0, 4) + "->" +
             std::to_string(ordered_jump).substr(0, 4) +
             ", Blanks=" + std::to_string(short_blanks) + "v" + std::to_string(long_blanks) +
             ", Cap=" + std::to_string(f_cap.points.size()) + "/400");
}

// ============================================================================
// TEST 5: All 8 Operational Modes + ShaderVisualState
// ============================================================================
void test5_AllOperationalModesAndShaderVisualState() {
    beginStage(5, "All 8 Operational Modes + ShaderVisualState");

    const int w = 96, h = 96;
    std::vector<uint8_t> pixels;
    generateSyntheticCircle(w, h, pixels, 255, 220, 80, 0.34f);
    MaskExtractor::ImageBuffer img{pixels.data(), w, h, 4, w * 4};

    // 5A. Grid mode
    {
        LaserBridgeEngine eng;
        LaserBridgeConfig cfg;
        cfg.arm_laser = true;
        cfg.mode = OperationalMode::Grid;
        cfg.setSingleZone(2);
        eng.setConfig(cfg);
        LaserFrame f;
        eng.processFrame(nullptr, f);
        CHECK(countLitPoints(f) > 50, "Grid mode must emit lit calibration points");
        CHECK(f.zone_index == 2, "Grid mode preserves zone_index");
        float min_x = 1e9f, max_x = -1e9f;
        for (const auto& pt : f.points) {
            if (!pt.isBlanked()) { min_x = std::min(min_x, pt.x); max_x = std::max(max_x, pt.x); }
        }
        CHECK(min_x <= -0.94f && max_x >= 0.94f, "Grid outer bounds must reach [-0.95, +0.95]");
    }

    // 5B. TraceClip mode
    {
        LaserBridgeEngine eng;
        LaserBridgeConfig cfg;
        cfg.arm_laser = true;
        cfg.mode = OperationalMode::TraceClip;
        cfg.threshold = 0.25f;
        eng.setConfig(cfg);
        LaserFrame f;
        eng.processFrame(&img, f);
        CHECK(countLitPoints(f) > 20, "TraceClip mode must emit lit contour points");
    }

    // 5C. BeamRunners mode (all 5 RunnerDirection values + tail + spread)
    {
        LaserBridgeEngine eng;
        for (uint8_t dir = 0; dir <= 4; ++dir) {
            LaserBridgeConfig cfg;
            cfg.arm_laser = true;
            cfg.mode = OperationalMode::BeamRunners;
            cfg.threshold = 0.25f;
            cfg.runner_count = 4;
            cfg.runner_direction = dir;
            cfg.runner_tail = 0.45f;
            cfg.runner_spread = 0.35f;
            eng.setConfig(cfg);
            LaserFrame f;
            eng.processFrame(&img, f);
            CHECK(countLitPoints(f) > 10, "BeamRunners must emit lit points for all 5 directions");
        }
    }

    // 5D. Sweep mode (exact angle line-box intersection + sparks + trigger + ShaderVisualState)
    {
        const float test_angles[] = {0.0f, 30.0f, 45.0f, 90.0f, 135.0f, 225.0f, 315.0f};
        for (float deg : test_angles) {
            const float rad = deg * (3.14159265358979323846f / 180.0f);
            const float nx = std::cos(rad);
            const float ny = std::sin(rad);
            const float d = 0.25f;
            float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            CHECK(SweepMode::intersectLineWithBox(nx, ny, d, x1, y1, x2, y2), "Sweep line-box hit");
            CHECK_NEAR(nx * x1 + ny * y1, d, 1e-3, "Sweep endpoint 1 lies on exact sweep line");
            CHECK_NEAR(nx * x2 + ny * y2, d, 1e-3, "Sweep endpoint 2 lies on exact sweep line");
            CHECK(std::fabs(std::max(std::fabs(x1), std::fabs(y1)) - 1.0f) < 1e-3f, "Sweep endpoint 1 on box edge");
            CHECK(std::fabs(std::max(std::fabs(x2), std::fabs(y2)) - 1.0f) < 1e-3f, "Sweep endpoint 2 on box edge");
        }

        LaserBridgeEngine eng;
        LaserBridgeConfig cfg;
        cfg.arm_laser = true;
        cfg.mode = OperationalMode::Sweep;
        cfg.sweep_style = SweepStyle::Bar;
        cfg.sweep_angle_deg = 37.0f;
        cfg.sweep_laser_sparks = 16;
        cfg.sweep_time_sec = 0.5f;
        cfg.auto_sweep = false;
        eng.setConfig(cfg);
        LaserFrame f;
        eng.triggerSweep();
        // Pump frames at ~25ms intervals (stays within SafetyWatchdog 100ms silence timeout)
        for (int step = 0; step < 5; ++step) {
            eng.processFrame(&img, f);
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        eng.processFrame(&img, f);
        CHECK(countLitPoints(f) > 10, "Sweep mode emits lit bar + sparks after trigger");
        size_t spark_cnt = 0;
        for (const auto& pt : f.points) if (pt.isSpark() && !pt.isBlanked()) spark_cnt++;
        CHECK(spark_cnt > 0, "Sweep mode emits POINT_SPARK embers");
        const auto vis = eng.getShaderVisualState();
        CHECK(vis.sweep_active, "ShaderVisualState::sweep_active true in Sweep mode");
        CHECK_NEAR(vis.sweep_angle_deg, 37.0f, 1e-3, "ShaderVisualState::sweep_angle_deg synced");
        CHECK(vis.sweep_progress > 0.05f && vis.sweep_progress <= 1.0f, "Sweep progress advances after trigger");
    }

    // 5E. TraceBars mode (no 0-mirror glitch + GridBoth)
    {
        const float period = 0.30f;
        const float m_neg = TraceBarsMode::positiveMod(-0.05f, period);
        const float m_zero = TraceBarsMode::positiveMod(0.0f, period);
        const float m_pos = TraceBarsMode::positiveMod(0.05f, period);
        CHECK_NEAR(m_neg, 0.25f, 1e-4, "positiveMod(-0.05, 0.30) == 0.25 (no abs mirror glitch)");
        CHECK_NEAR(m_zero, 0.00f, 1e-4, "positiveMod(0.0, 0.30) == 0.0");
        CHECK_NEAR(m_pos, 0.05f, 1e-4, "positiveMod(0.05, 0.30) == 0.05");

        LaserBridgeEngine eng;
        LaserBridgeConfig cfg;
        cfg.arm_laser = true;
        cfg.mode = OperationalMode::TraceBars;
        cfg.threshold = 0.25f;
        cfg.bars_direction = BarsDirection::GridBoth;
        cfg.bar_width = 0.15f;
        cfg.bar_gap = 0.15f;
        eng.setConfig(cfg);
        LaserFrame f;
        eng.processFrame(&img, f);
        CHECK(countLitPoints(f) > 10, "TraceBars GridBoth emits lit points");
    }

    // 5F. Spotlight mode (wander + afterglow trail in ShaderVisualState)
    {
        LaserBridgeEngine eng;
        LaserBridgeConfig cfg;
        cfg.arm_laser = true;
        cfg.mode = OperationalMode::Spotlight;
        cfg.threshold = 0.25f;
        cfg.spot_size = 0.30f;
        cfg.spot_move_speed = 3.0f;
        cfg.spot_afterglow = 0.8f;
        eng.setConfig(cfg);

        LaserFrame f;
        eng.processFrame(&img, f);
        const auto vis1 = eng.getShaderVisualState();
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
        eng.processFrame(&img, f);
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
        eng.processFrame(&img, f);
        const auto vis2 = eng.getShaderVisualState();

        CHECK(countLitPoints(f) > 10, "Spotlight emits lit points");
        CHECK(vis2.spot_active, "ShaderVisualState::spot_active true");
        CHECK(vis2.spot_trail_count >= 2, "Spotlight accumulates afterglow trail points");
        const float moved = std::hypot(vis2.spot_x - vis1.spot_x, vis2.spot_y - vis1.spot_y);
        CHECK(moved > 1e-3f, "Spotlight center wanders over time");
    }

    // 5G. LaserCannon mode (persistent blast holes + clip reset)
    {
        LaserBridgeEngine eng;
        LaserBridgeConfig cfg;
        cfg.arm_laser = true;
        cfg.mode = OperationalMode::LaserCannon;
        cfg.threshold = 0.25f;
        cfg.cannon_shots_per_sec = 25.0f; // Fast fire for test
        cfg.cannon_hit_count = 12;
        eng.setConfig(cfg);

        LaserFrame f;
        eng.processFrame(&img, f);
        const int holes_t0 = eng.getShaderVisualState().cannon_hole_count;
        // Pump frames every 20ms (~50 FPS) so SafetyWatchdog silence timeout (100ms) does not trip
        for (int step = 0; step < 8; ++step) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            eng.processFrame(&img, f);
        }
        const auto vis_mid = eng.getShaderVisualState();
        CHECK(countLitPoints(f) > 10, "LaserCannon emits lit bolt/ripples/revealed contours");
        CHECK(vis_mid.cannon_active, "ShaderVisualState::cannon_active true");
        CHECK(vis_mid.cannon_hole_count > holes_t0 && vis_mid.cannon_hole_count >= 2,
              "LaserCannon accumulates persistent blast holes over time");

        eng.triggerClipReset();
        eng.processFrame(&img, f);
        const auto vis_reset = eng.getShaderVisualState();
        CHECK(vis_reset.cannon_hole_count == 1, "LaserCannon clip reset clears holes back to initial shot 1");
    }

    // 5H. TraceReveal mode (progressive reveal + clip reset)
    {
        LaserBridgeEngine eng;
        LaserBridgeConfig cfg;
        cfg.arm_laser = true;
        cfg.mode = OperationalMode::TraceReveal;
        cfg.threshold = 0.25f;
        cfg.reveal_pen_speed = 4.0f;
        cfg.reveal_tail_length = 0.3f;
        eng.setConfig(cfg);

        LaserFrame f;
        eng.processFrame(&img, f);
        const float prog0 = eng.getShaderVisualState().reveal_progress;
        for (int step = 0; step < 6; ++step) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            eng.processFrame(&img, f);
        }
        const auto vis_prog = eng.getShaderVisualState();
        CHECK(countLitPoints(f) > 5, "TraceReveal emits lit pen trace");
        CHECK(vis_prog.reveal_active, "ShaderVisualState::reveal_active true");
        CHECK(vis_prog.reveal_progress > prog0, "TraceReveal progress advances over time");

        eng.triggerClipReset();
        eng.processFrame(&img, f);
        const auto vis_reset = eng.getShaderVisualState();
        CHECK(vis_reset.reveal_progress < vis_prog.reveal_progress, "TraceReveal clip reset restarts progress");
    }

    endStage("All 8 modes + ShaderVisualState verified");
}

// ============================================================================
// TEST 6: Fail-Closed Safety & Watchdog
// ============================================================================
void test6_FailClosedSafetyAndWatchdog() {
    beginStage(6, "Fail-Closed Safety, 0ms Blackout, Timeout & 32x32 Hotspot");

    // 6A. Default arm_laser == false produces 0 lit points
    {
        LaserBridgeConfig def_cfg;
        CHECK(def_cfg.arm_laser == false, "Default LaserBridgeConfig::arm_laser MUST be false");
        CHECK(def_cfg.blackout == false, "Default LaserBridgeConfig::blackout MUST be false");
        CHECK(def_cfg.static_guard == true, "Default LaserBridgeConfig::static_guard MUST be true");

        LaserBridgeEngine eng;
        def_cfg.mode = OperationalMode::Grid;
        eng.setConfig(def_cfg);
        LaserFrame f;
        eng.processFrame(nullptr, f);
        CHECK(countLitPoints(f) == 0, "Disarmed default config MUST emit 0 lit points");
    }

    // 6B. blackout == true immediately blanks EVEN with video_delay_ms > 0
    {
        LaserBridgeEngine eng;
        LaserBridgeConfig cfg;
        cfg.arm_laser = true;
        cfg.blackout = false;
        cfg.mode = OperationalMode::Grid;
        cfg.video_delay_ms = 40.0f;
        eng.setConfig(cfg);

        LaserFrame f;
        // Fill delay line and wait for delayed armed frames to mature
        for (int i = 0; i < 6; ++i) {
            eng.processFrame(nullptr, f);
            std::this_thread::sleep_for(std::chrono::milliseconds(12));
        }
        CHECK(countLitPoints(f) > 0, "Armed delayed frame matures with lit points");

        // Engage blackout -> MUST blank immediately on the very next frame (0ms!)
        cfg.blackout = true;
        eng.setConfig(cfg);
        eng.processFrame(nullptr, f);
        CHECK(countLitPoints(f) == 0, "Blackout MUST immediately emit 0 lit points even with buffered delay frames");
    }

    // 6C. Silence timeout detection
    {
        SafetyWatchdog wd;
        wd.setWatchdogTimeoutMs(50);
        wd.setArmed(true);
        LaserFrame f;
        f.armed = true;
        f.points.push_back({-0.5f, 0.5f, 255, 255, 255, 0});
        f.points.push_back({ 0.5f, -0.5f, 255, 255, 255, 0});
        wd.filterAndValidateFrame(f, true);
        const uint64_t t_last = wd.getLastFrameTimeUs();
        CHECK(!wd.isTimedOut(t_last + 20000ULL, 50), "Not timed out at 20ms < 50ms");
        CHECK(wd.isTimedOut(t_last + 80000ULL, 50), "isTimedOut true at 80ms > 50ms");
        CHECK(wd.shouldOutputBeBlanked(t_last + 80000ULL), "shouldOutputBeBlanked true on silence timeout");
    }

    // 6D. 32x32 localized stationary hotspot detection (stationary burning dot caught while another shape moves!)
    {
        SafetyWatchdog wd;
        wd.setWatchdogTimeoutMs(500);
        wd.setStationaryMaxFrames(4);
        wd.setHotspotAction(HotspotAction::Blank);
        wd.setArmed(true);
        wd.setStaticGuardEnabled(true);

        LaserFrame last_f;
        for (int frame_idx = 0; frame_idx < 6; ++frame_idx) {
            LaserFrame f;
            f.armed = true;
            // Moving wide shape on left side (prevents global bounding-box hotspot!)
            const float shift_y = -0.8f + frame_idx * 0.28f;
            for (int k = 0; k < 40; ++k) {
                const float x = -0.9f + (static_cast<float>(k) / 40.0f) * 0.6f;
                f.points.push_back({x, shift_y, 0, 255, 0, 0});
            }
            // Localized stationary burning dot at (+0.65, +0.65): 36 points in one 32x32 cell
            for (int k = 0; k < 36; ++k) {
                f.points.push_back({0.65f, 0.65f, 255, 0, 0, 0});
            }
            wd.filterAndValidateFrame(f, true);
            last_f = f;
        }

        CHECK(wd.isHotspotDetected(), "32x32 localized guard MUST detect stationary burning dot despite moving shape");

        size_t moving_lit = 0;
        size_t hotdot_lit = 0;
        for (const auto& pt : last_f.points) {
            if (pt.x < 0.0f && !pt.isBlanked()) moving_lit++;
            if (pt.x > 0.5f && !pt.isBlanked()) hotdot_lit++;
        }
        CHECK(hotdot_lit == 0, "Stationary burning dot cell MUST be completely blanked");
        CHECK(moving_lit == 40, "Moving safe shape outside hot cell remains lit");
    }

    endStage("Fail-closed, 0ms delayed blackout, timeout, 32x32 localized hotspot");
}

// ============================================================================
// TEST 7: Preset Manager & AppPreferences
// ============================================================================
void test7_PresetManagerAndAppPreferences() {
    beginStage(7, "PresetManager CRUD, Atomic Overwrite, Clamping, Fail-Closed & Prefs");

    namespace fs = std::filesystem;
    const fs::path tmp_dir = fs::path("build") / "test_presets_tmp";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);

    struct ScopedDirCleanup {
        fs::path dir;
        ~ScopedDirCleanup() {
            std::error_code e;
            fs::remove_all(dir, e);
        }
    } cleanup{tmp_dir};

    PresetManager pm(tmp_dir.string());
    std::string err;
    CHECK(pm.loadDirectory(&err), "loadDirectory creates/opens temp presets dir");

    // 7A. Create/Save with arm_laser=true & out-of-range values -> verify clamping + fail-closed
    LaserBridgeConfig cfg;
    cfg.mode = OperationalMode::Spotlight;
    cfg.setSingleZone(5);
    cfg.arm_laser = true;       // MUST be stripped to false on save & load!
    cfg.scan_rate_kpps = 999;   // Clamped to 60
    cfg.intensity = 5.5f;       // Clamped to 1.0
    cfg.brightness = 9.0f;      // Clamped to +1.0
    cfg.contrast = 99.0f;       // Clamped to 3.0
    cfg.geometry.pos_x = 0.25f;
    cfg.geometry.corner_pin[0][0] = -0.8f;

    CHECK(pm.createOrSavePreset("Show Opener", cfg, &err), "createOrSavePreset succeeds");
    auto list1 = pm.listPresets();
    CHECK(list1.size() == 1 && list1[0] == "Show Opener", "listPresets returns created preset");

    auto loaded = pm.getPreset("Show Opener");
    CHECK(loaded.has_value(), "getPreset finds saved preset");
    if (loaded) {
        CHECK(loaded->config.arm_laser == false, "Fail-closed arm_laser=false enforced on save/load");
        CHECK(loaded->config.mode == OperationalMode::Spotlight, "Mode persisted");
        CHECK(loaded->config.zone == 5, "Zone persisted");
        CHECK(loaded->config.scan_rate_kpps == 60, "Out-of-range scan_rate_kpps clamped to 60");
        CHECK_NEAR(loaded->config.intensity, 1.0f, 1e-4, "Out-of-range intensity clamped to 1.0");
        CHECK_NEAR(loaded->config.brightness, 1.0f, 1e-4, "Out-of-range brightness clamped to 1.0");
        CHECK_NEAR(loaded->config.contrast, 3.0f, 1e-4, "Out-of-range contrast clamped to 3.0");
        CHECK_NEAR(loaded->config.geometry.corner_pin[0][0], -0.8f, 1e-4, "corner_pin persisted");
    }

    // 7B. Atomic overwrite (no lingering .tmp file)
    cfg.setSingleZone(7);
    CHECK(pm.createOrSavePreset("Show Opener", cfg, &err), "Atomic overwrite succeeds");
    CHECK(!fs::exists(tmp_dir / "Show Opener.json.tmp"), "No leftover .tmp file after atomic overwrite");
    auto reloaded = pm.getPreset("Show Opener");
    CHECK(reloaded.has_value() && reloaded->config.zone == 7, "Overwritten zone=7 loaded");

    // 7C. Duplicate, Rename, Export, Import (with crafted "arm_laser": true in JSON!)
    CHECK(pm.duplicatePreset("Show Opener", "Show Opener Copy", &err), "duplicatePreset succeeds");
    CHECK(pm.hasPreset("Show Opener Copy"), "Duplicate exists");
    CHECK(pm.renamePreset("Show Opener Copy", "Show Finale", &err), "renamePreset succeeds");
    CHECK(!pm.hasPreset("Show Opener Copy") && pm.hasPreset("Show Finale"), "Rename updated registry");

    const fs::path export_file = tmp_dir / "exported_test.json";
    CHECK(pm.exportPreset("Show Finale", export_file.string(), &err), "exportPreset succeeds");
    CHECK(fs::exists(export_file), "Exported file exists on disk");

    // Inject "arm_laser": true into exported JSON to verify import STILL enforces fail-closed arm_laser=false
    {
        std::ifstream ifs(export_file, std::ios::binary);
        std::ostringstream ss;
        ss << ifs.rdbuf();
        std::string txt = ss.str();
        const size_t pos = txt.find("\"arm_laser\": false");
        CHECK(pos != std::string::npos, "Serialized JSON explicitly writes arm_laser: false");
        if (pos != std::string::npos) {
            txt.replace(pos, 18, "\"arm_laser\": true ");
        }
        std::ofstream ofs(export_file, std::ios::binary | std::ios::trunc);
        ofs << txt;
    }

    std::string imported_name;
    CHECK(pm.importPreset(export_file.string(), imported_name, &err), "importPreset succeeds");
    auto imported = pm.getPreset(imported_name);
    CHECK(imported.has_value() && imported->config.arm_laser == false,
          "importPreset MUST enforce fail-closed arm_laser=false even if file says true");

    // 7D. Malformed JSON error handling
    const fs::path bad_json = tmp_dir / "malformed.json";
    {
        std::ofstream ofs(bad_json, std::ios::binary | std::ios::trunc);
        ofs << "{ \"schema_version\": 1, \"config\": { BROKEN JSON ";
    }
    std::string bad_out;
    std::string bad_err;
    CHECK(!pm.importPreset(bad_json.string(), bad_out, &bad_err), "Malformed JSON rejected");
    CHECK(!bad_err.empty(), "Malformed JSON returns descriptive error string");

    // 7E. Delete
    CHECK(pm.deletePreset("Show Opener", &err), "deletePreset succeeds");
    CHECK(!pm.hasPreset("Show Opener"), "Deleted preset removed from registry");

    // 7F. AppPreferences save/load round-trip
    AppPreferences prefs_in;
    prefs_in.last_preset = "Show Finale";
    prefs_in.window_x = 120;
    prefs_in.window_y = 80;
    prefs_in.window_w = 1600;
    prefs_in.window_h = 920;
    prefs_in.window_maximized = true;
    prefs_in.output_mode = "beyond_dll";
    prefs_in.preferred_zone = 4;
    prefs_in.udp_port = 9122;
    prefs_in.webserver_port = 8081;
    prefs_in.beyond_host = "127.0.0.1";
    prefs_in.show_blanking_paths = false;

    const fs::path prefs_path = tmp_dir / "prefs.json";
    CHECK(pm.saveAppPreferences(prefs_in, prefs_path.string(), &err), "saveAppPreferences succeeds");
    AppPreferences prefs_out;
    CHECK(pm.loadAppPreferences(prefs_path.string(), prefs_out, &err), "loadAppPreferences succeeds");
    CHECK(prefs_out.last_preset == "Show Finale", "Prefs last_preset matches");
    CHECK(prefs_out.window_w == 1600 && prefs_out.window_maximized == true, "Prefs window state matches");
    CHECK(prefs_out.preferred_zone == 4 && prefs_out.udp_port == 9122, "Prefs zone & udp_port match");
    CHECK(prefs_out.show_blanking_paths == false, "Prefs show_blanking_paths matches");

    endStage("CRUD, atomic overwrite, clamping, malformed JSON, fail-closed, prefs");
}

// ============================================================================
// TEST 8: Protocol v2 & Networking (Real Loopback UDP)
// ============================================================================
void test8_ProtocolV2AndNetworking() {
    beginStage(8, "Protocol v2 & Real Loopback UDP Transport");

#ifdef _WIN32
    WinsockSession wsa;

    // Bind raw non-blocking UDP data receiver on ephemeral loopback port (avoids colliding with live 9022)
    SOCKET data_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(data_sock != INVALID_SOCKET, "Create loopback UDP receiver socket");
    u_long nb = 1;
    ioctlsocket(data_sock, FIONBIO, &nb);

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind_addr.sin_port = 0; // OS picks free ephemeral port
    CHECK(bind(data_sock, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) == 0,
          "Bind ephemeral UDP data port");

    int addr_len = sizeof(bind_addr);
    CHECK(getsockname(data_sock, reinterpret_cast<sockaddr*>(&bind_addr), &addr_len) == 0,
          "Query bound ephemeral UDP port");
    const uint16_t data_port = ntohs(bind_addr.sin_port);

    BeyondNetAdapter net;
    CHECK(net.open("127.0.0.1", data_port), "BeyondNetAdapter open loopback");

    // 8A. Protocol v2 FRAME packet with multi-zone + all wire flags (LIT, BLANK, DWELL, CORNER, SPARK)
    LaserFrame tx_frame;
    tx_frame.frame_index = 42;
    tx_frame.timestamp_us = monotonicNowUs();
    const uint8_t zlist[3] = {1, 3, 5};
    tx_frame.setZones(zlist, 3);
    tx_frame.scan_rate_kpps = 35;
    tx_frame.intensity = 0.85f;
    tx_frame.armed = true;
    tx_frame.blackout = false;
    tx_frame.mode = OperationalMode::Sweep;
    tx_frame.source_width = 320;
    tx_frame.source_height = 180;

    tx_frame.points.push_back({-0.5f,  0.5f, 255, 0, 0, POINT_CORNER | POINT_DWELL});
    tx_frame.points.push_back({ 0.0f,  0.0f, 0, 0, 0, POINT_BLANKED});
    tx_frame.points.push_back({ 0.75f, -0.25f, 255, 180, 30, POINT_SPARK});

    CHECK(net.sendFrame(tx_frame), "BeyondNetAdapter::sendFrame loopback");

    std::vector<uint8_t> rx_buf(65536);
    int rx_n = -1;
    for (int tries = 0; tries < 25; ++tries) {
        sockaddr_in from{};
        int flen = sizeof(from);
        rx_n = recvfrom(data_sock, reinterpret_cast<char*>(rx_buf.data()), static_cast<int>(rx_buf.size()),
                        0, reinterpret_cast<sockaddr*>(&from), &flen);
        if (rx_n > 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    const size_t expected_frame_bytes = sizeof(LaserPacketHeader) + 3 * sizeof(PangolinWirePoint);
    CHECK(rx_n == static_cast<int>(expected_frame_bytes), "Received exact Protocol v2 FRAME byte size");

    double frame_latency_ms = 999.0;
    if (rx_n == static_cast<int>(expected_frame_bytes)) {
        LaserPacketHeader hdr{};
        std::memcpy(&hdr, rx_buf.data(), sizeof(hdr));
        const uint64_t rx_now = monotonicNowUs();
        frame_latency_ms = (rx_now >= hdr.timestamp_us)
            ? static_cast<double>(rx_now - hdr.timestamp_us) * 0.001
            : 0.0;

        CHECK(hdr.magic == LASERBRIDGE_MAGIC, "Header magic 'LSRB'");
        CHECK(hdr.version == LASERBRIDGE_PROTOCOL_VERSION, "Header version == 2");
        CHECK(hdr.packet_type == static_cast<uint8_t>(PacketType::FRAME), "PacketType::FRAME");
        CHECK(hdr.active_zone_count == 3 && hdr.active_zones[0] == 1 &&
              hdr.active_zones[1] == 3 && hdr.active_zones[2] == 5, "Multi-zone array preserved");
        CHECK(hdr.source_width == 320 && hdr.source_height == 180, "Source dimensions preserved");
        CHECK(hdr.mode == static_cast<uint8_t>(OperationalMode::Sweep), "Mode preserved");
        CHECK((hdr.flags & PACKET_FLAG_ARMED) != 0, "PACKET_FLAG_ARMED set");
        CHECK(hdr.point_count == 3, "Point count == 3");
        CHECK(frame_latency_ms < 50.0, "Loopback monotonic latency < 50ms");

        PangolinWirePoint wpts[3]{};
        std::memcpy(wpts, rx_buf.data() + sizeof(LaserPacketHeader), sizeof(wpts));
        const uint8_t f0 = decodeWirePointFlags(wpts[0].flags);
        const uint8_t f1 = decodeWirePointFlags(wpts[1].flags);
        const uint8_t f2 = decodeWirePointFlags(wpts[2].flags);
        CHECK((f0 & POINT_BLANKED) == 0 && (f0 & POINT_CORNER) != 0 && (f0 & POINT_DWELL) != 0,
              "Point 0 preserves CORNER|DWELL lit flags");
        CHECK((f1 & POINT_BLANKED) != 0 && wpts[1].r == 0 && wpts[1].g == 0 && wpts[1].b == 0,
              "Point 1 preserves POINT_BLANKED flag");
        CHECK((f2 & POINT_BLANKED) == 0 && (f2 & POINT_SPARK) != 0,
              "Point 2 preserves POINT_SPARK flag");
    }

    // 8B. 120x68 RGB24 PREVIEW_FRAME loopback datagram
    std::vector<uint8_t> src_rgba(320 * 180 * 4, 0);
    for (size_t i = 0; i < 320 * 180; ++i) {
        src_rgba[i * 4 + 0] = 44;
        src_rgba[i * 4 + 1] = 155;
        src_rgba[i * 4 + 2] = 222;
        src_rgba[i * 4 + 3] = 255;
    }
    CHECK(net.sendPreviewFrame(src_rgba.data(), 320, 180, 99, 120, 68, true), "sendPreviewFrame 120x68 RGB24");

    rx_n = -1;
    for (int tries = 0; tries < 25; ++tries) {
        sockaddr_in from{};
        int flen = sizeof(from);
        rx_n = recvfrom(data_sock, reinterpret_cast<char*>(rx_buf.data()), static_cast<int>(rx_buf.size()),
                        0, reinterpret_cast<sockaddr*>(&from), &flen);
        if (rx_n > 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const size_t expected_prev_bytes = sizeof(PreviewFrameHeader) + 120 * 68 * 3;
    CHECK(rx_n == static_cast<int>(expected_prev_bytes), "Received exact 120x68 RGB24 preview datagram");
    if (rx_n == static_cast<int>(expected_prev_bytes)) {
        PreviewFrameHeader ph{};
        std::memcpy(&ph, rx_buf.data(), sizeof(ph));
        CHECK(ph.magic == LASERBRIDGE_MAGIC && ph.packet_type == static_cast<uint8_t>(PacketType::PREVIEW_FRAME),
              "PreviewFrameHeader magic & type");
        CHECK(ph.width == 120 && ph.height == 68 && ph.payload_bytes == 120 * 68 * 3, "Preview dims 120x68");
        const uint8_t* p0 = rx_buf.data() + sizeof(PreviewFrameHeader);
        CHECK(p0[0] == 44 && p0[1] == 155 && p0[2] == 222, "Preview RGB24 pixel data matches");
    }

    closesocket(data_sock);

    // 8C. ControlReceiver round-trip on free high port for CONTROL_CMD, HEARTBEAT, CONFIG_SYNC, TELEMETRY
    ControlReceiver ctrl;
    uint16_t ctrl_port = 0;
    for (uint16_t cand = 19023; cand < 19060; ++cand) {
        if (ctrl.open(cand)) { ctrl_port = cand; break; }
    }
    CHECK(ctrl.isOpen() && ctrl_port != 0, "ControlReceiver bound to loopback test port");

    auto pollWait = [&](ControlReceiver::ReceivedMessage& msg) {
        for (int i = 0; i < 30; ++i) {
            if (ctrl.pollMessage(msg)) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };

    // CONTROL_CMD
    ControlCommandPacket cmd{};
    cmd.command = static_cast<uint8_t>(ControlCommandType::ZONE_SELECT);
    cmd.seq = 7;
    cmd.target_zone = 4;
    CHECK(net.sendControlCommand(cmd, "127.0.0.1", ctrl_port), "sendControlCommand loopback");
    ControlReceiver::ReceivedMessage rmsg;
    CHECK(pollWait(rmsg) && rmsg.type == PacketType::CONTROL_CMD &&
          rmsg.cmd.command == static_cast<uint8_t>(ControlCommandType::ZONE_SELECT) &&
          rmsg.cmd.target_zone == 4, "ControlReceiver decoded CONTROL_CMD");

    // HEARTBEAT
    CHECK(net.sendHeartbeat(2, ctrl_port, PACKET_FLAG_ARMED, "127.0.0.1", ctrl_port), "sendHeartbeat loopback");
    CHECK(pollWait(rmsg) && rmsg.type == PacketType::HEARTBEAT &&
          rmsg.heartbeat.sender_role == 2 && rmsg.heartbeat.reply_port == ctrl_port,
          "ControlReceiver decoded HEARTBEAT");

    // CONFIG_SYNC
    const std::string sample_json = "{\"schema_version\":1,\"config\":{\"zone\":3}}";
    CHECK(net.sendConfigSyncJson(sample_json, 11, "127.0.0.1", ctrl_port), "sendConfigSyncJson loopback");
    CHECK(pollWait(rmsg) && rmsg.type == PacketType::CONFIG_SYNC && rmsg.config_json == sample_json,
          "ControlReceiver decoded CONFIG_SYNC JSON");

    // TELEMETRY
    TelemetrySnapshot tsnap{};
    tsnap.processing_fps = 123.5f;
    tsnap.point_count = 777;
    tsnap.beyond_connected = true;
    tsnap.setBeyondVersion("Build 5500");
    CHECK(net.sendTelemetry(tsnap, 12, "127.0.0.1", ctrl_port), "sendTelemetry loopback");
    CHECK(pollWait(rmsg) && rmsg.type == PacketType::TELEMETRY &&
          rmsg.telemetry.point_count == 777 && rmsg.telemetry.beyond_connected &&
          std::string(rmsg.telemetry.beyond_version) == "Build 5500",
          "ControlReceiver decoded TELEMETRY");

    ctrl.close();
    net.close();

    std::ostringstream det;
    det << std::fixed << std::setprecision(2) << "Loopback latency=" << frame_latency_ms << "ms, 5 packet types";
    endStage(det.str());
#else
    endStage("Skipped (non-Windows)");
#endif
}

// ============================================================================
// TEST 9: Resolume Sync Client (Deterministic JSON Parsing & Fast Offline Stop)
// ============================================================================
void test9_ResolumeSyncClient() {
    beginStage(9, "Resolume Sync Client (JSON Parsing & Non-Blocking Offline Stop)");

    // 9A. Deterministic JSON parsing: BPM, phase, connected clip vs preview selected clip
    const std::string json_clip1 = R"({
      "id": 999999,
      "tempocontroller": {
        "tempo": { "bpm": { "value": 128.5 }, "phase": { "value": 0.42 } }
      },
      "layers": [{
        "clips": [
          { "id": 1001, "selected": { "value": true }, "connected": { "value": false } },
          { "id": 2002, "selected": { "value": false }, "connected": { "value": true } }
        ]
      }]
    })";

    ResolumeSyncState st;
    CHECK(ResolumeSyncClient::parseResolumeJson(json_clip1, st), "parseResolumeJson succeeds");
    CHECK_NEAR(st.bpm, 128.5f, 1e-3, "Parsed BPM == 128.5");
    CHECK_NEAR(st.phase, 0.42f, 1e-3, "Parsed phase == 0.42");
    CHECK(st.active_clip_id == 2002u, "Connected clip ID 2002 selected (ignored preview selected 1001)");
    CHECK(st.clip_triggered == true, "Initial connected clip raises clip_triggered");

    // Polling same state again with preview selection changed must NOT re-trigger
    const std::string json_preview_change = R"({
      "tempocontroller": {
        "tempo": { "bpm": { "value": 128.5 }, "phase": { "value": 0.75 } }
      },
      "layers": [{
        "clips": [
          { "id": 1005, "selected": { "value": true }, "connected": { "value": false } },
          { "id": 2002, "selected": { "value": false }, "connected": { "value": true } }
        ]
      }]
    })";
    CHECK(ResolumeSyncClient::parseResolumeJson(json_preview_change, st), "Second poll succeeds");
    CHECK(st.active_clip_id == 2002u, "Active clip unchanged when only preview selection changes");
    CHECK(st.clip_triggered == false, "Preview selection change does NOT fire clip_triggered");

    // Switching connected clip to 3003 MUST fire clip_triggered
    const std::string json_clip2 = R"({
      "tempocontroller": { "tempo": { "bpm": { "value": 132.0 }, "phase": { "value": 0.1 } } },
      "layers": [{ "clips": [
          { "id": 3003, "connected": { "value": "Connected" } }
      ] }]
    })";
    CHECK(ResolumeSyncClient::parseResolumeJson(json_clip2, st), "Clip switch poll succeeds");
    CHECK_NEAR(st.bpm, 132.0f, 1e-3, "Updated BPM == 132.0");
    CHECK(st.active_clip_id == 3003u && st.clip_triggered == true, "Clip switch to 3003 fires clip_triggered");

    // 9B. Fast non-blocking offline stop()
    ResolumeSyncClient client;
    client.start(59876); // Unused closed loopback port
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const uint64_t t0 = monotonicNowUs();
    client.stop();
    const double stop_ms = static_cast<double>(monotonicNowUs() - t0) * 0.001;
    CHECK(stop_ms < 300.0, "Offline ResolumeSyncClient::stop() must complete quickly (<300ms)");

    std::ostringstream det;
    det << std::fixed << std::setprecision(1) << "Offline stop=" << stop_ms << "ms";
    endStage(det.str());
}

// ============================================================================
// TEST 10: BEYOND SDK Integration Probe (BEYONDIO.dll)
// ============================================================================
void test10_BeyondSdkIntegrationProbe() {
    beginStage(10, "BEYOND SDK Integration Probe (BEYONDIO.dll)");

    namespace fs = std::filesystem;
    const bool dll_present = fs::exists("C:\\BEYOND5.5\\BEYONDIO.dll") ||
                             fs::exists("C:\\BEYOND\\BEYONDIO.dll") ||
                             fs::exists("BEYONDIO.dll") ||
                             fs::exists("build\\BEYONDIO.dll");

    BeyondIpcAdapter ipc;
    const bool beyond_online = ipc.open("", 0);

    // STRICT FAIL-CLOSED: open() MUST NEVER enable laser output
    CHECK(!ipc.isLaserOutputEnabled(), "BeyondIpcAdapter::open() MUST NOT enable laser output");

    if (dll_present) {
        CHECK(ipc.getDllVersion() > 0, "Loaded BEYONDIO.dll must report getDllVersion() > 0");
    }

    // Exercise blackout(), reconnect(), populateTelemetry(), and close() gracefully whether BEYOND.exe is online or offline
    TelemetrySnapshot snap{};
    ipc.populateTelemetry(snap);
    CHECK(snap.beyond_connected == beyond_online, "populateTelemetry matches beyond_online status");

    (void)ipc.blackout();
    CHECK(!ipc.isLaserOutputEnabled(), "Laser output remains disabled after blackout()");
    (void)ipc.reconnect();
    CHECK(!ipc.isLaserOutputEnabled(), "reconnect() MUST NOT enable laser output");
    ipc.close();
    CHECK(ipc.getConnectionState() == BeyondConnectionState::Disconnected, "close() transitions to Disconnected");

    std::ostringstream det;
    det << "DLL=" << (dll_present ? "Loaded" : "NotInstalled")
        << ", v" << ipc.getDllVersion()
        << ", BEYOND.exe=" << (beyond_online ? "ONLINE" : "offline");
    endStage(det.str());
}

// ============================================================================
// TEST 11: FFGL DLL Export & Parameter Audit (LoadLibraryA + plugMain)
// ============================================================================
void test11_FfglDllExportAndParameterAudit() {
    beginStage(11, "FFGL DLL Export & Parameter Audit (FFGLLaserBridge.dll)");

#ifdef _WIN32
    namespace fs = std::filesystem;
    std::string dll_path;
    const char* candidates[] = {
        "build\\FFGLLaserBridge.dll",
        "FFGLLaserBridge.dll"
    };
    for (const char* c : candidates) {
        if (fs::exists(c)) { dll_path = c; break; }
    }

    if (dll_path.empty()) {
        if (g_metrics.strict_mode) {
            CHECK(false, "FFGLLaserBridge.dll not found in strict mode");
            endStage("MISSING");
        } else {
            endStage("SKIPPED pre-build (FFGLLaserBridge.dll not built yet; re-run with --strict post-build)");
        }
        return;
    }

    // Minimal ABI-exact FFGL 2.1/2.2 definitions (no GL headers required)
    using FFUInt32 = uint32_t;
    using FFInstanceID = void*;
    union FFMixed {
        FFUInt32 UIntValue;
        void* PointerValue;
    };
    struct FFPluginInfo {
        FFUInt32 APIMajorVersion;
        FFUInt32 APIMinorVersion;
        char PluginUniqueID[4];
        char PluginName[16];
        FFUInt32 PluginType;
    };
    struct FFStringBuf {
        char* address;
        FFUInt32 maxToWrite;
    };
    struct FFGetString {
        FFUInt32 parameterNumber;
        FFStringBuf stringBuffer;
    };
    using PfnPlugMain = FFMixed(__stdcall*)(FFUInt32, FFMixed, FFInstanceID);

    constexpr FFUInt32 kFF_GET_INFO = 0;
    constexpr FFUInt32 kFF_DEINITIALISE = 2;
    constexpr FFUInt32 kFF_GET_NUM_PARAMETERS = 4;
    constexpr FFUInt32 kFF_GET_PARAMETER_NAME = 5;
    constexpr FFUInt32 kFF_GET_PARAMETER_DEFAULT = 6;
    constexpr FFUInt32 kFF_INITIALISE_V2 = 34;
    constexpr FFUInt32 kFF_GET_PARAM_GROUP = 50;
    constexpr FFUInt32 kFF_SUCCESS = 0;

    HMODULE hDll = LoadLibraryA(dll_path.c_str());
    CHECK(hDll != nullptr, "LoadLibraryA(FFGLLaserBridge.dll) succeeded");
    if (!hDll) {
        endStage("LoadLibrary failed");
        return;
    }

    auto plugMain = reinterpret_cast<PfnPlugMain>(GetProcAddress(hDll, "plugMain"));
    CHECK(plugMain != nullptr, "GetProcAddress(plugMain) succeeded");
    if (!plugMain) {
        FreeLibrary(hDll);
        endStage("Missing plugMain");
        return;
    }

    FFMixed zero{};
    zero.PointerValue = nullptr;

    // 11A. FF_GET_INFO -> UID 'LSRB', FFGL API 2.1/2.2
    FFMixed info_res = plugMain(kFF_GET_INFO, zero, nullptr);
    const auto* info = reinterpret_cast<const FFPluginInfo*>(info_res.PointerValue);
    CHECK(info != nullptr, "FF_GET_INFO returned non-null PluginInfoStruct");
    if (info) {
        CHECK(std::memcmp(info->PluginUniqueID, "LSRB", 4) == 0, "Plugin UID must be 'LSRB'");
        CHECK(info->APIMajorVersion == 2 && (info->APIMinorVersion == 1 || info->APIMinorVersion == 2),
              "FFGL API version must be 2.1 or 2.2");
    }

    // 11B. FF_INITIALISE_V2
    FFMixed init_res = plugMain(kFF_INITIALISE_V2, zero, nullptr);
    CHECK(init_res.UIntValue == kFF_SUCCESS, "FF_INITIALISE_V2 returned FF_SUCCESS");

    // 11C. All 81 parameters + names + 10 FFGL 2.2 groups
    FFMixed num_res = plugMain(kFF_GET_NUM_PARAMETERS, zero, nullptr);
    CHECK(num_res.UIntValue == 81u, "FF_GET_NUM_PARAMETERS must equal 81");

    std::set<std::string> groups;
    bool all_named = true;
    const FFUInt32 param_count = std::min<FFUInt32>(num_res.UIntValue, 128u);
    for (FFUInt32 i = 0; i < param_count; ++i) {
        FFMixed idx{};
        idx.UIntValue = i;
        FFMixed name_res = plugMain(kFF_GET_PARAMETER_NAME, idx, nullptr);
        const char* pname = reinterpret_cast<const char*>(name_res.PointerValue);
        if (!pname || pname[0] == '\0') all_named = false;

        char gbuf[64]{};
        FFGetString gs{};
        gs.parameterNumber = i;
        gs.stringBuffer.address = gbuf;
        gs.stringBuffer.maxToWrite = sizeof(gbuf) - 1;
        FFMixed g_in{};
        g_in.PointerValue = &gs;
        FFMixed g_res = plugMain(kFF_GET_PARAM_GROUP, g_in, nullptr);
        if (g_res.UIntValue == kFF_SUCCESS && gbuf[0] != '\0') {
            groups.insert(std::string(gbuf));
        }
    }
    CHECK(all_named, "All 81 FFGL parameters have non-empty names");
    CHECK(groups.size() == 10u, "FFGL parameters organized into all 10 collapsible groups");

    // 11D. Fail-closed parameter defaults: PARAM_ARM_LASER(2)=0, PARAM_BLACKOUT(3)=0, PARAM_STATIC_GUARD(4)=1
    auto getDefaultFloat = [&](FFUInt32 param_id) -> float {
        FFMixed idx{};
        idx.UIntValue = param_id;
        FFMixed res = plugMain(kFF_GET_PARAMETER_DEFAULT, idx, nullptr);
        float f = -1.0f;
        std::memcpy(&f, &res.UIntValue, sizeof(float));
        return f;
    };
    CHECK_NEAR(getDefaultFloat(2), 0.0f, 1e-5, "FFGL PARAM_ARM_LASER default MUST be 0.0 (fail-closed)");
    CHECK_NEAR(getDefaultFloat(3), 0.0f, 1e-5, "FFGL PARAM_BLACKOUT default MUST be 0.0");
    CHECK_NEAR(getDefaultFloat(4), 1.0f, 1e-5, "FFGL PARAM_STATIC_GUARD default MUST be 1.0 (ON)");

    // 11E. Clean Deinitialise & FreeLibrary
    FFMixed deinit_res = plugMain(kFF_DEINITIALISE, zero, nullptr);
    CHECK(deinit_res.UIntValue == kFF_SUCCESS, "FF_DEINITIALISE returned FF_SUCCESS");
    CHECK(FreeLibrary(hDll) != 0, "FreeLibrary(FFGLLaserBridge.dll) succeeded");

    endStage("UID=LSRB, Params=" + std::to_string(num_res.UIntValue) +
             ", Groups=" + std::to_string(groups.size()) + ", Fail-Closed OK");
#else
    endStage("Skipped (non-Windows)");
#endif
}

// ============================================================================
// TEST 12: Long-Duration Soak, Concurrency & Memory Stability (1200 frames @ 320x180)
// ============================================================================
void test12_SoakConcurrencyAndMemoryStability() {
    beginStage(12, "Long-Duration Soak (1200 frames @ 320x180), Concurrency & Memory");

    const int w = 320, h = 180;
    std::vector<uint8_t> frame_a, frame_b;
    generateSyntheticCircle(w, h, frame_a, 255, 200, 60, 0.36f, 0.48f, 0.50f);
    generateHollowRing(w, h, frame_b);
    MaskExtractor::ImageBuffer img_a{frame_a.data(), w, h, 4, w * 4};
    MaskExtractor::ImageBuffer img_b{frame_b.data(), w, h, 4, w * 4};

    LaserBridgeEngine engine;
    LaserBridgeConfig init_cfg;
    init_cfg.arm_laser = true;
    init_cfg.mode = OperationalMode::TraceClip;
    init_cfg.threshold = 0.25f;
    init_cfg.maximum_points = 1500;
    engine.setConfig(init_cfg);

    std::atomic<bool> stop_mutator{false};
    std::thread mutator([&]() {
        int iter = 0;
        while (!stop_mutator.load(std::memory_order_relaxed)) {
            const OperationalMode m = static_cast<OperationalMode>(iter % 8);
            engine.modifyConfig([&](LaserBridgeConfig& c) {
                c.arm_laser = true;
                c.mode = m;
                c.threshold = 0.20f + 0.05f * static_cast<float>(iter % 4);
                c.brightness = (iter % 2 == 0) ? 0.05f : -0.05f;
                c.geometry.rotation_deg = static_cast<float>((iter * 7) % 360) - 180.0f;
            });
            engine.updateTempoAndClip(120.0f + static_cast<float>(iter % 20),
                                      static_cast<float>(iter % 100) * 0.01f,
                                      (iter % 50) == 0);
            if ((iter % 30) == 0) engine.triggerSweep();
            if ((iter % 80) == 0) engine.triggerClipReset();
            iter++;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    LaserFrame out_frame;
    const int warmup_frames = 200;
    const int measured_frames = 1000;
    size_t mem_after_warmup = 0;
    size_t mem_after_soak = 0;

    for (int i = 0; i < warmup_frames; ++i) {
        engine.processFrame((i & 1) ? &img_a : &img_b, out_frame);
    }
    const bool mem_ok_1 = queryProcessWorkingSetBytes(mem_after_warmup);

    const uint64_t t_start = monotonicNowUs();
    size_t total_points_generated = 0;
    for (int i = 0; i < measured_frames; ++i) {
        engine.processFrame((i & 1) ? &img_a : &img_b, out_frame);
        total_points_generated += out_frame.points.size();
        (void)engine.getShaderVisualState();
        (void)engine.getTelemetrySnapshot();
    }
    const uint64_t t_end = monotonicNowUs();
    const bool mem_ok_2 = queryProcessWorkingSetBytes(mem_after_soak);

    stop_mutator.store(true, std::memory_order_relaxed);
    mutator.join();

    const double elapsed_sec = std::max(1e-6, static_cast<double>(t_end - t_start) * 1e-6);
    const double fps = static_cast<double>(measured_frames) / elapsed_sec;
    const double avg_ms = (elapsed_sec / static_cast<double>(measured_frames)) * 1000.0;

    CHECK(fps > 60.0, "320x180 soak throughput must exceed 60 FPS video rate");
    CHECK(total_points_generated > 0, "Soak generated laser points across concurrent mode switches");

    double mem_delta_mb = 0.0;
    if (mem_ok_1 && mem_ok_2) {
        const ptrdiff_t diff = static_cast<ptrdiff_t>(mem_after_soak) - static_cast<ptrdiff_t>(mem_after_warmup);
        mem_delta_mb = static_cast<double>(diff) / (1024.0 * 1024.0);
        CHECK(mem_delta_mb < 16.0, "Working set memory growth over 1000 frames must remain < 16 MB");
    }

    std::ostringstream det;
    det << std::fixed << std::setprecision(1)
        << fps << " FPS (" << std::setprecision(3) << avg_ms << " ms/f), "
        << "MemDelta=" << std::setprecision(2) << mem_delta_mb << " MB";
    endStage(det.str());
}

// ============================================================================
// TEST 13: Cursive-Blanking ("Huruf Sambung"), Frame-Wrap & UDP Blanking-Safe Regression
// ============================================================================
void test13_CursiveBlankingAndFrameWrapRegression() {
    beginStage(13, "Cursive-Blanking, Frame-Wrap & UDP Blanking-Safe Regression");

    // 13A. 8 disconnected vertical lines across tight & normal point budgets (150, 300, 500, 1500)
    //      with blank_dwell=1 (must enforce >= 2) and blank_dwell=3.
    std::vector<LaserPath> lines;
    for (int i = 0; i < 8; ++i) {
        const float x = -0.84f + static_cast<float>(i) * 0.24f;
        LaserPath p;
        p.closed = false;
        p.addPoint({x, -0.75f, 0, 255, 255, 0});
        p.addPoint({x,  0.75f, 0, 255, 255, 0});
        lines.push_back(std::move(p));
    }

    const uint32_t budgets[] = {150u, 300u, 500u, 1500u};
    const uint16_t dwells[] = {1u, 3u};

    for (uint16_t dwell : dwells) {
        for (uint32_t budget : budgets) {
            LaserBridgeConfig cfg;
            cfg.arm_laser = true;
            cfg.point_spacing = 0.02f;
            cfg.blank_dwell = dwell;
            cfg.corner_dwell = 2;
            cfg.maximum_points = budget;

            LaserFrame frame;
            GalvoOptimizer::optimizePaths(lines, cfg, frame);

            CHECK(!frame.points.empty(), "Disconnected lines frame non-empty");
            CHECK(frame.points.size() <= budget, "Point budget strictly enforced on disconnected lines");
            CHECK(frame.points.front().isBlanked(), "Frame starts with blanked lead-in dwell");
            CHECK(frame.points.back().isBlanked(), "Frame ends with blanked lead-out/wrap transit");

            // Invariant 1: ZERO cursive bridges — no two consecutive LIT points may jump across lines!
            bool any_cursive_bridge = false;
            size_t lit_count = 0;
            size_t first_lit_idx = frame.points.size();
            size_t last_lit_idx = 0;
            for (size_t i = 0; i < frame.points.size(); ++i) {
                if (!frame.points[i].isBlanked()) {
                    lit_count++;
                    if (first_lit_idx == frame.points.size()) first_lit_idx = i;
                    last_lit_idx = i;
                    if (i > 0 && !frame.points[i - 1].isBlanked()) {
                        if (std::fabs(frame.points[i].x - frame.points[i - 1].x) > 0.02f) {
                            any_cursive_bridge = true;
                        }
                    }
                }
            }
            CHECK(lit_count >= 16, "Disconnected lines preserve lit points");
            CHECK(!any_cursive_bridge, "ZERO consecutive LIT points may bridge disconnected lines");

            // Invariant 2: When budget wasn't forced into extreme fallback (budget >= 300),
            // verify >= 2 exact blanked departure/arrival dwells on every lit-to-blank / blank-to-lit edge
            // AND verify distance-scaled frame-wrap return transit steps toward first_lit_pt!
            if (budget >= 300 && first_lit_idx < last_lit_idx) {
                bool dep_arr_ok = true;
                for (size_t i = 0; i + 2 < frame.points.size(); ++i) {
                    // Departure edge: LIT -> BLANK
                    if (!frame.points[i].isBlanked() && frame.points[i + 1].isBlanked()) {
                        const auto& dep = frame.points[i];
                        if (!frame.points[i + 2].isBlanked() ||
                            frame.points[i + 1].distanceTo(dep) > 1e-4f ||
                            frame.points[i + 2].distanceTo(dep) > 1e-4f) {
                            dep_arr_ok = false;
                        }
                    }
                    // Arrival edge: BLANK -> LIT
                    if (i >= 1 && frame.points[i].isBlanked() && !frame.points[i + 1].isBlanked()) {
                        const auto& arr = frame.points[i + 1];
                        if (!frame.points[i - 1].isBlanked() ||
                            frame.points[i].distanceTo(arr) > 1e-4f ||
                            frame.points[i - 1].distanceTo(arr) > 1e-4f) {
                            dep_arr_ok = false;
                        }
                    }
                }
                CHECK(dep_arr_ok, "Every contour jump has >=2 exact blanked departure & arrival dwell points");

                const auto& first_lit = frame.points[first_lit_idx];
                const auto& last_lit = frame.points[last_lit_idx];
                const float wrap_dist = last_lit.distanceTo(first_lit);
                if (wrap_dist > 0.2f) {
                    const float end_to_start_dist = frame.points.back().distanceTo(first_lit);
                    CHECK(end_to_start_dist < wrap_dist * 0.5f,
                          "Frame-wrap blanked transit steps back toward first_frame_pt");
                }
            }
        }
    }

    // 13B. Extreme overload fallback guard: 50 disconnected lines at maximum_points=80
    {
        std::vector<LaserPath> many_lines;
        for (int i = 0; i < 50; ++i) {
            const float x = -0.95f + static_cast<float>(i) * (1.90f / 49.0f);
            LaserPath p;
            p.closed = false;
            p.addPoint({x, -0.5f, 255, 255, 255, 0});
            p.addPoint({x,  0.5f, 255, 255, 255, 0});
            many_lines.push_back(std::move(p));
        }

        LaserBridgeConfig cfg;
        cfg.arm_laser = true;
        cfg.point_spacing = 0.05f;
        cfg.blank_dwell = 2;
        cfg.maximum_points = 80;

        LaserFrame frame;
        GalvoOptimizer::optimizePaths(many_lines, cfg, frame);
        CHECK(frame.points.size() <= 80u, "Extreme overload strictly respects maximum_points=80");
        CHECK(frame.points.back().isBlanked(), "Extreme overload fallback ends blanked");

        bool any_bridge = false;
        for (size_t i = 1; i < frame.points.size(); ++i) {
            if (!frame.points[i].isBlanked() && !frame.points[i - 1].isBlanked()) {
                if (std::fabs(frame.points[i].x - frame.points[i - 1].x) > 0.01f) {
                    any_bridge = true;
                }
            }
        }
        CHECK(!any_bridge, "Extreme overload fallback guard NEVER bridges two lit contours across blanking");
    }

    // 13C. BeyondNetAdapter UDP transport: kMaxUdpPoints == 4096 + blanking-safe >4096 fallback
    CHECK(BeyondNetAdapter::kMaxUdpPoints == 4096u, "BeyondNetAdapter::kMaxUdpPoints raised to 4096");

#ifdef _WIN32
    WinsockSession wsa;
    SOCKET rx_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    CHECK(rx_sock != INVALID_SOCKET, "Create loopback socket for UDP blanking regression");
    u_long nb = 1;
    ioctlsocket(rx_sock, FIONBIO, &nb);
    int rcv_buf = 1024 * 1024;
    setsockopt(rx_sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcv_buf), sizeof(rcv_buf));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    CHECK(bind(rx_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "Bind loopback UDP port");
    int alen = sizeof(addr);
    getsockname(rx_sock, reinterpret_cast<sockaddr*>(&addr), &alen);
    const uint16_t test_port = ntohs(addr.sin_port);

    BeyondNetAdapter net;
    CHECK(net.open("127.0.0.1", test_port), "Open BeyondNetAdapter for blanking regression");

    auto recvDatagram = [&](std::vector<uint8_t>& buf) -> int {
        for (int t = 0; t < 30; ++t) {
            sockaddr_in from{};
            int flen = sizeof(from);
            int n = recvfrom(rx_sock, reinterpret_cast<char*>(buf.data()), static_cast<int>(buf.size()),
                             0, reinterpret_cast<sockaddr*>(&from), &flen);
            if (n > 0) return n;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return -1;
    };

    std::vector<uint8_t> rx_buf(65536);

    // Sub-test 1: 3000-point frame (< 4096) arrives lossless without any downsampling
    {
        LaserFrame f3k;
        f3k.armed = true;
        f3k.frame_index = 101;
        f3k.timestamp_us = monotonicNowUs();
        f3k.points.reserve(3000);
        for (int i = 0; i < 3000; ++i) {
            const bool is_gap = ((i % 300) == 299);
            const float x = -0.8f + static_cast<float>(i / 300) * 0.18f;
            const float y = -0.5f + static_cast<float>(i % 300) / 300.0f;
            f3k.points.push_back({x, y, is_gap ? uint8_t(0) : uint8_t(255), 0, 0,
                                  is_gap ? uint8_t(POINT_BLANKED) : uint8_t(0)});
        }
        CHECK(net.sendFrame(f3k), "Send 3000-point frame over UDP (within 4096 cap)");
        const int n = recvDatagram(rx_buf);
        CHECK(n == static_cast<int>(sizeof(LaserPacketHeader) + 3000 * sizeof(PangolinWirePoint)),
              "3000-point UDP datagram received lossless without downsampling");
    }

    // Sub-test 2: 5000-point frame (> 4096 fallback) with 1-point blanked gaps between 10 clusters
    {
        LaserFrame f5k;
        f5k.armed = true;
        f5k.frame_index = 102;
        f5k.timestamp_us = monotonicNowUs();
        f5k.points.reserve(5000);
        for (int c = 0; c < 10; ++c) {
            const float x = -0.9f + static_cast<float>(c) * 0.20f;
            for (int j = 0; j < 499; ++j) {
                const float y = -0.6f + static_cast<float>(j) * (1.2f / 498.0f);
                f5k.points.push_back({x, y, 0, 255, 180, 0});
            }
            // Single blanked separator point between clusters
            f5k.points.push_back({x, 0.6f, 0, 0, 0, POINT_BLANKED});
        }
        CHECK(net.sendFrame(f5k), "Send 5000-point frame triggering UDP blanking-safe fallback");
        const int n = recvDatagram(rx_buf);
        CHECK(n == static_cast<int>(sizeof(LaserPacketHeader) + 4096 * sizeof(PangolinWirePoint)),
              "5000-point UDP fallback emits 4096 wire points");
        if (n == static_cast<int>(sizeof(LaserPacketHeader) + 4096 * sizeof(PangolinWirePoint))) {
            const auto* wpts = reinterpret_cast<const PangolinWirePoint*>(rx_buf.data() + sizeof(LaserPacketHeader));
            bool udp_bridge = false;
            for (size_t i = 1; i < 4096; ++i) {
                const bool prev_lit = (wpts[i - 1].flags & WIRE_PT_LIT) != 0;
                const bool cur_lit = (wpts[i].flags & WIRE_PT_LIT) != 0;
                if (prev_lit && cur_lit) {
                    const float dx = std::fabs(static_cast<float>(wpts[i].x - wpts[i - 1].x) / 32767.0f);
                    if (dx > 0.05f) udp_bridge = true;
                }
            }
            CHECK(!udp_bridge, "UDP >4096 fallback sampling NEVER bridges disconnected clusters with a lit line");
        }
    }

    net.close();
    closesocket(rx_sock);
#endif

    endStage("0 cursive bridges across budgets 80..1500, frame-wrap transit & UDP 4096/5000 safe");
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--strict") == 0) {
            g_metrics.strict_mode = true;
        }
    }

    Logger::instance().setConsoleOutputEnabled(false);

    std::cout << "====================================================================\n";
    std::cout << "  LaserBridge Pro Automated Verification & QA Test Suite (13 Stages)\n";
    std::cout << "====================================================================\n\n";

    test1_ImageConditioningAndMaskExtraction();
    test2_Vectorizer();
    test3_GeometryTransformAndHomography();
    test4_GalvoOptimizer();
    test5_AllOperationalModesAndShaderVisualState();
    test6_FailClosedSafetyAndWatchdog();
    test7_PresetManagerAndAppPreferences();
    test8_ProtocolV2AndNetworking();
    test9_ResolumeSyncClient();
    test10_BeyondSdkIntegrationProbe();
    test11_FfglDllExportAndParameterAudit();
    test12_SoakConcurrencyAndMemoryStability();
    test13_CursiveBlankingAndFrameWrapRegression();

    std::cout << "\n====================================================================\n";
    std::cout << "  SUMMARY: Stages " << g_metrics.stages_passed << "/"
              << (g_metrics.stages_passed + g_metrics.stages_failed)
              << " PASSED | Checks: " << g_metrics.checks_passed << " passed, "
              << g_metrics.checks_failed << " failed\n";
    std::cout << "====================================================================\n";

    return (g_metrics.checks_failed == 0 && g_metrics.stages_failed == 0) ? 0 : 1;
}
