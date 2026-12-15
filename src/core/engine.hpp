#pragma once

#include "../common/laser_types.hpp"
#include "../common/safety.hpp"
#include "../common/ring_buffer.hpp"
#include "mask_extractor.hpp"
#include "vectorizer.hpp"
#include "geometry_transform.hpp"
#include "galvo_optimizer.hpp"
#include "modes/grid_mode.hpp"
#include "modes/trace_clip_mode.hpp"
#include "modes/beam_runners_mode.hpp"
#include "modes/sweep_mode.hpp"
#include "modes/trace_bars_mode.hpp"
#include "modes/spotlight_mode.hpp"
#include "modes/laser_cannon_mode.hpp"
#include "modes/trace_reveal_mode.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <algorithm>

namespace laserbridge {

// Synchronized visual state for FFGL video shaders & Desktop Studio canvas (POD-friendly, zero drift)
struct CannonHoleVisual {
    float x = 0.0f;       // Normalized [-1, 1]
    float y = 0.0f;       // Normalized [-1, 1]
    float radius = 0.0f;  // Normalized radius
    float age_sec = 0.0f; // Seconds since impact (drives ripple expansion & fade)
};

struct SpotlightTrailPoint {
    float x = 0.0f;       // Normalized [-1, 1]
    float y = 0.0f;       // Normalized [-1, 1]
    float radius = 0.0f;  // Normalized radius
    float age_sec = 0.0f; // Seconds since sample (drives afterglow fade)
};

struct ShaderVisualState {
    static constexpr int kMaxCannonHoles = LaserCannonMode::kMaxHoles; // 32
    static constexpr int kMaxSpotTrail = SpotlightMode::kMaxTrail;     // 16

    OperationalMode mode = OperationalMode::TraceClip;
    uint64_t timestamp_us = 0;

    // Sweep state
    bool sweep_active = false;
    float sweep_progress = 0.0f;     // 0.0 .. 1.0
    float sweep_angle_deg = 0.0f;    // 0 .. 360
    int sweep_action = 0;            // 0=Erase, 1=Reveal
    int sweep_style = 0;             // 0=Bar, 1=Trace
    float sweep_bar_glow = 1.0f;
    float sweep_trail_length = 0.2f;

    // Spotlight state
    bool spot_active = false;
    float spot_x = 0.0f;             // [-1, 1]
    float spot_y = 0.0f;             // [-1, 1]
    float spot_radius = 0.25f;
    float spot_afterglow = 0.5f;
    float spot_rim_glow = 0.6f;
    uint8_t spot_color[3] = {255, 255, 255};
    int spot_trail_count = 0;
    SpotlightTrailPoint spot_trail[kMaxSpotTrail]{};

    // Laser Cannon state (up to 32 persistent blast holes)
    bool cannon_active = false;
    int cannon_hole_count = 0;
    int cannon_target_hits = 16;
    float cannon_ripple_intensity = 1.0f;
    uint8_t cannon_ripple_tint[3] = {0, 210, 255};
    CannonHoleVisual cannon_holes[kMaxCannonHoles]{};

    // Trace Reveal state
    bool reveal_active = false;
    float reveal_progress = 0.0f;    // 0.0 .. 1.0
    float reveal_pen_x = 0.0f;       // [-1, 1]
    float reveal_pen_y = 0.0f;       // [-1, 1]
    bool reveal_pen_active = false;
    int reveal_completed_shapes = 0;
    int reveal_total_shapes = 0;
    int reveal_draw_order = 0;       // 0=L, 1=R, 2=T, 3=B
};

class LaserBridgeEngine {
public:
    static constexpr size_t kDelayRingCapacity = 64; // Power of 2; holds >500ms at 120 FPS

    LaserBridgeEngine() {
        start_time_us_ = monotonicNowUs();
        clip_trigger_time_us_.store(start_time_us_, std::memory_order_relaxed);
        prev_frame_start_us_ = 0;
        config_snapshot_.store(legacy_config_);
    }

    // Thread-safe full config replacement (sanitizes & clamps values)
    void setConfig(const LaserBridgeConfig& cfg) {
        LaserBridgeConfig clean = cfg;
        clean.clampAndSanitize();
        config_snapshot_.store(clean);
        legacy_config_ = clean;
        legacy_ref_dirty_.store(false, std::memory_order_release);
    }

