#include "engine/script/detail/combat_luau.hpp"
#include "engine/contracts/combat_luau.hpp"
#include "engine/contracts/gameplay_luau.hpp"

#include <lualib.h>
#include <nlohmann/json.hpp>

namespace maha::script::detail {

void add_combat_contract(nlohmann::json& metadata, std::string& declarations)
{
    constexpr auto frame = combat::luau_frame;
    constexpr auto decision = combat::luau_decision;
    declarations += "export type CombatFrame = " + std::string(frame) + "\n";
    declarations += "export type CombatDecision = " + std::string(decision) + "\n";
    metadata["callbacks"] = nlohmann::json::array({{
        {"provider", combat::module_id}, {"name", "combat_update"}, {"phase", "post_physics"},
        {"parameters", "frame: CombatFrame"}, {"returns", "CombatDecision"},
        {"types", {{"CombatFrame", frame}, {"CombatDecision", decision}}},
    }});
    declarations += "export type GameplayFrame = " + std::string(gameplay::luau_frame) + "\n";
    declarations += "export type GameplayDecision = " + std::string(gameplay::luau_decision) + "\n";
    metadata["callbacks"].push_back({
        {"provider", combat::module_id}, {"name", "gameplay_update"}, {"phase", "pre_physics"},
        {"parameters", "frame: GameplayFrame"}, {"returns", "GameplayDecision"},
        {"types", {{"GameplayFrame", gameplay::luau_frame}, {"GameplayDecision", gameplay::luau_decision}}},
    });
}

void push_combat_frame(lua_State* vm, const combat::CombatFrame& frame)
{
    lua_createtable(vm, 0, 7);
    const auto number = [&](const char* name, std::uint64_t value) {
        lua_pushnumber(vm, static_cast<double>(value));
        lua_rawsetfield(vm, -2, name);
    };
    number("tick", frame.tick);
    number("health", frame.health);
    lua_pushboolean(vm, frame.attack_pressed);
    lua_rawsetfield(vm, -2, "attack_pressed");
    if (frame.attack_tick) number("attack_tick", *frame.attack_tick);
    number("cooldown_until", frame.cooldown_until);
    number("windup_ticks", frame.windup_ticks);
    number("active_ticks", frame.active_ticks);
    lua_setreadonly(vm, -1, true);
}

combat::CombatDecision read_combat_decision(lua_State* vm)
{
    if (!lua_istable(vm, -1)) luaL_error(vm, "combat_update must return a CombatDecision table");
    const auto flag = [&](const char* name) {
        lua_rawgetfield(vm, -1, name);
        if (!lua_isboolean(vm, -1)) luaL_error(vm, "combat_update result requires a boolean %s", name);
        const bool value = lua_toboolean(vm, -1);
        lua_pop(vm, 1);
        return value;
    };
    return {flag("begin_attack"), flag("strike")};
}

}
