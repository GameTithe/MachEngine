#include "engine/script/api_registry.hpp"
#include "engine/script/detail/bindings.hpp"
#include "engine/script/detail/arena_luau.hpp"
#include "engine/script/detail/combat_luau.hpp"
#include "engine/modules/resolver.hpp"

#ifdef MAHA_HAS_INPUT_TYPES
#include "engine/input/actions.hpp"
#endif

#include <algorithm>
#include <array>
#include <map>
#include <set>

namespace maha::script {
namespace detail {

std::span<const Binding> bindings()
{
    static constexpr std::array native_bindings{
        Binding{"maha.world", "entity", "id: string", "Entity", "world-generation", &find_entity},
        Binding{"maha.world", "position", "entity: Entity", "(number, number, number)", "world-generation", &entity_position},
        Binding{"maha.world", "move", "entity: Entity, dx: number, dy: number, dz: number", "()", "callback-transaction", &move_entity},
        Binding{"maha.world", "spawn", "x: number, y: number, z: number", "()", "callback-transaction", &spawn_entity},
        Binding{"maha.script.luau", "after", "ticks: number, callback: string", "()", "module-generation", &schedule_timer},
        Binding{"maha.navigation.grid", "findPath", "start: Vec3, goal: Vec3", "PathResult", "fixed-physics-state",
            &find_path, "navigation"},
        Binding{"maha.navigation.grid", "moveToward", "entity: Entity, goal: Vec3, speed_mps: number", "PathResult",
            "callback-transaction", &move_toward, "navigation", true},
        Binding{"maha.move.character", "setDesiredVelocity", "entity: Entity, velocity: Vec3", "()",
            "callback-transaction", &desired_velocity, "character", true},
    };
    return native_bindings;
}

bool selected(const Binding& binding, std::span<const std::string> modules)
{
    const auto has = [&](std::string_view id) { return std::ranges::find(modules, id) != modules.end(); };
    return has(binding.owner) && (!binding.requires_movement
        || (has("maha.move.character") && has("maha.navigation.grid")));
}

}

kernel::Result<ApiSurface> build_api_surface(std::span<const std::string> selected_modules)
{
    using nlohmann::json;
    json metadata{
        {"api_version", 1},
        {"namespace", "maha"},
        {"functions", json::array()},
    };
    std::set<std::string_view> names;
    std::string declarations;
    if (std::ranges::find(selected_modules, "maha.world") != selected_modules.end()) {
        declarations += "declare extern type Entity with\nend\n";
    }
#ifdef MAHA_HAS_INPUT_TYPES
    auto input_types = input::selected_luau_metadata(selected_modules);
    if (!input_types.empty()) {
        std::map<std::string, std::string> aliases;
        for (const auto& module : input_types) {
            for (const auto& [name, definition] : module.at("types").items()) {
                const auto& body = definition.get_ref<const std::string&>();
                const auto [alias, inserted] = aliases.try_emplace(name, body);
                if (!inserted && alias->second != body) {
                    return std::unexpected(kernel::Diagnostic{"E_SCRIPT_API", "Conflicting input type declaration", name});
                }
            }
        }
        for (const auto& [name, body] : aliases) {
            declarations += "export type " + name + " = " + body + "\n";
        }
        metadata["types"] = std::move(input_types);
    }
#endif
    const bool navigation = std::ranges::find(selected_modules, "maha.navigation.grid") != selected_modules.end();
    if (navigation) {
        declarations += "export type Vec3 = {x: number, y: number, z: number}\n"
            "export type PathResult = {status: \"complete\" | \"partial\" | \"unreachable\", points: {Vec3}, "
            "grid_revision: number, reason: string?, expanded_nodes: number, truncated: boolean}\n";
    }
    declarations += "declare maha: {\n";
    std::map<std::string_view, std::string> context;
    for (const auto& binding : detail::bindings()) {
        if (!detail::selected(binding, selected_modules)) {
            continue;
        }
        if (!binding.invoke || !names.insert(binding.name).second) {
            return std::unexpected(kernel::Diagnostic{"E_SCRIPT_API", "Invalid native API registration", binding.name});
        }
        const auto name = binding.group.empty() ? std::string(binding.name)
            : "ctx." + std::string(binding.group) + "." + binding.name;
        metadata["functions"].push_back({
            {"provider", binding.owner},
            {"name", name},
            {"parameters", binding.parameters},
            {"returns", binding.returns},
            {"lifetime", binding.lifetime},
            {"status", "implemented"},
            {"error", "E_SCRIPT_RUNTIME"},
        });
        const auto signature = std::string("    ") + binding.name + ": (" + std::string(binding.parameters)
            + ") -> " + std::string(binding.returns) + ",\n";
        if (binding.group.empty()) declarations += signature;
        else context[binding.group] += "    " + signature;
    }
    declarations += "}\n";
    if (!context.empty()) {
        declarations += "declare ctx: {\n";
        for (const auto& [name, signature] : context) {
            declarations += "    " + std::string(name) + ": {\n" + signature + "    },\n";
        }
        declarations += "}\n";
    }
    if (std::ranges::find(selected_modules, combat::module_id) != selected_modules.end()) {
        detail::add_combat_contract(metadata, declarations);
    }
    detail::add_arena_contract(metadata, declarations, selected_modules);
    const auto hash = modules::sha256(metadata.dump() + "\n" + declarations);
    metadata["sha256"] = hash;
    return ApiSurface{std::move(metadata), std::move(declarations), hash};
}

}