    // Thread-safe atomic in-place config mutation (preferred for UI / FFGL threads)
    template<typename Fn>
    void modifyConfig(Fn&& fn) {
        config_snapshot_.modify([&](LaserBridgeConfig& c) {
            fn(c);
            c.clampAndSanitize();
        });
        legacy_ref_dirty_.store(false, std::memory_order_release);
    }

    // Thread-safe snapshot copy of active configuration
    LaserBridgeConfig getConfig() const {
        return config_snapshot_.load();
    }

    // Backward-compatible mutable reference for single-threaded / legacy FFGL callers.
    // Marks dirty so processFrame() synchronizes mutations safely into the snapshot.
    LaserBridgeConfig& getConfigRef() {
        legacy_ref_dirty_.store(true, std::memory_order_release);
        return legacy_config_;
    }

    SafetyWatchdog& getSafetyWatchdog() {
        return safety_;
    }

    const SafetyWatchdog& getSafetyWatchdog() const {
        return safety_;
    }

    // Thread-safe manual sweep trigger (MIDI / OSC / UI / FFGL event button)
    void triggerSweep() {
        manual_sweep_epoch_.fetch_add(1, std::memory_order_release);
    }

    // Thread-safe manual clip reset (resets Sweep auto-fire, Laser Cannon holes, Trace Reveal)
    void triggerClipReset() {
        clip_trigger_time_us_.store(monotonicNowUs(), std::memory_order_release);
        clip_trigger_epoch_.fetch_add(1, std::memory_order_release);
    }

    // Thread-safe Resolume tempo and clip trigger update from sync client or FFGL SetBeatInfo
    void updateTempoAndClip(float bpm, float phase, bool clip_triggered) {
        if (std::isfinite(bpm) && bpm >= 1.0f && bpm <= 999.0f) {
            bpm_.store(bpm, std::memory_order_relaxed);
        }
        if (std::isfinite(phase)) {
            phase_.store(phase, std::memory_order_relaxed);
        }
        const bool was_triggered = prev_clip_triggered_.exchange(clip_triggered, std::memory_order_acq_rel);
        if (clip_triggered && !was_triggered) {
            triggerClipReset();
        }
    }

    double getElapsedSeconds() const {
        const uint64_t now_us = monotonicNowUs();
        const uint64_t dt_us = (now_us >= start_time_us_) ? (now_us - start_time_us_) : 0ULL;
        return static_cast<double>(dt_us) * 1e-6;
    }

    // Calculate effective synchronized time based on BeatDivision (thread-safe)
    double getSynchronizedTime(BeatDivision div) const {
        const uint64_t now_us = monotonicNowUs();
        const uint64_t trig_us = clip_trigger_time_us_.load(std::memory_order_acquire);
        const double t = (now_us >= trig_us) ? (static_cast<double>(now_us - trig_us) * 1e-6) : 0.0;
        const float bpm = bpm_.load(std::memory_order_relaxed);

        if (div == BeatDivision::Off || bpm < 1.0f) {
            return t;
        }

        // 1 beat = 60 / BPM seconds
        const double beat_sec = 60.0 / static_cast<double>(bpm);
        double division_sec = beat_sec;

        switch (div) {
            case BeatDivision::Div4Bars:  division_sec = beat_sec * 16.0; break;
            case BeatDivision::Div2Bars:  division_sec = beat_sec * 8.0;  break;
            case BeatDivision::Div1Bar:   division_sec = beat_sec * 4.0;  break;
            case BeatDivision::Div1_2:    division_sec = beat_sec * 2.0;  break;
            case BeatDivision::Div1_4:    division_sec = beat_sec * 1.0;  break;
            case BeatDivision::Div1_8:    division_sec = beat_sec * 0.5;  break;
            case BeatDivision::Div1_16:   division_sec = beat_sec * 0.25; break;
            default: break;
        }

        return t / division_sec;
    }

    // Live synchronized visual state for FFGL video shaders & Desktop Studio canvas (thread-safe)
    ShaderVisualState getShaderVisualState() const {
        return shader_state_snapshot_.load();
    }

