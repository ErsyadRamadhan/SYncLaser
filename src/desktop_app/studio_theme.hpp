#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#ifdef DrawText
#undef DrawText
#endif
#include <d2d1.h>
#include <dwrite.h>
#include <cstdint>
#include <cmath>
#include <algorithm>

namespace laserbridge::studio {

// SYncLaser — Calm Modern Creative SaaS Palette (Warm Obsidian + Optical Coral Signature Accent)
namespace theme {

inline D2D1_COLOR_F hex(uint32_t rgb, float alpha = 1.0f) {
    float r = static_cast<float>((rgb >> 16) & 0xFF) / 255.0f;
    float g = static_cast<float>((rgb >> 8) & 0xFF) / 255.0f;
    float b = static_cast<float>(rgb & 0xFF) / 255.0f;
    return D2D1::ColorF(r, g, b, alpha);
}

// Surfaces (Warm Obsidian — 60%)
constexpr uint32_t kBgRoot       = 0x0C0D10; // Stage backdrop
constexpr uint32_t kBgCanvasWell = 0x07080A; // 16:9 projection well
constexpr uint32_t kBgPanel      = 0x121318; // Header, left rail, right inspector, bottom strip
constexpr uint32_t kBgCard       = 0x171920; // Soft grouped cards & segmented wells
constexpr uint32_t kBgControl    = 0x1E212B; // Buttons, inputs, inactive zone cells
constexpr uint32_t kBgTrack      = 0x232732; // Slider & toggle tracks
constexpr uint32_t kBgHover      = 0x262A36; // Hover elevation & active segmented pill
constexpr uint32_t kBgActive     = 0x2E3342; // Pressed elevation

// Hairline Borders (drawn via white @ alpha, plus solid fallbacks)
constexpr uint32_t kBorderSubtle  = 0xFFFFFF; // use alpha 0.06f
constexpr uint32_t kBorder        = 0xFFFFFF; // use alpha 0.09f
constexpr uint32_t kBorderStrong  = 0xFFFFFF; // use alpha 0.16f
constexpr uint32_t kHighlightTop  = 0xFFFFFF; // subtle 1px top specular edge
constexpr float    kAlphaSubtle   = 0.06f;
constexpr float    kAlphaBorder   = 0.09f;
constexpr float    kAlphaStrong   = 0.16f;
constexpr float    kAlphaTopEdge  = 0.05f;

// Typography (30% — WCAG AA >= 4.5:1 verified on #121318 and #171920)
constexpr uint32_t kTextPrimary   = 0xF2F3F5;
constexpr uint32_t kTextSecondary = 0xA8B0BE;
constexpr uint32_t kTextMuted     = 0x858D9D;

// Signature Accent — Optical Coral (10%)
constexpr uint32_t kAccent        = 0xFF6B4A;
constexpr uint32_t kAccentHover   = 0xFF8164;
constexpr uint32_t kAccentBright  = 0xFFA088;
constexpr float    kAccentTintA   = 0.13f;
constexpr float    kAccentBorderA = 0.38f;

// Restrained Semantic Signals (Real State Only)
constexpr uint32_t kEmerald       = 0x22C55E; // Online / Live / OK
constexpr uint32_t kAmber         = 0xF59E0B; // Armed / Dwell / Static Guard
constexpr uint32_t kCrimson       = 0xEF4444; // Blackout / Error / Overload
constexpr uint32_t kCrimsonSoft   = 0xFCA5A5;

// Layout Metrics (in DIPs)
constexpr float kTopBarH          = 52.0f;
constexpr float kLeftRailW        = 204.0f;
constexpr float kRightPanelW      = 320.0f;
constexpr float kBottomBarH       = 32.0f;
constexpr float kBottomDrawerH    = 180.0f;
constexpr float kCanvasToolbarH   = 44.0f;

// Concentric Corner Radii
constexpr float kRadiusCard       = 10.0f;
constexpr float kRadiusMd         = 8.0f;
constexpr float kRadiusSm         = 6.0f;
constexpr float kRadiusInner      = 5.0f;
constexpr float kRadiusPill       = 14.0f;

// HSV (h in [0,360), s,v in [0,1]) to RGB8
inline void hsvToRgb8(float h_deg, float s, float v, uint8_t& r, uint8_t& g, uint8_t& b) {
    float h = std::fmod(h_deg, 360.0f);
    if (h < 0.0f) h += 360.0f;
    float c = v * s;
    float x = c * (1.0f - std::fabs(std::fmod(h / 60.0f, 2.0f) - 1.0f));
    float m = v - c;
    float rf = 0, gf = 0, bf = 0;
    if (h < 60.0f)       { rf = c; gf = x; bf = 0; }
    else if (h < 120.0f) { rf = x; gf = c; bf = 0; }
    else if (h < 180.0f) { rf = 0; gf = c; bf = x; }
    else if (h < 240.0f) { rf = 0; gf = x; bf = c; }
    else if (h < 300.0f) { rf = x; gf = 0; bf = c; }
    else                 { rf = c; gf = 0; bf = x; }
    r = static_cast<uint8_t>(std::clamp((rf + m) * 255.0f, 0.0f, 255.0f));
    g = static_cast<uint8_t>(std::clamp((gf + m) * 255.0f, 0.0f, 255.0f));
    b = static_cast<uint8_t>(std::clamp((bf + m) * 255.0f, 0.0f, 255.0f));
}

inline float rgb8ToHueDeg(uint8_t r8, uint8_t g8, uint8_t b8) {
    float r = r8 / 255.0f;
    float g = g8 / 255.0f;
    float b = b8 / 255.0f;
    float mx = std::max({r, g, b});
    float mn = std::min({r, g, b});
    float d = mx - mn;
    if (d < 1e-5f) return 0.0f;
    float h = 0.0f;
    if (mx == r)      h = 60.0f * std::fmod((g - b) / d, 6.0f);
    else if (mx == g) h = 60.0f * (((b - r) / d) + 2.0f);
    else              h = 60.0f * (((r - g) / d) + 4.0f);
    if (h < 0.0f) h += 360.0f;
    return h;
}

} // namespace theme

struct StudioFonts {
    IDWriteTextFormat* ui_regular   = nullptr; // Segoe UI 12.5 Regular
    IDWriteTextFormat* ui_small     = nullptr; // Segoe UI 11.5 Regular
    IDWriteTextFormat* ui_semibold  = nullptr; // Segoe UI 12.0 SemiBold (labels / tabs / active items)
    IDWriteTextFormat* ui_card      = nullptr; // Segoe UI 13.0 SemiBold (card headings)
    IDWriteTextFormat* ui_brand     = nullptr; // Segoe UI 14.5 SemiBold (SYncLaser wordmark)
    IDWriteTextFormat* ui_center    = nullptr; // Segoe UI 12.0 SemiBold centered
    IDWriteTextFormat* ui_center_sm = nullptr; // Segoe UI 11.0 SemiBold centered
    IDWriteTextFormat* ui_right_sm  = nullptr; // Segoe UI 11.0 Regular right-aligned
    IDWriteTextFormat* mono         = nullptr; // Consolas 11.0 Regular (numeric values / status)
    IDWriteTextFormat* mono_small   = nullptr; // Consolas 10.5 Regular (logs / coords)
    IDWriteTextFormat* mono_right   = nullptr; // Consolas 11.0 Regular right-aligned
    IDWriteTextFormat* mono_sm_r    = nullptr; // Consolas 10.5 Regular right-aligned

