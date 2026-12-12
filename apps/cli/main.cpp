#include "engine/commands/journal.hpp"
#include "engine/commands/launch.hpp"
#include "engine/commands/project.hpp"
#include "engine/kernel/kernel.hpp"

#include <algorithm>
#include <charconv>
#include <iostream>
#include <map>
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
            if (value == L"--headless" || value == L"--gpu-debug" || value == L"--reuse-native") {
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

Json dispatch(const Arguments& args, Json& revision, const std::string& request_id)
{
    using namespace maha::modules;
    using namespace maha::commands;
    const auto command = args.position[0];
    const auto verb = args.position.size() > 1 ? args.position[1] : L"";
    const auto catalog_root = args.get(L"--catalog");
    const auto catalog = load_catalog(catalog_root.empty() ? fs::u8path(MAHA_SOURCE_ROOT) / "modules"
                                                           : fs::path(catalog_root));
    if (command == L"project" && verb == L"create") {
        args.check(3, {L"--preset", L"--target"});
        if (args.get(L"--target", L"windows-x64") != L"windows-x64") {
            throw ValidationError("E_ARGUMENT", "--target", "Only windows-x64 is supported");
        }
        auto preset = args.required_path(L"--preset");
        if (!preset.has_parent_path() && !fs::exists(preset)) {
            preset = fs::u8path(MAHA_SOURCE_ROOT) / "presets" / (preset.native() + L".preset.json");
        }
        auto result = create_project(fs::path(args.position[2]), preset, catalog);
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
    if (command == L"build") {
        args.check(1, {L"--project", L"--configuration"});
        auto result = build_player(args.required_path(L"--project"), catalog,
                                   utf8(args.get(L"--configuration", L"development")));
        revision = result.at("revision");
        return result;
    }
    if (command == L"run") {
        args.check(1, {L"--project", L"--headless", L"--gpu-debug", L"--reuse-native", L"--ticks",
                       L"--capture", L"--candidate"});
        RunOptions options;
        options.headless = args.options.contains(L"--headless");
        options.gpu_debug = args.options.contains(L"--gpu-debug");
        options.reuse_native = args.options.contains(L"--reuse-native");
        if (args.options.contains(L"--capture")) options.capture = args.required_path(L"--capture");
        if (args.options.contains(L"--candidate")) options.candidate = args.required_path(L"--candidate");
        const auto tick_text = utf8(args.get(L"--ticks", L"0"));
        const auto parsed = std::from_chars(tick_text.data(), tick_text.data() + tick_text.size(), options.ticks);
        if (parsed.ec != std::errc{} || parsed.ptr != tick_text.data() + tick_text.size() || options.ticks > 36000) {
            throw ValidationError("E_ARGUMENT", "--ticks", "Expected an integer from 0 to 36000");
        }
        auto result = run_player(args.required_path(L"--project"), catalog, options);
        revision = result.at("revision");
        return result;
    }
    if (command == L"package") {
        args.check(1, {L"--project", L"--output"});
        auto result = package_player(args.required_path(L"--project"), catalog, args.required_path(L"--output"));
        revision = result.at("revision");
        return result;
    }
    if (command == L"ask") {
        args.check(2, {L"--project"});
        if (args.options.contains(L"--catalog")) {
            throw ValidationError("E_ARGUMENT", "--catalog", "AgentHost uses the repository module catalog");
        }
        auto result = ask_player(args.required_path(L"--project"), verb, request_id);
        revision = result.at("revision");
        return result;
    }
    if (command == L"profile" && verb == L"plan") {
        args.check(2, {L"--project", L"--candidate"});
        auto result = plan_change(args.required_path(L"--project"),
                                  read_document(args.required_path(L"--candidate"), DocumentKind::project), catalog);
        revision = result.at("base_revision");
        return result;
    }
    if (command == L"change" && verb == L"apply") {
        args.check(2, {L"--project", L"--plan"});
        const auto request = args.get(L"--request-id");
        if (request.empty()) throw ValidationError("E_ARGUMENT", "--request-id", "A retryable change requires a request ID");
        auto result = apply_change(args.required_path(L"--project"),
                                   read_document(args.required_path(L"--plan"), DocumentKind::plan), utf8(request), catalog);
        revision = result.at("revision");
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
