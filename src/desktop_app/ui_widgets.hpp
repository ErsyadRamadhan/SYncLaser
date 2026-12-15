#pragma once

#include "studio_theme.hpp"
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

    // Active drag ID (0 = none)
    uint32_t active_id = 0;
    float drag_start_x = 0.0f;
    float drag_start_val = 0.0f;

    // Hover tooltip set during draw/layout pass
    std::string tooltip_text;
    float tooltip_x = 0.0f;
    float tooltip_y = 0.0f;

    void beginFrame() {
        tooltip_text.clear();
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

// Lightweight FNV-1a ID hash for immediate-mode widgets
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

    // Section Header with crisp bottom hairline (no decorative colored stripes)
    void sectionHeader(float x, float& y, float w, const char* title) {
        y += 6.0f;
        RectF r{x, y, w, 20.0f};
        drawText(title, r, fonts->ui_semibold, theme::kTextSecondary);
        drawLine(x, y + 20.5f, x + w, y + 20.5f, theme::kBorderSubtle, 1.0f);
        y += 26.0f;
    }

    // Flat action button
    enum class ButtonStyle { Default, Primary, Active, Danger, DangerSubtle, Warning, Subtle };

    bool button(const RectF& r, const std::string& label, ButtonStyle style = ButtonStyle::Default,
                const char* tooltip = nullptr, bool small_font = false) {
        const bool hov = isHovered(r);
        const bool clicked = hov && input->mouse_pressed && input->active_id == 0;
        setTooltipIfHovered(r, tooltip);

        uint32_t bg = theme::kBgControl;
        uint32_t border = theme::kBorder;
        uint32_t fg = theme::kTextPrimary;

        switch (style) {
            case ButtonStyle::Default:
                bg = hov ? theme::kBgHover : theme::kBgControl;
                border = hov ? theme::kBorderStrong : theme::kBorder;
                fg = theme::kTextPrimary;
                break;
            case ButtonStyle::Primary:
                bg = hov ? 0x17B2F4 : theme::kAccent;
                border = theme::kAccentBright;
                fg = 0x061018;
                break;
            case ButtonStyle::Active:
                bg = hov ? 0x16384E : theme::kAccentTint;
                border = theme::kAccent;
                fg = theme::kAccentBright;
                break;
            case ButtonStyle::Danger:
                bg = hov ? 0xF85959 : theme::kCrimson;
                border = 0xFCA5A5;
                fg = 0xFFFFFF;
                break;
            case ButtonStyle::DangerSubtle:
                bg = hov ? 0x4C1A20 : theme::kCrimsonTint;
                border = theme::kCrimson;
                fg = 0xFCA5A5;
                break;
            case ButtonStyle::Warning:
                bg = hov ? 0x47320E : theme::kAmberTint;
                border = theme::kAmber;
                fg = theme::kAmber;
                break;
            case ButtonStyle::Subtle:
                bg = hov ? theme::kBgControl : theme::kBgPanel;
                border = hov ? theme::kBorder : theme::kBorderSubtle;
                fg = hov ? theme::kTextPrimary : theme::kTextSecondary;
                break;
        }

        fillRound(r, theme::kRadiusSm, bg);
        drawRound(r, theme::kRadiusSm, border, 1.0f);
        drawText(label, r, small_font ? fonts->ui_center_sm : fonts->ui_center, fg);
        return clicked;
    }

    // Compact toggle switch row
    bool toggleRow(float x, float& y, float w, const char* label, bool& value, const char* tooltip = nullptr) {
        RectF row{x, y, w, 24.0f};
        bool hov = isHovered(row);
        setTooltipIfHovered(row, tooltip);

        bool changed = false;
        if (hov && input->mouse_pressed && input->active_id == 0) {
            value = !value;
            changed = true;
        }

        drawText(label, RectF{x, y, w - 42.0f, 24.0f}, fonts->ui_regular,
                 hov ? theme::kTextPrimary : theme::kTextSecondary);

        RectF track{x + w - 34.0f, y + 4.0f, 34.0f, 16.0f};
        fillRound(track, 8.0f, value ? theme::kAccent : theme::kBgControl);
        drawRound(track, 8.0f, value ? theme::kAccentBright : theme::kBorder, 1.0f);

        float knob_x = value ? (track.right() - 14.0f) : (track.x + 2.0f);
        fillRound(RectF{knob_x, track.y + 2.0f, 12.0f, 12.0f}, 6.0f,
                  value ? 0xFFFFFF : theme::kTextSecondary);

        y += 26.0f;
        return changed;
    }

    // Precision horizontal dark slider: drag, shift-fine, double-click reset, hover tooltip
    bool sliderFloat(float x, float& y, float w, const char* label, float& value,
                     float min_v, float max_v, float def_v, const char* fmt_str,
                     const char* tooltip = nullptr, uint32_t id_salt = 0) {
        const uint32_t id = uiHash(label, 2166136261u ^ id_salt);
        RectF row{x, y, w, 34.0f};
        RectF track{x, y + 19.0f, w, 10.0f};
        bool hov = isHovered(row);
        setTooltipIfHovered(row, tooltip);

        bool changed = false;
        if (hov && input->mouse_double_click) {
            if (std::fabs(value - def_v) > 1e-6f) {
                value = def_v;
                changed = true;
            }
            input->active_id = 0;
        } else if (hov && input->mouse_pressed && input->active_id == 0) {
            input->active_id = id;
            input->drag_start_x = input->mouse_x;
            input->drag_start_val = value;
            if (!input->shift_down) {
                float norm = std::clamp((input->mouse_x - track.x) / std::max(1.0f, track.w), 0.0f, 1.0f);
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
                float dx = (input->mouse_x - input->drag_start_x) / std::max(1.0f, track.w);
                nv = std::clamp(input->drag_start_val + dx * (max_v - min_v) * 0.2f, min_v, max_v);
            } else {
                float norm = std::clamp((input->mouse_x - track.x) / std::max(1.0f, track.w), 0.0f, 1.0f);
                nv = min_v + norm * (max_v - min_v);
            }
            if (std::fabs(nv - value) > 1e-6f) {
                value = nv;
                changed = true;
            }
        }

        value = std::clamp(value, min_v, max_v);
        float frac = (max_v > min_v) ? ((value - min_v) / (max_v - min_v)) : 0.0f;

        // Top row: label left, tabular value right
        drawText(label, RectF{x, y, w * 0.65f, 16.0f}, fonts->ui_small,
                 (hov || input->active_id == id) ? theme::kTextPrimary : theme::kTextSecondary);

        char val_buf[64];
        std::snprintf(val_buf, sizeof(val_buf), fmt_str, value);
        drawText(val_buf, RectF{x + w * 0.55f, y, w * 0.45f, 16.0f}, fonts->mono_right,
                 (input->active_id == id) ? theme::kAccentBright : theme::kTextPrimary);

        // Track
        fillRound(track, 3.0f, theme::kBgControl);
        drawRound(track, 3.0f, (hov || input->active_id == id) ? theme::kBorderStrong : theme::kBorder, 1.0f);

        float fill_w = std::max(0.0f, frac * (track.w - 2.0f));
        if (fill_w > 1.0f) {
            fillRound(RectF{track.x + 1.0f, track.y + 1.0f, fill_w, track.h - 2.0f}, 2.0f,
                      (input->active_id == id) ? theme::kAccentBright : theme::kAccent);
        }

        // Subtle thumb indicator
        float thumb_x = track.x + std::clamp(frac * track.w, 3.0f, track.w - 3.0f);
        fillRound(RectF{thumb_x - 2.0f, track.y - 1.0f, 4.0f, track.h + 2.0f}, 2.0f, theme::kTextPrimary);

        y += 37.0f;
        return changed;
    }

    bool sliderInt(float x, float& y, float w, const char* label, int& value,
                   int min_v, int max_v, int def_v, const char* suffix = "",
                   const char* tooltip = nullptr, uint32_t id_salt = 0) {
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
        return ch;
    }

    // Segmented horizontal selector (2..5 options)
    bool segmentedRow(float x, float& y, float w, const char* label, int& selected,
                      const std::vector<const char*>& options, const char* tooltip = nullptr) {
        if (label && label[0]) {
            drawText(label, RectF{x, y, w, 16.0f}, fonts->ui_small, theme::kTextSecondary);
            y += 18.0f;
        }
        bool changed = false;
        const int n = static_cast<int>(options.size());
        if (n <= 0) return false;
        const float gap = 2.0f;
        const float bw = (w - gap * (n - 1)) / static_cast<float>(n);

        for (int i = 0; i < n; ++i) {
            RectF br{x + i * (bw + gap), y, bw, 23.0f};
            bool active = (selected == i);
            if (button(br, options[i], active ? ButtonStyle::Active : ButtonStyle::Default, tooltip, true)) {
                if (selected != i) {
                    selected = i;
                    changed = true;
                }
            }
        }
        y += 28.0f;
        return changed;
    }

    // Compact Hue strip picker (0..360 deg -> RGB8)
    bool hueStripRow(float x, float& y, float w, const char* label, uint8_t rgb[3], uint32_t id_salt = 0) {
        const uint32_t id = uiHash(label, 0x55AA1234u ^ id_salt);
        float hue = theme::rgb8ToHueDeg(rgb[0], rgb[1], rgb[2]);

        drawText(label, RectF{x, y, w - 38.0f, 16.0f}, fonts->ui_small, theme::kTextSecondary);
        // Live swatch
        RectF sw{x + w - 30.0f, y + 2.0f, 30.0f, 12.0f};
        setColorF(D2D1::ColorF(rgb[0] / 255.0f, rgb[1] / 255.0f, rgb[2] / 255.0f, 1.0f));
        rt->FillRoundedRectangle(sw.rounded(2.0f), brush);
        drawRound(sw, 2.0f, theme::kBorderStrong, 1.0f);

        RectF strip{x, y + 19.0f, w, 12.0f};
        const int segs = 36;
        const float seg_w = strip.w / static_cast<float>(segs);
        for (int i = 0; i < segs; ++i) {
            uint8_t r8, g8, b8;
            theme::hsvToRgb8(i * (360.0f / segs), 1.0f, 1.0f, r8, g8, b8);
            setColorF(D2D1::ColorF(r8 / 255.0f, g8 / 255.0f, b8 / 255.0f, 1.0f));
            rt->FillRectangle(D2D1::RectF(strip.x + i * seg_w, strip.y, strip.x + (i + 1) * seg_w + 0.5f, strip.bottom()), brush);
        }
        drawRect(strip, theme::kBorder, 1.0f);

        bool hov = isHovered(strip);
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

        float marker_x = strip.x + (hue / 360.0f) * strip.w;
        fillRect(RectF{marker_x - 2.0f, strip.y - 2.0f, 4.0f, strip.h + 4.0f}, 0xFFFFFF);
        drawRect(RectF{marker_x - 2.0f, strip.y - 2.0f, 4.0f, strip.h + 4.0f}, 0x000000, 1.0f);

        y += 37.0f;
        return changed;
    }

    // Draw tooltip overlay on top of everything
    void drawTooltip(float win_w, float win_h) {
        if (!input || input->tooltip_text.empty()) return;
        float tw = std::min(300.0f, std::max(90.0f, static_cast<float>(input->tooltip_text.size()) * 6.4f + 18.0f));
        float th = 24.0f;
        float tx = std::clamp(input->tooltip_x + 12.0f, 8.0f, win_w - tw - 8.0f);
        float ty = input->tooltip_y + 18.0f;
        if (ty + th > win_h - 8.0f) ty = input->tooltip_y - th - 8.0f;

        RectF r{tx, ty, tw, th};
        fillRound(r, 4.0f, 0x10131A, 0.96f);
        drawRound(r, 4.0f, theme::kBorderStrong, 1.0f);
        drawText(input->tooltip_text, RectF{r.x + 8.0f, r.y, r.w - 16.0f, r.h}, fonts->ui_small, theme::kTextPrimary);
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

// Clean native dark Win32 text-input popup dialog for Preset New / Rename / Duplicate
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

            st->bg_brush = CreateSolidBrush(RGB(22, 25, 32));
            st->edit_brush = CreateSolidBrush(RGB(29, 34, 43));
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
            SetTextColor(hdc, RGB(210, 218, 228));
            SetBkColor(hdc, RGB(22, 25, 32));
            return reinterpret_cast<LRESULT>(st ? st->bg_brush : GetStockObject(BLACK_BRUSH));
        }
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetTextColor(hdc, RGB(236, 240, 246));
            SetBkColor(hdc, RGB(29, 34, 43));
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
    const wchar_t* cls_name = L"LaserBridgeTextPromptCls";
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
