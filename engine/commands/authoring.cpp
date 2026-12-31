#include "engine/commands/authoring.hpp"

#include "engine/assets/verified_reference.hpp"
#include "engine/commands/launch.hpp"
#include "engine/commands/prefab.hpp"
#include "engine/modules/player_profile.hpp"
#include "engine/modules/resolver.hpp"
#include "engine/world/world.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <set>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

namespace maha::commands {
namespace fs = std::filesystem;
namespace {

using modules::ValidationError;

std::string digest(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw ValidationError("E_SCENE_IO", "/scene", "Cannot open the scene");
    stream.exceptions(std::ios::badbit);
    return modules::sha256(std::string(std::istreambuf_iterator<char>(stream), {}));
}

fs::path snapshot_path(const fs::path& root, const std::string& hash)
{
    if (hash.size() != 64 || hash.find_first_not_of("0123456789abcdef") != std::string::npos) {
        throw ValidationError("E_SCENE_HASH", "/settings/scene_snapshot", "Invalid scene content hash");
    }
    const auto directory = root / "scenes";
    const auto path = directory / (hash + ".scene.json");
    for (const auto* entry : {&directory, &path}) {
        const auto flags = GetFileAttributesW(entry->c_str());
        if (flags == INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) continue;
        } else if (!(flags & FILE_ATTRIBUTE_REPARSE_POINT) &&
                   bool(flags & FILE_ATTRIBUTE_DIRECTORY) == (entry == &directory)) continue;
        throw ValidationError("E_SCENE_IO", "/scene", "Expected a local scene snapshot inside the project");
    }
    return path;
}

template<class T>
T checked(kernel::Result<T> result)
{
    if (!result) {
        const auto& error = result.error();
        throw ValidationError(error.code, error.path, error.message);
    }
    return std::move(*result);
}

bool references(const Json& input, const std::string& id)
{
    if (input.is_string()) return input.get_ref<const std::string&>().find(id) != std::string::npos;
    if (!input.is_structured()) return false;
    if (input.contains(id)) return true;
    return std::ranges::any_of(input, [&](const Json& item) { return references(item, id); });
}

kernel::Mat4 matrix_of(const world::PlayWorld& world, const std::string& id)
{
    return checked(world.world_transform(checked(world.resolve(checked(kernel::Uuid::parse(id))))));
}

Json decompose(const kernel::Mat4& local)
{
    // Kernel uses row vectors, so the lengths of the basis rows are the local scales.
    auto r = local.rows;
    double scale[3]{};
    for (int i = 0; i < 3; ++i) {
        scale[i] = std::hypot(r[i][0], r[i][1], r[i][2]);
        if (!std::isfinite(scale[i]) || scale[i] == 0) {
            throw ValidationError("E_TRANSFORM", "/parent", "Parent produces a degenerate local transform");
        }
        for (int j = 0; j < 3; ++j) r[i][j] /= scale[i];
    }
    double q[4]{};
    const double trace = r[0][0] + r[1][1] + r[2][2];
    if (trace > 0) {
        q[3] = std::sqrt(1 + trace) / 2;
        for (int i = 0; i < 3; ++i) {
            const auto j = (i + 1) % 3, k = (i + 2) % 3;
            q[i] = (r[j][k] - r[k][j]) / (4 * q[3]);
        }
    } else {
        int i = r[1][1] > r[0][0] ? 1 : 0;
        if (r[2][2] > r[i][i]) i = 2;
        const auto j = (i + 1) % 3, k = (i + 2) % 3;
        q[i] = std::sqrt(1 + r[i][i] - r[j][j] - r[k][k]) / 2;
        q[j] = (r[i][j] + r[j][i]) / (4 * q[i]);
        q[k] = (r[i][k] + r[k][i]) / (4 * q[i]);
        q[3] = (r[j][k] - r[k][j]) / (4 * q[i]);
    }
    const auto rebuilt = checked(kernel::local_matrix({{r[3][0], r[3][1], r[3][2]},
        {q[0], q[1], q[2], q[3]}, {scale[0], scale[1], scale[2]}}));
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            if (std::abs(rebuilt.rows[i][j] - local.rows[i][j]) > 1e-8 * scale[i]) {
                throw ValidationError("E_TRANSFORM", "/parent", "Reparenting would require shear");
            }
        }
    }
    return {{"translation", {r[3][0], r[3][1], r[3][2]}}, {"rotation", q}, {"scale", scale}};
}

