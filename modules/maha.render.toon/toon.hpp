#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include "engine/render/render_graph.hpp"

#include <nlohmann/json_fwd.hpp>

namespace maha::toon {

inline constexpr std::string_view module_id = "maha.render.toon";
inline constexpr std::string_view service = "render.style.toon";

render::SceneStyleShaders shader_sources() noexcept;
kernel::Result<contracts::RenderSceneLighting> configure(const nlohmann::json& project_settings);

}
