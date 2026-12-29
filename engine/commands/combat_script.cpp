#include "engine/commands/combat_script.hpp"

#include "engine/contracts/combat_luau.hpp"
#include "engine/contracts/gameplay_luau.hpp"
#include "engine/contracts/melee_combat.hpp"
#include "engine/modules/player_profile.hpp"
#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <fstream>

namespace maha::commands {
namespace fs = std::filesystem;
using modules::Json;
using modules::ValidationError;

namespace {
constexpr std::size_t max_bytes = 8192;
constexpr auto location = "/settings/combat/script";

void check_source(const std::string& source)
{
    if (source.size() > max_bytes) {
        throw ValidationError("E_SCRIPT_LIMIT", location, "A combat rule may contain up to 8192 UTF-8 bytes");
    }
    if (std::ranges::any_of(source, [](unsigned char c) { return c < 32 && c != '\t' && c != '\r' && c != '\n'; })) {
        throw ValidationError("E_SCRIPT_TYPE", location, "Unexpected control character in the combat rule");
    }
    try {
        static_cast<void>(Json(source).dump());
    } catch (const Json::exception&) {
        throw ValidationError("E_SCRIPT_TYPE", location, "Expected UTF-8 Luau source");
    }
    if (!source.starts_with("--!strict\n") && !source.starts_with("--!strict\r\n")) {
        throw ValidationError("E_SCRIPT_TYPE", location, "Start the script with --!strict on its own line");
    }
    if (source.find("--!nocheck") != std::string::npos || source.find("--!nonstrict") != std::string::npos) {
        throw ValidationError("E_SCRIPT_TYPE", location, "Combat rules must retain strict type checking");
    }
}

const Json& combat_settings(const Json& project)
{
    const auto& settings = project.at("settings");
    if (!modules::is_action_profile(project.at("preset").at("id").get_ref<const std::string&>()) ||
        !settings.contains("combat") || !settings.at("combat").is_object()) {
        throw ValidationError("E_SCRIPT_API", location, "Choose an action project with melee combat");
    }
    return settings.at("combat");
}

} // namespace

std::string read_combat_script(const fs::path& path)
{
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error)) || error) {
        throw ValidationError("E_SCRIPT_IO", location, "Expected a regular Luau source file");
    }
    const auto size = fs::file_size(path, error);
    if (error || size > max_bytes) {
        throw ValidationError("E_SCRIPT_LIMIT", location, "Expected a Luau file of at most 8192 bytes");
    }
    std::ifstream stream(path, std::ios::binary);
    std::string source(static_cast<std::size_t>(size), '\0');
    if (!stream || !stream.read(source.data(), static_cast<std::streamsize>(size)) ||
        stream.peek() != std::char_traits<char>::eof() || stream.bad()) {
        throw ValidationError("E_SCRIPT_IO", location, "Could not read the complete Luau file");
    }
    if (source.starts_with("\xef\xbb\xbf")) source.erase(0, 3);
    check_source(source);
    return source;
}

Json gameplay_script(const Json& project)
{
    const auto& settings = combat_settings(project);
    const auto source = settings.value("gameplay", std::string(gameplay::default_source));
    return {{"id", "gameplay"}, {"language", "Luau"}, {"origin", settings.contains("gameplay") ? "project" : "module"},
        {"callback", "gameplay_update"}, {"types", {{"GameplayFrame", gameplay::luau_frame},
        {"GameplayDecision", gameplay::luau_decision}}}, {"max_bytes", max_bytes},
        {"sha256", modules::sha256(source)}, {"source", source}};
}

Json combat_script(const Json& project, const modules::Catalog& catalog)
{
    const auto& settings = combat_settings(project);
    const auto module = catalog.packages.find(std::string(combat::module_id));
    if (module == catalog.packages.end() || !catalog.packages.contains("maha.script.luau")) {
        throw ValidationError("E_SCRIPT_API", location, "Combat and Luau packages are required");
    }
    const bool custom = settings.contains("script");
    auto source = custom ? settings.at("script").get<std::string>() : read_combat_script(module->second.root / "melee.luau");
    const combat::Rules defaults{};
    Json rules{{"damage", defaults.damage}, {"windup_ticks", defaults.windup_ticks}, {"active_ticks", defaults.active_ticks},
        {"recovery_ticks", defaults.recovery_ticks}, {"immunity_ticks", defaults.immunity_ticks}, {"reach_m", defaults.reach_m}};
    if (settings.contains("rules")) rules.update(settings.at("rules"));
    return {
        {"id", "melee_rules"}, {"language", "Luau"}, {"origin", custom ? "project" : "module"},
        {"callback", "combat_update"}, {"types", {{"CombatFrame", combat::luau_frame}, {"CombatDecision", combat::luau_decision}}},
        {"rules", std::move(rules)}, {"max_bytes", max_bytes}, {"sha256", modules::sha256(source)}, {"source", std::move(source)},
    };
}

void edit_combat_script(Json& project, const modules::Catalog& catalog, const Json& command,
                        bool loadout_changed)
{
    const bool player = command.is_object() && command.value("op", Json(nullptr)) == "gameplay";
    if (!command.is_object() || command.size() != 3 || (!player && command.value("op", Json(nullptr)) != "script") ||
        !command.contains("expected_sha256") || !command.contains("source")) {
        throw ValidationError("E_ARGUMENT", location, "Expected one guarded combat rule replacement");
    }
    const auto current = player ? gameplay_script(project) : combat_script(project, catalog);
    if (command.at("expected_sha256") != current.at("sha256")) {
        throw ValidationError("E_STALE_SCRIPT", location, "The combat rule changed since inspection");
    }
    const auto& source = command.at("source");
    if (!source.is_null()) {
        if (!source.is_string()) throw ValidationError("E_ARGUMENT", location, "Expected Luau text or null to reset");
        check_source(source.get_ref<const std::string&>());
    }
    if (source == current.at("source") || (source.is_null() && current.at("origin") == "module")) {
        // Keep the module default inherited when only the held mesh changes.
        if (player && loadout_changed) return;
        throw ValidationError("E_UNCHANGED", location, "The combat rule is already current");
    }
    const auto lock = modules::resolve(catalog, project);
    const auto& selected = lock.at("activation_order");
    for (const auto* required : {"maha.script.luau", "maha.combat.melee"}) {
        if (std::find(selected.begin(), selected.end(), required) == selected.end()) {
            throw ValidationError("E_SCRIPT_API", required, "The rule requires the selected combat and Luau modules");
        }
    }
    // This changes only the private candidate. Player checks types, budgets and decisions before journal publication.
    auto& settings = project.at("settings").at("combat");
    const auto key = player ? "gameplay" : "script";
    if (source.is_null()) settings.erase(key);
    else settings[key] = source;
}

}
