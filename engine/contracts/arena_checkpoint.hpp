#pragma once

#include "engine/contracts/arena_rules.hpp"
#include "engine/contracts/melee_combat.hpp"

#include <array>
#include <cstdint>

namespace maha::arena {

// The in-memory transfer has no VM references, World handles, or device resources.
struct Checkpoint {
    static constexpr std::uint32_t schema = 1;
    std::uint32_t version{};
    std::uint64_t tick{}, dash_ticks{};
    std::array<char, 65> scene_hash{};
    kernel::Uuid player, enemy;
    kernel::Vec3 player_position{}, enemy_position{}, dash_velocity{};
    unsigned dash_remaining{};
    double yaw{}, pitch{}, zoom{};
    ScriptCheckpoint script;
    EnemyState enemy_state{};
    combat::CombatCheckpoint combat;
    std::array<combat::FighterCheckpoint, 2> fighters{};
};

}
