#include "modules/maha.render.toon/toon.hpp"
#include "shaders.hpp"

#include <cmath>
#include <nlohmann/json.hpp>

namespace maha::toon {
namespace {

std::unexpected<kernel::Diagnostic> invalid(std::string path, std::string message)
{
    return std::unexpected(kernel::Diagnostic{"E_RENDER_TOON_SETTINGS", std::move(message), std::move(path)});
}

}

render::SceneStyleShaders shader_sources() noexcept
{
    return {detail::material_shader, detail::outline_shader, false, true};
}

kernel::Result<contracts::RenderSceneLighting> configure(const nlohmann::json& project_settings)
{
    contracts::RenderSceneLighting lighting;
    const auto found = project_settings.find("toon");
    if (found == project_settings.end()) return lighting;
    const auto& settings = *found;
    if (!settings.is_object()) return invalid("/settings/toon", "Expected Toon settings as an object");
    for (const auto& [name, value] : settings.items()) {
        if (name == "outline_color") {
            if (!value.is_array() || value.size() != 3) {
                return invalid("/settings/toon/outline_color", "Expected three linear RGB channels");
            }
            for (std::size_t i = 0; i < lighting.outline_color.size(); ++i) {
                if (!value[i].is_number()) return invalid("/settings/toon/outline_color", "Expected a numeric color");
                const auto channel = value[i].get<double>();
                if (!(channel >= 0 && channel <= 1)) {
                    return invalid("/settings/toon/outline_color", "Outline RGB must be in [0, 1]");
                }
                lighting.outline_color[i] = static_cast<float>(channel);
            }
        } else if (name == "exposure_ev") {
            if (!value.is_number()) return invalid("/settings/toon/exposure_ev", "Expected numeric exposure");
            const auto exposure = value.get<double>();
            if (!std::isfinite(exposure) || std::abs(exposure) > 24) {
                return invalid("/settings/toon/exposure_ev", "Exposure must be finite and within [-24, 24] EV");
            }
            lighting.exposure_ev = static_cast<float>(exposure);
        } else {
            return invalid("/settings/toon/" + name, "Unsupported Toon setting");
        }
    }
    return lighting;
}

}