    // Real-time processing telemetry helpers (thread-safe)
    float getProcessingFps() const {
        return processing_fps_.load(std::memory_order_relaxed);
    }

    float getProcessingLatencyMs() const {
        return processing_latency_ms_.load(std::memory_order_relaxed);
    }

    TelemetrySnapshot getTelemetrySnapshot() const {
        return telemetry_snapshot_.load();
    }

    void populateTelemetry(TelemetrySnapshot& out) const {
        const TelemetrySnapshot snap = telemetry_snapshot_.load();
        out.processing_fps = snap.processing_fps;
        out.processing_latency_ms = snap.processing_latency_ms;
        out.point_count = snap.point_count;
        out.lit_points = snap.lit_points;
        out.blank_points = snap.blank_points;
        out.dwell_points = snap.dwell_points;
        out.max_points = snap.max_points;
        out.scanner_load_pct = snap.scanner_load_pct;
        out.resolume_bpm = snap.resolume_bpm;
        out.resolume_source_w = snap.resolume_source_w;
        out.resolume_source_h = snap.resolume_source_h;
        out.armed = snap.armed;
        out.blackout_active = snap.blackout_active;
        out.static_guard_active = snap.static_guard_active;
    }

    // Main real-time frame processing step (zero-allocation steady state)
    // Input: Source image buffer (or null if Grid mode)
    // Output: Optimized, transformed, delayed (if configured), safety-sanitized LaserFrame
    bool processFrame(const MaskExtractor::ImageBuffer* src_img, LaserFrame& out_frame) {
        const uint64_t frame_start_us = monotonicNowUs();

        // 0. Pull latest thread-safe config snapshot
        if (legacy_ref_dirty_.exchange(false, std::memory_order_acq_rel)) {
            LaserBridgeConfig synced = legacy_config_;
            synced.clampAndSanitize();
            config_snapshot_.store(synced);
            worker_config_ = synced;
            worker_config_ver_ = config_snapshot_.version();
        } else {
            config_snapshot_.loadIfChanged(worker_config_, worker_config_ver_);
        }
        const LaserBridgeConfig& cfg = worker_config_;

        const double t_now = static_cast<double>(frame_start_us - start_time_us_) * 1e-6;

        // Detect mode changes & clip/manual triggers for stateful modes
        const bool mode_changed = (cfg.mode != last_mode_);
        last_mode_ = cfg.mode;

        const uint64_t clip_epoch = clip_trigger_epoch_.load(std::memory_order_acquire);
        const bool clip_reset_fired = (clip_epoch != seen_clip_epoch_);
        if (clip_reset_fired) {
            seen_clip_epoch_ = clip_epoch;
            sweep_state_.onClipTrigger(t_now, cfg.auto_sweep);
            cannon_state_.reset(t_now, getSynchronizedTime(cfg.cannon_sync));
            reveal_state_.reset(t_now, getSynchronizedTime(cfg.reveal_sync));
        }

        const uint64_t manual_sweep_ep = manual_sweep_epoch_.load(std::memory_order_acquire);
        if (manual_sweep_ep != seen_manual_sweep_epoch_) {
            seen_manual_sweep_epoch_ = manual_sweep_ep;
            sweep_state_.trigger(t_now);
        }

        if (mode_changed) {
            if (cfg.mode == OperationalMode::LaserCannon) {
                cannon_state_.reset(t_now, getSynchronizedTime(cfg.cannon_sync));
            } else if (cfg.mode == OperationalMode::TraceReveal) {
                reveal_state_.reset(t_now, getSynchronizedTime(cfg.reveal_sync));
            } else if (cfg.mode == OperationalMode::Spotlight) {
                spot_state_.reset();
            } else if (cfg.mode == OperationalMode::Sweep && cfg.auto_sweep) {
                sweep_state_.trigger(t_now);
            }
        }

        frame_counter_++;
        out_frame.frame_index = frame_counter_;
        out_frame.timestamp_us = frame_start_us;
        out_frame.setZones(cfg.target_zones, cfg.target_zone_count);
        out_frame.zone_index = cfg.zone;
        out_frame.scan_rate_kpps = cfg.scan_rate_kpps;
        out_frame.intensity = cfg.intensity;
        out_frame.armed = cfg.arm_laser;
        out_frame.blackout = cfg.blackout;
        out_frame.mode = cfg.mode;
        out_frame.source_width = (src_img && src_img->width > 0) ? static_cast<uint16_t>(src_img->width) : 0;
        out_frame.source_height = (src_img && src_img->height > 0) ? static_cast<uint16_t>(src_img->height) : 0;

        // Track whether we can feed cached_contours_ straight into GalvoOptimizer without copying
        const std::vector<LaserPath>* paths_to_optimize = &intermediate_paths_;
        const ZoneCalibration* active_zone_cal = GeometryTransformer::findZoneCalibration(cfg, cfg.zone);
        const bool need_geometry = !cfg.geometry.isIdentity() ||
                                   (active_zone_cal && !active_zone_cal->transform.isIdentity());

        // 1. Operational Mode Processing
        if (cfg.mode == OperationalMode::Grid) {
            GridMode::generateGrid(cfg, intermediate_paths_);
        } else {
            if (src_img && src_img->data && src_img->width > 0 && src_img->height > 0) {
                MaskExtractor::extractMask(*src_img, cfg, cached_mask_, mask_scratch_);
                Vectorizer::extractContours(cached_mask_, src_img->width, src_img->height,
                                            src_img, cfg, cached_contours_, vectorizer_scratch_);
            } else {
                cached_contours_.clear();
            }

            switch (cfg.mode) {
                case OperationalMode::TraceClip:
                    if (!need_geometry) {
                        // Zero-copy fast path for TraceClip when no geometric warp is active
                        paths_to_optimize = &cached_contours_;
                    } else {
                        TraceClipMode::process(cached_contours_, cfg, intermediate_paths_);
                    }
                    break;
                case OperationalMode::BeamRunners: {
                    const double sync_t = (cfg.runner_sync != BeatDivision::Off)
                        ? getSynchronizedTime(cfg.runner_sync)
                        : t_now;
                    BeamRunnersMode::process(cached_contours_, cfg, sync_t, intermediate_paths_);
                    break;
                }
                case OperationalMode::Sweep: {
                    const bool beat_sync = (cfg.sweep_sync != BeatDivision::Off);
                    const double sync_u = beat_sync ? getSynchronizedTime(cfg.sweep_sync) : 0.0;
                    SweepMode::process(cached_contours_, cfg, t_now, sync_u, beat_sync,
                                       sweep_state_, intermediate_paths_);
                    break;
                }
                case OperationalMode::TraceBars: {
                    const bool beat_sync = (cfg.bars_sync != BeatDivision::Off);
                    const double sync_t = beat_sync ? getSynchronizedTime(cfg.bars_sync) : t_now;
                    TraceBarsMode::process(cached_contours_, cfg, sync_t, intermediate_paths_, beat_sync);
                    break;
                }
                case OperationalMode::Spotlight: {
                    const bool beat_sync = (cfg.spot_sync != BeatDivision::Off);
                    const double anim_t = beat_sync ? getSynchronizedTime(cfg.spot_sync) : t_now;
                    SpotlightMode::process(cached_contours_, cfg, t_now, anim_t, beat_sync,
                                           spot_state_, intermediate_paths_);
                    break;
                }
                case OperationalMode::LaserCannon: {
                    const bool beat_sync = (cfg.cannon_sync != BeatDivision::Off);
                    const double sync_u = beat_sync ? getSynchronizedTime(cfg.cannon_sync) : 0.0;
                    LaserCannonMode::process(cached_contours_, cfg, t_now, sync_u, beat_sync,
                                             cannon_state_, intermediate_paths_);
                    break;
                }
                case OperationalMode::TraceReveal: {
                    const bool beat_sync = (cfg.reveal_sync != BeatDivision::Off);
                    const double sync_u = beat_sync ? getSynchronizedTime(cfg.reveal_sync) : 0.0;
                    TraceRevealMode::process(cached_contours_, cfg, t_now, sync_u, beat_sync,
                                             reveal_state_, intermediate_paths_);
                    break;
                }
                default:
                    TraceClipMode::process(cached_contours_, cfg, intermediate_paths_);
                    break;
            }
        }

        // 2. Global Geometry Transform (Affine + 4-Corner Perspective Homography) + Per-Zone Calibration
        if (need_geometry) {
            if (paths_to_optimize != &intermediate_paths_) {
                intermediate_paths_ = *paths_to_optimize;
                paths_to_optimize = &intermediate_paths_;
            }
            if (!cfg.geometry.isIdentity()) {
                GeometryTransformer::applyTransform(intermediate_paths_, cfg.geometry);
            }
            if (active_zone_cal && !active_zone_cal->transform.isIdentity()) {
                GeometryTransformer::applyTransform(intermediate_paths_, active_zone_cal->transform);
            }
        }

        // 3. Galvo Path Optimization (Nearest-Neighbor Ordering, Distance-Scaled Blanking, Corner Dwells, Budget)
        GalvoOptimizer::optimizePaths(*paths_to_optimize, cfg, out_frame, galvo_scratch_);

        // Apply per-zone intensity trim if configured
        if (active_zone_cal && active_zone_cal->intensity_scale < 0.999f) {
            GeometryTransformer::applyZoneIntensity(out_frame, cfg, cfg.zone);
        }

        // 4. Video Delay Ring Buffer (aligns laser emission by 0..500ms to match projector video latency)
        applyVideoDelayBuffer(cfg, frame_start_us, out_frame);

        // 5. Safety Watchdog Filtering (runs AFTER delay buffer so Disarm/Blackout is 0ms immediate!)
        safety_.filterAndValidateFrame(out_frame, cfg);

        // 6. Publish synchronized ShaderVisualState snapshot for FFGL shaders & Desktop UI
        publishShaderVisualState(cfg, frame_start_us);

        // 7. Measure real processing FPS, latency, point statistics, and publish TelemetrySnapshot
        const uint64_t frame_end_us = monotonicNowUs();
        updatePerformanceTelemetry(cfg, out_frame, frame_start_us, frame_end_us);

        return true;
    }