    bool create(IDWriteFactory* dw) {
        release();
        if (!dw) return false;
        auto mk = [&](const wchar_t* family, DWRITE_FONT_WEIGHT w, float sz,
                      DWRITE_TEXT_ALIGNMENT halign, IDWriteTextFormat** out) -> bool {
            HRESULT hr = dw->CreateTextFormat(
                family, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                sz, L"en-us", out);
            if (FAILED(hr) || !*out) return false;
            (*out)->SetTextAlignment(halign);
            (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            return true;
        };

        bool ok = true;
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    12.5f, DWRITE_TEXT_ALIGNMENT_LEADING,  &ui_regular);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    11.5f, DWRITE_TEXT_ALIGNMENT_LEADING,  &ui_small);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.0f, DWRITE_TEXT_ALIGNMENT_LEADING,  &ui_semibold);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.0f, DWRITE_TEXT_ALIGNMENT_LEADING,  &ui_card);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 14.5f, DWRITE_TEXT_ALIGNMENT_LEADING,  &ui_brand);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.0f, DWRITE_TEXT_ALIGNMENT_CENTER,   &ui_center);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.0f, DWRITE_TEXT_ALIGNMENT_CENTER,   &ui_center_sm);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    11.0f, DWRITE_TEXT_ALIGNMENT_TRAILING, &ui_right_sm);
        ok &= mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    11.0f, DWRITE_TEXT_ALIGNMENT_LEADING,  &mono);
        ok &= mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    10.5f, DWRITE_TEXT_ALIGNMENT_LEADING,  &mono_small);
        ok &= mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    11.0f, DWRITE_TEXT_ALIGNMENT_TRAILING, &mono_right);
        ok &= mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    10.5f, DWRITE_TEXT_ALIGNMENT_TRAILING, &mono_sm_r);
        return ok;
    }

    void release() {
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(ui_regular);
        rel(ui_small);
        rel(ui_semibold);
        rel(ui_card);
        rel(ui_brand);
        rel(ui_center);
        rel(ui_center_sm);
        rel(ui_right_sm);
        rel(mono);
        rel(mono_small);
        rel(mono_right);
        rel(mono_sm_r);
    }
};

} // namespace laserbridge::studio
