#include "engine/commands/project.hpp"
#include "engine/commands/authoring.hpp"

#include "engine/commands/journal.hpp"
#include "engine/commands/launch.hpp"
#include "engine/commands/movement_speed.hpp"
#include "engine/commands/module_settings.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/player_profile.hpp"
#include "engine/modules/resolver.hpp"

#ifdef MAHA_PROJECT_SEED_COOKER
#include "tools/assetcook/cook.hpp"
#endif

#include <fstream>
#include <string>
#include <system_error>
#include <utility>

namespace maha::commands {
namespace fs = std::filesystem;
namespace {

using modules::Json;
using modules::ValidationError;

constexpr auto project_file = "project.maha.json";

std::string utf8_path(const fs::path& path)
{
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

bool empty_or_missing(const fs::path& directory)
{
    const auto status = fs::symlink_status(directory);
    if (!fs::exists(status)) {
        return false;
    }
    if (!fs::is_directory(status) || !fs::is_empty(directory)) {
        throw ValidationError("E_PROJECT_EXISTS", utf8_path(directory), "Project destination is occupied");
    }
    return true;
}

class StagedProject {
public:
    explicit StagedProject(const fs::path& parent)
        // Leave room for nested asset staging paths on Win32. Directory creation is exclusive.
        : path_(parent / (".maha-create-" + kernel::Uuid::generate().str().substr(0, 13)))
    {
        if (!fs::create_directory(path_)) {
            throw ValidationError("E_PROJECT_CREATE", utf8_path(path_), "Cannot reserve project staging directory");
        }
    }

    ~StagedProject()
    {
        if (path_.empty()) return;
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    StagedProject(const StagedProject&) = delete;
    StagedProject& operator=(const StagedProject&) = delete;

    void write(const Json& manifest) const
    {
        std::ofstream stream(path_ / project_file, std::ios::binary | std::ios::out);
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        stream << manifest.dump(2) << '\n';
        stream.close();
    }

    const fs::path& path() const { return path_; }

    void publish(const fs::path& directory, bool existing_empty, bool seeded)
    {
        if (!existing_empty) {
            modules::publish_path_no_replace(path_, directory);
            path_.clear();
            return;
        }
        if (!empty_or_missing(directory)) {
            throw ValidationError("E_PROJECT_CREATE", utf8_path(directory), "Project directory disappeared");
        }
        if (!seeded) {
            modules::publish_path_no_replace(path_ / project_file, directory / project_file);
            return;
        }

        auto original = path_;
        original += ".empty";
        modules::publish_path_no_replace(directory, original);
        try {
            if (!empty_or_missing(original)) {
                throw ValidationError("E_PROJECT_CREATE", utf8_path(original), "Original empty directory disappeared");
            }
            modules::publish_path_no_replace(path_, directory);
            path_.clear();
        } catch (...) {
            if (!fs::exists(fs::symlink_status(directory))) {
                modules::publish_path_no_replace(original, directory);
            } else {
                std::error_code ignored;
                fs::remove(original, ignored);
            }
            throw;
        }
        std::error_code ignored;
        fs::remove(original, ignored);
    }

private:
    fs::path path_;
};

void seed_action_project(const fs::path& project, const Json& manifest)
{
#ifdef MAHA_PROJECT_SEED_COOKER
    const auto seed = fs::u8path(MAHA_SOURCE_ROOT) / "presets" / "arena";
    const fs::path source = "assets/arena/combatant.gltf";
    const fs::path variants = "assets/arena/combatant.variants.json";
    fs::create_directories(project / source.parent_path());
    fs::copy_file(seed / "arena.scene.json", project / "primitive.scene.json");
    fs::copy_file(seed / source.filename(), project / source);
    fs::copy_file(seed / variants.filename(), project / variants);
    static_cast<void>(assets::cook({.project = project, .source = source, .variants = variants,
        .initial_asset_id = "74000000-0000-4000-8000-000000000001", .style = "toon"}));
    validate_action_candidate(project, manifest);
#else
    throw ValidationError("E_PROJECT_CREATE", utf8_path(project), "Action starter assets require the development cooker");
#endif
}

Json package_summary(const modules::Package& package)
{
    const auto& manifest = package.manifest;
    const auto status = manifest.value("implementation_status", std::string("planned"));
    const bool available = status == "implemented" || status == "validated";
    return {
        {"id", manifest.at("id")},
        {"version", manifest.at("version")},
        {"kind", manifest.at("kind")},
        {"scope", manifest.at("scope")},
        {"implementation_status", status},
        {"provides", available ? manifest.at("provides") : Json::array()},
        {"declared_provides", manifest.at("provides")},
    };
}

Json project_from_preset(const Json& preset, std::string_view name)
{
    return {
        {"schema_version", 1},
        {"project_id", kernel::Uuid::generate().str()},
        {"name", name},
        {"target", preset.at("target")},
        {"preset", {{"id", preset.at("id")}, {"version", preset.at("version")}}},
        {"modules", preset.at("modules")},
        {"bindings", preset.at("bindings")},
        {"settings", preset.at("settings")},
    };
}

}

Json preview_project(const fs::path& preset_file, const modules::Catalog& catalog, const Json& overrides)
{
    const auto preset = modules::read_document(preset_file, modules::DocumentKind::preset);
    auto manifest = project_from_preset(preset, preset.at("id").get_ref<const std::string&>());
    const auto accepted = set_module_settings(catalog, manifest, overrides, true);
    const auto order = modules::activation_order(catalog, manifest);
    return {{"activation_order", order}, {"changes", accepted},
            {"parameters", modules::module_parameters(catalog, manifest, order)}};
}

Json create_project(const fs::path& project_directory, const fs::path& preset_file, const modules::Catalog& catalog,
                    const Json& overrides, const std::function<void()>& before_publish,
                    const std::function<void(const fs::path&)>& prepare_staging)
{
    if (project_directory.empty()) {
        throw ValidationError("E_PROJECT_CREATE", "project", "Project directory is required");
    }
    auto destination = fs::absolute(project_directory).lexically_normal();
    if (destination.has_relative_path() && destination.filename().empty()) {
        destination = destination.parent_path();
    }
    if (!destination.has_filename()) {
        throw ValidationError("E_PROJECT_CREATE", utf8_path(destination), "Project needs a directory name");
    }

    const bool existing_empty = empty_or_missing(destination);
    const auto preset = modules::read_document(preset_file, modules::DocumentKind::preset);
    auto manifest = project_from_preset(preset, utf8_path(destination.filename()));
    if (!overrides.is_null()) set_module_settings(catalog, manifest, overrides);
    modules::validate_document(manifest, modules::DocumentKind::project, utf8_path(destination / project_file));
    static_cast<void>(modules::resolve(catalog, manifest));

    fs::create_directories(destination.parent_path());
    StagedProject staging{destination.parent_path()};
    staging.write(manifest);
    const auto seeded = modules::is_action_profile(preset.at("id").get_ref<const std::string&>());
    if (seeded) seed_action_project(staging.path(), manifest);
    if (prepare_staging) prepare_staging(staging.path());
    if (before_publish) before_publish();
    staging.publish(destination, existing_empty, seeded || prepare_staging);
    return manifest;
}

Json list_modules(const modules::Catalog& catalog)
{
    auto packages = Json::array();
    auto diagnostics = Json::array();
    for (const auto& entry : catalog.packages) {
        packages.push_back(package_summary(entry.second));
    }
    for (const auto& diagnostic : catalog.diagnostics) {
        diagnostics.push_back({{"code", diagnostic.code}, {"path", diagnostic.location}, {"message", diagnostic.message}});
    }
    return {{"modules", std::move(packages)}, {"diagnostics", std::move(diagnostics)}};
}

Json inspect_project(const fs::path& root, const modules::Catalog& catalog)
{
    Json installed = Json::array(), presets = Json::array(), unavailable = Json::array();
    for (const auto& [id, package] : catalog.packages) {
        const auto status = package.manifest.value("implementation_status", "planned");
        if (status == "implemented" || status == "validated") installed.push_back(id);
    }
    for (const auto id : modules::action_profiles) {
        const auto file = fs::u8path(MAHA_SOURCE_ROOT) / "presets" / (std::string(id) + ".preset.json");
        try {
            const auto preset = modules::read_document(file, modules::DocumentKind::preset);
            if (preset.at("id").get_ref<const std::string&>() != id) {
                throw ValidationError("E_PROFILE_PRESET", "/id", "Preset ID mismatch");
            }
            const auto project = project_from_preset(preset, id);
            presets.push_back({{"id", id}, {"bindings", preset.at("bindings")}, {"target", preset.at("target")},
                               {"activation_order", modules::activation_order(catalog, project)}});
        } catch (const ValidationError& error) {
            unavailable.push_back({{"id", id}, {"code", error.code}, {"message", error.what()}});
        }
    }
    Json result{{"installed", std::move(installed)}, {"presets", std::move(presets)}, {"unavailable", std::move(unavailable)}};
    result["labels"] = {
        {"camera.primary", "주 카메라"}, {"control.player", "플레이어 조작"}, {"aim.player", "조준"},
        {"movement.player", "이동"}, {"render.style", "화풍"}, {"rules.main", "게임 규칙"},
        {"maha.control.look", "시선 회전"}, {"maha.control.orbit", "카메라 회전"},
        {"maha.control.top_down", "평면 이동"}, {"maha.aim.camera_ray", "화면 중앙"},
        {"maha.aim.cursor_ground", "지면 위 마우스 커서"}, {"maha.move.character", "캐릭터 모터"},
        {"game.rules.arena", "아레나"},
        {"maha.navigation.grid", "격자 경로 탐색"}, {"maha.physics.jolt", "물리 (Jolt)"},
        {"maha.presentation.character", "캐릭터 표시"}, {"maha.combat.melee", "근접 전투"},
        {"maha.input", "입력"}, {"maha.animation", "애니메이션"}, {"maha.assets", "에셋"},
        {"maha.world", "월드"}, {"maha.script.luau", "Luau 스크립트"}, {"maha.render.dx12", "DirectX 12"},
        {"maha.render.core", "렌더링 기반"}, {"maha.ai.basic", "기본 적 행동"},
        {"movement_speed", "이동 속도"}, {"damage", "공격력"}};
    auto& providers = result["providers"] = Json::object();
    for (const auto& [id, package] : catalog.packages) {
        const auto& manifest = package.manifest;
        if (!manifest.contains("editor")) continue;
        const auto& editor = manifest.at("editor");
        if (editor.contains("name")) result["labels"][id] = editor.at("name");
        if (editor.contains("role") && manifest.value("implementation_status", "planned") != "planned") {
            providers[editor.at("role").get<std::string>()].push_back(id);
        }
    }
    for (auto& choices : providers) {
        std::sort(choices.begin(), choices.end(), [&](const Json& a, const Json& b) {
            const auto order = [&](const Json& id) {
                return catalog.packages.at(id.get_ref<const std::string&>()).manifest.at("editor").at("order").get<int>();
            };
            return order(a) == order(b) ? a < b : order(a) < order(b);
        });
    }
    if (root.empty()) return result;

    const auto active = snapshot_project(root);
    const auto& project = active.document;
    const auto& profile = project.at("preset").at("id").get_ref<const std::string&>();
    const auto& settings = project.at("settings");
    result.update({{"revision", active.revision}, {"project_id", project.at("project_id")}, {"name", project.at("name")},
                   {"preset", profile}, {"bindings", project.at("bindings")}, {"settings", settings},
                   {"lock", modules::resolve(catalog, project)}, {"target", project.at("target")}});
    if (profile == "foundation.primitive") {
        result["parameters"]["movement_speed"] = {
            {"min", minimum_movement_speed}, {"max", maximum_movement_speed},
            {"default", fallback_movement_speed},
            {"value", configured_movement_speed(settings)}, {"unit", "m/s"}};
    }
    std::string verification_inputs;
    if (modules::is_action_profile(profile)) {
        validate_action_candidate(root, project, &verification_inputs);
        std::ifstream input(action_scene(root, project), std::ios::binary);
        result["scene"] = Json::parse(input);
        result["parameters"] = modules::module_parameters(catalog, project, result.at("lock").at("activation_order"));
        for (const auto& [key, field] : result.at("parameters").items()) result["labels"][key] = field.at("label");
    }
    auto inspected = inspect_build(root, active, result.at("lock"), verification_inputs);
    result["build"] = std::move(inspected.build);
    result["verification"] = std::move(inspected.verification);
    auto history = project_history(root);
    if (history.at("revision") != active.revision ||
        history.at("entries").back().at("project_sha256") != modules::sha256(project.dump(2) + '\n')) {
        throw ValidationError("E_STALE_REVISION", "/revision", "Project changed during inspection");
    }
    result["history"] = std::move(history);
    return result;
}

Json inspect_module(const modules::Catalog& catalog, std::string_view id)
{
    auto found = catalog.packages.find(std::string(id));
    if (found == catalog.packages.end()) {
        throw ValidationError("E_MODULE_NOT_FOUND", std::string(id), "Module is not in the local catalog");
    }
    auto result = package_summary(found->second);
    result["manifest"] = found->second.manifest;
    return result;
}

Json validate_project(const fs::path& project_directory, const modules::Catalog& catalog, std::uint64_t* revision)
{
    const auto active = snapshot_project(project_directory);
    auto lock = modules::resolve(catalog, active.document);
    if (modules::is_action_profile(active.document.at("preset").at("id").get_ref<const std::string&>())) {
        validate_action_candidate(project_directory, active.document);
    }
    if (revision) *revision = active.revision;
    return lock;
}

Json resolve_project(const fs::path& project_directory, const modules::Catalog& catalog, std::uint64_t* revision)
{
    return resolve_active_project(project_directory, catalog, true, revision);
}

}