    const std::vector<uint8_t>& getCachedMask() const { return cached_mask_; }

private:
    struct DelayedFrameSlot {
        uint64_t emit_time_us = 0;
        LaserFrame frame;
    };

    void applyVideoDelayBuffer(const LaserBridgeConfig& cfg, uint64_t now_us, LaserFrame& io_frame) {
        const float delay_ms = std::clamp(cfg.video_delay_ms, 0.0f, 500.0f);
        if (delay_ms <= 0.5f) {
            // Instant pass-through: flush any stale delayed frames
            delay_head_ = 0;
            delay_tail_ = 0;
            io_frame.timestamp_us = now_us;
            return;
        }

        const uint64_t delay_us = static_cast<uint64_t>(delay_ms * 1000.0f);

        // Push freshly generated frame into delay ring
        if ((delay_tail_ - delay_head_) >= kDelayRingCapacity) {
            // Drop oldest un-emitted frame if buffer saturates
            delay_head_++;
        }
        DelayedFrameSlot& slot = delay_ring_[delay_tail_ & (kDelayRingCapacity - 1)];
        slot.emit_time_us = now_us + delay_us;
        slot.frame = io_frame;
        delay_tail_++;

        // Pop all mature frames (emit_time_us <= now_us), outputting the most recently matured one
        bool emitted = false;
        while (delay_head_ < delay_tail_) {
            DelayedFrameSlot& head_slot = delay_ring_[delay_head_ & (kDelayRingCapacity - 1)];
            if (head_slot.emit_time_us <= now_us) {
                io_frame = std::move(head_slot.frame);
                io_frame.timestamp_us = now_us;
                io_frame.armed = cfg.arm_laser;
                io_frame.blackout = cfg.blackout;
                delay_head_++;
                emitted = true;
            } else {
                break;
            }
        }

        if (!emitted) {
            // Initial warmup period while delay line fills: output safe blanked empty frame
            io_frame.points.clear();
            io_frame.timestamp_us = now_us;
        }
    }

