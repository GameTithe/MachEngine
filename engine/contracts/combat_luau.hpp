#pragma once

#include <string_view>

namespace maha::combat {

inline constexpr std::string_view luau_frame = "{ tick: number, health: number, attack_pressed: boolean, "
    "attack_tick: number?, cooldown_until: number, windup_ticks: number, active_ticks: number }";
inline constexpr std::string_view luau_decision = "{ begin_attack: boolean, strike: boolean }";

}
