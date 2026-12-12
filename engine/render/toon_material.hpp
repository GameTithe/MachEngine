#pragma once

#include "engine/contracts/render_snapshot.hpp"

#include <algorithm>

namespace maha::render {

inline bool valid_toon_material(const contracts::RenderToonMaterial& material)
{
    if (material.thresholds.empty() || material.thresholds.size() > 7
        || !(material.outline_width_px >= 0 && material.outline_width_px <= 8)
        || !std::ranges::all_of(material.shadow_color_linear, [](float channel) {
            return channel >= 0 && channel <= 1;
        })) return false;

    float previous = 0;
    for (const auto threshold : material.thresholds) {
        if (!(threshold > previous && threshold < 1)) return false;
        previous = threshold;
    }
    return true;
}

}