    void publishShaderVisualState(const LaserBridgeConfig& cfg, uint64_t now_us) {
        ShaderVisualState vis{};
        vis.mode = cfg.mode;
        vis.timestamp_us = now_us;

        // Sweep state
        vis.sweep_active = (cfg.mode == OperationalMode::Sweep) && sweep_state_.last_visual.active;
        vis.sweep_progress = sweep_state_.last_visual.progress;
        vis.sweep_angle_deg = sweep_state_.last_visual.angle_deg;
        vis.sweep_action = sweep_state_.last_visual.action;
        vis.sweep_style = sweep_state_.last_visual.style;
        vis.sweep_bar_glow = sweep_state_.last_visual.bar_glow;
        vis.sweep_trail_length = sweep_state_.last_visual.trail_length;

        // Spotlight state
        vis.spot_active = (cfg.mode == OperationalMode::Spotlight);
        vis.spot_x = spot_state_.center_x;
        vis.spot_y = spot_state_.center_y;
        vis.spot_radius = spot_state_.radius;
        vis.spot_afterglow = spot_state_.afterglow;
        vis.spot_rim_glow = spot_state_.rim_glow;
        vis.spot_color[0] = spot_state_.color[0];
        vis.spot_color[1] = spot_state_.color[1];
        vis.spot_color[2] = spot_state_.color[2];
        vis.spot_trail_count = std::min(spot_state_.trail_count, ShaderVisualState::kMaxSpotTrail);
        for (int i = 0; i < vis.spot_trail_count; ++i) {
            vis.spot_trail[i].x = spot_state_.trail[i].x;
            vis.spot_trail[i].y = spot_state_.trail[i].y;
            vis.spot_trail[i].radius = spot_state_.trail[i].radius;
            vis.spot_trail[i].age_sec = spot_state_.trail[i].age_sec;
        }

        // Laser Cannon state
        vis.cannon_active = (cfg.mode == OperationalMode::LaserCannon);
        vis.cannon_hole_count = std::min(cannon_state_.hole_count, ShaderVisualState::kMaxCannonHoles);
        vis.cannon_target_hits = cannon_state_.target_hits;
        vis.cannon_ripple_intensity = cfg.cannon_ripple_intensity;
        vis.cannon_ripple_tint[0] = cfg.cannon_ripple_tint[0];
        vis.cannon_ripple_tint[1] = cfg.cannon_ripple_tint[1];
        vis.cannon_ripple_tint[2] = cfg.cannon_ripple_tint[2];
        for (int i = 0; i < vis.cannon_hole_count; ++i) {
            vis.cannon_holes[i].x = cannon_state_.holes[i].x;
            vis.cannon_holes[i].y = cannon_state_.holes[i].y;
            vis.cannon_holes[i].radius = cannon_state_.holes[i].radius;
            vis.cannon_holes[i].age_sec = cannon_state_.holes[i].age_sec;
        }

        // Trace Reveal state
        vis.reveal_active = (cfg.mode == OperationalMode::TraceReveal);
        vis.reveal_progress = reveal_state_.reveal_progress;
        vis.reveal_pen_x = reveal_state_.pen_x;
        vis.reveal_pen_y = reveal_state_.pen_y;
        vis.reveal_pen_active = reveal_state_.pen_active;
        vis.reveal_completed_shapes = reveal_state_.completed_shapes;
        vis.reveal_total_shapes = reveal_state_.total_shapes;
        vis.reveal_draw_order = reveal_state_.draw_order;

        shader_state_snapshot_.store(vis);
    }

