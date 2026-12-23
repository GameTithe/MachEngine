#pragma once

#include "engine/kernel/kernel.hpp"
#include <cstdint>
#include <string_view>

namespace maha::arena {

inline constexpr std::string_view enemy_module = "maha.ai.basic";
inline constexpr std::string_view rules_module = "game.rules.arena";
inline constexpr std::string_view enemy_script = "arena_enemy";
inline constexpr std::string_view rules_script = "arena_rules";

enum class EnemyState { idle, chase, attack, recover, dead };
enum class RoundState { playing, won, lost, restarting };

struct ScriptCheckpoint {
    std::uint32_t version{1};
    std::uint64_t tick{}, heartbeat_remaining{}, active_until{};
    RoundState round{};
    friend bool operator==(const ScriptCheckpoint&, const ScriptCheckpoint&) = default;
};

struct Frame {
    std::uint64_t tick{};
    std::uint32_t player_health{};
    std::uint32_t enemy_health{};
    std::uint64_t enemy_cooldown{};
    bool restart_requested{};
    kernel::Vec3 player_position;
    kernel::Vec3 enemy_position;
};

struct EnemyDecision {
    EnemyState state{};
    bool attack{};
};

struct Subscription {
    std::uint64_t world_epoch{};
};

inline std::string_view name(EnemyState state)
{
    using enum EnemyState;
    switch (state) {
    case idle: return "Idle";
    case chase: return "Chase";
    case attack: return "Attack";
    case recover: return "Recover";
    case dead: return "Dead";
    }
    return {};
}

inline std::string_view name(RoundState state)
{
    using enum RoundState;
    switch (state) {
    case playing: return "Playing";
    case won: return "Won";
    case lost: return "Lost";
    case restarting: return "Restarting";
    }
    return {};
}

}
