#pragma once

#include "engine/contracts/arena_rules.hpp"
#include "engine/contracts/melee_combat.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace maha::arena {

struct SwitchCheckpoint {
    static constexpr std::uint32_t capacity = 64;
    std::uint32_t count{};
    std::array<kernel::Uuid, capacity> entities{};

    // A sorted, zero-padded set makes transfers comparable across worlds and activation orders.
    bool valid() const noexcept
    {
        if (count > capacity) return false;
        for (std::size_t i = 0; i < entities.size(); ++i) {
            if (i >= count) {
                if (entities[i] != kernel::Uuid{}) return false;
            } else if (entities[i] == kernel::Uuid{} || (i && entities[i - 1].bytes >= entities[i].bytes)) return false;
        }
        return true;
    }
    friend bool operator==(const SwitchCheckpoint&, const SwitchCheckpoint&) = default;
};

// The in-memory transfer has no VM references, World handles, or device resources.
struct Checkpoint {
    static constexpr std::uint32_t schema = 2;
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
    SwitchCheckpoint switches;
};

}