    void updatePerformanceTelemetry(const LaserBridgeConfig& cfg,
                                    const LaserFrame& frame,
                                    uint64_t frame_start_us,
                                    uint64_t frame_end_us) {
        const float latency_ms = (frame_end_us >= frame_start_us)
            ? static_cast<float>(frame_end_us - frame_start_us) * 0.001f
            : 0.0f;

        if (smoothed_latency_ms_ <= 0.0f) {
            smoothed_latency_ms_ = latency_ms;
        } else {
            smoothed_latency_ms_ = smoothed_latency_ms_ * 0.85f + latency_ms * 0.15f;
        }

        if (prev_frame_start_us_ > 0 && frame_start_us > prev_frame_start_us_) {
            const double dt_sec = static_cast<double>(frame_start_us - prev_frame_start_us_) * 1e-6;
            if (dt_sec > 1e-6) {
                const float inst_fps = static_cast<float>(1.0 / dt_sec);
                if (smoothed_fps_ <= 0.0f) {
                    smoothed_fps_ = inst_fps;
                } else {
                    smoothed_fps_ = smoothed_fps_ * 0.85f + inst_fps * 0.15f;
                }
            }
        }
        prev_frame_start_us_ = frame_start_us;

        processing_latency_ms_.store(smoothed_latency_ms_, std::memory_order_relaxed);
        processing_fps_.store(smoothed_fps_, std::memory_order_relaxed);

        uint32_t lit = 0, blank = 0, dwell = 0;
        for (const auto& pt : frame.points) {
            if (pt.isBlanked()) blank++;
            else lit++;
            if (pt.isDwell()) dwell++;
        }

        const uint32_t total = static_cast<uint32_t>(frame.points.size());
        const float effective_refresh = std::clamp(smoothed_fps_, 30.0f, 60.0f);
        const float pps_capacity = std::max(1000.0f, static_cast<float>(cfg.scan_rate_kpps) * 1000.0f);
        const float scanner_load = std::min(200.0f, (static_cast<float>(total) * effective_refresh / pps_capacity) * 100.0f);

        TelemetrySnapshot snap{};
        snap.processing_fps = smoothed_fps_;
        snap.processing_latency_ms = smoothed_latency_ms_;
        snap.point_count = total;
        snap.lit_points = lit;
        snap.blank_points = blank;
        snap.dwell_points = dwell;
        snap.max_points = cfg.maximum_points;
        snap.scanner_load_pct = scanner_load;
        snap.resolume_bpm = bpm_.load(std::memory_order_relaxed);
        snap.resolume_source_w = frame.source_width;
        snap.resolume_source_h = frame.source_height;
        snap.armed = safety_.isArmed() && cfg.arm_laser;
        snap.blackout_active = safety_.isBlackout() || cfg.blackout;
        snap.static_guard_active = safety_.isHotspotDetected();

        telemetry_snapshot_.store(snap);
    }

