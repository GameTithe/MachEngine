#include "engine/commands/journal.hpp"
#include "engine/commands/authoring.hpp"
#include "engine/commands/assetdb.hpp"
#include "engine/commands/combat_script.hpp"
#include "engine/commands/prefab.hpp"
#include "engine/commands/launch.hpp"
#include "engine/commands/native_game.hpp"
#include "engine/commands/module_settings.hpp"
#include "engine/commands/movement_speed.hpp"
#include "engine/commands/project.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/player_profile.hpp"
#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
using maha::modules::Json;
using maha::modules::DocumentKind;
using maha::modules::ValidationError;

std::string utf8(std::wstring_view value)
{
    const auto text = fs::path(value).u8string();
    return {text.begin(), text.end()};
}

struct Arguments {
    std::vector<std::wstring_view> position;
    std::map<std::wstring_view, std::wstring_view> options;

    Arguments(int argc, wchar_t** argv)
    {
        for (int i = 1; i < argc; ++i) {
            const std::wstring_view value = argv[i];
            if (!value.starts_with(L"--")) {
                position.push_back(value);
                continue;
            }
            if (value == L"--json") continue;
            if (value == L"--headless" || value == L"--gpu-debug" || value == L"--reuse-native" || value == L"--trust-native" ||
                value == L"--debug-overlay" || value == L"--software-dx12" ||
                value == L"--clear-variants" || value == L"--reset") {
                if (!options.emplace(value, L"true").second) {
                    throw ValidationError("E_ARGUMENT", utf8(value), "Option is repeated");
                }
                continue;
            }
            if (i + 1 == argc || std::wstring_view(argv[i + 1]).starts_with(L"--")) {
                throw ValidationError("E_ARGUMENT", utf8(value), "Option requires a value");
            }
            if (!options.emplace(value, argv[++i]).second) {
                throw ValidationError("E_ARGUMENT", utf8(value), "Option is repeated");
            }
        }
        if (position.empty()) throw ValidationError("E_ARGUMENT", {}, "Expected a command");
    }

    std::wstring_view get(std::wstring_view key, std::wstring_view fallback = {}) const
    {
        const auto entry = options.find(key);
        return entry == options.end() ? fallback : entry->second;
    }

    fs::path required_path(std::wstring_view key) const
    {
        const auto value = get(key);
        if (value.empty()) throw ValidationError("E_ARGUMENT", utf8(key), "Required path has no value");
        return fs::path(value);
    }

    void check(std::size_t positional_count, std::initializer_list<std::wstring_view> allowed = {}) const
    {
        if (position.size() != positional_count) {
            throw ValidationError("E_ARGUMENT", {}, "Wrong number of positional arguments");
        }
        for (const auto& [option, value] : options) {
            if (option != L"--request-id" && option != L"--catalog"
                && std::ranges::find(allowed, option) == allowed.end()) {
                throw ValidationError("E_ARGUMENT", utf8(option), "Option is not valid for the command");
            }
        }
    }
};

fs::path preset_path(fs::path path)
{
    if (!path.has_parent_path() && (maha::modules::is_action_profile(utf8(path.native())) || !fs::exists(path))) {
        return fs::u8path(MAHA_SOURCE_ROOT) / "presets" / (path.native() + L".preset.json");
    }
    return path;
}

Json describe_camera_change(const maha::commands::ProjectSnapshot& active, std::string_view provider)
{
    const auto requirements = maha::modules::camera_binding_requirements(provider);
    if (!requirements) {
        throw ValidationError("E_CAMERA_BINDING", "/bindings/camera.primary", "Unknown camera provider: " + std::string(provider));
    }
    const auto& bindings = active.document.at("bindings");
    const auto current_camera = bindings.value("camera.primary", "");
    if (current_camera == provider) return nullptr;

    Json changes = Json::array();
    for (const auto& [slot, next] : {std::pair{"camera.primary", requirements->camera},
                                     std::pair{"control.player", requirements->control},
                                     std::pair{"aim.player", requirements->aim}}) {
        const auto current = bindings.contains(slot) ? bindings.at(slot) : Json(nullptr);
        if (current != Json(next)) changes.push_back({{"slot", slot}, {"from", current}, {"to", next}});
    }
    constexpr auto first_person = "maha.camera.first_person";
    return {{"status", "blocked"}, {"base_revision", active.revision}, {"binding_changes", std::move(changes)},
        {"presentation", {{"module", "maha.presentation.character"}, {"required", true},
            {"owner_head_before", current_camera == first_person ? "hidden" : "visible"},
            {"owner_head_after", provider == first_person ? "hidden" : "visible"}}},
        {"reason", "Camera selection requires confirming its matching control, aim and character presentation. Choose an action preset."}};
}

