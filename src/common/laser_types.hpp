#pragma once

#include <cstdint>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <vector>
#include <string>
#include <algorithm>
#include <chrono>

namespace laserbridge {

// Shared monotonic microsecond clock across all producers, consumers, and transports.
inline uint64_t monotonicNowUs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

// Status flags for laser points
enum LaserPointFlags : uint8_t {
    POINT_BLANKED   = 0x01,  // Laser off / transit move
    POINT_DWELL     = 0x02,  // Stationary dwell point (corner or beam runner)
    POINT_CORNER    = 0x04,  // Detected corner vertex
    POINT_SPARK     = 0x08   // Dynamic ember/spark point
};

// Observable operational modes
enum class OperationalMode : int {
    TraceClip = 0,
    Grid = 1,
    BeamRunners = 2,
    Sweep = 3,
    TraceBars = 4,
    Spotlight = 5,
    LaserCannon = 6,
    TraceReveal = 7
};

// Edge extraction methods
enum class ExtractionMode : int {
    Luma = 0,
    Alpha = 1,
    Edges = 2
};

// Color assignment strategies
enum class ColorMode : int {
    ClipColor = 0,
    FixedColor = 1,
    FixedWhite = 2
};

// Musical beat synchronization divisions
enum class BeatDivision : int {
    Off = 0,
    Div4Bars = 1,
    Div2Bars = 2,
    Div1Bar = 3,
    Div1_2 = 4,
    Div1_4 = 5,
    Div1_8 = 6,
    Div1_16 = 7
};

// Direction of raster bars
enum class BarsDirection : int {
    Left = 0,
    Right = 1,
    Top = 2,
    Bottom = 3,
    GridBoth = 4
};

// Sweep action
enum class SweepAction : int {
    Erase = 0,
    Reveal = 1
};

// Sweep style
enum class SweepStyle : int {
    Bar = 0,
    Trace = 1
};

// Video trail styles
enum class VideoTrailStyle : int {
    None = 0,
    Glow = 1,
    Sparks = 2,
    GlowSparks = 3
};

// Trace reveal draw order / side
enum class DrawOrder : int {
    Left = 0,
    Right = 1,
    Top = 2,
    Bottom = 3
};

// Beam Runners motion direction
enum class RunnerDirection : uint8_t {
    FreeRun = 0,
    LeftToRight = 1,
    TopToBottom = 2,
    CenterOut = 3,
    CenterIn = 4
};

// Normalized laser point coordinates [-1.0f, +1.0f]
struct LaserPoint {
    float x = 0.0f;
    float y = 0.0f;
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t flags = 0;

    bool isBlanked() const { return (flags & POINT_BLANKED) != 0; }
    void setBlanked(bool b_val) {
        if (b_val) flags |= POINT_BLANKED;
        else flags &= ~POINT_BLANKED;
    }

    bool isDwell() const { return (flags & POINT_DWELL) != 0; }
    void setDwell(bool d) {
        if (d) flags |= POINT_DWELL;
        else flags &= ~POINT_DWELL;
    }

    bool isCorner() const { return (flags & POINT_CORNER) != 0; }
    void setCorner(bool c) {
        if (c) flags |= POINT_CORNER;
        else flags &= ~POINT_CORNER;
    }

    bool isSpark() const { return (flags & POINT_SPARK) != 0; }
    void setSpark(bool s) {
        if (s) flags |= POINT_SPARK;
        else flags &= ~POINT_SPARK;
    }

    // Distance to another point
    float distanceTo(const LaserPoint& other) const {
        float dx = x - other.x;
        float dy = y - other.y;
        return std::sqrt(dx * dx + dy * dy);
    }
};

// A contiguous polyline or closed contour of laser points
struct LaserPath {
    std::vector<LaserPoint> points;
    bool closed = true;

    size_t size() const { return points.size(); }
    bool empty() const { return points.empty(); }
    void clear() { points.clear(); }
    void addPoint(const LaserPoint& pt) { points.push_back(pt); }
};

// 2D affine + 4-corner perspective warp transform in normalized [-1, +1] laser space
struct GeometryTransform {
    float pos_x = 0.0f;            // -1.0 to +1.0
    float pos_y = 0.0f;            // -1.0 to +1.0
    float scale_x = 1.0f;          // 0.05 to 3.0
    float scale_y = 1.0f;          // 0.05 to 3.0
    bool uniform_scale = true;
    float rotation_deg = 0.0f;     // -180.0 to +180.0
    bool aspect_lock = true;
    float aspect_ratio = 1.0f;     // 0.25 to 4.0
    bool flip_x = false;
    bool flip_y = false;

