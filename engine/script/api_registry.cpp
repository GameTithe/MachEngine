#include "engine/script/api_registry.hpp"
#include "engine/script/detail/bindings.hpp"
#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <array>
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
    };
    return native_bindings;
}

bool selected(const Binding& binding, std::span<const std::string> modules)
{
    return std::ranges::find(modules, binding.owner) != modules.end();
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
    declarations += "declare maha: {\n";
    for (const auto& binding : detail::bindings()) {
        if (!detail::selected(binding, selected_modules)) {
            continue;
        }
        if (!binding.invoke || !names.insert(binding.name).second) {
            return std::unexpected(kernel::Diagnostic{"E_SCRIPT_API", "Invalid native API registration", binding.name});
        }
        metadata["functions"].push_back({
            {"provider", binding.owner},
            {"name", binding.name},
            {"parameters", binding.parameters},
            {"returns", binding.returns},
            {"lifetime", binding.lifetime},
            {"status", "implemented"},
            {"error", "E_SCRIPT_RUNTIME"},
        });
        declarations += std::string("    ") + binding.name + ": (" + std::string(binding.parameters) +
            ") -> " + std::string(binding.returns) + ",\n";
    }
    declarations += "}\n";
    const auto hash = modules::sha256(metadata.dump() + "\n" + declarations);
    metadata["sha256"] = hash;
    return ApiSurface{std::move(metadata), std::move(declarations), hash};
}

}
