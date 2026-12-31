#include "document.hpp"
#include "project_sections.hpp"
#include "creation.hpp"

#include "engine/assets/render_asset.hpp"
#include "engine/assets/ready.hpp"
#include "engine/contracts/avatar_grip.hpp"
#include "engine/commands/launch.hpp"
#include "engine/commands/module_settings.hpp"
#include "engine/commands/assetdb.hpp"
#include "engine/commands/combat_script.hpp"
#include "engine/commands/project.hpp"
#include "engine/commands/prefab.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/player_profile.hpp"
#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>

namespace maha::studio {
using modules::ValidationError;

std::string utf8(const fs::path& path)
{
    const auto bytes = path.u8string();
    return std::string(bytes.begin(), bytes.end());
}

fs::path preset_file(const std::string& preset)
{
    if (!modules::is_action_profile(preset)) throw ValidationError("E_PROFILE", "", "Choose an action preset");
    return fs::u8path(MAHA_SOURCE_ROOT) / "presets" / (preset + ".preset.json");
}

const Json* find_entity(const Json& scene, std::string_view id)
{
    const auto& entities = scene.at("entities");
    const auto it = std::ranges::find_if(entities, [&](const Json& item) { return item.at("id").get_ref<const std::string&>() == id; });
    return it == entities.end() ? nullptr : &*it;
}

std::string entity_name(const Json& entity)
{
    if (entity.contains("name")) return entity.at("name").get<std::string>();
    const auto& id = entity.at("id").get_ref<const std::string&>();
    if (id.starts_with("73000000-0000-4000-8000-000000000")) {
        static const std::map<std::string_view, std::string_view> labels{
            {"001", "Player"}, {"002", "Hit sphere"}, {"003", "Body pivot"},
            {"010", "Enemy"}, {"011", "Hit sphere"}, {"012", "Body pivot"},
            {"100", "Arena floor"}, {"102", "South wall"}, {"104", "North wall"},
            {"106", "East wall"}, {"108", "West wall"}, {"110", "Divider"},
            {"112", "Barrier A"}, {"114", "Barrier B"}, {"116", "Step 01"},
            {"118", "Step 02"}, {"120", "Step 03"}, {"122", "Ramp"}};
        if (const auto it = labels.find(std::string_view(id).substr(33)); it != labels.end())
            return std::string(it->second);
        if (entity.at("components").contains("mesh_renderer")) return "Surface";
    }
    const auto& parts = entity.at("components");
    return std::string(parts.contains("mesh_renderer") ? "Mesh " : "Object ") + id.substr(0, 6);
}

bool Draft::same_data(const Draft& other) const
{
    return project == other.project && scene == other.scene;
}

namespace {

void set_loadout(const fs::path& root, Json& scene, Json& settings, const std::string& id, const Json& value)
{
    if (!value.is_object() || value.size() != 2 || !value.contains("model") || !value.contains("weapon") ||
        (value.at("model").is_null() && value.at("weapon").is_null()))
        throw ValidationError("E_ARGUMENT", "/value", "캐릭터 모델이나 무기 중 하나 이상을 지정하세요.");
    auto& entities = scene.at("entities");
    const auto player = std::ranges::find_if(entities, [&](const Json& e) { return e.at("id") == id; });
    if (player == entities.end() || !player->at("components").contains("character_motor") ||
        !player->at("components").contains("mesh_renderer") || settings.at("arena").at("enemy") == id ||
        !settings.contains("character_presentation") || !commands::prefab_info(settings, id).is_null())
        throw ValidationError("E_ENTITY", "/entity", "플레이어 캐릭터만 장비를 설정할 수 있습니다.");

    const auto registry = commands::list_assets(root).at("assets");
    for (const auto& [slot, asset] : value.items()) {
        if (asset.is_null()) continue;
        if (!asset.is_string() || std::ranges::none_of(registry, [&](const Json& record) {
                return record.at("asset_id") == asset && !record.value("stale", false);
            }))
            throw ValidationError("E_ASSET_STALE", "/value/" + slot, "등록된 최신 3D 모델을 선택하세요.");
    }
    auto& presentation = settings.at("character_presentation");
    auto loadout = presentation.value("loadout", Json{{"actor",id},{"weapon",nullptr}});
    if (loadout.at("actor") != id)
        throw ValidationError("E_ENTITY", "/entity", "다른 캐릭터에 연결된 장비입니다.");
    const auto& model = value.at("model");
    const auto& weapon = value.at("weapon");
    const auto held = std::ranges::find_if(entities, [&](const Json& e) { return e.at("id") == loadout.at("weapon"); });
    if (!loadout.at("weapon").is_null() && (held == entities.end() || held->at("parent") != id ||
        !held->at("components").contains("mesh_renderer") ||
        !commands::prefab_info(settings, held->at("id").get<std::string>()).is_null()))
        throw ValidationError("E_ENTITY", "/value/weapon", "장착된 무기의 연결 상태를 확인하세요.");
    const auto previous = player->at("components").at("mesh_renderer").at("asset_id").get<std::string>();
    if (weapon.is_null() && model == previous) return;
    Json restored;
    if (!model.is_null() && previous != model.get_ref<const std::string&>()) {
        const auto uuid = kernel::Uuid::parse(model.get<std::string>());
        const auto ready = uuid ? assets::read_ready_asset(root, *uuid) : std::nullopt;
        if (!ready) throw ValidationError("E_ASSET_STALE", "/value/model", "모델을 다시 가져오세요.");
        restored = saved_motion(settings, model.get_ref<const std::string&>(), ready->metadata);
        const auto render = assets::load_render_asset(*ready);
        auto& heads = presentation.at("head_sections").get_ref<Json::array_t&>();
        std::erase_if(heads, [&](const Json& head) { return head.at("mesh_entity") == id; });
        // Node numbers are local to a cooked mesh. Never reuse the previous avatar's head index.
        for (std::size_t i = 0; i < render.geometry->node_head_masks.size(); ++i) {
            if (render.geometry->node_head_masks[i].whole_mesh &&
                std::ranges::find(render.parts, i, &assets::RenderPart::node) != render.parts.end())
                heads.push_back({{"actor",id},{"mesh_entity",id},{"node",i}});
        }
        player->at("components")["mesh_renderer"] = {{"asset_id",model},{"color",{1,1,1,1}}};
    }
    const auto& active = player->at("components").at("mesh_renderer").at("asset_id").get_ref<const std::string&>();
    auto origin = contracts::weapon_origin(active);
    auto old_origin = contracts::weapon_origin(previous);
    bool animated_grip = false;
    bool previous_grip = false;
    if (active == contracts::arena_avatar && active != previous && settings.contains("combat") &&
        !settings.at("combat").contains("animation"))
        settings.at("combat")["animation"] = {{"asset_id",active},{"skin",0},{"attack_clip",0}};
    if (settings.contains("combat") && settings.at("combat").contains("animation")) {
        auto& animation = settings.at("combat").at("animation");
        if (animation.contains("motion_set") && animation.at("asset_id") == previous) {
            previous_grip = true;
            old_origin = animation.at("motion_set").at("grip").get<std::array<double,3>>();
            if (active == previous) {
                animated_grip = true;
                origin = old_origin;
            } else if (active == contracts::arena_avatar) {
                animation = {{"asset_id",active},{"skin",0},{"attack_clip",0}};
            } else settings.at("combat").erase("animation");
        }
    }
    if (!restored.is_null()) {
        animated_grip = true;
        origin = restored.at("motion_set").at("grip").get<std::array<double,3>>();
        settings.at("combat")["animation"] = std::move(restored);
    }
    if (held != entities.end()) {
        auto& transform = held->at("components").at("transform");
        auto& translation = transform.at("translation");
        // A model switch can update the default grip without resetting manual placement.
        if (translation == Json(old_origin)) translation = origin;
        if (previous_grip && !animated_grip && transform.at("rotation") == Json(contracts::animated_weapon_rotation))
            transform["rotation"] = contracts::default_weapon_rotation;
        if (animated_grip && !previous_grip && transform.at("rotation") == Json(contracts::default_weapon_rotation))
            transform["rotation"] = contracts::animated_weapon_rotation;
    }
    if (!weapon.is_null()) {
        const Json mesh{{"asset_id",weapon},{"color",{1,1,1,1}}};
        if (held != entities.end()) {
            held->at("components")["mesh_renderer"] = mesh;
        } else {
            loadout["weapon"] = kernel::Uuid::generate().str();
            const Json grip{{"translation",origin},{"rotation",animated_grip ? contracts::animated_weapon_rotation : contracts::default_weapon_rotation},
                            {"scale",{1,1,1}}};
            entities.push_back({{"id",loadout.at("weapon")},{"parent",id},{"name","Right hand weapon"},
                {"components",{{"transform",grip},{"mesh_renderer",mesh}}}});
        }
    }
    presentation["loadout"] = std::move(loadout);
}

}

void Draft::place_asset(const Json& value, const Json& assets)
{
    if (!value.is_object() || value.size() != 2 || !value.contains("asset_id") || !value.contains("translation") ||
        !value.at("asset_id").is_string() || !value.at("translation").is_array() ||
        value.at("translation").size() != 3 ||
        !std::ranges::all_of(value.at("translation"), [](const Json& n) {
            return n.is_number() && std::isfinite(n.get<double>());
        }))
        throw ValidationError("E_ARGUMENT", "/value", "모델 에셋과 위치를 확인하세요.");
    const auto asset_id = value.at("asset_id").get<std::string>();
    if (std::ranges::none_of(assets, [&](const Json& asset) {
            return asset.at("asset_id") == asset_id && !asset.value("stale", false);
        }))
        throw ValidationError("E_ASSET_STALE", "/value/asset_id", "등록 상태를 확인하고 에셋을 다시 가져오세요.");
    const auto id = kernel::Uuid::generate().str();
    const Json transform{{"translation", value.at("translation")}, {"rotation", {0,0,0,1}}, {"scale", {1,1,1}}};
    const Json mesh{{"asset_id", asset_id}, {"color", {1,1,1,1}}};
    scene["entities"].push_back({{"id", id}, {"parent", nullptr}, {"name", "Model"},
        {"components", {{"transform", transform}, {"mesh_renderer", mesh}}}});
    selected = id;
    label = "모델 배치";
}

void Draft::change(const fs::path& root, const modules::Catalog& catalog, const Json& command)
{
    if (command.at("op") == "game_setting") {
        const auto key = command.at("key").get<std::string>();
        commands::edit_game_value(project, key, command.at("value"));
        label = "게임 설정  /  " + key;
        return;
    }
    const auto* game = commands::native_game(project);
    if (command.at("op") == "project_section") {
        const auto id = command.at("module").get<std::string>();
        if (id == "studio.game")
            throw ValidationError("E_GAME_DATA", id, "게임 설정은 game_setting으로 변경하세요.");
        project_sections().set(project.at("settings"), id, command.at("data"));
        label = "프로젝트 데이터 변경  /  " + id;
        return;
    }
    if (command.at("op") == "toon_settings") {
        if (project.at("bindings").value("render.style", "") != "maha.render.toon")
            throw ValidationError("E_RENDER_STYLE", "/bindings/render.style", "툰 조명은 툰 렌더링에서만 편집할 수 있습니다.");
        const auto field = command.at("field").get<std::string>();
        const auto& value = command.at("value");
        const auto scalar = [&] {
            if (!value.is_number() || !std::isfinite(value.get<double>()) ||
                value.get<double>() < 0 || value.get<double>() > 1)
                throw ValidationError("E_RENDER_TOON_SETTINGS", "/settings/toon/" + field, "값은 0에서 1 사이여야 합니다.");
        };
        auto& settings = project["settings"]["toon"];
        if (field == "light_direction") {
            if (!value.is_array() || value.size() != 3 ||
                !std::ranges::all_of(value, [](const Json& n) { return n.is_number() && std::isfinite(n.get<double>()); }) ||
                std::hypot(value[0].get<double>(), value[1].get<double>(), value[2].get<double>()) < 1e-9)
                throw ValidationError("E_RENDER_TOON_SETTINGS", "/settings/toon/light_direction",
                    "광원 방향에는 0이 아닌 유한한 세 숫자가 필요합니다.");
        } else if (field == "light_lux") {
            if (!value.is_number() || !std::isfinite(value.get<double>()) ||
                value.get<double>() < 0 || value.get<double>() > 1e9)
                throw ValidationError("E_RENDER_TOON_SETTINGS", "/settings/toon/light_lux", "조도는 0에서 1e9 사이여야 합니다.");
        } else if (field == "exposure_ev") {
            if (!value.is_number() || !std::isfinite(value.get<double>()) ||
                value.get<double>() < -24 || value.get<double>() > 24)
                throw ValidationError("E_RENDER_TOON_SETTINGS", "/settings/toon/exposure_ev", "노출은 -24에서 24 EV 사이여야 합니다.");
        } else if (field == "outline_color") {
            if (!value.is_array() || value.size() != 3 ||
                !std::ranges::all_of(value, [](const Json& n) {
                    return n.is_number() && std::isfinite(n.get<double>()) && n.get<double>() >= 0 && n.get<double>() <= 1;
                }))
                throw ValidationError("E_RENDER_TOON_SETTINGS", "/settings/toon/outline_color",
                    "외곽선 색상은 0에서 1 사이의 RGB 세 값이어야 합니다.");
        } else if (field == "ambient" || field == "shadow_strength" || field == "softness" || field == "face_fill") {
            scalar();
        } else {
            throw ValidationError("E_ARGUMENT", "/field", "지원하지 않는 툰 조명 설정입니다.");
        }
        settings[field] = value;
        label = "툰 조명  /  " + field;
        return;
    }
    if (command.at("op") == "profile") {
        if (game) throw ValidationError("E_GAME_PROFILE", "", "게임 모듈의 프로젝트 설정을 사용하세요.");
        if (command.contains("preset")) {
            const auto preset = command.at("preset").get<std::string>();
            const auto plan = modules::read_document(preset_file(preset), modules::DocumentKind::preset);
            if (plan.at("id") != preset) throw ValidationError("E_PROFILE", "", "Mismatched preset");
            project = commands::select_preset(project, plan);
        }
        auto values = command.value("fields", Json::object());
        for (auto key : {"movement_speed", "damage"}) {
            if (!command.contains(key)) continue;
            if (values.contains(key)) throw ValidationError("E_ARGUMENT", key, "Setting supplied twice");
            values[key] = command.at(key);
        }
        commands::set_module_settings(catalog, project, values);
        activation_order = modules::activation_order(catalog, project);
        label = "게임 설정 변경";
        return;
    }
    if (command.at("op") == "prefab") {
        const auto action = command.at("action").get<std::string>();
        selected = commands::edit_prefab(root, scene, project.at("settings"),
            command.at("entity").get<std::string>(), action, command.value("value", Json(nullptr)));
        if (const auto* data = commands::native_game(project)) commands::validate_game_roles(*data, scene);
        label = "프리팹  /  " + action;
        return;
    }
    const auto field = command.at("field").get<std::string>();
    if (field == "loadout") {
        if (game) throw ValidationError("E_GAME_PROFILE", "", "게임 오브젝트의 메시를 편집하세요.");
        const auto id = command.at("entity").get<std::string>();
        set_loadout(root, scene, project.at("settings"), id, command.at("value"));
        selected = id;
        label = "플레이어 모델과 장비";
        return;
    }
    if (field == "create_asset")
        return place_asset(command.at("value"), commands::list_assets(root).at("assets"));
    const auto id = field == "create" ? kernel::Uuid::generate().str() : command.at("entity").get<std::string>();
    const Json value = field == "duplicate" ? Json(kernel::Uuid::generate().str()) : command.at("value");
    const auto* before = find_entity(scene, id);
    if (field == "asset_id") {
        if (!game || !before || !before->at("components").contains("mesh_renderer") || !value.is_string() ||
            before->at("components").at("mesh_renderer").at("asset_id").get_ref<const std::string&>().starts_with("builtin."))
            throw ValidationError("E_GAME_DATA", "asset_id", "게임에 배치한 모델만 교체할 수 있습니다.");
        const auto registry = commands::list_assets(root);
        if (std::ranges::none_of(registry.at("assets"), [&](const Json& row) {
                return row.at("asset_id") == value && !row.value("stale", true);
            })) throw ValidationError("E_ASSET_STALE", "asset_id", "사용할 수 있는 등록 모델을 선택하세요.");
    }
    const auto original_name = before ? entity_name(*before) : "";
    if (field == "create") {
        scene = commands::edit_scene(root, scene, project.at("settings"), id, field, value);
        selected = id;
    } else {
        auto& settings = project.at("settings");
        if ((field == "delete" || field == "parent") && settings.contains("character_presentation")) {
            auto& presentation = settings.at("character_presentation");
            if (presentation.contains("loadout") && presentation.at("loadout").at("weapon") == id &&
                (field == "delete" || value != presentation.at("loadout").at("actor")))
                presentation.at("loadout")["weapon"] = nullptr;
        }
        selected = commands::edit_prefab(root, scene, settings, id, field, value);
    }
    if (const auto* data = commands::native_game(project)) commands::validate_game_roles(*data, scene);
    label = (original_name.empty() ? entity_name(*find_entity(scene, id)) : original_name) + "  /  " + field;
}

Document Document::load(const fs::path& root, const modules::Catalog& catalog, std::string selected)
{
    Document doc;
    doc.root = fs::absolute(root).lexically_normal();
    doc.base = commands::snapshot_project(doc.root);
    const auto& settings = doc.base.document.at("settings");
    auto sections = project_sections().load(settings);
    // Keep the on-disk image for stale-write guards. Opening alone never publishes migrations.
    if (settings.contains("project_sections") && settings.at("project_sections") != sections) {
        doc.migrated_base = doc.base.document;
        doc.migrated_base->at("settings")["project_sections"] = std::move(sections);
    }
    doc.saved = commands::inspect_project(doc.root, catalog);
    // The journal fingerprints canonical JSON. The Wiki worker compares the actual bytes, including line endings.
    const auto manifest = assets::read_file(doc.root / "project.maha.json", 32ull * 1024 * 1024);
    if (Json::parse(manifest) != doc.base.document)
        throw ValidationError("E_STALE_REVISION", "", "Project changed while opening it");
    doc.saved["wiki_project_sha256"] = modules::sha256(manifest);
    doc.saved["takes"] = motion_takes(doc.root);
    doc.saved["script"] = commands::combat_script(doc.base.document, catalog);
    auto registry = commands::list_assets(doc.root);
    doc.saved["assets"] = std::move(registry.at("assets"));
    doc.saved["vfx"] = std::move(registry.at("vfx"));
    if (registry.contains("vfx_error")) doc.saved["vfx_error"] = std::move(registry.at("vfx_error"));
    const auto& saved = doc.saved;
    if (!saved.contains("scene")) throw ValidationError("E_PROFILE", "", "Studio requires a 3D action project");
    if (saved.at("revision") != doc.base.revision ||
        saved.at("history").at("entries").back().at("project_sha256") != modules::sha256(doc.base.document.dump(2) + '\n'))
        throw ValidationError("E_STALE_REVISION", "", "Project changed while opening it");
    const auto& scene = saved.at("scene");
    if (!find_entity(scene, selected)) selected.clear();
    doc.current = {doc.migrated_base ? *doc.migrated_base : doc.base.document, scene, std::move(selected),
                   "저장한 장면", saved.at("lock").at("activation_order")};
    doc.saved["generated_models"] = generated_models(doc.current);
    return doc;
}

std::string Document::asset_name(const Json& asset) const
{
    const auto& id = asset.at("asset_id").get_ref<const std::string&>();
    const auto& source = asset.at("source").get_ref<const std::string&>();
    if (source.starts_with("assets/generated/") && saved.contains("generated_models")) {
        const auto& models = saved.at("generated_models");
        if (models.contains(id)) return models.at(id).at("name").get<std::string>();
        return "제작 모델 " + id.substr(0, 8);
    }
    return utf8(fs::u8path(source).filename());
}

bool Document::dirty() const
{
    return current.scene != saved.at("scene") || current.project != (migrated_base ? *migrated_base : base.document);
}

bool Document::can_undo() const
{
    return !past.empty() || (!dirty() && saved.at("history").at("can_undo") == true);
}

bool Document::can_redo() const
{
    return !future.empty() || (!dirty() && saved.at("history").at("can_redo") == true);
}

void Document::accept(Draft draft, std::string_view op)
{
    if (op == "undo") {
        future.push_back(std::move(current));
        past.pop_back();
    } else {
        past.push_back(std::move(current));
        if (past.size() > 128) past.pop_front();
        if (op == "redo") future.pop_back();
        else future.clear();
    }
    current = std::move(draft);
}

Json Document::inspect(const Draft& draft) const
{
    return {{"revision", base.revision}, {"scene", draft.scene}, {"settings", draft.project.at("settings")},
            {"bindings", draft.project.at("bindings")}, {"preset", draft.project.at("preset").at("id")}};
}

Json Document::history() const
{
    auto history = saved.at("history");
    history["can_undo"] = can_undo();
    history["can_redo"] = can_redo();
    history["draft"] = Json::array();
    for (std::size_t i = 0; i < past.size(); ++i)
        history["draft"].push_back(i + 1 < past.size() ? past[i + 1].label : current.label);
    history["draft_redo"] = future.size();
    return history;
}

Document Document::publish(const modules::Catalog& catalog, std::string_view action, const std::string& request_id,
                           const StagePlayer& stage, const commands::BuildProgress& progress, commands::NativeAccess access) const
{
    const auto fresh = commands::snapshot_project(root);
    if (fresh.revision != base.revision || fresh.document != base.document)
        throw ValidationError("E_STALE_REVISION", "", "Another writer modified this project");
    if (action == "undo" || action == "redo" || dirty()) {
        project_sections().load(current.project.at("settings"));
        auto plan = action == "undo" || action == "redo" ? commands::plan_history(root, action, catalog) :
            commands::plan_draft(root, catalog, base, saved.at("scene"), current.scene, current.project);
        if (action == "undo" || action == "redo")
            project_sections().load(plan.at("candidate").at("settings"));
        if (plan.at("base_revision") != base.revision)
            throw ValidationError("E_STALE_REVISION", "", "Project changed before applying this operation");
        commands::apply_change(root, plan, request_id, catalog, nullptr,
            [&](const Json& candidate, const Json& lock, std::uint64_t revision) {
                auto verified = commands::native_game(candidate)
                    ? commands::prepare_game(root, candidate, lock, revision, access, progress)
                    : commands::prepare_action_change(root, catalog, candidate, lock, revision,
                                                       access.software_dx12, commands::PlayerTarget::studio, progress);
                if (stage) stage(candidate, lock, verified.build);
                if (progress) progress(commands::BuildStep::publish);
                return verified;
            });
    } else if (action == "build" || action == "play") {
        if (commands::native_game(fresh.document)) {
            const auto lock = modules::resolve(catalog, fresh.document);
            if (action == "build" || commands::inspect_build(root, fresh, lock, {}).build.is_null()) {
                const auto prepared = commands::prepare_game(root, fresh.document, lock, fresh.revision, access, progress);
                if (progress) progress(commands::BuildStep::publish);
                commands::publish_build_receipt(root, catalog, modules::sha256(lock.dump()), prepared.build);
            }
        } else {
            commands::build_player(root, catalog, "development", commands::PlayerTarget::studio, progress);
        }
    }
    return load(root, catalog, current.selected);
}
}
