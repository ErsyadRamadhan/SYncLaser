#pragma once

#include "studio_theme.hpp"
#include "../common/laser_types.hpp"
#include <commdlg.h>
#include <dwmapi.h>
#include <string>
#include <vector>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <functional>

namespace laserbridge::studio {

inline std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

inline std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    float right() const { return x + w; }
    float bottom() const { return y + h; }
    bool contains(float px, float py) const {
        return px >= x && px <= (x + w) && py >= y && py <= (y + h);
    }
    D2D1_RECT_F d2d() const { return D2D1::RectF(x, y, x + w, y + h); }
    D2D1_ROUNDED_RECT rounded(float r) const { return D2D1::RoundedRect(d2d(), r, r); }
};

struct AnimSlot {
    uint32_t id = 0;
    float value = 0.0f;
};

struct UiInputState {
    float mouse_x = -1000.0f;
    float mouse_y = -1000.0f;
    bool mouse_down = false;
    bool mouse_pressed = false;
    bool mouse_released = false;
    bool mouse_right_pressed = false;
    bool mouse_double_click = false;
    bool shift_down = false;
    bool ctrl_down = false;
    float wheel_delta = 0.0f;

    // Frame timing for zero-allocation damped GPU micro-interactions
    float dt = 0.016f;
    float damp_alpha = 0.25f;

    uint32_t active_id = 0;
    float drag_start_x = 0.0f;
    float drag_start_val = 0.0f;

    // Fixed-size zero-allocation animation state table (toggles + slider hover halos)
    static constexpr size_t kMaxAnimSlots = 48;
    AnimSlot anim_slots[kMaxAnimSlots]{};
    size_t anim_slot_count = 0;

    // Discrete interaction event flags for Undo/Toast hooks (never 60/sec during drag)
    bool discrete_edit_began = false;
    std::string reset_toast_label;

    // Hover-intent tooltip state (350ms initial delay, 0ms peer transfer, 250ms grace)
    std::string tooltip_text;
    std::string prev_tooltip_text;
    float tooltip_x = 0.0f;
    float tooltip_y = 0.0f;
    float tooltip_hover_sec = 0.0f;
    float tooltip_grace_sec = 0.0f;
    bool tooltip_visible = false;

    float dampSlot(uint32_t id, float target) {
        for (size_t i = 0; i < anim_slot_count; ++i) {
            if (anim_slots[i].id == id) {
                anim_slots[i].value += (target - anim_slots[i].value) * damp_alpha;
                if (std::fabs(target - anim_slots[i].value) < 0.002f) {
                    anim_slots[i].value = target;
                }
                return anim_slots[i].value;
            }
        }
        if (anim_slot_count < kMaxAnimSlots) {
            anim_slots[anim_slot_count++] = AnimSlot{id, target};
        }
        return target;
    }

    void beginFrame(float frame_dt) {
        dt = std::clamp(frame_dt, 0.001f, 0.05f);
        damp_alpha = 1.0f - std::exp(-dt * 18.0f); // ~140ms smooth ease-out
        tooltip_text.clear();
        discrete_edit_began = false;
        reset_toast_label.clear();
    }

    void updateTooltipIntent() {
        if (!tooltip_text.empty()) {
            tooltip_grace_sec = 0.0f;
            if (tooltip_visible) {
                // Instant peer tooltip transfer
                tooltip_hover_sec = 0.35f;
            } else {
                tooltip_hover_sec += dt;
                if (tooltip_hover_sec >= 0.35f) {
                    tooltip_visible = true;
                }
            }
        } else {
            tooltip_hover_sec = 0.0f;
            if (tooltip_visible) {
                tooltip_grace_sec += dt;
                if (tooltip_grace_sec >= 0.25f) {
                    tooltip_visible = false;
                    tooltip_grace_sec = 0.0f;
                }
            }
        }
        prev_tooltip_text = tooltip_text;
    }

    void endFrame() {
        mouse_pressed = false;
        mouse_released = false;
        mouse_right_pressed = false;
        mouse_double_click = false;
        wheel_delta = 0.0f;
        if (!mouse_down) {
            active_id = 0;
        }
    }
};

inline uint32_t uiHash(const char* s, uint32_t seed = 2166136261u) {
    uint32_t h = seed;
    while (s && *s) {
        h ^= static_cast<uint8_t>(*s++);
        h *= 16777619u;
    }
    return h ? h : 1u;
}

class UiContext {
public:
    ID2D1HwndRenderTarget* rt = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    const StudioFonts* fonts = nullptr;
    UiInputState* input = nullptr;
    RectF clip_rect{0, 0, 10000, 10000};

    void setColor(uint32_t rgb, float alpha = 1.0f) {
        if (brush) brush->SetColor(theme::hex(rgb, alpha));
    }

    void setColorF(D2D1_COLOR_F c) {
        if (brush) brush->SetColor(c);
    }

    void fillRect(const RectF& r, uint32_t rgb, float alpha = 1.0f) {
        setColor(rgb, alpha);
        rt->FillRectangle(r.d2d(), brush);
    }

    void drawRect(const RectF& r, uint32_t rgb, float stroke = 1.0f, float alpha = 1.0f) {
        setColor(rgb, alpha);
        rt->DrawRectangle(D2D1::RectF(r.x + 0.5f, r.y + 0.5f, r.right() - 0.5f, r.bottom() - 0.5f), brush, stroke);
    }

    void fillRound(const RectF& r, float radius, uint32_t rgb, float alpha = 1.0f) {
        setColor(rgb, alpha);
        rt->FillRoundedRectangle(r.rounded(radius), brush);
    }

