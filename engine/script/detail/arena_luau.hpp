#pragma once

#include "engine/contracts/arena_rules.hpp"
#include "engine/script/api_registry.hpp"

struct lua_State;

namespace maha::script::detail {

void add_arena_contract(nlohmann::json& metadata, std::string& declarations, std::span<const std::string> selected);
void push_arena_frame(lua_State* vm, const arena::Frame& frame);
arena::EnemyDecision read_enemy_decision(lua_State* vm);
arena::RoundState read_round_state(lua_State* vm);

}