void edit(Json& entities, const world::AuthoringWorld& scene, const Json& settings,
          const std::string& id, std::string_view field, const Json& value)
{
    const auto entity = std::ranges::find_if(entities, [&](const Json& item) { return item.at("id") == id; });
    if (field == "create") {
        if (entity != entities.end()) throw ValidationError("E_DUPLICATE", id, "Entity already exists");
        const Json transform{{"translation", value}, {"rotation", {0,0,0,1}}, {"scale", {1,1,1}}};
        const Json mesh{{"asset_id", "builtin.cube"}, {"color", {0.29, 0.69, 0.96, 1}}};
        entities.push_back({{"id", id}, {"parent", nullptr},
            {"components", {{"transform", transform}, {"mesh_renderer", mesh}}}});
        return;
    }
    if (entity == entities.end()) throw ValidationError("E_ENTITY", id, "Unknown scene entity");
    auto& components = entity->at("components");
    if (field == "name") {
        (*entity)["name"] = value;
    } else if (field == "duplicate" && value.is_string() && components.contains("mesh_renderer")) {
        // Gameplay bindings and colliders refer to a single actor. Duplicate just its visual.
        auto transform = components.at("transform");
        auto& x = transform.at("translation").at(0);
        x = x.get<double>() + 1.5;
        Json copy{{"id", checked(kernel::Uuid::parse(value.get<std::string>())).str()},
                  {"parent", entity->value("parent", Json(nullptr))},
                  {"components", {{"transform", transform}, {"mesh_renderer", components.at("mesh_renderer")}}}};
        if (entity->contains("name")) copy["name"] = entity->at("name");
        entities.push_back(std::move(copy));
    } else if (field == "delete" && value == true) {
        check_entity_removal(entities, settings, id);
        entities.erase(entity);
    } else if (field == "parent" && (value.is_string() || value.is_null())) {
        const auto world = scene.create_play_world();
        const auto original = matrix_of(*world, id);
        const auto parent = value.is_null() ? kernel::Mat4::identity() : matrix_of(*world, value.get<std::string>());
        components["transform"] = decompose(original * checked(kernel::inverse(parent)));
        (*entity)["parent"] = value;
    } else if (field == "translation" || field == "rotation" || field == "scale") {
        components.at("transform")[field] = value;
    } else if (field == "color" && components.contains("mesh_renderer")) {
        components.at("mesh_renderer")["color"] = value;
    } else if (field == "asset_id" && components.contains("mesh_renderer") && value.is_string()) {
        components.at("mesh_renderer")["asset_id"] = checked(kernel::Uuid::parse(value.get<std::string>())).str();
    } else {
        throw ValidationError("E_ARGUMENT", "--field", "Unsupported scene operation or missing component");
    }
}

}

void check_entity_removal(const Json& entities, const Json& settings, const std::string& id)
{
    auto references_to_check = settings;
    if (settings.contains("project_sections") && settings.at("project_sections").contains("studio.game")) {
        auto& roles = references_to_check.at("project_sections").at("studio.game").at("data").at("roles");
        // Optional bindings remain in the project so Undo can restore the original role and animation.
        for (auto& [name, binding] : roles.items())
            if (binding.at("required") == false && binding.at("entity") == id) binding.erase("entity");
    }
    if (references(references_to_check, id) || std::ranges::any_of(entities, [&](const Json& other) {
            return other.at("id") != id && references(other, id);
        })) {
        throw ValidationError("E_ENTITY_REFERENCED", id, "Remove child and gameplay references before deleting");
    }
}

fs::path action_scene(const fs::path& root, const Json& project)
{
    const auto source = root / "primitive.scene.json";
    const auto& settings = project.at("settings");
    if (!settings.contains("scene_snapshot")) return source;
    const auto& reference = settings.at("scene_snapshot");
    if (!reference.is_object() || reference.size() != 2 || !reference.contains("sha256") ||
        !reference.at("sha256").is_string() || reference.value("source_sha256", Json(nullptr)) != digest(source)) {
        throw ValidationError("E_SCENE_STALE", "/settings/scene_snapshot", "The original scene changed or the snapshot reference is invalid");
    }
    const auto& hash = reference.at("sha256").get_ref<const std::string&>();
    const auto path = snapshot_path(root, hash);
    if (digest(path) != hash) throw ValidationError("E_SCENE_HASH", "/scene", "Scene snapshot changed");
    return path;
}