    void drawRound(const RectF& r, float radius, uint32_t rgb, float stroke = 1.0f, float alpha = 1.0f) {
        setColor(rgb, alpha);
        D2D1_RECT_F dr = D2D1::RectF(r.x + 0.5f, r.y + 0.5f, r.right() - 0.5f, r.bottom() - 0.5f);
        rt->DrawRoundedRectangle(D2D1::RoundedRect(dr, radius, radius), brush, stroke);
    }

    void drawLine(float x0, float y0, float x1, float y1, uint32_t rgb, float stroke = 1.0f, float alpha = 1.0f) {
        setColor(rgb, alpha);
        rt->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), brush, stroke);
    }

    // Subtle 1px top specular highlight along elevated pills/cards/popovers
    void drawTopSpecular(const RectF& r, float radius) {
        float inset = std::min(radius, r.w * 0.25f);
        drawLine(r.x + inset, r.y + 1.0f, r.right() - inset, r.y + 1.0f,
                 theme::kHighlightTop, 1.0f, theme::kAlphaTopEdge);
    }

    void drawText(const std::string& text, const RectF& r, IDWriteTextFormat* fmt, uint32_t rgb, float alpha = 1.0f) {
        if (!fmt || text.empty()) return;
        std::wstring w = utf8ToWide(text);
        setColor(rgb, alpha);
        rt->DrawText(w.c_str(), static_cast<UINT32>(w.size()), fmt, r.d2d(), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    bool isHovered(const RectF& r) const {
        if (!input) return false;
        return clip_rect.contains(input->mouse_x, input->mouse_y) && r.contains(input->mouse_x, input->mouse_y);
    }

    void setTooltipIfHovered(const RectF& r, const char* tip) {
        if (tip && tip[0] && isHovered(r) && input->active_id == 0) {
            input->tooltip_text = tip;
            input->tooltip_x = input->mouse_x;
            input->tooltip_y = input->mouse_y;
        }
    }

    // -------------------------------------------------------------------------
    // Signature SYncLaser Prism Brand Mark (22x22 DIPs, native Direct2D)
    // Chamfered diamond prism pierced by one diagonal Optical Coral beam + core
    // -------------------------------------------------------------------------
    void drawBrandMark(float x, float y, float size = 22.0f) {
        const float cx = x + size * 0.5f;
        const float cy = y + size * 0.5f;
        const float r  = size * 0.43f;
        const float c  = 2.2f; // subtle chamfer at vertices

        // Piercing diagonal Optical Coral laser beam (bottom-left to top-right)
        drawLine(x + 1.5f, y + size - 3.0f, x + size - 1.5f, y + 3.0f, theme::kAccent, 1.85f, 0.98f);

        // Chamfered prism diamond outline (8-vertex crisp closed loop)
        D2D1_POINT_2F pts[8] = {
            D2D1::Point2F(cx - c, cy - r),
            D2D1::Point2F(cx + c, cy - r),
            D2D1::Point2F(cx + r, cy - c),
            D2D1::Point2F(cx + r, cy + c),
            D2D1::Point2F(cx + c, cy + r),
            D2D1::Point2F(cx - c, cy + r),
            D2D1::Point2F(cx - r, cy + c),
            D2D1::Point2F(cx - r, cy - c)
        };
        setColor(theme::kTextPrimary, 0.95f);
        for (int i = 0; i < 8; ++i) {
            rt->DrawLine(pts[i], pts[(i + 1) % 8], brush, 1.45f);
        }

        // Bright refraction core dot at exact prism center
        setColor(theme::kAccentBright, 1.0f);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.5f, 2.5f), brush);
    }

    // -------------------------------------------------------------------------
    // Custom 16x16 Direct2D Geometric Mode Icons (1.5px stroke, ultra-clean)
    // -------------------------------------------------------------------------
    void drawModeIcon(OperationalMode mode, float x, float y, uint32_t col, float alpha = 1.0f) {
        setColor(col, alpha);
        const float cx = x + 8.0f;
        const float cy = y + 8.0f;

        switch (mode) {
            case OperationalMode::Grid: {
                // 2x2 rounded squares
                rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + 2, y + 2, x + 7, y + 7), 1.2f, 1.2f), brush, 1.4f);
                rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + 9, y + 2, x + 14, y + 7), 1.2f, 1.2f), brush, 1.4f);
                rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + 2, y + 9, x + 7, y + 14), 1.2f, 1.2f), brush, 1.4f);
                rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + 9, y + 9, x + 14, y + 14), 1.2f, 1.2f), brush, 1.4f);
                break;
            }
            case OperationalMode::TraceClip: {
                // Clean contour loop (rotated diamond + vertex dots)
                D2D1_POINT_2F p[4] = {
                    D2D1::Point2F(cx, y + 2.0f),
                    D2D1::Point2F(x + 14.0f, cy),
                    D2D1::Point2F(cx, y + 14.0f),
                    D2D1::Point2F(x + 2.0f, cy)
                };
                for (int i = 0; i < 4; ++i) rt->DrawLine(p[i], p[(i + 1) % 4], brush, 1.45f);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 1.6f, 1.6f), brush);
                break;
            }
            case OperationalMode::BeamRunners: {
                // Parallel velocity dashes with lead dots
                rt->DrawLine(D2D1::Point2F(x + 2, y + 4.5f), D2D1::Point2F(x + 10.5f, y + 4.5f), brush, 1.5f);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + 13.5f, y + 4.5f), 1.4f, 1.4f), brush);
                rt->DrawLine(D2D1::Point2F(x + 5.5f, y + 8.5f), D2D1::Point2F(x + 14, y + 8.5f), brush, 1.5f);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + 2.5f, y + 8.5f), 1.4f, 1.4f), brush);
                rt->DrawLine(D2D1::Point2F(x + 2, y + 12.5f), D2D1::Point2F(x + 9.5f, y + 12.5f), brush, 1.5f);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + 12.5f, y + 12.5f), 1.4f, 1.4f), brush);
                break;
            }
            case OperationalMode::Sweep: {
                // Angled sweep bar + trailing motion lines
                rt->DrawLine(D2D1::Point2F(x + 3.0f, y + 13.0f), D2D1::Point2F(x + 13.0f, y + 3.0f), brush, 1.8f);
                setColor(col, alpha * 0.55f);
                rt->DrawLine(D2D1::Point2F(x + 2.0f, y + 8.5f), D2D1::Point2F(x + 8.5f, y + 2.0f), brush, 1.2f);
                rt->DrawLine(D2D1::Point2F(x + 7.5f, y + 14.0f), D2D1::Point2F(x + 14.0f, y + 7.5f), brush, 1.2f);
                break;
            }
            case OperationalMode::TraceBars: {
                // 3 crisp vertical bars
                rt->DrawLine(D2D1::Point2F(x + 4.0f, y + 2.5f), D2D1::Point2F(x + 4.0f, y + 13.5f), brush, 1.8f);
                rt->DrawLine(D2D1::Point2F(x + 8.0f, y + 2.5f), D2D1::Point2F(x + 8.0f, y + 13.5f), brush, 1.8f);
                rt->DrawLine(D2D1::Point2F(x + 12.0f, y + 2.5f), D2D1::Point2F(x + 12.0f, y + 13.5f), brush, 1.8f);
                break;
            }
            case OperationalMode::Spotlight: {
                // Concentric aperture circle
                rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 5.8f, 5.8f), brush, 1.45f);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.1f, 2.1f), brush);
                break;
            }
            case OperationalMode::LaserCannon: {
                // Radial burst rays + impact core
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.0f, 2.0f), brush);
                for (int i = 0; i < 6; ++i) {
                    float a = i * 1.0471975f;
                    rt->DrawLine(
                        D2D1::Point2F(cx + std::cos(a) * 3.5f, cy + std::sin(a) * 3.5f),
                        D2D1::Point2F(cx + std::cos(a) * 6.4f, cy + std::sin(a) * 6.4f),
                        brush, 1.35f);
                }
                break;
            }
            case OperationalMode::TraceReveal: {
                // Progressive zig-zag / pen path + active tip dot
                rt->DrawLine(D2D1::Point2F(x + 2.5f, y + 12.0f), D2D1::Point2F(x + 6.5f, y + 4.5f), brush, 1.45f);
                rt->DrawLine(D2D1::Point2F(x + 6.5f, y + 4.5f), D2D1::Point2F(x + 10.0f, y + 11.0f), brush, 1.45f);
                rt->DrawLine(D2D1::Point2F(x + 10.0f, y + 11.0f), D2D1::Point2F(x + 13.2f, y + 5.0f), brush, 1.45f);
                rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + 13.2f, y + 5.0f), 1.9f, 1.9f), brush);
                break;
            }
        }
    }

    // Soft SaaS Card surface container
    void drawCardBox(const RectF& r) {
        fillRound(r, theme::kRadiusCard, theme::kBgCard);
        drawRound(r, theme::kRadiusCard, theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);
    }

    // Card title row (Title Case, calm typography, zero ALL-CAPS)
    void cardTitle(float x, float& y, float w, const char* title, const char* right_meta = nullptr) {
        drawText(title, RectF{x, y, w * 0.72f, 20.0f}, fonts->ui_card, theme::kTextPrimary);
        if (right_meta && right_meta[0]) {
            drawText(right_meta, RectF{x + w * 0.45f, y, w * 0.55f, 20.0f}, fonts->ui_right_sm, theme::kTextMuted);
        }
        y += 26.0f;
    }

    // Collapsible Disclosure Header (returns true when toggled)
    bool collapsibleHeader(float x, float& y, float w, const char* title, bool& expanded, const char* summary = nullptr) {
        RectF r{x, y, w, 28.0f};
        bool hov = isHovered(r);
        bool toggled = false;
        if (hov && input->mouse_pressed && input->active_id == 0) {
            expanded = !expanded;
            toggled = true;
        }
        if (hov) {
            fillRound(r, theme::kRadiusSm, theme::kBgHover, 0.55f);
        }
        std::string lbl = std::string(expanded ? "\xE2\x96\xBE  " : "\xE2\x96\xB8  ") + title;
        drawText(lbl, RectF{x + 4.0f, y, w * 0.70f, 28.0f}, fonts->ui_semibold,
                 hov ? theme::kTextPrimary : theme::kTextSecondary);
        if (summary && summary[0]) {
            drawText(summary, RectF{x + w * 0.50f, y, w * 0.50f - 6.0f, 28.0f}, fonts->ui_right_sm, theme::kTextMuted);
        }
        y += 30.0f;
        return toggled;
    }

    // Refined SaaS Button (NeutralActive keeps secondary selections calm instead of competing with Coral)
    enum class ButtonStyle { Default, Primary, Active, NeutralActive, Danger, DangerSubtle, Warning, Subtle, Ghost };

    bool button(const RectF& r, const std::string& label, ButtonStyle style = ButtonStyle::Default,
                const char* tooltip = nullptr, bool small_font = false, float radius = theme::kRadiusSm) {
        const bool hov = isHovered(r);
        const bool clicked = hov && input->mouse_pressed && input->active_id == 0;
        setTooltipIfHovered(r, tooltip);

        uint32_t bg = theme::kBgControl;
        float bg_a = 1.0f;
        uint32_t border = theme::kBorder;
        float border_a = theme::kAlphaBorder;
        uint32_t fg = theme::kTextPrimary;
        bool top_spec = false;

        switch (style) {
            case ButtonStyle::Default:
                bg = hov ? theme::kBgHover : theme::kBgControl;
                border = theme::kBorder;
                border_a = hov ? theme::kAlphaStrong : theme::kAlphaBorder;
                fg = theme::kTextPrimary;
                break;
            case ButtonStyle::Primary:
                bg = hov ? theme::kAccentHover : theme::kAccent;
                border = theme::kAccentBright;
                border_a = 0.45f;
                fg = 0xFFFFFF;
                top_spec = true;
                break;
            case ButtonStyle::Active:
                bg = theme::kAccent;
                bg_a = hov ? 0.20f : theme::kAccentTintA;
                border = theme::kAccent;
                border_a = theme::kAccentBorderA;
                fg = theme::kAccentBright;
                break;
            case ButtonStyle::NeutralActive:
                bg = hov ? theme::kBgActive : theme::kBgHover;
                border = theme::kBorder;
                border_a = 0.14f;
                fg = theme::kTextPrimary;
                top_spec = true;
                break;
            case ButtonStyle::Danger:
                bg = hov ? 0xF85959 : theme::kCrimson;
                border = theme::kCrimsonSoft;
                border_a = 0.45f;
                fg = 0xFFFFFF;
                break;
            case ButtonStyle::DangerSubtle:
                bg = theme::kCrimson;
                bg_a = hov ? 0.22f : 0.14f;
                border = theme::kCrimson;
                border_a = 0.36f;
                fg = theme::kCrimsonSoft;
                break;
            case ButtonStyle::Warning:
                bg = theme::kAmber;
                bg_a = hov ? 0.22f : 0.14f;
                border = theme::kAmber;
                border_a = 0.38f;
                fg = theme::kAmber;
                break;
            case ButtonStyle::Subtle:
                bg = hov ? theme::kBgControl : theme::kBgCard;
                border = theme::kBorder;
                border_a = hov ? theme::kAlphaBorder : theme::kAlphaSubtle;
                fg = hov ? theme::kTextPrimary : theme::kTextSecondary;
                break;
            case ButtonStyle::Ghost:
                bg = theme::kBgHover;
                bg_a = hov ? 0.85f : 0.0f;
                border_a = 0.0f;
                fg = hov ? theme::kTextPrimary : theme::kTextSecondary;
                break;
        }

        if (bg_a > 0.001f) fillRound(r, radius, bg, bg_a);
        if (border_a > 0.001f) drawRound(r, radius, border, 1.0f, border_a);
        if (top_spec) drawTopSpecular(r, radius);
        drawText(label, r, small_font ? fonts->ui_center_sm : fonts->ui_center, fg);
        return clicked;
    }

    // Calm Neutral Canvas Overlay Toggle Pill (elevated dark surface + tiny 4px active dot, zero Coral competition)
    bool overlayPill(const RectF& r, const std::string& label, bool active, const char* tooltip = nullptr) {
        const bool hov = isHovered(r);
        const bool clicked = hov && input->mouse_pressed && input->active_id == 0;
        setTooltipIfHovered(r, tooltip);

        if (active) {
            fillRound(r, 7.0f, hov ? theme::kBgActive : theme::kBgHover);
            drawRound(r, 7.0f, theme::kBorder, 1.0f, 0.14f);
            drawTopSpecular(r, 7.0f);
            setColor(theme::kTextPrimary, 0.92f);
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.x + 9.5f, r.y + r.h * 0.5f), 2.0f, 2.0f), brush);
            drawText(label, RectF{r.x + 15.0f, r.y, r.w - 19.0f, r.h}, fonts->ui_center_sm, theme::kTextPrimary);
        } else {
            fillRound(r, 7.0f, hov ? theme::kBgControl : theme::kBgCard);
            drawRound(r, 7.0f, theme::kBorder, 1.0f, hov ? theme::kAlphaBorder : theme::kAlphaSubtle);
            drawText(label, r, fonts->ui_center_sm, hov ? theme::kTextPrimary : theme::kTextSecondary);
        }
        return clicked;
    }

    // Pill Status / Safety Button with leading 6px semantic dot
    bool pillDotButton(const RectF& r, const std::string& label, uint32_t dot_col,
                       ButtonStyle style, const char* tooltip = nullptr) {
        const bool hov = isHovered(r);
        const bool clicked = hov && input->mouse_pressed && input->active_id == 0;
        setTooltipIfHovered(r, tooltip);

        uint32_t bg = theme::kBgCard;
        float bg_a = 1.0f;
        uint32_t border = theme::kBorder;
        float border_a = theme::kAlphaBorder;
        uint32_t fg = theme::kTextPrimary;

        if (style == ButtonStyle::Warning) {
            bg = theme::kAmber; bg_a = hov ? 0.22f : 0.14f;
            border = theme::kAmber; border_a = 0.40f; fg = theme::kAmber;
        } else if (style == ButtonStyle::Danger) {
            bg = hov ? 0xF85959 : theme::kCrimson; bg_a = 1.0f;
            border = theme::kCrimsonSoft; border_a = 0.45f; fg = 0xFFFFFF;
        } else if (style == ButtonStyle::DangerSubtle) {
            bg = theme::kCrimson; bg_a = hov ? 0.22f : 0.13f;
            border = theme::kCrimson; border_a = 0.36f; fg = theme::kCrimsonSoft;
        } else {
            bg = hov ? theme::kBgHover : theme::kBgCard;
            border_a = hov ? theme::kAlphaStrong : theme::kAlphaBorder;
            fg = hov ? theme::kTextPrimary : theme::kTextSecondary;
        }

        fillRound(r, theme::kRadiusPill, bg, bg_a);
        drawRound(r, theme::kRadiusPill, border, 1.0f, border_a);

        setColor(dot_col, 1.0f);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.x + 13.0f, r.y + r.h * 0.5f), 3.0f, 3.0f), brush);
        drawText(label, RectF{r.x + 22.0f, r.y, r.w - 28.0f, r.h}, fonts->ui_semibold, fg);
        return clicked;
    }

    // Modern Pill Switch Toggle (36x20px, 14px circular knob with damped GPU slide + track lerp)
    bool toggleRow(float x, float& y, float w, const char* label, bool& value, const char* tooltip = nullptr) {
        const uint32_t id = uiHash(label, 0x70661E01u);
        RectF row{x, y, w, 26.0f};
        bool hov = isHovered(row);
        setTooltipIfHovered(row, tooltip);

        bool changed = false;
        if (hov && input->mouse_pressed && input->active_id == 0) {
            value = !value;
            changed = true;
        }

        const float t = input->dampSlot(id, value ? 1.0f : 0.0f);

        drawText(label, RectF{x, y, w - 44.0f, 26.0f}, fonts->ui_regular,
                 hov ? theme::kTextPrimary : theme::kTextSecondary);

        RectF track{x + w - 36.0f, y + 3.0f, 36.0f, 20.0f};
        D2D1_COLOR_F c_off = theme::hex(theme::kBgTrack);
        D2D1_COLOR_F c_on  = theme::hex(theme::kAccent);
        D2D1_COLOR_F c_cur = D2D1::ColorF(
            c_off.r + (c_on.r - c_off.r) * t,
            c_off.g + (c_on.g - c_off.g) * t,
            c_off.b + (c_on.b - c_off.b) * t,
            1.0f);
        setColorF(c_cur);
        rt->FillRoundedRectangle(track.rounded(10.0f), brush);
        drawRound(track, 10.0f, value ? theme::kAccentBright : theme::kBorder, 1.0f,
                  theme::kAlphaSubtle + (0.35f - theme::kAlphaSubtle) * t);

        float cx = (track.x + 10.0f) + ((track.right() - 10.0f) - (track.x + 10.0f)) * t;
        setColor(0xFFFFFF, 0.86f + 0.14f * t);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, track.y + 10.0f), 7.0f, 7.0f), brush);

        y += 30.0f;
        return changed;
    }

    // Calm SaaS Slider: 4px rounded track, Optical Coral fill, 12px circular thumb + soft halo on hover/drag
    bool sliderFloat(float x, float& y, float w, const char* label, float& value,
                     float min_v, float max_v, float def_v, const char* fmt_str,
                     const char* tooltip = nullptr, uint32_t id_salt = 0) {
        const uint32_t id = uiHash(label, 2166136261u ^ id_salt);
        RectF row{x, y, w, 38.0f};
        RectF hit{x - 4.0f, y + 14.0f, w + 8.0f, 22.0f};
        bool hov = isHovered(row) || isHovered(hit);
        bool active = (input->active_id == id);
        setTooltipIfHovered(row, tooltip);

        bool changed = false;
        if (hov && input->mouse_double_click) {
            if (std::fabs(value - def_v) > 1e-6f) {
                input->discrete_edit_began = true;
                value = def_v;
                changed = true;
                input->reset_toast_label = label ? label : "";
            }
            input->active_id = 0;
        } else if (hov && input->active_id == 0 && std::fabs(input->wheel_delta) > 0.01f) {
            // Smooth mouse-wheel fine-tuning (1% per notch; 0.1% with Shift) — consumes wheel_delta
            float step = (max_v - min_v) * (input->shift_down ? 0.001f : 0.01f) * input->wheel_delta;
            float nv = std::clamp(value + step, min_v, max_v);
            if (std::fabs(nv - value) > 1e-6f) {
                input->discrete_edit_began = true;
                value = nv;
                changed = true;
            }
            input->wheel_delta = 0.0f;
        } else if (hov && input->mouse_pressed && input->active_id == 0) {
            input->active_id = id;
            active = true;
            input->discrete_edit_began = true;
            input->drag_start_x = input->mouse_x;
            input->drag_start_val = value;
            if (!input->shift_down) {
                float norm = std::clamp((input->mouse_x - x) / std::max(1.0f, w), 0.0f, 1.0f);
                float nv = min_v + norm * (max_v - min_v);
                if (std::fabs(nv - value) > 1e-6f) {
                    value = nv;
                    changed = true;
                }
            }
        }

        if (input->active_id == id && input->mouse_down) {
            float nv = value;
            if (input->shift_down) {
                float dx = (input->mouse_x - input->drag_start_x) / std::max(1.0f, w);
                nv = std::clamp(input->drag_start_val + dx * (max_v - min_v) * 0.2f, min_v, max_v);
            } else {
                float norm = std::clamp((input->mouse_x - x) / std::max(1.0f, w), 0.0f, 1.0f);
                nv = min_v + norm * (max_v - min_v);
            }
            if (std::fabs(nv - value) > 1e-6f) {
                value = nv;
                changed = true;
            }
        }

        value = std::clamp(value, min_v, max_v);
        float frac = (max_v > min_v) ? ((value - min_v) / (max_v - min_v)) : 0.0f;

        // Top row: Title Case label left, tabular Consolas value right (highlights on hover/drag)
        drawText(label, RectF{x, y, w * 0.68f, 18.0f}, fonts->ui_small,
                 (hov || active) ? theme::kTextPrimary : theme::kTextSecondary);

        char val_buf[64];
        std::snprintf(val_buf, sizeof(val_buf), fmt_str, value);
        drawText(val_buf, RectF{x + w * 0.56f, y, w * 0.44f, 18.0f}, fonts->mono_right,
                 (hov || active) ? theme::kAccentBright : theme::kTextPrimary);

        // 4px refined track
        const float ty = y + 25.0f;
        RectF track{x, ty - 2.0f, w, 4.0f};
        fillRound(track, 2.0f, theme::kBgTrack);

        float fill_w = std::max(0.0f, frac * w);
        if (fill_w > 1.0f) {
            fillRound(RectF{x, ty - 2.0f, fill_w, 4.0f}, 2.0f, active ? theme::kAccentHover : theme::kAccent);
        }

        // Crisp 12px circular thumb + damped Coral halo on hover/drag
        float thumb_x = x + std::clamp(frac * w, 6.0f, std::max(6.0f, w - 6.0f));
        D2D1_POINT_2F tc = D2D1::Point2F(thumb_x, ty);
        const float halo_t = input->dampSlot(id ^ 0x9E3779B9u, active ? 1.0f : (hov ? 0.7f : 0.0f));
        if (halo_t > 0.01f) {
            setColor(theme::kAccent, 0.24f * halo_t);
            rt->FillEllipse(D2D1::Ellipse(tc, 6.5f + 4.2f * halo_t, 6.5f + 4.2f * halo_t), brush);
        }
        float tr = 5.8f + 0.8f * halo_t;
        setColor(theme::kTextPrimary, 1.0f);
        rt->FillEllipse(D2D1::Ellipse(tc, tr, tr), brush);
        setColor(theme::kBgRoot, 0.95f);
        rt->DrawEllipse(D2D1::Ellipse(tc, tr, tr), brush, 1.4f);

        y += 40.0f;
        return changed;
    }

    bool sliderInt(float x, float& y, float w, const char* label, int& value,
                   int min_v, int max_v, int def_v, const char* suffix = "",
                   const char* tooltip = nullptr, uint32_t id_salt = 0) {
        // Handle exact integer wheel stepping (+/-1, or +/-10 with Ctrl) before delegating to float slider
        RectF row{x, y, w, 38.0f};
        bool wheel_changed = false;
        if (isHovered(row) && input->active_id == 0 && std::fabs(input->wheel_delta) > 0.01f) {
            int step = (input->ctrl_down ? 10 : 1) * (input->wheel_delta > 0.0f ? 1 : -1);
            int nv = std::clamp(value + step, min_v, max_v);
            if (nv != value) {
                input->discrete_edit_began = true;
                value = nv;
                wheel_changed = true;
            }
            input->wheel_delta = 0.0f;
        }
        float fv = static_cast<float>(value);
        char fmt[32];
        std::snprintf(fmt, sizeof(fmt), "%%.0f%s", suffix ? suffix : "");
        bool ch = sliderFloat(x, y, w, label, fv, static_cast<float>(min_v), static_cast<float>(max_v),
                              static_cast<float>(def_v), fmt, tooltip, id_salt);
        int nv = std::clamp(static_cast<int>(std::lround(fv)), min_v, max_v);
        if (nv != value) {
            value = nv;
            return true;
        }
        return ch || wheel_changed;
    }

    // Unified SaaS Segmented Control (well + nested elevated pill; optional damped sliding pill x)
    bool segmentedControl(const RectF& r, int& selected, const std::vector<const char*>& options,
                          bool dark_well = false, const char* tooltip = nullptr, float* anim_pill_x = nullptr) {
        const int n = static_cast<int>(options.size());
        if (n <= 0) return false;

        fillRound(r, theme::kRadiusMd, dark_well ? theme::kBgPanel : theme::kBgCard);
        drawRound(r, theme::kRadiusMd, theme::kBorderSubtle, 1.0f, theme::kAlphaSubtle);
        setTooltipIfHovered(r, tooltip);

        const float pad = 3.0f;
        const float inner_w = r.w - pad * 2.0f;
        const float inner_h = r.h - pad * 2.0f;
        const float seg_w = inner_w / static_cast<float>(n);
        bool changed = false;

        // First pass: interaction & hover fill
        for (int i = 0; i < n; ++i) {
            RectF sr{r.x + pad + i * seg_w, r.y + pad, seg_w, inner_h};
            bool active = (selected == i);
            bool hov = isHovered(sr);

            if (hov && input->mouse_pressed && input->active_id == 0 && !active) {
                selected = i;
                changed = true;
            }
            if (!active && hov) {
                fillRound(sr, theme::kRadiusInner, theme::kBgControl, 0.55f);
            }
        }

        // Draw active pill (damped horizontal slide when anim_pill_x is provided)
        float target_px = r.x + pad + selected * seg_w;
        float draw_px = target_px;
        if (anim_pill_x) {
            if (*anim_pill_x <= 0.0f) *anim_pill_x = target_px;
            *anim_pill_x += (target_px - *anim_pill_x) * input->damp_alpha;
            if (std::fabs(target_px - *anim_pill_x) < 0.25f) *anim_pill_x = target_px;
            draw_px = *anim_pill_x;
        }
        RectF active_r{draw_px, r.y + pad, seg_w, inner_h};
        fillRound(active_r, theme::kRadiusInner, theme::kBgHover);
        drawRound(active_r, theme::kRadiusInner, theme::kBorder, 1.0f, 0.12f);
        drawTopSpecular(active_r, theme::kRadiusInner);

        // Text pass on top of sliding pill
        for (int i = 0; i < n; ++i) {
            RectF sr{r.x + pad + i * seg_w, r.y + pad, seg_w, inner_h};
            bool active = (selected == i);
            bool hov = isHovered(sr);
            drawText(options[i], sr, fonts->ui_center_sm,
                     active ? theme::kTextPrimary : (hov ? theme::kTextPrimary : theme::kTextSecondary));
        }
        return changed;
    }

    bool segmentedRow(float x, float& y, float w, const char* label, int& selected,
                      const std::vector<const char*>& options, bool dark_well = true, const char* tooltip = nullptr) {
        if (label && label[0]) {
            drawText(label, RectF{x, y, w, 18.0f}, fonts->ui_small, theme::kTextSecondary);
            y += 20.0f;
        }
        bool ch = segmentedControl(RectF{x, y, w, 30.0f}, selected, options, dark_well, tooltip);
        y += 36.0f;
        return ch;
    }

    // Refined Hue Strip Picker (rounded bar + circular white indicator)
    bool hueStripRow(float x, float& y, float w, const char* label, uint8_t rgb[3], uint32_t id_salt = 0) {
        const uint32_t id = uiHash(label, 0x55AA1234u ^ id_salt);
        float hue = theme::rgb8ToHueDeg(rgb[0], rgb[1], rgb[2]);

        drawText(label, RectF{x, y, w - 38.0f, 18.0f}, fonts->ui_small, theme::kTextSecondary);
        RectF sw{x + w - 26.0f, y + 2.0f, 26.0f, 14.0f};
        setColorF(D2D1::ColorF(rgb[0] / 255.0f, rgb[1] / 255.0f, rgb[2] / 255.0f, 1.0f));
        rt->FillRoundedRectangle(sw.rounded(7.0f), brush);
        drawRound(sw, 7.0f, theme::kBorderStrong, 1.0f, theme::kAlphaStrong);

        RectF strip{x, y + 22.0f, w, 10.0f};
        const int segs = 36;
        const float seg_w = strip.w / static_cast<float>(segs);
        for (int i = 0; i < segs; ++i) {
            uint8_t r8, g8, b8;
            theme::hsvToRgb8(i * (360.0f / segs), 1.0f, 1.0f, r8, g8, b8);
            setColorF(D2D1::ColorF(r8 / 255.0f, g8 / 255.0f, b8 / 255.0f, 1.0f));
            rt->FillRectangle(D2D1::RectF(strip.x + i * seg_w, strip.y, strip.x + (i + 1) * seg_w + 0.5f, strip.bottom()), brush);
        }
        drawRound(strip, 4.0f, theme::kBorder, 1.0f, theme::kAlphaBorder);

        bool hov = isHovered(RectF{strip.x - 4.0f, strip.y - 4.0f, strip.w + 8.0f, strip.h + 8.0f});
        bool changed = false;
        if (hov && input->mouse_pressed && input->active_id == 0) {
            input->active_id = id;
        }
        if (input->active_id == id && input->mouse_down) {
            float norm = std::clamp((input->mouse_x - strip.x) / std::max(1.0f, strip.w), 0.0f, 1.0f);
            hue = norm * 359.0f;
            theme::hsvToRgb8(hue, 1.0f, 1.0f, rgb[0], rgb[1], rgb[2]);
            changed = true;
        }

        float marker_x = strip.x + std::clamp((hue / 360.0f) * strip.w, 5.0f, std::max(5.0f, strip.w - 5.0f));
        D2D1_POINT_2F mc = D2D1::Point2F(marker_x, strip.y + strip.h * 0.5f);
        setColor(0xFFFFFF, 1.0f);
        rt->FillEllipse(D2D1::Ellipse(mc, 6.2f, 6.2f), brush);
        setColor(theme::kBgRoot, 0.95f);
        rt->DrawEllipse(D2D1::Ellipse(mc, 6.2f, 6.2f), brush, 1.4f);

        y += 40.0f;
        return changed;
    }

    // Calm floating tooltip overlay (respects 350ms hover-intent delay + 0ms peer transfer)
    void drawTooltip(float win_w, float win_h) {
        if (!input) return;
        input->updateTooltipIntent();
        if (!input->tooltip_visible || input->tooltip_text.empty()) return;
        float tw = std::min(320.0f, std::max(90.0f, static_cast<float>(input->tooltip_text.size()) * 6.5f + 22.0f));
        float th = 26.0f;
        float tx = std::clamp(input->tooltip_x + 12.0f, 8.0f, win_w - tw - 8.0f);
        float ty = input->tooltip_y + 18.0f;
        if (ty + th > win_h - 8.0f) ty = input->tooltip_y - th - 8.0f;

        RectF r{tx, ty, tw, th};
        fillRound(r, 6.0f, 0x1A1D26, 0.97f);
        drawRound(r, 6.0f, theme::kBorderStrong, 1.0f, theme::kAlphaStrong);
        drawTopSpecular(r, 6.0f);
        drawText(input->tooltip_text, RectF{r.x + 10.0f, r.y, r.w - 20.0f, r.h}, fonts->ui_small, theme::kTextPrimary);
    }
};

