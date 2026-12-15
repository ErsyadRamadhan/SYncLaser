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

// Pro VJ / Laser Control Studio Palette (zero gradients, zero AI-slop glow)
namespace theme {

inline D2D1_COLOR_F hex(uint32_t rgb, float alpha = 1.0f) {
    float r = static_cast<float>((rgb >> 16) & 0xFF) / 255.0f;
    float g = static_cast<float>((rgb >> 8) & 0xFF) / 255.0f;
    float b = static_cast<float>(rgb & 0xFF) / 255.0f;
    return D2D1::ColorF(r, g, b, alpha);
}

// Surfaces
constexpr uint32_t kBgRoot       = 0x0F1115; // Main window & stage root
constexpr uint32_t kBgCanvasWell = 0x090B0E; // Laser projection viewport well
constexpr uint32_t kBgPanel      = 0x161920; // Inspector & top/bottom bars
constexpr uint32_t kBgControl    = 0x1D222B; // Control well, tracks, buttons
constexpr uint32_t kBgHover      = 0x252C38; // Hover elevation
constexpr uint32_t kBgActive     = 0x2D3645; // Pressed / selected tab fill

// Separators & borders (crisp 1px)
constexpr uint32_t kBorder       = 0x2A313D;
constexpr uint32_t kBorderSubtle = 0x202631;
constexpr uint32_t kBorderStrong = 0x3A4454;

// Typography
constexpr uint32_t kTextPrimary   = 0xE8ECF2;
constexpr uint32_t kTextSecondary = 0x9AA4B2;
constexpr uint32_t kTextMuted     = 0x647082;

// Deliberate Functional Accents
constexpr uint32_t kAccent        = 0x0EA5E9; // Electric cyan-blue primary active
constexpr uint32_t kAccentBright  = 0x22D3EE; // Blanking transit / active pin highlight
constexpr uint32_t kAccentTint    = 0x122A3A; // Subtle active tab / toggle background

// Semantic Real-State Signals
constexpr uint32_t kEmerald       = 0x10B981; // Connected / Live / OK
constexpr uint32_t kEmeraldTint   = 0x0D2B22;
constexpr uint32_t kAmber         = 0xF59E0B; // Warning / Armed Caution / Dwell / Hotspot
constexpr uint32_t kAmberTint     = 0x33240B;
constexpr uint32_t kCrimson       = 0xEF4444; // Blackout / Panic / Armed Hot / Error
constexpr uint32_t kCrimsonDark   = 0xB91C1C;
constexpr uint32_t kCrimsonTint   = 0x361418;

// Layout Metrics (in DIPs)
constexpr float kTopBarH          = 48.0f;
constexpr float kLeftPanelW       = 292.0f;
constexpr float kRightPanelW      = 304.0f;
constexpr float kBottomBarH       = 34.0f;
constexpr float kBottomDrawerH    = 176.0f;
constexpr float kCanvasToolbarH   = 36.0f;
constexpr float kRadiusSm         = 4.0f;
constexpr float kRadiusMd         = 6.0f;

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
    IDWriteTextFormat* ui_regular   = nullptr; // Segoe UI 12
    IDWriteTextFormat* ui_small     = nullptr; // Segoe UI 11
    IDWriteTextFormat* ui_semibold  = nullptr; // Segoe UI 11.5 SemiBold
    IDWriteTextFormat* ui_brand     = nullptr; // Segoe UI 13 Bold
    IDWriteTextFormat* mono         = nullptr; // Consolas 11
    IDWriteTextFormat* mono_small   = nullptr; // Consolas 10.5
    IDWriteTextFormat* ui_center    = nullptr; // Segoe UI 11.5 centered
    IDWriteTextFormat* ui_center_sm = nullptr; // Segoe UI 10.5 centered
    IDWriteTextFormat* mono_right   = nullptr; // Consolas 11 right-aligned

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
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    12.0f, DWRITE_TEXT_ALIGNMENT_LEADING,  &ui_regular);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    11.0f, DWRITE_TEXT_ALIGNMENT_LEADING,  &ui_small);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.5f, DWRITE_TEXT_ALIGNMENT_LEADING,  &ui_semibold);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_BOLD,      13.0f, DWRITE_TEXT_ALIGNMENT_LEADING,  &ui_brand);
        ok &= mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    11.0f, DWRITE_TEXT_ALIGNMENT_LEADING,  &mono);
        ok &= mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    10.5f, DWRITE_TEXT_ALIGNMENT_LEADING,  &mono_small);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.5f, DWRITE_TEXT_ALIGNMENT_CENTER,   &ui_center);
        ok &= mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 10.5f, DWRITE_TEXT_ALIGNMENT_CENTER,   &ui_center_sm);
        ok &= mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    11.0f, DWRITE_TEXT_ALIGNMENT_TRAILING, &mono_right);
        return ok;
    }

    void release() {
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(ui_regular);
        rel(ui_small);
        rel(ui_semibold);
        rel(ui_brand);
        rel(mono);
        rel(mono_small);
        rel(ui_center);
        rel(ui_center_sm);
        rel(mono_right);
    }
};

} // namespace laserbridge::studio