    // 4-corner pin targets (TL, TR, BR, BL) in normalized [-1, +1] space.
    // Default identity quad: {-1,-1}, {1,-1}, {1,1}, {-1,1}
    float corner_pin[4][2] = {
        {-1.0f, -1.0f},
        { 1.0f, -1.0f},
        { 1.0f,  1.0f},
        {-1.0f,  1.0f}
    };

    bool isCornerPinIdentity() const {
        constexpr float kDefault[4][2] = {
            {-1.0f, -1.0f},
            { 1.0f, -1.0f},
            { 1.0f,  1.0f},
            {-1.0f,  1.0f}
        };
        for (int i = 0; i < 4; ++i) {
            if (std::fabs(corner_pin[i][0] - kDefault[i][0]) > 1e-5f ||
                std::fabs(corner_pin[i][1] - kDefault[i][1]) > 1e-5f) {
                return false;
            }
        }
        return true;
    }

    bool isIdentity() const {
        if (std::fabs(pos_x) > 1e-5f || std::fabs(pos_y) > 1e-5f) return false;
        if (std::fabs(scale_x - 1.0f) > 1e-5f || std::fabs(scale_y - 1.0f) > 1e-5f) return false;
        if (std::fabs(rotation_deg) > 1e-5f) return false;
        if (!aspect_lock && std::fabs(aspect_ratio - 1.0f) > 1e-5f) return false;
        if (std::fabs(aspect_ratio - 1.0f) > 1e-5f) return false;
        if (flip_x || flip_y) return false;
        return isCornerPinIdentity();
    }

    void reset() {
        pos_x = 0.0f;
        pos_y = 0.0f;
        scale_x = 1.0f;
        scale_y = 1.0f;
        uniform_scale = true;
        rotation_deg = 0.0f;
        aspect_lock = true;
        aspect_ratio = 1.0f;
        flip_x = false;
        flip_y = false;
        corner_pin[0][0] = -1.0f; corner_pin[0][1] = -1.0f;
        corner_pin[1][0] =  1.0f; corner_pin[1][1] = -1.0f;
        corner_pin[2][0] =  1.0f; corner_pin[2][1] =  1.0f;
        corner_pin[3][0] = -1.0f; corner_pin[3][1] =  1.0f;
    }

    void clampValues() {
        pos_x = std::clamp(pos_x, -1.0f, 1.0f);
        pos_y = std::clamp(pos_y, -1.0f, 1.0f);
        scale_x = std::clamp(scale_x, 0.05f, 3.0f);
        scale_y = std::clamp(scale_y, 0.05f, 3.0f);
        if (uniform_scale) scale_y = scale_x;
        rotation_deg = std::clamp(rotation_deg, -180.0f, 180.0f);
        aspect_ratio = std::clamp(aspect_ratio, 0.25f, 4.0f);
        for (int i = 0; i < 4; ++i) {
            corner_pin[i][0] = std::clamp(corner_pin[i][0], -1.5f, 1.5f);
            corner_pin[i][1] = std::clamp(corner_pin[i][1], -1.5f, 1.5f);
        }
    }
};

// Region-of-interest crop / routing box in normalized [0..1] input image space
struct MappingRegion {
    uint32_t id = 1;
    char name[32] = "Region 1";
    bool enabled = true;
    float x = 0.0f;          // Normalized left [0..1]
    float y = 0.0f;          // Normalized top [0..1]
    float w = 1.0f;          // Normalized width [0..1]
    float h = 1.0f;          // Normalized height [0..1]
    uint16_t target_zone = 0; // 0 = use global zone

    void setName(const char* n) {
        if (!n) return;
        std::strncpy(name, n, sizeof(name) - 1);
        name[sizeof(name) - 1] = '\0';
    }

