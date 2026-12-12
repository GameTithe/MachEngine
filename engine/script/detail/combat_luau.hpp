#pragma once

#include "engine/contracts/melee_combat.hpp"

#include <lua.h>
#include <nlohmann/json_fwd.hpp>

namespace maha::script::detail {

void add_combat_contract(nlohmann::json& metadata, std::string& declarations);
void push_combat_frame(lua_State* vm, const combat::CombatFrame& frame);
combat::CombatDecision read_combat_decision(lua_State* vm);

}