bool enum_setting(const maha::modules::Catalog& catalog, std::string_view key)
{
    for (const auto& [id, package] : catalog.packages) {
        const auto* fields = maha::modules::runtime_fields(package.manifest);
        if (fields && fields->contains(key)) return fields->at(key).at("type") == "enum";
    }
    return false;
}

Json setting_value(std::string_view text)
{
    if (text == "true") return true;
    if (text == "false") return false;

    const auto end = text.data() + text.size();
    std::int64_t integer{};
    const auto whole = std::from_chars(text.data(), end, integer);
    if (whole.ec == std::errc{} && whole.ptr == end) return integer;
    double number{};
    const auto decimal = std::from_chars(text.data(), end, number);
    if (decimal.ec == std::errc{} && decimal.ptr == end && std::isfinite(number)) return number;
    throw ValidationError("E_ARGUMENT", "--set", "Expected a number, true, false or a module option ID");
}

std::uint64_t unsigned_argument(std::wstring_view value, std::string_view option)
{
    const auto bytes = utf8(value);
    std::uint64_t result{};
    const auto parsed = std::from_chars(bytes.data(), bytes.data() + bytes.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != bytes.data() + bytes.size()) {
        throw ValidationError("E_ARGUMENT", std::string(option), "Expected a nonnegative integer");
    }
    return result;
}

