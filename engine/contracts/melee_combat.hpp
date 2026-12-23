#pragma once

#include "engine/contracts/game_intent.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace maha::combat {

inline constexpr std::string_view module_id = "maha.combat.melee";

inline constexpr std::uint32_t maximum_damage = 10000;

struct Rules {
    std::uint32_t damage{10};
    std::uint32_t windup_ticks{6};
    std::uint32_t active_ticks{4};
    std::uint32_t recovery_ticks{12};
    std::uint32_t immunity_ticks{};
    double reach_m{1.6};
};

struct Participant {
    kernel::Uuid entity;
    kernel::OwnerToken controller;
    std::uint32_t health;
};

struct AttackRequest {
    kernel::Handle attacker;
    contracts::AimIntent aim;
};

struct TargetAttack {
    kernel::Handle attacker;
    kernel::Handle target;
    contracts::IntentOwner owner;
};

enum class EventKind { attack_started, hit, death };

struct Event {
    std::uint64_t tick{};
    std::uint64_t attack_instance_id{};
    kernel::Uuid source;
    std::optional<kernel::Uuid> target;
    EventKind kind{};
    std::uint32_t damage{};
};

struct Status {
    kernel::Uuid entity;
    std::uint32_t health{};
    std::uint64_t cooldown_until{};
    std::uint64_t immune_until{};
    std::optional<std::uint64_t> attack_instance;
};

struct CombatCheckpoint {
    std::uint32_t version{1};
    std::uint64_t tick{}, last_attack{};
    Rules rules;
};

struct FighterCheckpoint {
    kernel::Uuid entity;
    std::uint32_t health{};
    std::uint64_t cooldown_until{}, immune_until{}, attack_id{}, attack_start{};
    kernel::Vec3 direction{};
    // Bit positions refer to the validated UUID-sorted roster, never to World handles.
    std::array<std::uint64_t, 4> hit{};
};

struct CombatFrame {
    std::uint64_t tick{};
    std::uint32_t health{};
    bool attack_pressed{};
    std::optional<std::uint64_t> attack_tick;
    std::uint64_t cooldown_until{};
    std::uint32_t windup_ticks{};
    std::uint32_t active_ticks{};
};

struct CombatDecision {
    bool begin_attack{};
    bool strike{};
};

}