    // Thread-safe configuration management
    ThreadSafeSnapshot<LaserBridgeConfig> config_snapshot_;
    LaserBridgeConfig legacy_config_;
    std::atomic<bool> legacy_ref_dirty_{false};
    LaserBridgeConfig worker_config_;
    uint64_t worker_config_ver_ = 0;

    SafetyWatchdog safety_;
    uint64_t start_time_us_ = 0;

    // Thread-safe tempo & trigger state
    std::atomic<float> bpm_{120.0f};
    std::atomic<float> phase_{0.0f};
    std::atomic<bool> prev_clip_triggered_{false};
    std::atomic<uint64_t> clip_trigger_time_us_{0};
    std::atomic<uint64_t> clip_trigger_epoch_{0};
    std::atomic<uint64_t> manual_sweep_epoch_{0};
    uint64_t seen_clip_epoch_ = 0;
    uint64_t seen_manual_sweep_epoch_ = 0;

    // Stateful mode trackers
    OperationalMode last_mode_ = OperationalMode::TraceClip;
    SweepMode::State sweep_state_;
    SpotlightMode::State spot_state_;
    LaserCannonMode::State cannon_state_;
    TraceRevealMode::State reveal_state_;

    // Pre-allocated zero-allocation hot-path scratch buffers
    uint32_t frame_counter_ = 0;
    std::vector<uint8_t> cached_mask_;
    std::vector<LaserPath> cached_contours_;
    std::vector<LaserPath> intermediate_paths_;
    MaskExtractor::ScratchBuffers mask_scratch_;
    Vectorizer::ScratchBuffers vectorizer_scratch_;
    GalvoOptimizer::ScratchBuffers galvo_scratch_;

    // Pre-allocated video delay ring buffer
    std::array<DelayedFrameSlot, kDelayRingCapacity> delay_ring_{};
    size_t delay_head_ = 0;
    size_t delay_tail_ = 0;

    // Real-time visual & performance telemetry snapshots
    ThreadSafeSnapshot<ShaderVisualState> shader_state_snapshot_;
    ThreadSafeSnapshot<TelemetrySnapshot> telemetry_snapshot_;
    uint64_t prev_frame_start_us_ = 0;
    float smoothed_latency_ms_ = 0.0f;
    float smoothed_fps_ = 0.0f;
    std::atomic<float> processing_latency_ms_{0.0f};
    std::atomic<float> processing_fps_{0.0f};
};

} // namespace laserbridge
