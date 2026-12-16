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

    bool drawAndInteract(
        UiContext& ui,
        ID2D1Factory* d2d_factory,
        const RectF& area,
        LaserBridgeConfig& cfg,
        int active_calib_zone,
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

        // Stage backdrop (#0C0D10 — clean, calm, zero chrome clutter)
        ui.fillRect(area, theme::kBgRoot);

        // 1. Floating Top Pill Bar (44px transparent band over stage)
        const float pad_x = 18.0f;
        const float tb_y = area.y + 8.0f;
        const float tb_h = 30.0f;

        // Left floating segmented pill: Composite | Laser | Mask | Calib (eliminates duplicate 'Grid')
        {
            const float seg_w = std::min(272.0f, area.w * 0.44f);
            int vm = static_cast<int>(flags.view_mode);
            if (ui.segmentedControl(RectF{area.x + pad_x, tb_y, seg_w, tb_h},
                                    vm, {"Composite", "Laser", "Mask", "Calib"}, false,
                                    "Switch stage preview mode")) {
                flags.view_mode = static_cast<CanvasViewMode>(vm);
                cfg.show_mask = (flags.view_mode == CanvasViewMode::Mask);
                if (flags.view_mode == CanvasViewMode::CalibrationGrid) {
                    flags.show_grid = true;
                }
                config_changed = true;
            }
        }

        // Right floating overlay pills (calm NeutralActive with tiny dot — zero Coral clutter) + subtle Reset
        {
            float rx = area.right() - pad_x;
            const float ph = 26.0f;
            const float py = tb_y + 2.0f;

            auto rightOverlay = [&](const char* lbl, float bw, bool active, const char* tip) -> bool {
                if (rx - bw < area.x + pad_x + 280.0f) return false;
                rx -= bw;
                RectF pr{rx, py, bw, ph};
                bool hit = ui.overlayPill(pr, lbl, active, tip);
                rx -= 5.0f;
                return hit;
            };

            // Subtle Ghost Reset action
            if (rx - 48.0f >= area.x + pad_x + 280.0f) {
                rx -= 48.0f;
                if (ui.button(RectF{rx, py, 48.0f, ph}, "Reset", UiContext::ButtonStyle::Ghost,
                              "Reset 4-corner perspective warp (undoable with Ctrl+Z)", true, 7.0f)) {
                    if (on_reset_warp) on_reset_warp();
                    config_changed = true;
                }
                rx -= 5.0f;
            }
            if (rightOverlay("Regions", 66.0f, flags.show_regions, "Show editable mapping regions")) {
                flags.show_regions = !flags.show_regions;
            }
            if (rightOverlay("Dwell", 54.0f, flags.show_dwell, "Highlight corner and dwell hotspots")) {
                flags.show_dwell = !flags.show_dwell;
            }
            if (rightOverlay("Blanking", 68.0f, flags.show_blanking, "Show dashed blanking transit paths")) {
                flags.show_blanking = !flags.show_blanking;
            }
            if (rightOverlay("Guides", 60.0f, flags.show_grid, "Toggle alignment guides [G]")) {
                flags.show_grid = !flags.show_grid;
            }
            if (rightOverlay("Warp", 54.0f, flags.show_corner_pins, "Show interactive 4-corner perspective pins")) {
                flags.show_corner_pins = !flags.show_corner_pins;
            }
        }

        // 2. Generous 16:9 Projection Viewport
        RectF stage{area.x, area.y + theme::kCanvasToolbarH, area.w, std::max(100.0f, area.h - theme::kCanvasToolbarH)};
        const float stage_pad = 24.0f;
        float avail_w = std::max(120.0f, stage.w - stage_pad * 2.0f);
        float avail_h = std::max(100.0f, stage.h - stage_pad * 2.0f - 22.0f);
        constexpr float kAspect = 16.0f / 9.0f;

        float vp_w = avail_w;
        float vp_h = vp_w / kAspect;
        if (vp_h > avail_h) {
            vp_h = avail_h;
            vp_w = vp_h * kAspect;
        }
        RectF vp{
            stage.x + (stage.w - vp_w) * 0.5f,
            stage.y + (stage.h - 20.0f - vp_h) * 0.5f,
            vp_w,
            vp_h
        };

        // Rounded matte projection well (#07080A, r=10px) with peripheral safety frame signifier
        ui.fillRound(vp, theme::kRadiusCard, theme::kBgCanvasWell);
        if (is_blackout) {
            ui.drawRound(vp, theme::kRadiusCard, theme::kCrimson, 1.5f, 0.85f);
        } else if (is_armed) {
            ui.drawRound(vp, theme::kRadiusCard, theme::kAmber, 1.5f, 0.78f);
        } else {
            ui.drawRound(vp, theme::kRadiusCard, theme::kBorder, 1.0f, theme::kAlphaBorder);
        }

        auto laserToScreen = [&](float lx, float ly) -> D2D1_POINT_2F {
            float sx = vp.x + (lx * 0.5f + 0.5f) * vp.w;
            float sy = vp.y + (-ly * 0.5f + 0.5f) * vp.h;
            return D2D1::Point2F(sx, sy);
        };
        auto screenToLaser = [&](float sx, float sy, float& lx, float& ly) {
            lx = ((sx - vp.x) / std::max(1.0f, vp.w)) * 2.0f - 1.0f;
            ly = -(((sy - vp.y) / std::max(1.0f, vp.h)) * 2.0f - 1.0f);
        };

        // Subtle quiet edge ruler ticks (25%, 50%, 75%)
        for (int i = 1; i < 4; ++i) {
            float f = static_cast<float>(i) / 4.0f;
            float tick = (i == 2) ? 5.0f : 3.0f;
            float tx_pos = vp.x + f * vp.w;
            float ty_pos = vp.y + f * vp.h;
            ui.drawLine(tx_pos, vp.y - tick - 2.0f, tx_pos, vp.y - 2.0f, theme::kBorder, 1.0f, 0.14f);
            ui.drawLine(tx_pos, vp.bottom() + 2.0f, tx_pos, vp.bottom() + tick + 2.0f, theme::kBorder, 1.0f, 0.14f);
            ui.drawLine(vp.x - tick - 2.0f, ty_pos, vp.x - 2.0f, ty_pos, theme::kBorder, 1.0f, 0.14f);
            ui.drawLine(vp.right() + 2.0f, ty_pos, vp.right() + tick + 2.0f, ty_pos, theme::kBorder, 1.0f, 0.14f);
        }

        // Clip interior to viewport
        ui.rt->PushAxisAlignedClip(vp.d2d(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        // 3. Background Video or Mask Layer
        if (flags.view_mode == CanvasViewMode::Composite && video_snap.width > 0 && video_snap.height > 0 && !video_snap.bgra.empty()) {
            uploadBitmap(ui.rt, video_snap);
            if (video_bitmap_) {
                ui.rt->DrawBitmap(video_bitmap_, vp.d2d(), 0.52f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
        } else if (flags.view_mode == CanvasViewMode::Mask && mask_snap.width > 0 && mask_snap.height > 0 && !mask_snap.bgra.empty()) {
            uploadBitmap(ui.rt, mask_snap);
            if (video_bitmap_) {
                ui.rt->DrawBitmap(video_bitmap_, vp.d2d(), 0.85f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            }
        }

        // 4. Optional Calibration Grid Overlay (quiet hairlines)
        if (flags.show_grid || flags.view_mode == CanvasViewMode::CalibrationGrid) {
            for (int i = 1; i < 8; ++i) {
                float f = static_cast<float>(i) / 8.0f;
                bool center = (i == 4);
                float alpha = center ? 0.15f : 0.06f;
                ui.drawLine(vp.x + f * vp.w, vp.y, vp.x + f * vp.w, vp.bottom(), theme::kBorder, 1.0f, alpha);
                ui.drawLine(vp.x, vp.y + f * vp.h, vp.right(), vp.y + f * vp.h, theme::kBorder, 1.0f, alpha);
            }
            D2D1_POINT_2F p0 = laserToScreen(-0.95f,  0.95f);
            D2D1_POINT_2F p1 = laserToScreen( 0.95f, -0.95f);
            ui.setColor(theme::kAccent, 0.28f);
            ui.rt->DrawRectangle(D2D1::RectF(p0.x, p0.y, p1.x, p1.y), ui.brush, 1.0f);
            D2D1_POINT_2F c = laserToScreen(0.0f, 0.0f);
            ui.rt->DrawEllipse(D2D1::Ellipse(c, vp.h * 0.35f, vp.h * 0.35f), ui.brush, 1.0f);
        }

        // 5. Render Real LaserFrame Vectors
        if (!is_blackout && !preview_frame.points.empty()) {
            ensureDashedStroke(d2d_factory);
            const auto& pts = preview_frame.points;
            const float gain = std::clamp(preview_frame.intensity, 0.05f, 1.0f);

            // Pass A: Subtle silver dashed blanking transit lines
            if (flags.show_blanking && pts.size() >= 2) {
                ui.setColor(theme::kTextSecondary, 0.20f);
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

            // Pass B: Lit laser vectors (true RGB optical bloom + crisp beam core)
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

                ui.setColorF(D2D1::ColorF(r, g, b, 0.24f));
                ui.rt->DrawLine(a, bpt, ui.brush, 4.0f);

                ui.setColorF(D2D1::ColorF(
                    std::min(1.0f, r * 1.15f + 0.08f),
                    std::min(1.0f, g * 1.15f + 0.08f),
                    std::min(1.0f, b * 1.15f + 0.08f),
                    0.98f));
                ui.rt->DrawLine(a, bpt, ui.brush, 1.5f);
            }

            // Pass C: Sparks & Optional Dwell Hotspots
            for (size_t i = 0; i < pts.size(); ++i) {
                const auto& pt = pts[i];
                if (pt.isBlanked()) continue;
                if (pt.isSpark()) {
                    D2D1_POINT_2F p = laserToScreen(pt.x, pt.y);
                    ui.setColorF(D2D1::ColorF(pt.r / 255.0f, pt.g / 255.0f, pt.b / 255.0f, 0.95f));
                    ui.rt->FillEllipse(D2D1::Ellipse(p, 2.2f, 2.2f), ui.brush);
                } else if (flags.show_dwell && (pt.isDwell() || pt.isCorner())) {
                    if (i > 0 && std::fabs(pts[i - 1].x - pt.x) < 1e-4f && std::fabs(pts[i - 1].y - pt.y) < 1e-4f) {
                        continue;
                    }
                    D2D1_POINT_2F p = laserToScreen(pt.x, pt.y);
                    ui.setColor(theme::kAmber, 0.72f);
                    ui.rt->DrawEllipse(D2D1::Ellipse(p, 2.8f, 2.8f), ui.brush, 1.0f);
                }
            }
        }

        GeometryTransform& active_xform = getActiveTransform(cfg, active_calib_zone);

        // 6. Interactive Mapping Regions (ROI) Overlay
        if (flags.show_regions && !cfg.regions.empty()) {
            for (size_t i = 0; i < cfg.regions.size(); ++i) {
                const auto& reg = cfg.regions[i];
                RectF rr{vp.x + reg.x * vp.w, vp.y + reg.y * vp.h, reg.w * vp.w, reg.h * vp.h};
                bool sel = (static_cast<int>(i) == selected_region_idx);
                uint32_t col = !reg.enabled ? theme::kTextMuted : (sel ? theme::kAccent : theme::kEmerald);

                ui.fillRound(rr, 4.0f, col, sel ? 0.11f : 0.04f);
                ui.drawRound(rr, 4.0f, col, sel ? 1.5f : 1.0f, reg.enabled ? 0.85f : 0.45f);

                char tag[64];
                std::snprintf(tag, sizeof(tag), "%s · Zone %u", reg.name,
                              reg.target_zone == 0 ? cfg.zone : reg.target_zone);
                RectF lbl_bg{rr.x + 6.0f, rr.y + 6.0f, std::min(rr.w - 12.0f, 128.0f), 20.0f};
                ui.fillRound(lbl_bg, 5.0f, theme::kBgPanel, 0.88f);
                ui.drawText(tag, RectF{lbl_bg.x + 6.0f, lbl_bg.y, lbl_bg.w - 8.0f, lbl_bg.h},
                            ui.fonts->ui_small, col);

                // Clean circular bottom-right resize handle
                D2D1_POINT_2F rpt = D2D1::Point2F(rr.right(), rr.bottom());
                ui.setColor(col, 0.95f);
                ui.rt->FillEllipse(D2D1::Ellipse(rpt, 4.5f, 4.5f), ui.brush);
            }
        }

        // 7. 4-Corner Perspective Warp Mesh (subtle hairline grid + soft Coral perimeter)
        D2D1_POINT_2F pin_pts[4];
        for (int i = 0; i < 4; ++i) {
            pin_pts[i] = laserToScreen(active_xform.corner_pin[i][0], active_xform.corner_pin[i][1]);
        }

        if (flags.show_corner_pins) {
            auto bilerp = [&](float u, float v) -> D2D1_POINT_2F {
                float x = (1 - u) * (1 - v) * pin_pts[0].x + u * (1 - v) * pin_pts[1].x +
                          u * v * pin_pts[2].x + (1 - u) * v * pin_pts[3].x;
                float y = (1 - u) * (1 - v) * pin_pts[0].y + u * (1 - v) * pin_pts[1].y +
                          u * v * pin_pts[2].y + (1 - u) * v * pin_pts[3].y;
                return D2D1::Point2F(x, y);
            };

            ui.setColor(theme::kBorder, 0.08f);
            for (int k = 1; k < 4; ++k) {
                float f = k / 4.0f;
                ui.rt->DrawLine(bilerp(f, 0.0f), bilerp(f, 1.0f), ui.brush, 1.0f);
                ui.rt->DrawLine(bilerp(0.0f, f), bilerp(1.0f, f), ui.brush, 1.0f);
            }

            ui.setColor(theme::kAccent, 0.42f);
            for (int i = 0; i < 4; ++i) {
                ui.rt->DrawLine(pin_pts[i], pin_pts[(i + 1) % 4], ui.brush, 1.15f);
            }
        }

        // Refined Center Pos X/Y draggable crosshair
        D2D1_POINT_2F center_pt = laserToScreen(active_xform.pos_x, active_xform.pos_y);
        {
            bool hov_c = std::hypot(ui.input->mouse_x - center_pt.x, ui.input->mouse_y - center_pt.y) <= 10.0f;
            bool act_c = (drag_mode_ == DragMode::CenterPos);
            uint32_t c_col = (act_c || hov_c) ? theme::kAccentBright : theme::kTextSecondary;
            float ca = (act_c || hov_c) ? 0.95f : 0.45f;
            if (act_c || hov_c) {
                ui.setColor(theme::kAccent, 0.18f);
                ui.rt->FillEllipse(D2D1::Ellipse(center_pt, 10.0f, 10.0f), ui.brush);
            }
            ui.drawLine(center_pt.x - 8.0f, center_pt.y, center_pt.x + 8.0f, center_pt.y, c_col, 1.1f, ca);
            ui.drawLine(center_pt.x, center_pt.y - 8.0f, center_pt.x, center_pt.y + 8.0f, c_col, 1.1f, ca);
            ui.setColor(c_col, ca);
            ui.rt->DrawEllipse(D2D1::Ellipse(center_pt, 4.5f, 4.5f), ui.brush, 1.1f);
        }

        // Peripheral Safety Status Pills inside Viewport
        if (is_blackout) {
            RectF banner{vp.x + vp.w * 0.5f - 150.0f, vp.y + vp.h * 0.5f - 21.0f, 300.0f, 42.0f};
            ui.fillRound(banner, theme::kRadiusCard, theme::kBgCard, 0.94f);
            ui.drawRound(banner, theme::kRadiusCard, theme::kCrimson, 1.2f, 0.45f);
            ui.drawTopSpecular(banner, theme::kRadiusCard);
            ui.setColor(theme::kCrimson, 1.0f);
            ui.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(banner.x + 18.0f, banner.y + banner.h * 0.5f), 3.5f, 3.5f), ui.brush);
            ui.drawText("Blackout Active  \xC2\xB7  Press Space to Resume",
                        RectF{banner.x + 28.0f, banner.y, banner.w - 36.0f, banner.h},
                        ui.fonts->ui_semibold, theme::kTextPrimary);
        } else {
            if (is_armed) {
                RectF arm_pill{vp.right() - 108.0f, vp.y + 12.0f, 96.0f, 24.0f};
                ui.fillRound(arm_pill, 12.0f, theme::kBgRoot, 0.84f);
                ui.drawRound(arm_pill, 12.0f, theme::kAmber, 1.0f, 0.55f);
                ui.setColor(theme::kAmber, 1.0f);
                ui.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(arm_pill.x + 12.0f, arm_pill.y + 12.0f), 3.0f, 3.0f), ui.brush);
                ui.drawText("Armed \xC2\xB7 Live", RectF{arm_pill.x + 20.0f, arm_pill.y, arm_pill.w - 24.0f, arm_pill.h},
                            ui.fonts->ui_small, theme::kAmber);
            }
            if (hotspot_active) {
                RectF banner{vp.x + vp.w * 0.5f - 98.0f, vp.y + 12.0f, 196.0f, 28.0f};
                ui.fillRound(banner, 14.0f, theme::kBgPanel, 0.92f);
                ui.drawRound(banner, 14.0f, theme::kAmber, 1.0f, 0.55f);
                ui.drawText("Static Guard Active", banner, ui.fonts->ui_center_sm, theme::kAmber);
            }
        }

        ui.rt->PopAxisAlignedClip();

        // 8. Refined Circular Corner-Pin Handles (outside viewport clip)
        const char* pin_labels[4] = {"BL", "BR", "TR", "TL"};
        if (flags.show_corner_pins) {
            for (int i = 0; i < 4; ++i) {
                bool active_pin = (drag_mode_ == DragMode::CornerPin && drag_pin_idx_ == i);
                bool hov = std::hypot(ui.input->mouse_x - pin_pts[i].x, ui.input->mouse_y - pin_pts[i].y) <= 10.5f;

                if (active_pin || hov) {
                    ui.setColor(theme::kAccent, active_pin ? 0.28f : 0.20f);
                    ui.rt->FillEllipse(D2D1::Ellipse(pin_pts[i], 10.5f, 10.5f), ui.brush);
                }

                ui.setColor((active_pin || hov) ? theme::kAccent : theme::kBgControl, 1.0f);
                ui.rt->FillEllipse(D2D1::Ellipse(pin_pts[i], 5.5f, 5.5f), ui.brush);

                ui.setColor(theme::kTextPrimary, (active_pin || hov) ? 1.0f : 0.88f);
                ui.rt->DrawEllipse(D2D1::Ellipse(pin_pts[i], 5.5f, 5.5f), ui.brush, 1.5f);

                // WCAG AA readable TL/TR/BL/BR corner label
                float lx_off = (i == 0 || i == 3) ? 10.0f : -28.0f;
                float ly_off = (i == 0 || i == 1) ? -20.0f : 7.0f;
                ui.drawText(pin_labels[i], RectF{pin_pts[i].x + lx_off, pin_pts[i].y + ly_off, 24.0f, 14.0f},
                            ui.fonts->mono_small, (active_pin || hov) ? theme::kTextPrimary : theme::kTextMuted, 1.0f);
            }
        }

        // 9. Direct Canvas Mouse Interaction (Corner Pins, Center Pos, ROI Regions, Wheel Scale)
        const bool in_stage = stage.contains(ui.input->mouse_x, ui.input->mouse_y);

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
            bool grabbed = false;
            if (flags.show_corner_pins) {
                for (int i = 0; i < 4; ++i) {
                    if (std::hypot(ui.input->mouse_x - pin_pts[i].x, ui.input->mouse_y - pin_pts[i].y) <= 11.5f) {
                        drag_mode_ = DragMode::CornerPin;
                        drag_pin_idx_ = i;
                        ui.input->active_id = kCanvasDragId;
                        ui.input->discrete_edit_began = true;
                        grabbed = true;
                        break;
                    }
                }
            }
            if (!grabbed && std::hypot(ui.input->mouse_x - center_pt.x, ui.input->mouse_y - center_pt.y) <= 11.0f) {
                drag_mode_ = DragMode::CenterPos;
                ui.input->active_id = kCanvasDragId;
                ui.input->discrete_edit_began = true;
                grabbed = true;
            }
            if (!grabbed && flags.show_regions && !cfg.regions.empty()) {
                for (int i = static_cast<int>(cfg.regions.size()) - 1; i >= 0; --i) {
                    const auto& reg = cfg.regions[i];
                    RectF rr{vp.x + reg.x * vp.w, vp.y + reg.y * vp.h, reg.w * vp.w, reg.h * vp.h};
                    if (std::hypot(ui.input->mouse_x - rr.right(), ui.input->mouse_y - rr.bottom()) <= 11.0f) {
                        selected_region_idx = i;
                        drag_mode_ = DragMode::RegionResize;
                        ui.input->active_id = kCanvasDragId;
                        ui.input->discrete_edit_began = true;
                        grabbed = true;
                        break;
                    }
                    if (rr.contains(ui.input->mouse_x, ui.input->mouse_y)) {
                        selected_region_idx = i;
                        drag_mode_ = DragMode::RegionMove;
                        region_drag_offset_x_ = ((ui.input->mouse_x - vp.x) / std::max(1.0f, vp.w)) - reg.x;
                        region_drag_offset_y_ = ((ui.input->mouse_y - vp.y) / std::max(1.0f, vp.h)) - reg.y;
                        ui.input->active_id = kCanvasDragId;
                        ui.input->discrete_edit_began = true;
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

        // 10. Quiet Stage Caption (Zero ALL-CAPS telemetry spam)
        const float foot_y = stage.bottom() - 24.0f;
        if (active_calib_zone > 0) {
            RectF zpill{stage.x + 18.0f, foot_y, 134.0f, 20.0f};
            ui.fillRound(zpill, 10.0f, theme::kAccent, theme::kAccentTintA);
            ui.drawRound(zpill, 10.0f, theme::kAccent, 1.0f, theme::kAccentBorderA);
            ui.drawText("Zone " + std::to_string(active_calib_zone) + " Calibration",
                        zpill, ui.fonts->ui_center_sm, theme::kAccentBright);
        } else if (!is_armed && !is_blackout) {
            ui.drawText("Preview only  ·  Drag pins to warp  ·  Scroll to scale",
                        RectF{stage.x + 18.0f, foot_y, stage.w * 0.65f, 20.0f},
                        ui.fonts->ui_small, theme::kTextMuted);
        }

        if (vp.contains(ui.input->mouse_x, ui.input->mouse_y)) {
            float cur_lx = 0.0f, cur_ly = 0.0f;
            screenToLaser(ui.input->mouse_x, ui.input->mouse_y, cur_lx, cur_ly);
            char xy_buf[48];
            std::snprintf(xy_buf, sizeof(xy_buf), "XY  %+.2f, %+.2f", cur_lx, cur_ly);
            ui.drawText(xy_buf, RectF{stage.right() - 150.0f, foot_y, 132.0f, 20.0f},
                        ui.fonts->mono_right, theme::kTextMuted);
        }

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
