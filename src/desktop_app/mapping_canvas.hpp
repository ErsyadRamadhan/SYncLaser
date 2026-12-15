#pragma once

#include "ui_widgets.hpp"
#include "test_pattern.hpp"
#include "../common/laser_types.hpp"
#include <vector>
#include <string>
#include <cmath>
#include <cstdio>
#include <algorithm>

namespace laserbridge::studio {

enum class CanvasViewMode : int {
    Composite = 0,
    LaserOnly = 1,
    Mask = 2,
    CalibrationGrid = 3
};

struct CanvasOverlayFlags {
    CanvasViewMode view_mode = CanvasViewMode::Composite;
    bool show_blanking = true;
    bool show_dwell = true;
    bool show_grid = false;
    bool show_regions = true;
    bool show_corner_pins = true;
};

struct PreviewImageSnapshot {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgra;
    uint64_t version = 0;
};

class MappingCanvas {
public:
    enum class DragMode { None, CornerPin, CenterPos, RegionMove, RegionResize };

    void releaseResources() {
        if (video_bitmap_) { video_bitmap_->Release(); video_bitmap_ = nullptr; }
        bmp_w_ = 0;
        bmp_h_ = 0;
        if (dashed_stroke_) { dashed_stroke_->Release(); dashed_stroke_ = nullptr; }
    }