Json dispatch(const Arguments& args, Json& revision, const std::string& request_id)
{
    using namespace maha::modules;
    using namespace maha::commands;
    const auto command = args.position[0];
    const auto verb = args.position.size() > 1 ? args.position[1] : L"";
    const auto catalog_root = args.get(L"--catalog");
    const auto catalog = load_catalog(catalog_root.empty() ? fs::u8path(MAHA_SOURCE_ROOT) / "modules"
                                                           : fs::path(catalog_root));
    if (command == L"wiki") {
        if (!catalog_root.empty()) throw ValidationError("E_ARGUMENT", "--catalog", "Wiki uses the engine module catalog");
        Json action;
        if (verb == L"connect") {
            args.check(2, {L"--project", L"--directory", L"--automatic", L"--share"});
            const auto flag = [&](std::wstring_view option, std::wstring_view fallback) {
                const auto value = args.get(option, fallback);
                if (value != L"on" && value != L"off")
                    throw ValidationError("E_ARGUMENT", utf8(option), "Expected on or off");
                return value == L"on";
            };
            const auto directory = args.options.contains(L"--directory")
                ? utf8(fs::absolute(args.required_path(L"--directory")).native()) : "";
            action = {{"op","attach"},{"directory",directory},{"automatic",flag(L"--automatic",L"on")},
                      {"share",flag(L"--share",L"off")}};
        } else {
            args.check(2, {L"--project"});
            if (verb == L"sync") action = {{"op","manual"}};
            else if (verb == L"status") action = {{"op","status"}};
            else if (verb == L"disconnect") action = {{"op","detach"}};
            else throw ValidationError("E_ARGUMENT", "wiki", "Expected connect, sync, status or disconnect");
        }
        std::uint64_t observed{};
        auto result = project_wiki(args.required_path(L"--project"), catalog, std::move(action),
                                   verb == L"connect" ? "attach" : "sync", observed);
        revision = observed;
        return result;
    }
    if (command == L"project" && verb == L"inspect") {
        args.check(2, {L"--project"});
        auto result = inspect_project(args.options.contains(L"--project") ? args.required_path(L"--project") : fs::path{}, catalog);
        if (result.contains("revision")) revision = result.at("revision");
        return result;
    }
    if (command == L"project" && verb == L"create") {
        args.check(3, {L"--preset", L"--target"});
        if (args.get(L"--target", L"windows-x64") != L"windows-x64") {
            throw ValidationError("E_ARGUMENT", "--target", "Only windows-x64 is supported");
        }
        auto result = create_project(fs::path(args.position[2]), preset_path(args.required_path(L"--preset")), catalog);
        revision = 0;
        return result;
    }
    if (command == L"modules" && verb == L"list") {
        args.check(2, {L"--project"});
        auto summary = list_modules(catalog);
        if (const auto path = args.get(L"--project"); !path.empty()) {
            const auto authored = snapshot_project(fs::path(path));
            summary["selected_roots"] = authored.document.at("modules");
            revision = authored.revision;
        }
        return summary;
    }
    if (command == L"modules" && verb == L"inspect") {
        args.check(3, {L"--project"});
        const auto id = utf8(args.position[2]);
        auto module = inspect_module(catalog, id);
        if (const auto path = args.get(L"--project"); !path.empty()) {
            const auto authored = snapshot_project(fs::path(path));
            revision = authored.revision;
            module["selected_root"] = std::ranges::any_of(authored.document.at("modules"), [&](const Json& item) {
                return item.at("id") == id;
            });
        }
        return module;
    }
    if (command == L"asset" && verb == L"list") {
        args.check(2, {L"--project"});
        auto result = list_assets(args.required_path(L"--project"));
        revision = result.at("revision");
        return result;
    }
    if (command == L"asset" && verb == L"reimport") {
        args.check(2, {L"--project", L"--id", L"--source", L"--style", L"--target", L"--variants",
                       L"--clear-variants", L"--expected-key", L"--expected-revision"});
        Json input = Json::object();
        const auto copy = [&](std::wstring_view flag, std::string_view key) {
            if (args.options.contains(flag)) input[key] = utf8(args.get(flag));
        };
        copy(L"--id", "asset_id");
        copy(L"--source", "source");
        copy(L"--style", "style");
        copy(L"--target", "target");
        copy(L"--variants", "variants");
        copy(L"--expected-key", "expected_key");
        if (args.options.contains(L"--clear-variants")) {
            if (input.contains("variants")) throw ValidationError("E_ARGUMENT", "--variants", "Choose variants or clear them");
            input["variants"] = nullptr;
        }
        if (args.options.contains(L"--expected-revision")) {
            input["expected_revision"] = unsigned_argument(args.get(L"--expected-revision"), "--expected-revision");
        }
        auto result = reimport_asset(args.required_path(L"--project"), input);
        revision = result.at("revision");
        if (catalog_root.empty()) record_game_change(args.required_path(L"--project"), catalog, result);
        return result;
    }
    if (command == L"project" && verb == L"validate") {
        args.check(2, {L"--project"});
        std::uint64_t resolved_revision{};
        auto result = validate_project(args.required_path(L"--project"), catalog, &resolved_revision);
        revision = resolved_revision;
        return result;
    }
    if (command == L"modules" && verb == L"resolve") {
        args.check(2, {L"--project"});
        std::uint64_t resolved_revision{};
        auto result = resolve_project(args.required_path(L"--project"), catalog, &resolved_revision);
        revision = resolved_revision;
        return result;
    }
    if (command == L"game" && (verb == L"build" || verb == L"export")) {
        args.check(2, {L"--project", L"--trust-native", L"--gpu-debug", L"--software-dx12"});
        if (!args.options.contains(L"--trust-native"))
            throw ValidationError("E_GAME_TRUST", "--trust-native", "Explicit trust is required to execute this project's CMake and C++ code");
        const auto root = fs::absolute(args.required_path(L"--project")).lexically_normal();
        const auto active = snapshot_project(root);
        revision = active.revision;
        if (!native_game(active.document))
            throw ValidationError("E_GAME_PROFILE", "--project", "Expected a project with a native game module");
        const NativeAccess access{true, true, args.options.contains(L"--software-dx12"), args.options.contains(L"--gpu-debug")};
        if (verb == L"export") return export_game(root, catalog, active, access);
        const auto lock = resolve(catalog, active.document);
        auto prepared = prepare_game(root, active.document, lock, active.revision, access);
        publish_build_receipt(root, catalog, sha256(lock.dump()), prepared.build);
        Json result{{"build",prepared.build}, {"player",prepared.player}, {"revision",active.revision}};
        if (catalog_root.empty()) record_game_change(root, catalog, result, "cli_build");
        return result;
    }
    if (command == L"build") {
        args.check(1, {L"--project", L"--configuration"});
        auto result = build_player(args.required_path(L"--project"), catalog,
                                   utf8(args.get(L"--configuration", L"development")));
        revision = result.at("revision");
        if (catalog_root.empty()) record_game_change(args.required_path(L"--project"), catalog, result, "cli_build");
        return result;
    }
    if (command == L"run") {
        args.check(1, {L"--project", L"--headless", L"--gpu-debug", L"--reuse-native", L"--ticks",
                       L"--capture", L"--candidate", L"--benchmark", L"--warmup", L"--debug-overlay", L"--software-dx12"});
        RunOptions options;
        options.headless = args.options.contains(L"--headless");
        options.gpu_debug = args.options.contains(L"--gpu-debug");
        options.reuse_native = args.options.contains(L"--reuse-native");
        options.debug_overlay = args.options.contains(L"--debug-overlay");
        options.software_dx12 = args.options.contains(L"--software-dx12");
        if (options.software_dx12 && !options.headless) {
            throw ValidationError("E_ARGUMENT", "--software-dx12", "Software DX12 verification requires --headless");
        }
        if (args.options.contains(L"--capture")) options.capture = args.required_path(L"--capture");
        if (args.options.contains(L"--candidate")) options.candidate = args.required_path(L"--candidate");
        options.ticks = unsigned_argument(args.get(L"--ticks", L"0"), "--ticks");
        if (options.ticks > 36000) {
            throw ValidationError("E_ARGUMENT", "--ticks", "Expected an integer from 0 to 36000");
        }
        if (args.options.contains(L"--benchmark")) {
            options.benchmark_seconds = unsigned_argument(args.get(L"--benchmark"), "--benchmark");
            if (options.benchmark_seconds == 0 || options.benchmark_seconds > 600 || options.headless ||
                options.ticks || !options.candidate.empty() || options.reuse_native) {
                throw ValidationError("E_ARGUMENT", "--benchmark", "Expected 1 to 600 seconds in a realtime, uncapped session");
            }
        }
        if (args.options.contains(L"--warmup")) {
            options.warmup_seconds = unsigned_argument(args.get(L"--warmup"), "--warmup");
            if (!options.benchmark_seconds || options.warmup_seconds > 60) {
                throw ValidationError("E_ARGUMENT", "--warmup", "Expected 0 to 60 warmup seconds for a benchmark");
            }
        }
        auto result = run_player(args.required_path(L"--project"), catalog, options);
        revision = result.at("revision");
        if (catalog_root.empty() && !args.options.contains(L"--candidate") && result.contains("verification") &&
            result.at("verification").value("verified",false))
            record_game_change(args.required_path(L"--project"), catalog, result, "cli_run");
        return result;
    }
    if (command == L"package") {
        args.check(1, {L"--project", L"--output", L"--software-dx12"});
        auto result = package_player(args.required_path(L"--project"), catalog, args.required_path(L"--output"),
            args.options.contains(L"--software-dx12"));
        revision = result.at("revision");
        return result;
    }
    if (command == L"ask") {
        args.check(2, {L"--project", L"--software-dx12", L"--expected-revision"});
        if (args.options.contains(L"--catalog")) {
            throw ValidationError("E_ARGUMENT", "--catalog", "AgentHost uses the repository module catalog");
        }
        if (args.options.contains(L"--expected-revision")) unsigned_argument(args.get(L"--expected-revision"), "--expected-revision");
        auto result = ask_player(args.required_path(L"--project"), verb, request_id,
            args.options.contains(L"--software-dx12"), args.get(L"--expected-revision"));
        revision = result.at("revision");
        record_game_change(args.required_path(L"--project"), catalog, result);
        return result;
    }
    const auto finish_plan = [&](Json plan) {
        revision = plan.at("base_revision");
        if (args.options.contains(L"--output-plan")) {
            const auto path = args.required_path(L"--output-plan");
            if (fs::exists(path)) throw ValidationError("E_PLAN_EXISTS", "--output-plan", "Choose a new plan path");
            auto staging = path;
            staging += "." + maha::kernel::Uuid::generate().str();
            replace_file_atomically(staging, plan.dump(2) + '\n');
            try {
                publish_path_no_replace(staging, path);
            } catch (...) {
                std::error_code ignored;
                fs::remove(staging, ignored);
                throw;
            }
        }
        return plan;
    };
    if (command == L"history" && verb == L"list") {
        args.check(2, {L"--project"});
        auto history = project_history(args.required_path(L"--project"));
        revision = history.at("revision");
        return history;
    }
    if (command == L"history" && (verb == L"undo" || verb == L"redo")) {
        args.check(2, {L"--project", L"--output-plan"});
        const auto project = args.required_path(L"--project");
        auto plan = plan_history(project, utf8(verb), catalog);
        if (is_action_profile(plan.at("target_profile").get_ref<const std::string&>())) {
            validate_action_candidate(project, plan.at("candidate"));
        }
        return finish_plan(std::move(plan));
    }
    if (command == L"script" && verb == L"inspect") {
        args.check(2, {L"--project"});
        const auto active = snapshot_project(args.required_path(L"--project"));
        revision = active.revision;
        return combat_script(active.document, catalog);
    }
    if (command == L"script" && verb == L"plan") {
        args.check(2, {L"--project", L"--source", L"--reset", L"--expected-sha256", L"--output-plan"});
        const bool reset = args.options.contains(L"--reset");
        if (reset == args.options.contains(L"--source")) {
            throw ValidationError("E_ARGUMENT", "--source", "Choose one Luau source file or --reset");
        }
        const auto project = args.required_path(L"--project");
        const auto active = snapshot_project(project);
        auto candidate = active.document;
        const Json expected = args.options.contains(L"--expected-sha256") ? Json(utf8(args.get(L"--expected-sha256")))
            : combat_script(candidate, catalog).at("sha256");
        const Json source = reset ? Json(nullptr) : Json(read_combat_script(args.required_path(L"--source")));
        edit_combat_script(candidate, catalog, {{"op", "script"}, {"expected_sha256", expected}, {"source", source}});
        auto plan = plan_change(project, candidate, catalog, &active);
        validate_action_candidate(project, candidate);
        return finish_plan(std::move(plan));
    }
    if (command == L"prefab" && verb == L"plan") {
        args.check(2, {L"--project", L"--entity", L"--action", L"--value", L"--output-plan"});
        const auto value = Json::parse(utf8(args.get(L"--value", L"null")), nullptr, false);
        if (value.is_discarded()) throw ValidationError("E_ARGUMENT", "--value", "Expected a JSON value");
        return finish_plan(plan_prefab(args.required_path(L"--project"), catalog,
            utf8(args.get(L"--entity")), utf8(args.get(L"--action")), value));
    }
    if (command == L"scene" && verb == L"plan") {
        args.check(2, {L"--project", L"--entity", L"--field", L"--value", L"--output-plan"});
        const auto value = Json::parse(utf8(args.get(L"--value")), nullptr, false);
        if (value.is_discarded()) throw ValidationError("E_ARGUMENT", "--value", "Expected a JSON value");
        return finish_plan(plan_scene(args.required_path(L"--project"), catalog,
            utf8(args.get(L"--entity")), utf8(args.get(L"--field")), value));
    }
    if (command == L"profile" && verb == L"plan") {
        args.check(2, {L"--project", L"--candidate", L"--preset", L"--set", L"--output-plan"});
        const auto project = args.required_path(L"--project");
        const bool external = args.options.contains(L"--candidate");
        const bool named = args.options.contains(L"--preset");
        const bool setting_requested = args.options.contains(L"--set");
        const auto assignment = utf8(args.get(L"--set"));
        const std::string_view setting = assignment;
        const auto separator = setting.find('=');
        const auto key = setting.substr(0, separator);
        if (external == (named || setting_requested) || (named && key == "camera.primary")) {
            throw ValidationError("E_ARGUMENT", "/profile", "Choose --candidate, --preset, --set or a preset with one module setting");
        }
        if (setting_requested && (key.empty() || separator == std::string_view::npos)) {
            throw ValidationError("E_ARGUMENT", "--set", "Expected key=value");
        }
        const auto active = snapshot_project(project);
        auto candidate = active.document;
        if (external) {
            candidate = read_document(args.required_path(L"--candidate"), DocumentKind::project);
        } else if (named) {
            candidate = maha::commands::select_preset(active.document, read_document(preset_path(args.required_path(L"--preset")), DocumentKind::preset));
        }
        if (setting_requested) {
            const auto raw = setting.substr(separator + 1);
            const auto& profile = candidate.at("preset").at("id").get_ref<const std::string&>();
            if (key == "camera.primary") {
                auto description = describe_camera_change(active, raw);
                if (!description.is_null()) {
                    revision = active.revision;
                    return description;
                }
            } else if (is_action_profile(profile)) {
                const auto name = key == "combat.rules.damage" ? "damage" : key;
                // An enum can legitimately use "true" and "false" as option IDs.
                const auto value = enum_setting(catalog, name) ? Json(std::string(raw)) : setting_value(raw);
                set_module_setting(catalog, candidate, name, value);
            } else if (key == "movement_speed" && is_scene_profile(profile)) {
                const auto speed = setting_value(raw);
                if (!valid_movement_speed(speed))
                    throw ValidationError("E_ARGUMENT", "--set", "Choose a movement speed from 0.01 to 32 m/s for a scene profile");
                candidate["settings"]["movement_speed"] = speed.get<double>();
            } else {
                throw ValidationError("E_ARGUMENT", "--set", "This profile does not accept the requested setting");
            }
        }
        auto result = plan_change(project, candidate, catalog, &active);
        if (is_action_profile(candidate.at("preset").at("id").get_ref<const std::string&>())) {
            validate_action_candidate(project, candidate);
        }
        return finish_plan(std::move(result));
    }
    if (command == L"change" && verb == L"apply") {
        args.check(2, {L"--project", L"--plan", L"--expected-revision", L"--software-dx12"});
        const auto request = args.get(L"--request-id");
        if (request.empty()) throw ValidationError("E_ARGUMENT", "--request-id", "A retryable change requires a request ID");
        const auto project = args.required_path(L"--project");
        const auto plan = read_document(args.required_path(L"--plan"), DocumentKind::plan);
        const bool software_dx12 = args.options.contains(L"--software-dx12");
        if (software_dx12 && !is_action_profile(plan.at("target_profile").get_ref<const std::string&>())) {
            throw ValidationError("E_ARGUMENT", "--software-dx12", "An action profile is required");
        }
        if (args.options.contains(L"--expected-revision") &&
            plan.at("base_revision") != unsigned_argument(args.get(L"--expected-revision"), "--expected-revision")) {
            throw ValidationError("E_STALE_REVISION", "/base_revision", "Expected revision does not match the plan");
        }
        auto result = apply_change(project, plan, utf8(request), catalog, nullptr,
            [&](const Json& candidate, const Json& lock, std::uint64_t next_revision) {
                return prepare_action_change(project, catalog, candidate, lock, next_revision, software_dx12);
            });
        revision = result.at("revision");
        // AgentHost owns a second verification and potential rollback before reporting its final revision.
        if (catalog_root.empty() && !request.starts_with(L"maha-ask:") && !request.starts_with(L"maha-ask-rollback:"))
            record_game_change(project, catalog, result);
        return result;
    }
    throw ValidationError("E_UNSUPPORTED", utf8(command), "Unsupported command");
}

}

int wmain(int argc, wchar_t** argv)
{
    Json reply = {{"status", "failed"}, {"request_id", maha::kernel::Uuid::generate().str()},
        {"project_revision", nullptr}, {"plan_hash", nullptr}, {"diagnostics", Json::array()}, {"result", nullptr}};
    try {
        const Arguments args(argc, argv);
        if (const auto id = args.get(L"--request-id"); !id.empty()) reply["request_id"] = utf8(id);
        reply["result"] = dispatch(args, reply["project_revision"], reply.at("request_id").get_ref<const std::string&>());
        if (reply["result"].contains("plan_sha256")) reply["plan_hash"] = reply["result"]["plan_sha256"];
        reply["status"] = "succeeded";
    } catch (const ValidationError& error) {
        reply["diagnostics"].push_back({{"code", error.code}, {"path", error.location}, {"message", error.what()}});
    } catch (const std::exception& error) {
        reply["diagnostics"].push_back({{"code", "E_COMMAND"}, {"path", ""}, {"message", error.what()}});
    }
    std::cout << reply.dump(-1, ' ', false, Json::error_handler_t::replace) << '\n';
    return reply["status"] == "succeeded" ? 0 : 1;
}
