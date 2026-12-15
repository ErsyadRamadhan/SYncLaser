#pragma once

#include "../../common/laser_types.hpp"
#include <vector>
#include <cmath>

namespace laserbridge {

class GridMode {
public:
    // Generates the calibration grid pattern for alignment & 4-corner perspective calibration:
    // - Outer boundary frame [-0.95, +0.95]
    // - Internal 4x4 grid divisions (-0.475, 0.0, +0.475)
    // - Center alignment crosshair & center registration diamond
    // - 4 corner registration L-brackets (TL distinctly accented for orientation check)
    static void generateGrid(const LaserBridgeConfig& config, std::vector<LaserPath>& out_paths) {
        out_paths.clear();
        out_paths.reserve(16);

        const float bound = 0.95f;
        uint8_t r = 0, g = 255, b = 255; // Default crisp cyan calibration grid
        uint8_t mark_r = 255, mark_g = 255, mark_b = 255; // Bright white registration marks
        uint8_t tl_r = 255, tl_g = 190, tl_b = 40;        // Warm amber TL origin marker

        if (config.color_mode == ColorMode::FixedWhite) {
            r = g = b = 255;
            mark_r = mark_g = mark_b = 255;
            tl_r = tl_g = tl_b = 255;
        } else if (config.color_mode == ColorMode::FixedColor) {
            r = config.fixed_color[0];
            g = config.fixed_color[1];
            b = config.fixed_color[2];
            mark_r = r; mark_g = g; mark_b = b;
            tl_r = r; tl_g = g; tl_b = b;
        }

        auto makePt = [&](float x, float y, uint8_t cr, uint8_t cg, uint8_t cb) -> LaserPoint {
            LaserPoint p{};
            p.x = x; p.y = y;
            p.r = cr; p.g = cg; p.b = cb;
            p.flags = 0;
            return p;
        };

        // 1. Outer Boundary Frame
        {
            LaserPath border;
            border.closed = true;
            border.addPoint(makePt(-bound, -bound, r, g, b));
            border.addPoint(makePt( bound, -bound, r, g, b));
            border.addPoint(makePt( bound,  bound, r, g, b));
            border.addPoint(makePt(-bound,  bound, r, g, b));
            out_paths.push_back(std::move(border));
        }

        // 2. Internal 4x4 Grid Lines (-0.475, 0.0, +0.475)
        const float step = bound * 0.5f;
        for (int i = -1; i <= 1; ++i) {
            const float coord = static_cast<float>(i) * step;

            LaserPath vline;
            vline.closed = false;
            vline.addPoint(makePt(coord, -bound, r, g, b));
            vline.addPoint(makePt(coord,  bound, r, g, b));
            out_paths.push_back(std::move(vline));

            LaserPath hline;
            hline.closed = false;
            hline.addPoint(makePt(-bound, coord, r, g, b));
            hline.addPoint(makePt( bound, coord, r, g, b));
            out_paths.push_back(std::move(hline));
        }

        // 3. Center Alignment Crosshair & Registration Diamond
        {
            const float cross_len = 0.18f;
            LaserPath cross_v;
            cross_v.closed = false;
            cross_v.addPoint(makePt(0.0f, -cross_len, mark_r, mark_g, mark_b));
            cross_v.addPoint(makePt(0.0f,  cross_len, mark_r, mark_g, mark_b));
            out_paths.push_back(std::move(cross_v));

            LaserPath cross_h;
            cross_h.closed = false;
            cross_h.addPoint(makePt(-cross_len, 0.0f, mark_r, mark_g, mark_b));
            cross_h.addPoint(makePt( cross_len, 0.0f, mark_r, mark_g, mark_b));
            out_paths.push_back(std::move(cross_h));

            const float dr = 0.08f;
            LaserPath diamond;
            diamond.closed = true;
            diamond.addPoint(makePt( 0.0f, -dr, mark_r, mark_g, mark_b));
            diamond.addPoint(makePt(   dr, 0.0f, mark_r, mark_g, mark_b));
            diamond.addPoint(makePt( 0.0f,   dr, mark_r, mark_g, mark_b));
            diamond.addPoint(makePt(  -dr, 0.0f, mark_r, mark_g, mark_b));
            out_paths.push_back(std::move(diamond));
        }

        // 4. Corner Registration Marks (L-brackets inside each corner for corner-pin calibration)
        const float inset = 0.04f;
        const float tick = 0.14f;
        const float c = bound - inset;

        // TL (-c, -c) — accented origin marker
        {
            LaserPath tl;
            tl.closed = false;
            tl.addPoint(makePt(-c, -c + tick, tl_r, tl_g, tl_b));
            tl.addPoint(makePt(-c, -c,        tl_r, tl_g, tl_b));
            tl.addPoint(makePt(-c + tick, -c, tl_r, tl_g, tl_b));
            out_paths.push_back(std::move(tl));
        }
        // TR (+c, -c)
        {
            LaserPath tr;
            tr.closed = false;
            tr.addPoint(makePt(c - tick, -c, mark_r, mark_g, mark_b));
            tr.addPoint(makePt(c,        -c, mark_r, mark_g, mark_b));
            tr.addPoint(makePt(c, -c + tick, mark_r, mark_g, mark_b));
            out_paths.push_back(std::move(tr));
        }
        // BR (+c, +c)
        {
            LaserPath br;
            br.closed = false;
            br.addPoint(makePt(c, c - tick, mark_r, mark_g, mark_b));
            br.addPoint(makePt(c, c,        mark_r, mark_g, mark_b));
            br.addPoint(makePt(c - tick, c, mark_r, mark_g, mark_b));
            out_paths.push_back(std::move(br));
        }
        // BL (-c, +c)
        {
            LaserPath bl;
            bl.closed = false;
            bl.addPoint(makePt(-c + tick, c, mark_r, mark_g, mark_b));
            bl.addPoint(makePt(-c,        c, mark_r, mark_g, mark_b));
            bl.addPoint(makePt(-c, c - tick, mark_r, mark_g, mark_b));
            out_paths.push_back(std::move(bl));
        }
    }
};

} // namespace laserbridge