    // Returns true if config (geometry or regions) was modified by direct canvas interaction
    bool drawAndInteract(
        UiContext& ui,
        ID2D1Factory* d2d_factory,
        const RectF& area,
        LaserBridgeConfig& cfg,
        int active_calib_zone, // 0 = Global, 1..16 = Per-Zone Calibration
        int& selected_region_idx,
        CanvasOverlayFlags& flags,
        const LaserFrame& preview_frame,
        const PreviewImageSnapshot& video_snap,
        const PreviewImageSnapshot& mask_snap,
        bool is_armed,
        bool is_blackout,
        bool hotspot_active,
        std::function<void()> on_reset_warp)
    {
        bool config_changed = false;

        // 1. Top Canvas View Toolbar (36px)
        RectF tb{area.x, area.y, area.w, theme::kCanvasToolbarH};
        ui.fillRect(tb, theme::kBgPanel);
        ui.drawLine(tb.x, tb.bottom() - 0.5f, tb.right(), tb.bottom() - 0.5f, theme::kBorder, 1.0f);

        float tx = tb.x + 10.0f;
        const float ty = tb.y + 6.0f;
        const float bh = 24.0f;

        const char* view_names[4] = {"Composite", "Laser Only", "Mask", "Calib Grid"};
        const float view_ws[4]    = {76.0f, 74.0f, 52.0f, 72.0f};
        for (int i = 0; i < 4; ++i) {
            RectF r{tx, ty, view_ws[i], bh};
            bool active = (static_cast<int>(flags.view_mode) == i);
            if (ui.button(r, view_names[i], active ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Default,
                          nullptr, true)) {
                flags.view_mode = static_cast<CanvasViewMode>(i);
                cfg.show_mask = (flags.view_mode == CanvasViewMode::Mask);
                if (flags.view_mode == CanvasViewMode::CalibrationGrid) {
                    flags.show_grid = true;
                }
                config_changed = true;
            }
            tx += view_ws[i] + 3.0f;
        }

        tx += 8.0f;
        ui.drawLine(tx, tb.y + 8.0f, tx, tb.bottom() - 8.0f, theme::kBorder, 1.0f);
        tx += 10.0f;

        auto toggleBtn = [&](const char* lbl, float bw, bool& flag, const char* tip) {
            if (tx + bw > tb.right() - 86.0f) return;
            RectF r{tx, ty, bw, bh};
            if (ui.button(r, lbl, flag ? UiContext::ButtonStyle::Active : UiContext::ButtonStyle::Subtle, tip, true)) {
                flag = !flag;
            }
            tx += bw + 4.0f;
        };

        toggleBtn("Blanking",  62.0f, flags.show_blanking,    "Show dim cyan blanking transit lines");
        toggleBtn("Dwell",     48.0f, flags.show_dwell,       "Highlight corner & dwell hotspots in amber");
        toggleBtn("Grid",      44.0f, flags.show_grid,        "Toggle calibration grid overlay [G]");
        toggleBtn("Regions",   58.0f, flags.show_regions,     "Show editable mapping ROI regions");
        toggleBtn("Warp Pins", 68.0f, flags.show_corner_pins, "Show 4-corner perspective warp handles");

        // Right-aligned Reset Warp button
        RectF reset_r{tb.right() - 82.0f, ty, 74.0f, bh};
        if (ui.button(reset_r, "Reset Warp", UiContext::ButtonStyle::Default, "Reset corner pins [Ctrl+Z]", true)) {
            if (on_reset_warp) on_reset_warp();
            config_changed = true;
        }

        // 2. Stage & 16:9 Projection Viewport
        RectF stage{area.x, tb.bottom(), area.w, std::max(100.0f, area.h - theme::kCanvasToolbarH)};
        ui.fillRect(stage, theme::kBgRoot);

        const float pad = 22.0f;
        float avail_w = std::max(120.0f, stage.w - pad * 2.0f);
        float avail_h = std::max(100.0f, stage.h - pad * 2.0f - 18.0f);
        constexpr float kAspect = 16.0f / 9.0f;

        float vp_w = avail_w;
        float vp_h = vp_w / kAspect;
        if (vp_h > avail_h) {
            vp_h = avail_h;
            vp_w = vp_h * kAspect;
        }
        RectF vp{
            stage.x + (stage.w - vp_w) * 0.5f,
            stage.y + (stage.h - 18.0f - vp_h) * 0.5f,
            vp_w,
            vp_h
        };

        // Projection well
        ui.fillRect(vp, theme::kBgCanvasWell);
        ui.drawRect(vp, theme::kBorderStrong, 1.0f);

        // Coordinate mapping helpers: laser [-1, 1] (Y up) <-> screen pixels
        auto laserToScreen = [&](float lx, float ly) -> D2D1_POINT_2F {
            float sx = vp.x + (lx * 0.5f + 0.5f) * vp.w;
            float sy = vp.y + (-ly * 0.5f + 0.5f) * vp.h;
            return D2D1::Point2F(sx, sy);
        };
        auto screenToLaser = [&](float sx, float sy, float& lx, float& ly) {
            lx = ((sx - vp.x) / std::max(1.0f, vp.w)) * 2.0f - 1.0f;
            ly = -(((sy - vp.y) / std::max(1.0f, vp.h)) * 2.0f - 1.0f);
        };

        // Subtle ruler ticks around projection frame
        for (int i = 0; i <= 8; ++i) {
            float f = static_cast<float>(i) / 8.0f;
            float tx_pos = vp.x + f * vp.w;
            float tick = (i % 2 == 0) ? 5.0f : 3.0f;
            ui.drawLine(tx_pos, vp.y - tick, tx_pos, vp.y, theme::kBorderStrong, 1.0f);
            ui.drawLine(tx_pos, vp.bottom(), tx_pos, vp.bottom() + tick, theme::kBorderStrong, 1.0f);

            float ty_pos = vp.y + f * vp.h;
            ui.drawLine(vp.x - tick, ty_pos, vp.x, ty_pos, theme::kBorderStrong, 1.0f);
            ui.drawLine(vp.right(), ty_pos, vp.right() + tick, ty_pos, theme::kBorderStrong, 1.0f);
        }

        // Clip drawing to viewport
        ui.rt->PushAxisAlignedClip(vp.d2d(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        // 3. Background Video or Mask Layer
        if (flags.view_mode == CanvasViewMode::Composite && video_snap.width > 0 && video_snap.height > 0 && !video_snap.bgra.empty()) {
            uploadBitmap(ui.rt, video_snap);
            if (video_bitmap_) {
                ui.rt->DrawBitmap(video_bitmap_, vp.d2d(), 0.58f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        } else if (flags.view_mode == CanvasViewMode::Mask && mask_snap.width > 0 && mask_snap.height > 0 && !mask_snap.bgra.empty()) {
            uploadBitmap(ui.rt, mask_snap);
            if (video_bitmap_) {
                ui.rt->DrawBitmap(video_bitmap_, vp.d2d(), 0.85f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            }
        }

        // 4. Optional Calibration Grid Overlay
        if (flags.show_grid || flags.view_mode == CanvasViewMode::CalibrationGrid) {
            for (int i = 1; i < 8; ++i) {
                float f = static_cast<float>(i) / 8.0f;
                bool center = (i == 4);
                uint32_t col = center ? theme::kBorderStrong : theme::kBorderSubtle;
                float alpha = center ? 0.75f : 0.45f;
                ui.drawLine(vp.x + f * vp.w, vp.y, vp.x + f * vp.w, vp.bottom(), col, 1.0f, alpha);
                ui.drawLine(vp.x, vp.y + f * vp.h, vp.right(), vp.y + f * vp.h, col, 1.0f, alpha);
            }
            // Safe-zone 95% box & circle
            D2D1_POINT_2F p0 = laserToScreen(-0.95f,  0.95f);
            D2D1_POINT_2F p1 = laserToScreen( 0.95f, -0.95f);
            ui.setColor(theme::kAccent, 0.35f);
            ui.rt->DrawRectangle(D2D1::RectF(p0.x, p0.y, p1.x, p1.y), ui.brush, 1.0f);
            D2D1_POINT_2F c = laserToScreen(0.0f, 0.0f);
            ui.rt->DrawEllipse(D2D1::Ellipse(c, vp.h * 0.35f, vp.h * 0.35f), ui.brush, 1.0f);
        }

        // 5. Render Real LaserFrame Vectors (Galvo Beam Visualization)
        if (!is_blackout && !preview_frame.points.empty()) {
            ensureDashedStroke(d2d_factory);
            const auto& pts = preview_frame.points;
            const float gain = std::clamp(preview_frame.intensity, 0.05f, 1.0f);

            // Pass A: Optional dim cyan blanking transit lines
            if (flags.show_blanking && pts.size() >= 2) {
                ui.setColor(theme::kAccentBright, 0.22f);
                for (size_t i = 1; i < pts.size(); ++i) {
                    if (pts[i].isBlanked() || pts[i - 1].isBlanked()) {
                        D2D1_POINT_2F a = laserToScreen(pts[i - 1].x, pts[i - 1].y);
                        D2D1_POINT_2F b = laserToScreen(pts[i].x, pts[i].y);
                        if (std::fabs(a.x - b.x) > 1.5f || std::fabs(a.y - b.y) > 1.5f) {
                            ui.rt->DrawLine(a, b, ui.brush, 1.0f, dashed_stroke_);
                        }
                    }
                }
            }

            // Pass B: Lit laser beam vectors (soft beam bloom + crisp core)
            for (size_t i = 1; i < pts.size(); ++i) {
                const auto& p_prev = pts[i - 1];
                const auto& p_cur  = pts[i];
                if (p_prev.isBlanked() || p_cur.isBlanked()) continue;

                float r = std::clamp((p_cur.r / 255.0f) * gain, 0.0f, 1.0f);
                float g = std::clamp((p_cur.g / 255.0f) * gain, 0.0f, 1.0f);
                float b = std::clamp((p_cur.b / 255.0f) * gain, 0.0f, 1.0f);
                if (r < 0.02f && g < 0.02f && b < 0.02f) continue;

                D2D1_POINT_2F a = laserToScreen(p_prev.x, p_prev.y);
                D2D1_POINT_2F bpt = laserToScreen(p_cur.x, p_cur.y);

                // Soft optical bloom halo
                ui.setColorF(D2D1::ColorF(r, g, b, 0.24f));
                ui.rt->DrawLine(a, bpt, ui.brush, 4.0f);

                // Crisp laser core
                ui.setColorF(D2D1::ColorF(
                    std::min(1.0f, r * 1.15f + 0.08f),
                    std::min(1.0f, g * 1.15f + 0.08f),
                    std::min(1.0f, b * 1.15f + 0.08f),
                    0.98f));
                ui.rt->DrawLine(a, bpt, ui.brush, 1.45f);
            }

            // Pass C: Sparks & Optional Dwell / Corner Hotspots
            for (size_t i = 0; i < pts.size(); ++i) {
                const auto& pt = pts[i];
                if (pt.isBlanked()) continue;
                if (pt.isSpark()) {
                    D2D1_POINT_2F p = laserToScreen(pt.x, pt.y);
                    ui.setColorF(D2D1::ColorF(pt.r / 255.0f, pt.g / 255.0f, pt.b / 255.0f, 0.95f));
                    ui.rt->FillEllipse(D2D1::Ellipse(p, 2.2f, 2.2f), ui.brush);
                } else if (flags.show_dwell && (pt.isDwell() || pt.isCorner())) {
                    // Avoid overdrawing consecutive identical dwell points
                    if (i > 0 && std::fabs(pts[i - 1].x - pt.x) < 1e-4f && std::fabs(pts[i - 1].y - pt.y) < 1e-4f) {
                        continue;
                    }
                    D2D1_POINT_2F p = laserToScreen(pt.x, pt.y);
                    ui.setColor(theme::kAmber, 0.85f);
                    ui.rt->DrawEllipse(D2D1::Ellipse(p, 3.0f, 3.0f), ui.brush, 1.0f);
                }
            }
        }

        // 6. Active Geometry Transform (Global or Per-Zone)
        GeometryTransform& active_xform = getActiveTransform(cfg, active_calib_zone);

        // 7. Interactive Mapping Regions (ROI) Overlay
        if (flags.show_regions && !cfg.regions.empty()) {
            for (size_t i = 0; i < cfg.regions.size(); ++i) {
                const auto& reg = cfg.regions[i];
                RectF rr{
                    vp.x + reg.x * vp.w,
                    vp.y + reg.y * vp.h,
                    reg.w * vp.w,
                    reg.h * vp.h
                };
                bool sel = (static_cast<int>(i) == selected_region_idx);
                uint32_t col = !reg.enabled ? theme::kTextMuted : (sel ? theme::kAmber : theme::kEmerald);

                ui.fillRect(rr, col, sel ? 0.10f : 0.04f);
                ui.drawRect(rr, col, sel ? 1.5f : 1.0f, reg.enabled ? 0.9f : 0.45f);

                char tag[64];
                std::snprintf(tag, sizeof(tag), "%s (Z%u)", reg.name,
                              reg.target_zone == 0 ? cfg.zone : reg.target_zone);
                RectF lbl_bg{rr.x + 1.0f, rr.y + 1.0f, std::min(rr.w - 2.0f, 118.0f), 16.0f};
                ui.fillRect(lbl_bg, theme::kBgRoot, 0.82f);
                ui.drawText(tag, RectF{lbl_bg.x + 4.0f, lbl_bg.y, lbl_bg.w - 4.0f, lbl_bg.h},
                            ui.fonts->mono_small, col);

                // Bottom-right resize handle
                RectF rh{rr.right() - 9.0f, rr.bottom() - 9.0f, 9.0f, 9.0f};
                ui.fillRect(rh, col, 0.95f);
            }
        }

        // 8. 4-Corner Perspective Warp Mesh & Draggable Pin Handles
        D2D1_POINT_2F pin_pts[4];
        for (int i = 0; i < 4; ++i) {
            pin_pts[i] = laserToScreen(active_xform.corner_pin[i][0], active_xform.corner_pin[i][1]);
        }

        if (flags.show_corner_pins) {
            // Subtle 4x4 perspective mesh inside the corner quad
            auto bilerp = [&](float u, float v) -> D2D1_POINT_2F {
                // corner_pin: 0=TL(-1,-1? wait: laser_types defines TL={-1,-1}, TR={1,-1}, BR={1,1}, BL={-1,1})
                float x = (1 - u) * (1 - v) * pin_pts[0].x + u * (1 - v) * pin_pts[1].x +
                          u * v * pin_pts[2].x + (1 - u) * v * pin_pts[3].x;
                float y = (1 - u) * (1 - v) * pin_pts[0].y + u * (1 - v) * pin_pts[1].y +
                          u * v * pin_pts[2].y + (1 - u) * v * pin_pts[3].y;
                return D2D1::Point2F(x, y);
            };

            ui.setColor(theme::kAccent, 0.25f);
            for (int k = 1; k < 4; ++k) {
                float f = k / 4.0f;
                ui.rt->DrawLine(bilerp(f, 0.0f), bilerp(f, 1.0f), ui.brush, 1.0f);
                ui.rt->DrawLine(bilerp(0.0f, f), bilerp(1.0f, f), ui.brush, 1.0f);
            }

            // Outer quad perimeter
            ui.setColor(theme::kAccentBright, 0.65f);
            for (int i = 0; i < 4; ++i) {
                ui.rt->DrawLine(pin_pts[i], pin_pts[(i + 1) % 4], ui.brush, 1.2f);
            }
        }

        // Center Pos X/Y draggable crosshair
        D2D1_POINT_2F center_pt = laserToScreen(active_xform.pos_x, active_xform.pos_y);
        {
            bool hov_c = std::hypot(ui.input->mouse_x - center_pt.x, ui.input->mouse_y - center_pt.y) <= 10.0f;
            uint32_t c_col = (drag_mode_ == DragMode::CenterPos || hov_c) ? theme::kAccentBright : theme::kTextSecondary;
            ui.drawLine(center_pt.x - 9.0f, center_pt.y, center_pt.x + 9.0f, center_pt.y, c_col, 1.2f, 0.85f);
            ui.drawLine(center_pt.x, center_pt.y - 9.0f, center_pt.x, center_pt.y + 9.0f, c_col, 1.2f, 0.85f);
            ui.setColor(c_col, 0.85f);
            ui.rt->DrawEllipse(D2D1::Ellipse(center_pt, 5.0f, 5.0f), ui.brush, 1.1f);
        }

        // Blackout / Hotspot status banner inside canvas
        if (is_blackout) {
            RectF banner{vp.x + vp.w * 0.5f - 110.0f, vp.y + vp.h * 0.5f - 22.0f, 220.0f, 44.0f};
            ui.fillRound(banner, 5.0f, theme::kCrimsonTint, 0.94f);
            ui.drawRound(banner, 5.0f, theme::kCrimson, 1.5f);
            ui.drawText("BLACKOUT ACTIVE [SPACE]", banner, ui.fonts->ui_center, theme::kCrimson);
        } else if (hotspot_active) {
            RectF banner{vp.x + vp.w * 0.5f - 110.0f, vp.y + 12.0f, 220.0f, 24.0f};
            ui.fillRound(banner, 4.0f, theme::kAmberTint, 0.92f);
            ui.drawRound(banner, 4.0f, theme::kAmber, 1.0f);
            ui.drawText("STATIC GUARD SUPPRESSING", banner, ui.fonts->ui_center_sm, theme::kAmber);
        }

        ui.rt->PopAxisAlignedClip();

        // Draw corner-pin handles OUTSIDE viewport clip so pins pushed to edges stay fully visible & grabbable
        const char* pin_labels[4] = {"BL", "BR", "TR", "TL"}; // y=-1 is bottom in laser coords, y=+1 is top
        if (flags.show_corner_pins) {
            for (int i = 0; i < 4; ++i) {
                bool active_pin = (drag_mode_ == DragMode::CornerPin && drag_pin_idx_ == i);
                bool hov = std::hypot(ui.input->mouse_x - pin_pts[i].x, ui.input->mouse_y - pin_pts[i].y) <= 10.0f;
                RectF hr{pin_pts[i].x - 6.0f, pin_pts[i].y - 6.0f, 12.0f, 12.0f};
                ui.fillRound(hr, 2.0f, active_pin ? theme::kAccentBright : (hov ? theme::kAccent : theme::kBgControl));
                ui.drawRound(hr, 2.0f, (active_pin || hov) ? 0xFFFFFF : theme::kAccentBright, 1.2f);

                // Small coordinate tag near corner
                float lx_off = (i == 0 || i == 3) ? 10.0f : -28.0f;
                float ly_off = (i == 0 || i == 1) ? -18.0f : 6.0f;
                ui.drawText(pin_labels[i], RectF{pin_pts[i].x + lx_off, pin_pts[i].y + ly_off, 22.0f, 14.0f},
                            ui.fonts->mono_small, (active_pin || hov) ? theme::kAccentBright : theme::kTextMuted);
            }
        }

        // 9. Direct Mouse Interaction Handling
        const bool in_stage = stage.contains(ui.input->mouse_x, ui.input->mouse_y);

        // Mouse wheel adjusts Uniform Scale over viewport
        if (vp.contains(ui.input->mouse_x, ui.input->mouse_y) && std::fabs(ui.input->wheel_delta) > 0.01f) {
            float step = (ui.input->wheel_delta > 0.0f) ? 0.05f : -0.05f;
            active_xform.scale_x = std::clamp(active_xform.scale_x + step, 0.05f, 3.0f);
            if (active_xform.uniform_scale) {
                active_xform.scale_y = active_xform.scale_x;
            } else {
                active_xform.scale_y = std::clamp(active_xform.scale_y + step, 0.05f, 3.0f);
            }
            config_changed = true;
        }

        if (ui.input->mouse_pressed && ui.input->active_id == 0 && in_stage) {
            // Priority 1: 4-Corner Pin handles
            bool grabbed = false;
            if (flags.show_corner_pins) {
                for (int i = 0; i < 4; ++i) {
                    if (std::hypot(ui.input->mouse_x - pin_pts[i].x, ui.input->mouse_y - pin_pts[i].y) <= 11.0f) {
                        drag_mode_ = DragMode::CornerPin;
                        drag_pin_idx_ = i;
                        ui.input->active_id = kCanvasDragId;
                        grabbed = true;
                        break;
                    }
                }
            }
            // Priority 2: Center Pos X/Y handle
            if (!grabbed && std::hypot(ui.input->mouse_x - center_pt.x, ui.input->mouse_y - center_pt.y) <= 11.0f) {
                drag_mode_ = DragMode::CenterPos;
                ui.input->active_id = kCanvasDragId;
                grabbed = true;
            }
            // Priority 3: Mapping Regions resize or move
            if (!grabbed && flags.show_regions && !cfg.regions.empty()) {
                for (int i = static_cast<int>(cfg.regions.size()) - 1; i >= 0; --i) {
                    const auto& reg = cfg.regions[i];
                    RectF rr{vp.x + reg.x * vp.w, vp.y + reg.y * vp.h, reg.w * vp.w, reg.h * vp.h};
                    RectF rh{rr.right() - 12.0f, rr.bottom() - 12.0f, 14.0f, 14.0f};
                    if (rh.contains(ui.input->mouse_x, ui.input->mouse_y)) {
                        selected_region_idx = i;
                        drag_mode_ = DragMode::RegionResize;
                        ui.input->active_id = kCanvasDragId;
                        grabbed = true;
                        break;
                    }
                    if (rr.contains(ui.input->mouse_x, ui.input->mouse_y)) {
                        selected_region_idx = i;
                        drag_mode_ = DragMode::RegionMove;
                        region_drag_offset_x_ = ((ui.input->mouse_x - vp.x) / std::max(1.0f, vp.w)) - reg.x;
                        region_drag_offset_y_ = ((ui.input->mouse_y - vp.y) / std::max(1.0f, vp.h)) - reg.y;
                        ui.input->active_id = kCanvasDragId;
                        grabbed = true;
                        break;
                    }
                }
            }
        }

        if (ui.input->active_id == kCanvasDragId && ui.input->mouse_down) {
            float lx = 0.0f, ly = 0.0f;
            screenToLaser(ui.input->mouse_x, ui.input->mouse_y, lx, ly);

            if (drag_mode_ == DragMode::CornerPin && drag_pin_idx_ >= 0 && drag_pin_idx_ < 4) {
                active_xform.corner_pin[drag_pin_idx_][0] = std::clamp(lx, -1.25f, 1.25f);
                active_xform.corner_pin[drag_pin_idx_][1] = std::clamp(ly, -1.25f, 1.25f);
                config_changed = true;
            } else if (drag_mode_ == DragMode::CenterPos) {
                active_xform.pos_x = std::clamp(lx, -1.0f, 1.0f);
                active_xform.pos_y = std::clamp(ly, -1.0f, 1.0f);
                config_changed = true;
            } else if (drag_mode_ == DragMode::RegionMove &&
                       selected_region_idx >= 0 && selected_region_idx < static_cast<int>(cfg.regions.size())) {
                auto& reg = cfg.regions[selected_region_idx];
                float nx = ((ui.input->mouse_x - vp.x) / std::max(1.0f, vp.w)) - region_drag_offset_x_;
                float ny = ((ui.input->mouse_y - vp.y) / std::max(1.0f, vp.h)) - region_drag_offset_y_;
                reg.x = std::clamp(nx, 0.0f, std::max(0.0f, 1.0f - reg.w));
                reg.y = std::clamp(ny, 0.0f, std::max(0.0f, 1.0f - reg.h));
                reg.clampValues();
                config_changed = true;
            } else if (drag_mode_ == DragMode::RegionResize &&
                       selected_region_idx >= 0 && selected_region_idx < static_cast<int>(cfg.regions.size())) {
                auto& reg = cfg.regions[selected_region_idx];
                float nx = (ui.input->mouse_x - vp.x) / std::max(1.0f, vp.w);
                float ny = (ui.input->mouse_y - vp.y) / std::max(1.0f, vp.h);
                reg.w = std::clamp(nx - reg.x, 0.05f, 1.0f - reg.x);
                reg.h = std::clamp(ny - reg.y, 0.05f, 1.0f - reg.y);
                reg.clampValues();
                config_changed = true;
            }
        } else if (!ui.input->mouse_down) {
            drag_mode_ = DragMode::None;
            drag_pin_idx_ = -1;
        }

        // 10. Minimal Monospace Stage Footer Strip (Cursor Coords + Active Calib Target + Safety State)
        float foot_y = stage.bottom() - 20.0f;
        float cur_lx = 0.0f, cur_ly = 0.0f;
        screenToLaser(ui.input->mouse_x, ui.input->mouse_y, cur_lx, cur_ly);
        char hud_left[160];
        if (active_calib_zone == 0) {
            std::snprintf(hud_left, sizeof(hud_left),
                          "TARGET: GLOBAL WARP   |   POS (%.2f, %.2f)   SCALE %.2fx   ROT %.0f deg",
                          active_xform.pos_x, active_xform.pos_y, active_xform.scale_x, active_xform.rotation_deg);
        } else {
            std::snprintf(hud_left, sizeof(hud_left),
                          "TARGET: ZONE %d CALIB   |   POS (%.2f, %.2f)   SCALE %.2fx   ROT %.0f deg",
                          active_calib_zone, active_xform.pos_x, active_xform.pos_y, active_xform.scale_x, active_xform.rotation_deg);
        }
        ui.drawText(hud_left, RectF{stage.x + 12.0f, foot_y, stage.w * 0.65f, 18.0f},
                    ui.fonts->mono_small, theme::kTextMuted);

        char hud_right[128];
        const char* state_str = is_blackout ? "BLACKOUT" : (is_armed ? "ARMED · LIVE" : "DISARMED · PREVIEW");
        uint32_t state_col = is_blackout ? theme::kCrimson : (is_armed ? theme::kAmber : theme::kTextSecondary);
        if (vp.contains(ui.input->mouse_x, ui.input->mouse_y)) {
            std::snprintf(hud_right, sizeof(hud_right), "XY (%+.2f, %+.2f)   |   %s", cur_lx, cur_ly, state_str);
        } else {
            std::snprintf(hud_right, sizeof(hud_right), "SCROLL: SCALE   DRAG PINS: WARP   |   %s", state_str);
        }
        ui.drawText(hud_right, RectF{stage.x + stage.w * 0.45f, foot_y, stage.w * 0.55f - 12.0f, 18.0f},
                    ui.fonts->mono_right, state_col);

        return config_changed;
    }

    static GeometryTransform& getActiveTransform(LaserBridgeConfig& cfg, int active_calib_zone) {
        if (active_calib_zone <= 0) return cfg.geometry;
        for (auto& zc : cfg.zone_calibrations) {
            if (zc.zone_index == static_cast<uint16_t>(active_calib_zone)) {
                return zc.transform;
            }
        }
        ZoneCalibration nz;
        nz.zone_index = static_cast<uint16_t>(active_calib_zone);
        cfg.zone_calibrations.push_back(nz);
        return cfg.zone_calibrations.back().transform;
    }

private:
    static constexpr uint32_t kCanvasDragId = 0xCA0BA501u;

    void uploadBitmap(ID2D1HwndRenderTarget* rt, const PreviewImageSnapshot& snap) {
        if (!rt || snap.width <= 0 || snap.height <= 0 || snap.bgra.empty()) return;
        if (!video_bitmap_ || bmp_w_ != snap.width || bmp_h_ != snap.height) {
            if (video_bitmap_) { video_bitmap_->Release(); video_bitmap_ = nullptr; }
            D2D1_BITMAP_PROPERTIES props{};
            props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
            props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_IGNORE;
            props.dpiX = 96.0f;
            props.dpiY = 96.0f;
            HRESULT hr = rt->CreateBitmap(
                D2D1::SizeU(static_cast<UINT32>(snap.width), static_cast<UINT32>(snap.height)),
                snap.bgra.data(),
                static_cast<UINT32>(snap.width * 4),
                props,
                &video_bitmap_);
            if (SUCCEEDED(hr)) {
                bmp_w_ = snap.width;
                bmp_h_ = snap.height;
            }
        } else {
            D2D1_RECT_U dst = D2D1::RectU(0, 0, static_cast<UINT32>(snap.width), static_cast<UINT32>(snap.height));
            video_bitmap_->CopyFromMemory(&dst, snap.bgra.data(), static_cast<UINT32>(snap.width * 4));
        }
    }

    void ensureDashedStroke(ID2D1Factory* factory) {
        if (dashed_stroke_ || !factory) return;
        D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties();
        props.dashStyle = D2D1_DASH_STYLE_DASH;
        factory->CreateStrokeStyle(props, nullptr, 0, &dashed_stroke_);
    }

    ID2D1Bitmap* video_bitmap_ = nullptr;
    int bmp_w_ = 0;
    int bmp_h_ = 0;
    ID2D1StrokeStyle* dashed_stroke_ = nullptr;

    DragMode drag_mode_ = DragMode::None;
    int drag_pin_idx_ = -1;
    float region_drag_offset_x_ = 0.0f;
    float region_drag_offset_y_ = 0.0f;
};

} // namespace laserbridge::studio