    void clampValues() {
        x = std::clamp(x, 0.0f, 0.99f);
        y = std::clamp(y, 0.0f, 0.99f);
        w = std::clamp(w, 0.01f, 1.0f - x);
        h = std::clamp(h, 0.01f, 1.0f - y);
        if (target_zone > 32) target_zone = 32;
    }
};

// Per-BEYOND-zone geometric calibration & intensity trim
struct ZoneCalibration {
    uint16_t zone_index = 1;
    bool enabled = true;
    float intensity_scale = 1.0f; // 0.0 to 1.0
    GeometryTransform transform;

    void clampValues() {
        zone_index = std::clamp<uint16_t>(zone_index, 1, 32);
        intensity_scale = std::clamp(intensity_scale, 0.0f, 1.0f);
        transform.clampValues();
    }
};

// A complete laser output frame destined for one or more projection zones
struct LaserFrame {
    uint32_t frame_index = 0;
    uint64_t timestamp_us = 0;
    uint16_t zone_index = 1;          // Primary zone 1 to 32
    uint8_t active_zones[16] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t active_zone_count = 1;
    uint16_t scan_rate_kpps = 30;     // 8 to 40 kpps
    float intensity = 1.0f;           // 0.0 to 1.0
    bool armed = false;               // Fail-closed default
    bool blackout = false;            // Explicit emergency/operator blackout
    uint16_t source_width = 0;
    uint16_t source_height = 0;
    OperationalMode mode = OperationalMode::TraceClip;
    std::vector<LaserPoint> points;

    void clear() {
        points.clear();
    }

    size_t totalPoints() const {
        return points.size();
    }

    void setSingleZone(uint16_t z) {
        uint8_t clamped = static_cast<uint8_t>(std::clamp<uint16_t>(z, 1, 32));
        zone_index = clamped;
        std::memset(active_zones, 0, sizeof(active_zones));
        active_zones[0] = clamped;
        active_zone_count = 1;
    }

    void setZones(const uint8_t* zones, uint8_t count) {
        std::memset(active_zones, 0, sizeof(active_zones));
        uint8_t out_n = 0;
        if (zones) {
            for (uint8_t i = 0; i < count && out_n < 16; ++i) {
                if (zones[i] >= 1 && zones[i] <= 32) {
                    active_zones[out_n++] = zones[i];
                }
            }
        }
        if (out_n == 0) {
            active_zones[0] = static_cast<uint8_t>(std::clamp<uint16_t>(zone_index, 1, 32));
            out_n = 1;
        }
        active_zone_count = out_n;
        zone_index = active_zones[0];
    }
};

// Complete parameter state of the LaserBridge engine
struct LaserBridgeConfig {
    // Mode
    OperationalMode mode = OperationalMode::TraceClip;

    // Output & Scanner group (FAIL-CLOSED DEFAULTS)
    uint16_t zone = 1;                  // Primary zone 1-32
    uint8_t target_zones[16] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t target_zone_count = 1;
    bool arm_laser = false;             // Fail-closed: MUST be explicitly armed
    bool blackout = false;              // Immediate hard blanking gate
    bool static_guard = true;           // Anti-hotspot stationary beam guard
    float intensity = 1.0f;             // 0.0 - 1.0
    ColorMode color_mode = ColorMode::ClipColor;
    uint8_t fixed_color[3] = {0, 255, 128};
    uint16_t scan_rate_kpps = 30;       // 8 - 40 kpps
    float point_spacing = 0.035f;       // Distance between interpolated points
    float corner_angle_deg = 45.0f;     // Threshold to detect corners
    uint16_t corner_dwell = 4;          // Points to linger on corners
    uint16_t blank_dwell = 4;           // Points to blank before/after jump
    uint32_t maximum_points = 2000;     // Hard limit per frame
    float video_delay_ms = 0.0f;        // Offset in milliseconds (-200ms to +500ms)

    // Image Conditioning group
    float brightness = 0.0f;            // -1.0 to +1.0
    float contrast = 1.0f;              // 0.0 to 3.0
    bool invert_mask = false;

    // Edge Detection & Mask group
    ExtractionMode extract_from = ExtractionMode::Luma;
    float threshold = 0.5f;             // 0.0 - 1.0
    bool color_key = false;
    uint8_t key_color[3] = {0, 255, 0};
    float key_tolerance_deg = 30.0f;    // Hue tolerance in degrees
    bool key_white = false;
    float min_shape_size = 0.01f;       // Minimum normalized perimeter / area
    float smoothing = 0.005f;           // Douglas-Peucker epsilon
    uint16_t max_shapes = 16;           // Max concurrent contours
    bool show_mask = false;             // Diagnostic video override

