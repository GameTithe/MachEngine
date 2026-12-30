#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "creation.hpp"
#include "asset_process.hpp"
#include "engine/assets/ready.hpp"
#include "engine/commands/assetdb.hpp"
#include "engine/commands/combat_script.hpp"
#include "engine/commands/prefab.hpp"
#include "engine/contracts/avatar_grip.hpp"
#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <vector>

namespace maha::studio {
namespace {
using modules::ValidationError;

void check(bool valid, std::string reason)
{
    if (!valid) throw ValidationError("E_CREATION", "", std::move(reason));
}

constexpr auto section = "studio.creative";
constexpr std::size_t max_take_bytes = 4 * 1024 * 1024;
constexpr std::size_t max_video_bytes = 32 * 1024 * 1024;

Json recipes(const Json& settings)
{
    if (!settings.contains("project_sections") || !settings.at("project_sections").contains(section)) return Json::object();
    const auto& saved = settings.at("project_sections").at(section);
    check(saved.at("version") == 1 && saved.at("data").is_object(), "이 제작 기록은 더 새로운 에디터가 필요합니다.");
    return saved.at("data");
}

Json current_recipes(const Draft& draft)
{
    const auto& settings = draft.project.at("settings");
    auto data = recipes(settings);
    const auto loadout = settings.value("character_presentation", Json::object()).value("loadout", Json::object());
    const auto matches = [&](const Json& id, const Json& record) {
        if (!id.is_string() || !record.is_object()) return false;
        const auto* e = find_entity(draft.scene, id.get_ref<const std::string&>());
        return e && e->at("components").contains("mesh_renderer") &&
            e->at("components").at("mesh_renderer").at("asset_id") == record.value("asset_id", "");
    };
    if (data.contains("rigs") && loadout.contains("actor")) {
        for (const auto& [id, info] : data.at("rigs").items()) {
            if (matches(loadout.at("actor"), info.at("recipe"))) {
                data["avatar"] = info.at("recipe");
                break;
            }
        }
    }
    for (const std::string slot : {"weapon", "avatar"}) {
        const auto* target = slot == "weapon" ? "weapon" : "actor";
        if (data.contains(slot) && (!loadout.contains(target) || !matches(loadout.at(target), data.at(slot))))
            data.erase(slot);
    }
    if (data.contains("props")) {
        auto& props = data.at("props").get_ref<Json::object_t&>();
        std::erase_if(props, [&](const auto& pair){ return !matches(pair.first, pair.second); });
    }
    return data;
}

Json registered(const Json& assets, const Json& id)
{
    for (const auto& entry : assets) {
        if (entry.at("asset_id") == id && !entry.value("stale", false)) return entry;
    }
    throw ValidationError("E_ASSET_STALE", "", "등록된 최신 모델을 선택하세요.");
}

Json scan_takes(const fs::path& root, const std::string& digest = {}, const fs::path& job = {})
{
    Json result = Json::array();
    const auto library = root / "assets", folder = library / "motions";
    if (assets::ordinary_path(library, true) && assets::ordinary_path(folder, true)) {
        std::error_code ec;
        std::vector<fs::path> candidates;
        for (fs::directory_iterator it(folder, ec), end; !ec && it != end && candidates.size() < 512; it.increment(ec)) {
            const auto& path = it->path();
            if (path.filename().native().ends_with(L".pose.json") || path.extension() == L".mp4" ||
                path.extension() == L".MP4") candidates.push_back(path);
        }
        std::ranges::sort(candidates);
        std::uintmax_t remaining = 128 * 1024 * 1024;
        for (const auto& path : candidates) {
            if (result.size() == 32 || remaining == 0) break;
            const bool video = path.extension() != L".json";
            const auto limit = std::min<std::uintmax_t>(remaining, video ? max_video_bytes : max_take_bytes);
            if (!assets::ordinary_path(path, false)) continue;
            const auto size = fs::file_size(path, ec);
            if (ec || !size || size > limit) continue;
            const auto bytes = assets::read_file(path, limit);
            remaining -= bytes.size();
            const auto hash = modules::sha256(bytes);
            if (!digest.empty() && hash == digest) {
                modules::create_file_atomically(job / (video ? "take.mp4" : "take.pose.json"), bytes);
                return {};
            }
            result.push_back({{"name", utf8(path.filename())}, {"kind", video ? "video" : "pose"}, {"sha256", hash}});
        }
    }
    check(digest.empty(), "동작 캡처가 바뀌었습니다. 프로젝트를 새로고침하세요.");
    return result;
}

void bind_motion(Draft& draft, const fs::path& root, const Json& result)
{
    auto& settings = draft.project.at("settings");
    const auto id = result.at("avatar").get<std::string>();
    const auto parsed = kernel::Uuid::parse(id);
    const auto ready = parsed ? assets::read_ready_asset(root, *parsed) : std::nullopt;
    check(ready && ready->metadata.contains("animation"), "캐릭터의 모션 데이터가 누락되었습니다.");
    auto motion = result.at("motion");
    motion["skeleton_sha256"] = ready->metadata.at("animation").at("skeleton_sha256");
    settings.at("combat")["animation"] = {{"asset_id", id}, {"skin", 0}, {"attack_clip", 0}, {"motion_set", motion}};
    const auto& held = settings.at("character_presentation").at("loadout").at("weapon");
    for (auto& e : draft.scene.at("entities")) {
        if (e.at("id") != held) continue;
        auto& t = e.at("components").at("transform");
        if (t.at("translation") == Json(contracts::weapon_origin(id))) t["translation"] = motion.at("grip");
        if (t.at("rotation") == Json(contracts::default_weapon_rotation)) t["rotation"] = contracts::animated_weapon_rotation;
    }
}

void bind_effects(Json& combat, Json& history, const Json& result)
{
    auto active = combat.value("effects", Json::array());
    for (std::size_t i = 0; i < result.at("effects").size(); ++i) {
        const auto& slot = result.at("effects").at(i);
        const auto& spec = result.at("recipe").at("effects").at(i);
        const auto name = spec.at("trigger").get<std::string>();
        const auto removed = std::erase_if(active.get_ref<Json::array_t&>(),
            [&](const auto& entry) { return entry.at("trigger") == slot.at("trigger"); });
        if (spec.at("style") == "remove") {
            check(removed != 0, "해제할 이펙트가 없습니다.");
            if (history.contains("effects")) history.at("effects").erase(name);
        } else {
            active.push_back(slot);
            history["effects"][name] = spec;
        }
    }
    if (active.empty()) combat.erase("effects");
    else combat["effects"] = std::move(active);
}

void check_target(const Document& doc, const Json& history, const std::string& id)
{
    const auto* target = find_entity(doc.current.scene, id);
    check(target && doc.current.selected == id && history.contains("props") && history.at("props").contains(id) &&
          commands::prefab_info(doc.current.project.at("settings"), id).is_null() &&
          target->at("components").contains("mesh_renderer") &&
          target->at("components").at("mesh_renderer").at("asset_id") == history.at("props").at(id).at("asset_id"),
          "직접 제작한 장면 모델을 선택한 뒤 교체하세요.");
}

void reserve_request(const Document& doc, const Json& command, const std::string& attempt)
{
    const auto id = command.at("request_id").get<std::string>();
    const auto folder = doc.root / ".maha" / "production";
    const auto file = folder / (id + ".json");
    commands::with_project_snapshot(doc.root, [&](const commands::ProjectSnapshot& disk) -> Json {
        if (disk.revision != doc.base.revision || disk.document != doc.base.document)
            throw ValidationError("E_STALE_REVISION", "", "제작 전에 프로젝트가 변경되었습니다. 새로고침하세요.");
        const auto& entries = doc.saved.at("history").at("entries");
        check(assets::ordinary_path(folder.parent_path(), true), "프로젝트 데이터 폴더를 확인하세요.");
        fs::create_directory(folder);
        check(assets::ordinary_path(folder, true), "제작 요청 기록 폴더를 확인하세요.");
        if (fs::exists(file) || std::ranges::any_of(entries, [&](const auto& item) {
                return item.at("request_id") == id;
            })) throw ValidationError("E_REQUEST_REUSED", "", "이미 접수한 요청입니다. 기록을 확인한 뒤 새 ID로 요청하세요.");
        // A disconnected client may retry after provider work has started but before a journal entry exists.
        modules::create_file_atomically(file, Json{{"attempt",attempt},{"revision",disk.revision},
            {"sha256",modules::sha256(command.dump())}}.dump());
        return nullptr;
    });
}

Json place_props(Document& doc, const modules::Catalog& catalog, Json& history, const Json& result,
                 const Json& assets)
{
    auto& draft = doc.current;
    Json placed = Json::array();
    for (std::size_t i = 0; i < result.at("props").size(); ++i) {
        const auto& asset = result.at("props").at(i);
        const auto& prop = result.at("recipe").at("props").at(i);
        if (prop.at("replace").is_null()) {
            draft.place_asset({{"asset_id",asset}, {"translation",prop.at("translation")}}, assets);
            draft.change(doc.root, catalog, {{"op","scene"}, {"field","name"},
                {"entity",draft.selected}, {"value",prop.at("name")}});
        } else {
            draft.selected = prop.at("replace").get<std::string>();
            for (auto& e : draft.scene.at("entities")) if (e.at("id") == draft.selected)
                e.at("components").at("mesh_renderer").at("asset_id") = asset;
        }
        history["props"][draft.selected] = {{"asset_id",asset},{"model",prop.at("model")}};
        placed.push_back({{"entity",draft.selected},{"asset_id",asset}});
    }
    return placed;
}
}

Json motion_takes(const fs::path& root)
{
    try { return scan_takes(root); }
    catch (const std::exception&) { return Json::array(); }
}

Json generated_models(const Draft& draft)
{
    // Keep presentation names separate from the AssetDB records used by refresh and reimport guards.
    Json names = Json::object();
    try {
        const auto data = current_recipes(draft);
        if (data.contains("avatar")) {
            const auto& item = data.at("avatar");
            const auto& model = item.at("model");
            const auto atlas = model.is_object() && model.value("method","") == "atlas";
            names[item.at("asset_id").get<std::string>()] = {
                {"name",atlas ? "Atlas 로봇" : "플레이어 모델"},{"category","character"}};
        }
        if (data.contains("weapon")) {
            const auto& item = data.at("weapon");
            const auto& model = item.at("model");
            const auto shape = model.contains("shape") && model.at("shape").is_string() ? model.at("shape").get<std::string>() : "";
            static const std::map<std::string,std::string> labels{
                {"sword","검"},{"axe","도끼"},{"spear","창"},{"shield","방패"},{"staff","지팡이"}};
            names[item.at("asset_id").get<std::string>()] = {
                {"name",labels.contains(shape) ? labels.at(shape) : "장착 무기"},{"category","weapon"}};
        }
        if (data.contains("props")) {
            for (const auto& e : draft.scene.at("entities")) {
                const auto& id = e.at("id").get_ref<const std::string&>();
                if (!data.at("props").contains(id)) continue;
                const auto& item = data.at("props").at(id);
                const auto key = item.at("asset_id").get<std::string>();
                if (!names.contains(key)) names[key] = {
                    {"name",entity_name(e)},{"category",item.at("model").at("category")}};
            }
        }
    } catch (const Json::exception&) {
        // Older or incomplete editor metadata must not prevent the original filenames from being shown.
    } catch (const ValidationError&) {}
    return names;
}

Json saved_motion(const Json& settings, const std::string& id, const Json& metadata)
{
    if (!metadata.contains("animation")) return nullptr;
    const auto data = recipes(settings);
    if (!data.contains("rigs") || !data.at("rigs").contains(id)) return nullptr;
    const auto& binding = data.at("rigs").at(id).at("binding");
    if (binding.at("asset_id") != id ||
        binding.at("motion_set").at("skeleton_sha256") != metadata.at("animation").at("skeleton_sha256"))
        return nullptr;
    return binding;
}

Json creation_context(const Document& doc, bool allow_art)
{
    Json history = Json::object();
    try { history = current_recipes(doc.current); }
    catch (const std::exception&) {}
    history.erase("rigs");
    if (history.contains("props") && history.at("props").is_object()) {
        auto& props = history.at("props");
        if (props.contains(doc.current.selected)) props = Json{{doc.current.selected, props.at(doc.current.selected)}};
        else props.clear();
    }
    return {{"allow_art", allow_art}, {"recipes", std::move(history)}, {"takes", doc.saved.at("takes")}};
}

Json compose(Document& doc, const modules::Catalog& catalog, const Json& command, std::stop_token stop,
             const std::function<void(std::string)>& status)
{
    auto& draft = doc.current;
    auto& settings = draft.project.at("settings");
    const auto actor = command.at("entity").get<std::string>();
    const auto* player = find_entity(draft.scene, actor);
    check(player && player->at("components").contains("character_motor") &&
          player->at("components").contains("mesh_renderer") && settings.at("arena").at("enemy") != actor,
          "플레이어를 확인하세요.");
    const auto current = player->at("components").at("mesh_renderer").at("asset_id");
    const auto game = commands::gameplay_script(draft.project);
    if (command.at("expected_sha256") != game.at("sha256"))
        throw ValidationError("E_STALE_SCRIPT", "", "게임 로직이 변경되었습니다.");
    if (!command.at("source").is_null()) {
        commands::edit_combat_script(draft.project, catalog, {{"op","gameplay"},
            {"expected_sha256",game.at("sha256")}, {"source",command.at("source")}}, true);
    }
    const auto combat = settings.at("combat").value("effects", Json::array());
    for (const auto& effect : command.at("effects")) {
        const auto trigger = effect.at("trigger").get<std::string>();
        if (effect.at("style") == "remove") {
            const std::string event = trigger == "startup" ? trigger : "player_" + trigger;
            check(std::ranges::any_of(combat, [&](const auto& item) { return item.at("trigger") == event; }),
                  "해제할 이펙트가 없습니다.");
        } else if (trigger == "slash") {
            check(commands::gameplay_script(draft.project).at("origin") != "module",
                  "기본 로직은 검격 신호를 보내지 않습니다. 좌클릭 시 slash를 켜거나 공격 시작에 연결하세요.");
        }
    }
    auto history = current_recipes(draft);
    for (const auto& prop : command.at("props")) {
        if (!prop.at("replace").is_null()) check_target(doc, history, prop.at("replace").get<std::string>());
    }
    const auto attempt = kernel::Uuid::generate().str();
    const auto job = fs::u8path(MAHA_SOURCE_ROOT) / "out" / "creative-jobs" / attempt;
    check(fs::create_directories(job), "제작 작업 폴더를 만들 수 없습니다.");
    const auto python = character_python(environment(L"MAHA_CHARACTER_PYTHON"), environment(L"USERPROFILE"), environment(L"PATH"));
    std::array<wchar_t,32768> exe{};
    const auto length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
    check(length && length < exe.size(), "MachStudio 위치를 확인하세요.");
    const auto cook = fs::path(exe.data()).parent_path() / "assetcook.exe";
    Json request{{"current",current}};
    for (const auto* key : {"avatar","weapon","motion","props","effects","allow_art"})
        request["recipe"][key] = command.at(key);

    const auto& registry = doc.saved.at("assets");
    std::map<std::string,Json> pinned;
    const auto pin = [&](const Json& id) {
        const auto asset = registered(registry, id);
        pinned[id.get<std::string>()] = asset.at("key");
        return asset;
    };
    for (const auto* slot : {"avatar","weapon"}) if (command.at(slot).is_string()) pin(command.at(slot));
    const auto& controls = command.at("motion");
    if (!controls.is_null()) {
        if (!command.at("avatar").is_object()) {
            const auto& source = command.at("avatar").is_null() ? current : command.at("avatar");
            if (source.get_ref<const std::string&>() != contracts::arena_avatar) request["rig_source"] = pin(source);
        }
        if (controls.contains("take") && !controls.at("take").is_null()) {
            const auto hash = controls.at("take").at("sha256").get<std::string>();
            check(assets::digest_text(hash), "동작 캡처 해시를 확인하세요.");
            scan_takes(doc.root, hash, job);
        }
    }
    if (stop.stop_requested()) throw ValidationError("E_CANCELLED", "", "작업을 취소했습니다.");
    reserve_request(doc, command, attempt);
    const auto result = commands::produce_assets(python, cook, command.at("source"), doc.root, job, request, stop, status);
    status("장면 구성과 에셋 참조 확인 중");
    const auto& avatar = result.at("avatar");
    const auto& weapon = result.at("weapon");
    const auto& recipe = result.at("recipe");
    if (!avatar.is_null() || !weapon.is_null()) {
        draft.change(doc.root, catalog, {{"op","scene"},{"field","loadout"},{"entity",actor},
            {"value",{{"model",avatar},{"weapon",weapon}}}});
        if (!avatar.is_null()) {
            auto model = recipe.at("avatar");
            if (model.is_null() && history.contains("avatar") && history.at("avatar").at("asset_id") == current)
                model = history.at("avatar").at("model");
            history["avatar"] = {{"asset_id",avatar}, {"model",model}, {"motion",recipe.at("motion")}};
        }
        if (!weapon.is_null()) history["weapon"] = {{"asset_id",weapon},{"model",recipe.at("weapon")}};
        if (!result.at("motion").is_null()) {
            bind_motion(draft, doc.root, result);
            history["rigs"][avatar.get<std::string>()] = {
                {"binding",settings.at("combat").at("animation")},{"recipe",history.at("avatar")}};
        }
    }
    // Binding the rig can take time. Recheck pins after that work and use this
    // snapshot for the entire prop batch, including repeated instances.
    const auto fresh = commands::list_assets(doc.root).at("assets");
    for (const auto& [id,key] : result.at("pins").items())
        check(registered(fresh,id).at("key") == key, "등록 중 에셋이 변경되었습니다.");
    for (const auto& [id,key] : pinned)
        check(registered(fresh,id).at("key") == key, "제작 중 원본 에셋이 변경되었습니다.");
    const auto placed = place_props(doc, catalog, history, result, fresh);
    bind_effects(settings.at("combat"), history, result);
    settings["project_sections"][section] = {{"version",1},{"data",std::move(history)}};
    check(doc.dirty(), "적용할 변경 사항이 없습니다.");
    return {{"artifacts",attempt},{"steps",result.at("steps")},{"avatar",avatar},{"weapon",weapon},
            {"props",placed},{"effects",result.at("effects")},{"animated",!result.at("motion").is_null()},
            {"gameplay",commands::gameplay_script(draft.project).at("sha256") != game.at("sha256")}};
}

}
