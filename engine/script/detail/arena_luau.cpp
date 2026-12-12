#include "engine/script/detail/arena_luau.hpp"

#include <lua.h>
#include <lualib.h>

#include <algorithm>

namespace maha::script::detail {

void add_arena_contract(nlohmann::json& metadata, std::string& declarations, std::span<const std::string> selected)
{
    const bool enemy = std::ranges::find(selected, arena::enemy_module) != selected.end();
    const bool rules = std::ranges::find(selected, arena::rules_module) != selected.end();
    if (!enemy && !rules) return;
    declarations += "export type ArenaFrame = {tick: number, player_health: number, enemy_health: number, "
        "enemy_cooldown: number, restart_requested: boolean, player_position: {x: number, y: number, z: number}, "
        "enemy_position: {x: number, y: number, z: number}}\n";
    if (enemy) {
        declarations += "export type EnemyState = \"Idle\" | \"Chase\" | \"Attack\" | \"Recover\" | \"Dead\"\n"
            "export type EnemyDecision = {state: EnemyState, attack: boolean}\n";
        metadata["callbacks"].push_back({{"provider", arena::enemy_module}, {"name", "enemy_update"},
            {"parameters", "frame: ArenaFrame"}, {"returns", "EnemyDecision"}, {"lifetime", "round-generation"}});
    }
    if (rules) {
        declarations += "export type RoundState = \"Playing\" | \"Won\" | \"Lost\" | \"Restarting\"\n";
        metadata["callbacks"].push_back({{"provider", arena::rules_module}, {"name", "round_update"},
            {"parameters", "frame: ArenaFrame"}, {"returns", "RoundState"}, {"lifetime", "round-generation"}});
    }
}

void push_arena_frame(lua_State* vm, const arena::Frame& frame)
{
    lua_createtable(vm, 0, 7);
    const auto number = [&](const char* key, std::uint64_t value) {
        lua_pushnumber(vm, static_cast<double>(value));
        lua_setfield(vm, -2, key);
    };
    number("tick", frame.tick);
    number("player_health", frame.player_health);
    number("enemy_health", frame.enemy_health);
    number("enemy_cooldown", frame.enemy_cooldown);
    lua_pushboolean(vm, frame.restart_requested);
    lua_setfield(vm, -2, "restart_requested");
    const auto position = [&](const char* key, kernel::Vec3 point) {
        lua_createtable(vm, 0, 3);
        lua_pushnumber(vm, point.x);
        lua_setfield(vm, -2, "x");
        lua_pushnumber(vm, point.y);
        lua_setfield(vm, -2, "y");
        lua_pushnumber(vm, point.z);
        lua_setfield(vm, -2, "z");
        lua_setreadonly(vm, -1, true);
        lua_setfield(vm, -2, key);
    };
    position("player_position", frame.player_position);
    position("enemy_position", frame.enemy_position);
    lua_setreadonly(vm, -1, true);
}

arena::EnemyDecision read_enemy_decision(lua_State* vm)
{
    luaL_checktype(vm, -1, LUA_TTABLE);
    lua_rawgetfield(vm, -1, "state");
    luaL_checktype(vm, -1, LUA_TSTRING);
    const std::string_view label = lua_tostring(vm, -1);
    using enum arena::EnemyState;
    for (const auto state : {idle, chase, attack, recover, dead}) {
        if (arena::name(state) != label) continue;
        lua_pop(vm, 1);
        lua_rawgetfield(vm, -1, "attack");
        luaL_checktype(vm, -1, LUA_TBOOLEAN);
        return {state, lua_toboolean(vm, -1) != 0};
    }
    luaL_error(vm, "Unknown enemy state");
    return {};
}

arena::RoundState read_round_state(lua_State* vm)
{
    luaL_checktype(vm, -1, LUA_TSTRING);
    const std::string_view label = lua_tostring(vm, -1);
    using enum arena::RoundState;
    for (const auto state : {playing, won, lost, restarting}) {
        if (arena::name(state) == label) return state;
    }
    luaL_error(vm, "Unknown round state");
    return {};
}

}