    // Beam Runners group
    uint16_t runner_count = 4;          // Number of simultaneous beams
    uint8_t runner_direction = 0;       // 0=Free, 1=LR, 2=TB, 3=CenterOut, 4=CenterIn
    float runner_speed = 1.0f;
    float runner_tail = 0.35f;          // 0.0 - 1.0 fading comet tail
    float runner_spread = 0.2f;         // 0.0 - 1.0 per-beam speed variance
    BeatDivision runner_sync = BeatDivision::Off;

    // Sweep group
    SweepAction sweep_action = SweepAction::Erase;
    SweepStyle sweep_style = SweepStyle::Bar;
    float sweep_time_sec = 2.0f;
    float sweep_angle_deg = 0.0f;       // 0 - 360 degrees
    float sweep_trail_length = 0.2f;
    float sweep_bar_glow = 1.0f;
    uint16_t sweep_laser_sparks = 0;    // Real laser spark embers
    bool auto_sweep = true;             // Auto-fire on Resolume clip trigger
    bool fire_sweep_trigger = false;    // Manual fire event
    BeatDivision sweep_sync = BeatDivision::Off;

    // Video Trail group
    VideoTrailStyle trail_style = VideoTrailStyle::None;
    float trail_amount = 0.5f;
    float spark_density = 0.5f;
    float spark_size = 0.02f;
    float spark_gravity = 0.8f;
    float spark_fade = 0.8f;
    uint8_t trail_color[3] = {255, 120, 20};

    // Trace Bars group
    BarsDirection bars_direction = BarsDirection::Left;
    float bar_width = 0.1f;
    float bar_gap = 0.2f;
    float bar_speed = 1.0f;
    BeatDivision bars_sync = BeatDivision::Off;

    // Spotlight group
    float spot_size = 0.25f;            // Radius
    float spot_move_range = 0.6f;
    float spot_move_speed = 1.0f;
    float spot_randomness = 0.5f;       // 0=circular, 1=chaotic
    float spot_afterglow = 0.5f;
    float spot_rim_glow = 0.6f;
    bool spot_white = true;
    uint8_t spot_color[3] = {0, 210, 255};
    BeatDivision spot_sync = BeatDivision::Off;

    // Laser Cannon group
    float cannon_shots_per_sec = 4.0f;
    float cannon_fire_chaos = 0.0f;     // 0=metronomic, 1=jitter
    uint16_t cannon_hit_count = 16;     // Hits to fully reveal clip
    float cannon_ripple_intensity = 1.0f;
    uint8_t cannon_ripple_color[3] = {0, 255, 255};
    uint8_t cannon_ripple_tint[3] = {0, 210, 255};
    BeatDivision cannon_sync = BeatDivision::Off;

    // Trace Reveal group
    DrawOrder reveal_draw_order = DrawOrder::Left;
    float reveal_pen_speed = 1.0f;
    float reveal_tail_length = 0.25f;
    BeatDivision reveal_sync = BeatDivision::Off;

    // Geometry & Mapping Workspace
    GeometryTransform geometry;
    std::vector<MappingRegion> regions;
    std::vector<ZoneCalibration> zone_calibrations;

    // Network & Connection
    uint16_t webserver_port = 8080;
    std::string beyond_host = "127.0.0.1";
    uint16_t beyond_port = 9022;

    // Keep single primary zone and target_zones[] synchronized
    void syncPrimaryZone() {
        zone = std::clamp<uint16_t>(zone, 1, 32);
        if (target_zone_count == 0 || target_zone_count > 16) {
            std::memset(target_zones, 0, sizeof(target_zones));
            target_zones[0] = static_cast<uint8_t>(zone);
            target_zone_count = 1;
        } else {
            // Ensure first zone matches primary zone when single-zone mode
            if (target_zone_count == 1) {
                target_zones[0] = static_cast<uint8_t>(zone);
            } else {
                zone = std::clamp<uint16_t>(target_zones[0], 1, 32);
            }
        }
    }

    void setSingleZone(uint16_t z) {
        zone = std::clamp<uint16_t>(z, 1, 32);
        std::memset(target_zones, 0, sizeof(target_zones));
        target_zones[0] = static_cast<uint8_t>(zone);
        target_zone_count = 1;
    }

