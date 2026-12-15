#pragma once

#include "../../common/laser_types.hpp"
#include <vector>

namespace laserbridge {

class TraceClipMode {
public:
    // Crisp outline tracing — avoids unnecessary copies when output aliases input.
    static void process(const std::vector<LaserPath>& input_paths,
                        const LaserBridgeConfig& /*config*/,
                        std::vector<LaserPath>& out_paths) {
        if (&out_paths == &input_paths) {
            return;
        }
        out_paths.clear();
        out_paths.reserve(input_paths.size());
        for (const auto& p : input_paths) {
            if (!p.points.empty()) {
                out_paths.push_back(p);
            }
        }
    }
};

} // namespace laserbridge