// Native Windows File Dialog helpers (comdlg32)
inline bool showOpenFileDialog(HWND owner, const wchar_t* title, const wchar_t* filter, std::string& out_path) {
    wchar_t buf[MAX_PATH] = {0};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        out_path = wideToUtf8(buf);
        return true;
    }
    return false;
}

inline bool showSaveFileDialog(HWND owner, const wchar_t* title, const wchar_t* filter,
                               const wchar_t* def_ext, const std::string& initial_name, std::string& out_path) {
    wchar_t buf[MAX_PATH] = {0};
    std::wstring init_w = utf8ToWide(initial_name);
    wcsncpy(buf, init_w.c_str(), MAX_PATH - 1);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrDefExt = def_ext;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn)) {
        out_path = wideToUtf8(buf);
        return true;
    }
    return false;
}

// Dark Warm-Obsidian Win32 text-input popup dialog for Preset New / Rename / Duplicate
struct TextPromptState {
    std::wstring title;
    std::wstring label;
    std::wstring value;
    bool accepted = false;
    bool done = false;
    HWND edit_hwnd = nullptr;
    HBRUSH bg_brush = nullptr;
    HBRUSH edit_brush = nullptr;
    HFONT font = nullptr;
};

inline LRESULT CALLBACK textPromptWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<TextPromptState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            st = reinterpret_cast<TextPromptState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));

            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));

            st->bg_brush = CreateSolidBrush(RGB(18, 19, 24));
            st->edit_brush = CreateSolidBrush(RGB(23, 25, 32));
            st->font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

            HWND lbl = CreateWindowExW(0, L"STATIC", st->label.c_str(),
                                       WS_CHILD | WS_VISIBLE, 16, 14, 328, 20, hwnd, nullptr, nullptr, nullptr);
            SendMessageW(lbl, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);

            st->edit_hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", st->value.c_str(),
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                            16, 38, 328, 26, hwnd, reinterpret_cast<HMENU>(101), nullptr, nullptr);
            SendMessageW(st->edit_hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            SendMessageW(st->edit_hwnd, EM_SETSEL, 0, -1);

            HWND btn_ok = CreateWindowExW(0, L"BUTTON", L"Confirm",
                                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                          184, 78, 76, 28, hwnd, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);
            HWND btn_cancel = CreateWindowExW(0, L"BUTTON", L"Cancel",
                                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                              268, 78, 76, 28, hwnd, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
            SendMessageW(btn_ok, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);
            SendMessageW(btn_cancel, WM_SETFONT, reinterpret_cast<WPARAM>(st->font), TRUE);

            SetFocus(st->edit_hwnd);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetTextColor(hdc, RGB(212, 216, 224));
            SetBkColor(hdc, RGB(18, 19, 24));
            return reinterpret_cast<LRESULT>(st ? st->bg_brush : GetStockObject(BLACK_BRUSH));
        }
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetTextColor(hdc, RGB(242, 243, 245));
            SetBkColor(hdc, RGB(23, 25, 32));
            return reinterpret_cast<LRESULT>(st ? st->edit_brush : GetStockObject(BLACK_BRUSH));
        }
        case WM_ERASEBKGND: {
            if (st && st->bg_brush) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                FillRect(reinterpret_cast<HDC>(wp), &rc, st->bg_brush);
                return 1;
            }
            break;
        }
        case WM_COMMAND: {
            if (!st) break;
            WORD id = LOWORD(wp);
            if (id == IDOK) {
                wchar_t buf[256] = {0};
                GetWindowTextW(st->edit_hwnd, buf, 255);
                st->value = buf;
                st->accepted = true;
                st->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDCANCEL) {
                st->accepted = false;
                st->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) {
                st->accepted = false;
                st->done = true;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                if (st->bg_brush) { DeleteObject(st->bg_brush); st->bg_brush = nullptr; }
                if (st->edit_brush) { DeleteObject(st->edit_brush); st->edit_brush = nullptr; }
                if (st->font) { DeleteObject(st->font); st->font = nullptr; }
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

inline bool showTextInputModal(HWND owner, const std::string& title, const std::string& label,
                               const std::string& initial, std::string& out_value) {
    static bool registered = false;
    const wchar_t* cls_name = L"SYncLaserTextPromptCls";
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = textPromptWndProc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = cls_name;
        RegisterClassExW(&wc);
        registered = true;
    }

    TextPromptState st;
    st.title = utf8ToWide(title);
    st.label = utf8ToWide(label);
    st.value = utf8ToWide(initial);

    RECT orc{};
    GetWindowRect(owner, &orc);
    int w = 376, h = 154;
    int px = orc.left + (orc.right - orc.left - w) / 2;
    int py = orc.top + (orc.bottom - orc.top - h) / 2;

    EnableWindow(owner, FALSE);
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, cls_name, st.title.c_str(),
                               WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                               px, py, w, h, owner, nullptr, hinst, &st);

    MSG msg{};
    while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN) {
            if (msg.wParam == VK_RETURN) {
                SendMessageW(dlg, WM_COMMAND, IDOK, 0);
                continue;
            } else if (msg.wParam == VK_ESCAPE) {
                SendMessageW(dlg, WM_COMMAND, IDCANCEL, 0);
                continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);

    if (st.accepted) {
        out_value = wideToUtf8(st.value);
        return true;
    }
    return false;
}

} // namespace laserbridge::studio