    void setTargetZones(const uint8_t* zones, uint8_t count) {
        std::memset(target_zones, 0, sizeof(target_zones));
        uint8_t out_n = 0;
        if (zones) {
            for (uint8_t i = 0; i < count && out_n < 16; ++i) {
                if (zones[i] >= 1 && zones[i] <= 32) {
                    bool dup = false;
                    for (uint8_t j = 0; j < out_n; ++j) {
                        if (target_zones[j] == zones[i]) { dup = true; break; }
                    }
                    if (!dup) target_zones[out_n++] = zones[i];
                }
            }
        }
        if (out_n == 0) {
            target_zones[0] = static_cast<uint8_t>(std::clamp<uint16_t>(zone, 1, 32));
            out_n = 1;
        }
        target_zone_count = out_n;
        zone = target_zones[0];
    }

    void clampAndSanitize() {
        int m = static_cast<int>(mode);
        mode = static_cast<OperationalMode>(std::clamp(m, 0, 7));
        zone = std::clamp<uint16_t>(zone, 1, 32);
        syncPrimaryZone();

        intensity = std::clamp(intensity, 0.0f, 1.0f);
        color_mode = static_cast<ColorMode>(std::clamp(static_cast<int>(color_mode), 0, 2));
        scan_rate_kpps = std::clamp<uint16_t>(scan_rate_kpps, 8, 60);
        point_spacing = std::clamp(point_spacing, 0.002f, 0.5f);
        corner_angle_deg = std::clamp(corner_angle_deg, 5.0f, 175.0f);
        corner_dwell = std::clamp<uint16_t>(corner_dwell, 0, 32);
        blank_dwell = std::clamp<uint16_t>(blank_dwell, 0, 32);
        maximum_points = std::clamp<uint32_t>(maximum_points, 50, 8192);
        video_delay_ms = std::clamp(video_delay_ms, -200.0f, 500.0f);

        brightness = std::clamp(brightness, -1.0f, 1.0f);
        contrast = std::clamp(contrast, 0.0f, 3.0f);

        extract_from = static_cast<ExtractionMode>(std::clamp(static_cast<int>(extract_from), 0, 2));
        threshold = std::clamp(threshold, 0.0f, 1.0f);
        key_tolerance_deg = std::clamp(key_tolerance_deg, 1.0f, 180.0f);
        min_shape_size = std::clamp(min_shape_size, 0.0f, 2.0f);
        smoothing = std::clamp(smoothing, 0.0001f, 0.25f);
        max_shapes = std::clamp<uint16_t>(max_shapes, 1, 128);

        runner_count = std::clamp<uint16_t>(runner_count, 1, 32);
        runner_direction = std::min<uint8_t>(runner_direction, 4);
        runner_speed = std::clamp(runner_speed, 0.0f, 10.0f);
        runner_tail = std::clamp(runner_tail, 0.0f, 1.0f);
        runner_spread = std::clamp(runner_spread, 0.0f, 1.0f);
        runner_sync = static_cast<BeatDivision>(std::clamp(static_cast<int>(runner_sync), 0, 7));

        sweep_action = static_cast<SweepAction>(std::clamp(static_cast<int>(sweep_action), 0, 1));
        sweep_style = static_cast<SweepStyle>(std::clamp(static_cast<int>(sweep_style), 0, 1));
        sweep_time_sec = std::clamp(sweep_time_sec, 0.1f, 30.0f);
        sweep_angle_deg = std::clamp(sweep_angle_deg, 0.0f, 360.0f);
        sweep_trail_length = std::clamp(sweep_trail_length, 0.0f, 1.0f);
        sweep_bar_glow = std::clamp(sweep_bar_glow, 0.0f, 2.0f);
        sweep_laser_sparks = std::clamp<uint16_t>(sweep_laser_sparks, 0, 256);
        sweep_sync = static_cast<BeatDivision>(std::clamp(static_cast<int>(sweep_sync), 0, 7));

        trail_style = static_cast<VideoTrailStyle>(std::clamp(static_cast<int>(trail_style), 0, 3));
        trail_amount = std::clamp(trail_amount, 0.0f, 1.0f);
        spark_density = std::clamp(spark_density, 0.0f, 1.0f);
        spark_size = std::clamp(spark_size, 0.001f, 0.2f);
        spark_gravity = std::clamp(spark_gravity, 0.0f, 3.0f);
        spark_fade = std::clamp(spark_fade, 0.0f, 2.0f);

        bars_direction = static_cast<BarsDirection>(std::clamp(static_cast<int>(bars_direction), 0, 4));
        bar_width = std::clamp(bar_width, 0.02f, 1.0f);
        bar_gap = std::clamp(bar_gap, 0.02f, 1.0f);
        bar_speed = std::clamp(bar_speed, 0.0f, 10.0f);
        bars_sync = static_cast<BeatDivision>(std::clamp(static_cast<int>(bars_sync), 0, 7));

        spot_size = std::clamp(spot_size, 0.05f, 0.9f);
        spot_move_range = std::clamp(spot_move_range, 0.0f, 1.0f);
        spot_move_speed = std::clamp(spot_move_speed, 0.0f, 10.0f);
        spot_randomness = std::clamp(spot_randomness, 0.0f, 1.0f);
        spot_afterglow = std::clamp(spot_afterglow, 0.0f, 5.0f);
        spot_rim_glow = std::clamp(spot_rim_glow, 0.0f, 2.0f);
        spot_sync = static_cast<BeatDivision>(std::clamp(static_cast<int>(spot_sync), 0, 7));

        cannon_shots_per_sec = std::clamp(cannon_shots_per_sec, 0.25f, 30.0f);
        cannon_fire_chaos = std::clamp(cannon_fire_chaos, 0.0f, 1.0f);
        cannon_hit_count = std::clamp<uint16_t>(cannon_hit_count, 1, 128);
        cannon_ripple_intensity = std::clamp(cannon_ripple_intensity, 0.0f, 2.0f);
        cannon_sync = static_cast<BeatDivision>(std::clamp(static_cast<int>(cannon_sync), 0, 7));

        reveal_draw_order = static_cast<DrawOrder>(std::clamp(static_cast<int>(reveal_draw_order), 0, 3));
        reveal_pen_speed = std::clamp(reveal_pen_speed, 0.05f, 10.0f);
        reveal_tail_length = std::clamp(reveal_tail_length, 0.0f, 1.0f);
        reveal_sync = static_cast<BeatDivision>(std::clamp(static_cast<int>(reveal_sync), 0, 7));

        geometry.clampValues();
        for (auto& r : regions) r.clampValues();
        for (auto& zc : zone_calibrations) zc.clampValues();

        if (webserver_port == 0) webserver_port = 8080;
        if (beyond_port == 0) beyond_port = 9022;
        if (beyond_host.empty()) beyond_host = "127.0.0.1";
    }
};

// Real-time performance, safety, and connection telemetry snapshot (POD-friendly)
struct TelemetrySnapshot {
    float input_fps = 0.0f;
    float processing_fps = 0.0f;
    float output_fps = 0.0f;
    float processing_latency_ms = 0.0f;
    float transport_latency_ms = 0.0f;

