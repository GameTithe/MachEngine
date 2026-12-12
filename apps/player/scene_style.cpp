#include "apps/player/scene_style.hpp"

#ifdef MAHA_PLAYER_HAS_PBR
#include "modules/maha.render.pbr/pbr.hpp"
#endif
#ifdef MAHA_PLAYER_HAS_TOON
#include "modules/maha.render.toon/toon.hpp"
#endif

namespace maha::runtime {
namespace {

template<class T>
T checked(kernel::Result<T> result)
{
    if (!result) throw modules::ValidationError(result.error().code, result.error().path, result.error().message);
    return std::move(*result);
}

}

std::optional<SceneStyle> select_scene_style(const modules::Json& request, const std::filesystem::path& project,
    const modules::Json& bindings, const modules::ModuleHost& host)
{
    const auto binding = bindings.find("render.style");
    if (binding == bindings.end()) return {};
    const auto provider = binding->at("provider").get<std::string>();
#ifdef MAHA_PLAYER_HAS_PBR
    if (provider == pbr::pbr_module && host.invoke(host.owner_of(provider), pbr::pbr_service)) {
        auto pbr_style = checked(pbr::configure(request, project));
        return SceneStyle{provider, std::move(pbr_style.ibl_key), std::move(pbr_style.lighting),
            {pbr::pbr_shader_source(), {}, true, false}};
    }
#endif
#ifdef MAHA_PLAYER_HAS_TOON
    if (provider == toon::module_id && host.invoke(host.owner_of(provider), toon::service)) {
        return SceneStyle{provider, {}, checked(toon::configure(request)), toon::shader_sources()};
    }
#endif
    throw modules::ValidationError("E_RENDER_STYLE", "/bindings/render.style", "Selected renderer style is unavailable");
}

}
