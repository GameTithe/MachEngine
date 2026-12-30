#include "engine/commands/assetdb.hpp"

#include "engine/commands/authoring.hpp"
#include "engine/contracts/animation_pose.hpp"
#include "engine/modules/player_profile.hpp"
#include "engine/assets/render_asset.hpp"
#include "engine/assets/player_motion.hpp"
#include "engine/assets/vfx_catalog.hpp"
#include "engine/render/toon_material.hpp"
#include "engine/world/world.hpp"

#ifdef MAHA_PROJECT_SEED_COOKER
#include "tools/assetcook/cook.hpp"
#endif

#include <algorithm>
#include <set>
#include <type_traits>

namespace maha::commands {
namespace fs = std::filesystem;
using modules::ValidationError;

#ifdef MAHA_PROJECT_SEED_COOKER
namespace {

template<class T>
T require(kernel::Result<T> value)
{
    if (!value) {
        const auto& error = value.error();
        throw ValidationError(error.code, error.path, error.message);
    }
    if constexpr (!std::is_void_v<T>) return std::move(*value);
}

fs::path relative_path(const std::string& text)
{
    const auto path = fs::u8path(text);
    if (path.has_root_path() || text.find('\0') != std::string::npos || text.find(':') != std::string::npos ||
        std::find(path.begin(), path.end(), fs::path("..")) != path.end()) {
        throw ValidationError("E_ASSET_PATH", {}, "Expected a project-relative asset path");
    }
    return path;
}

assets::ReimportRequest parse_request(const fs::path& project, const Json& request, std::uint64_t revision)
{
    if (!request.is_object()) throw ValidationError("E_ARGUMENT", {}, "Expected an asset reimport request");
    assets::ReimportRequest result{.project = project};
    for (const auto& [key, value] : request.items()) {
        if (key == "expected_revision") {
            if (!value.is_number_integer() || value != revision) {
                throw ValidationError("E_STALE_REVISION", key, "Project changed after asset inspection");
            }
            continue;
        }
        if (key == "variants" && value.is_null()) {
            result.variants = fs::path{};
            continue;
        }
        if (key == "expected_variants" && value.is_string()) {
            result.expected_variants = value.get<std::string>();
            continue;
        }
        if (!value.is_string() || value == "") throw ValidationError("E_ARGUMENT", key, "Expected a nonempty value");
        const auto& text = value.get_ref<const std::string&>();
        if (key == "asset_id") result.asset_id = text;
        else if (key == "source") result.source = relative_path(text);
        else if (key == "variants") result.variants = relative_path(text);
        else if (key == "style") result.style = text;
        else if (key == "target") result.target = text;
        else if (key == "expected_key") result.expected_key = text;
        else if (key == "expected_source") result.expected_source = text;
        else throw ValidationError("E_ARGUMENT", key, "Unknown asset reimport option");
    }
    return result;
}

void validate_animation(const Json& settings, const assets::ReadyAsset& asset)
{
    if (!settings.contains("combat") || !settings.at("combat").contains("animation")) return;
    const auto& binding = settings.at("combat").at("animation");
    if (binding.at("asset_id") != asset.record.at("asset_id")) return;
    auto rig = require(animation::Rig::from_cooked(asset.metadata, binding.value("skin", std::size_t{})));
    auto clip = require(animation::Clip::from_cooked(asset.metadata, binding.value("attack_clip", std::size_t{})));
    animation::Animator animator(std::move(rig));
    if (binding.contains("motion_set")) assets::player_motion(asset.metadata, binding, animator);
    require(animator.on_event(0, std::make_shared<animation::Clip>(std::move(clip)), animation::Playback::once));
    require(animator.sample(0));
}

void validate_candidate(const fs::path& root, const Json& project, const assets::ReadyAsset& asset)
{
    const auto& settings = project.at("settings");
    const auto& id = asset.record.at("asset_id").get_ref<const std::string&>();
    validate_animation(settings, asset);
    const auto& profile = project.at("preset").at("id").get_ref<const std::string&>();
    const auto scene = modules::is_action_profile(profile) ? action_scene(root, project) : root / "primitive.scene.json";
    if (!modules::is_action_profile(profile) && !fs::exists(scene)) return;

    std::set<std::string> resolved;
    const auto authored_world = require(world::AuthoringWorld::load(scene, [&](const kernel::Uuid& reference) {
        const auto key = reference.str();
        if (key == id || resolved.contains(key)) return true;
        if (!assets::read_ready_asset(root, reference)) return false;
        resolved.insert(key);
        return true;
    }));
    const auto authored = authored_world.to_json();
    std::set<std::string> meshes;
    for (const auto& entity : authored.at("entities")) {
        const auto& components = entity.at("components");
        if (components.contains("mesh_renderer") && components.at("mesh_renderer").at("asset_id") == id) {
            meshes.insert(entity.at("id").get<std::string>());
        }
    }
    if (meshes.empty()) return;

    const auto rendered = assets::load_render_asset(asset);
    const auto toon = project.at("bindings").value("render.style", "") == "maha.render.toon";
    std::set<std::size_t> skins;
    for (const auto& part : rendered.parts) {
        if (part.skin && skins.insert(*part.skin).second) {
            const animation::Animator bind(require(animation::Rig::from_cooked(asset.metadata, *part.skin)));
            require(bind.sample(0));
        }
        if (toon) {
            const auto& geometry = *rendered.geometry;
            const auto& variant = geometry.materials[geometry.primitives[part.primitive].material].toon;
            if (!variant || !render::valid_toon_material(*variant)) {
                throw ValidationError("E_RENDER_TOON_MATERIAL", id, "Referenced mesh needs a valid Toon variant");
            }
        }
    }
    if (settings.contains("character_presentation")) {
        for (const auto& head : settings.at("character_presentation").at("head_sections")) {
            if (meshes.contains(head.at("mesh_entity").get<std::string>()) &&
                std::ranges::find(rendered.parts, head.at("node").get<std::size_t>(), &assets::RenderPart::node)
                    == rendered.parts.end()) {
                throw ValidationError("E_CHARACTER_PRESENTATION", id, "Reimport removes a referenced head mesh node");
            }
        }
    }
}

} // namespace
#endif

Json list_assets(const fs::path& project)
{
#ifdef MAHA_PROJECT_SEED_COOKER
    return with_project_snapshot(project, [&](const ProjectSnapshot& snapshot) {
        Json result{{"revision", snapshot.revision}, {"assets", assets::list_cooked_assets(project)},
                    {"vfx", Json::array()}};
        // Keep the editor available for repair, even when a published effect is damaged.
        try {
            result["vfx"] = assets::read_vfx_catalog(project, snapshot.document.at("settings")).effects;
        } catch (const ValidationError& error) {
            result["vfx_error"] = {{"code", error.code}, {"path", error.location}, {"message", error.what()}};
        }
        return result;
    });
#else
    throw ValidationError("E_ASSET_COOKER", {}, "Asset inspection requires a development build");
#endif
}

Json reimport_asset(const fs::path& project, const Json& request)
{
#ifdef MAHA_PROJECT_SEED_COOKER
    return with_project_snapshot(project, [&](const ProjectSnapshot& snapshot) {
        const auto input = parse_request(project, request, snapshot.revision);
        auto result = assets::reimport(input, [&](const assets::ReadyAsset& candidate) {
            validate_candidate(project, snapshot.document, candidate);
        });
        result["revision"] = snapshot.revision;
        return result;
    });
#else
    throw ValidationError("E_ASSET_COOKER", {}, "Asset reimport requires a development build");
#endif
}

}