    uint32_t point_count = 0;
    uint32_t lit_points = 0;
    uint32_t blank_points = 0;
    uint32_t dwell_points = 0;
    uint32_t max_points = 2000;

    float scanner_load_pct = 0.0f;
    float cpu_usage_pct = 0.0f;
    uint64_t dropped_frames = 0;

    bool beyond_connected = false;
    char beyond_version[32] = "";
    uint16_t beyond_zone_count = 0;
    uint16_t beyond_projector_count = 0;

    bool resolume_connected = false;
    float resolume_bpm = 120.0f;
    uint16_t resolume_source_w = 0;
    uint16_t resolume_source_h = 0;

    bool armed = false;
    bool blackout_active = false;
    bool static_guard_active = false;
    char last_error[128] = "";

    void setBeyondVersion(const char* ver) {
        if (!ver) { beyond_version[0] = '\0'; return; }
        std::strncpy(beyond_version, ver, sizeof(beyond_version) - 1);
        beyond_version[sizeof(beyond_version) - 1] = '\0';
    }

    void setLastError(const char* err) {
        if (!err) { last_error[0] = '\0'; return; }
        std::strncpy(last_error, err, sizeof(last_error) - 1);
        last_error[sizeof(last_error) - 1] = '\0';
    }
};

} // namespace laserbridge
