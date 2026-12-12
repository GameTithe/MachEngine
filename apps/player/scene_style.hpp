#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include "engine/modules/catalog.hpp"
#include "engine/modules/module_host.hpp"
#include "engine/render/render_graph.hpp"

namespace maha::runtime {

struct SceneStyle {
    std::string provider;
    std::string ibl_key;
    contracts::RenderSceneLighting lighting;
    render::SceneStyleShaders shaders;
};

std::optional<SceneStyle> select_scene_style(const modules::Json& request, const std::filesystem::path& project,
    const modules::Json& bindings, const modules::ModuleHost& host);

}