Json select_preset(const Json& active, const Json& preset)
{
    if (!maha::modules::is_action_profile(preset.at("id").get_ref<const std::string&>()) ||
        active.at("target") != preset.at("target")) {
        throw ValidationError("E_PROFILE_PRESET", "/preset", "Choose a supported action preset for the current target");
    }
    auto candidate = active;
    candidate["preset"] = {{"id", preset.at("id")}, {"version", preset.at("version")}};
    const auto& next_bindings = preset.at("bindings");
    std::set<std::string> replaced_providers;
    for (const auto& [slot, owner] : active.at("bindings").items()) {
        if (next_bindings.contains(slot) && next_bindings.at(slot) != owner) {
            replaced_providers.insert(owner.get<std::string>());
        }
    }
    auto roots = preset.at("modules");
    const auto& next_roots = preset.at("modules");
    for (const auto& root : active.at("modules")) {
        const auto& id = root.at("id").get_ref<const std::string&>();
        if (!replaced_providers.contains(id) &&
            std::ranges::none_of(next_roots, [&](const Json& target) { return target.at("id") == id; })) {
            roots.push_back(root);
        }
    }
    candidate["modules"] = std::move(roots);
    candidate["bindings"] = next_bindings;
    auto settings = preset.at("settings");
    settings.update(active.at("settings"), true);
    candidate["settings"] = std::move(settings);
    return candidate;
}

namespace {
world::AssetResolver scene_assets(const fs::path& root)
{
    // A synchronous edit only changes the in-memory scene. Check each distinct
    // reference once for its input and output. Publishing starts a fresh check.
    return [root, verified = std::set<std::string>{}](const kernel::Uuid& id) mutable {
        const auto key = id.str();
        if (verified.contains(key)) return true;
        if (!assets::VerifiedReference::ready(root, id)) return false;
        verified.insert(key);
        return true;
    };
}

void check_scene(const Json& document, const world::AssetResolver& resolve)
{
    const auto next = checked(world::AuthoringWorld::from_json(document, resolve));
    checked(next.collider_bodies());
    checked(next.character_motors());
}
}

Json edit_scene(const fs::path& root, Json document, const Json& settings,
                std::string_view entity, std::string_view field, const Json& value)
{
    const auto resolve = scene_assets(root);
    const auto scene = checked(world::AuthoringWorld::from_json(document, resolve));
    edit(document.at("entities"), scene, settings, checked(kernel::Uuid::parse(entity)).str(), field, value);
    check_scene(document, resolve);
    return document;
}

Json plan_draft(const fs::path& root, const modules::Catalog& catalog, const ProjectSnapshot& base,
                const Json& original_scene, const Json& edited_scene, Json candidate)
{
    if (!modules::is_action_profile(candidate.at("preset").at("id").get_ref<const std::string&>())) {
        throw ValidationError("E_PROFILE", "/preset", "Scene edits require an action profile");
    }
    const auto source_hash = digest(root / "primitive.scene.json");
    std::ifstream input(action_scene(root, base.document), std::ios::binary);
    if (Json::parse(input) != original_scene) {
        throw ValidationError("E_SCENE_STALE", "/scene", "The scene changed outside the editor");
    }
    validate_prefabs(edited_scene, candidate.at("settings"));
    if (edited_scene != original_scene) {
        check_scene(edited_scene, scene_assets(root));
        const auto bytes = edited_scene.dump(2) + '\n';
        const auto hash = modules::sha256(bytes);
        const auto path = snapshot_path(root, hash);
        fs::create_directories(path.parent_path());
        if (!fs::exists(path)) modules::create_file_atomically(path, bytes);
        else if (digest(path) != hash) throw ValidationError("E_SCENE_HASH", "/scene", "Conflicting scene snapshot");
        candidate["settings"]["scene_snapshot"] = {{"source_sha256", source_hash}, {"sha256", hash}};
    }
    auto plan = plan_change(root, candidate, catalog, &base);
    validate_action_candidate(root, candidate);
    return plan;
}

Json plan_scene(const fs::path& root, const modules::Catalog& catalog,
                std::string_view entity, std::string_view field, const Json& value)
{
    const auto active = snapshot_project(root);
    if (!modules::is_action_profile(active.document.at("preset").at("id").get_ref<const std::string&>())) {
        throw ValidationError("E_PROFILE", "/preset", "Scene edits require an action profile");
    }
    std::ifstream input(action_scene(root, active.document), std::ios::binary);
    auto original = Json::parse(input);
    auto candidate = active.document;
    auto edited = original;
    if (field == "create") edited = edit_scene(root, original, candidate.at("settings"), entity, field, value);
    else edit_prefab(root, edited, candidate.at("settings"), entity, field, value);
    return plan_draft(root, catalog, active, original, edited, std::move(candidate));
}

}
