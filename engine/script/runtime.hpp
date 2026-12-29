#pragma once

#include "engine/contracts/arena_rules.hpp"
#include "engine/contracts/game_intent.hpp"
#include "engine/contracts/gameplay_luau.hpp"
#include "engine/contracts/melee_combat.hpp"
#include "engine/contracts/navigation.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace maha::world { class PlayWorld; }

namespace maha::script {

struct ModuleSource {
    std::string name;
    std::string source;
    std::string path;
    std::vector<std::string> imports;
};

struct Limits {
    std::size_t memory_bytes{16 * 1024 * 1024};
    std::uint32_t interrupts_per_call{10000};
    std::size_t commands_per_call{256};
    std::size_t timers{1024};
};

struct MotorGrant {
    std::string module;
    kernel::Uuid entity;
    kernel::OwnerToken owner;
};

struct NavigationContext {
    const contracts::navigation::Provider* provider{};
    std::span<const MotorGrant> motor_grants;
};

struct NavigationTrace {
    std::uint64_t tick;
    std::string module;
    kernel::Vec3 start;
    kernel::Vec3 goal;
    contracts::navigation::Status status;
    contracts::navigation::Reason reason;
    std::uint64_t grid_revision;
    std::size_t expanded_nodes;
    std::size_t points;
    bool truncated;
};

class Runtime {
public:
    static kernel::Result<std::unique_ptr<Runtime>> create(
        world::PlayWorld& world, std::span<const ModuleSource> modules,
        std::span<const std::string> selected_modules, Limits limits = {}, NavigationContext navigation = {});

    ~Runtime();
    kernel::Result<void> start();
    kernel::Result<void> fixed_update();
    kernel::Result<void> post_physics();
    kernel::Result<void> stop();
    [[nodiscard]] std::vector<contracts::MoveIntent> movement_intents() const;
    [[nodiscard]] std::span<const NavigationTrace> navigation_trace() const;
    [[nodiscard]] std::uint64_t tick() const;
    [[nodiscard]] std::size_t pending_timers() const;
    static kernel::Result<std::unique_ptr<Runtime>> create_gameplay(world::PlayWorld& world, std::string_view source);
    kernel::Result<gameplay::Decision> gameplay_update(const gameplay::Frame& frame);
    kernel::Result<combat::CombatDecision> combat_update(std::string_view module, const combat::CombatFrame& frame);
    kernel::Result<arena::EnemyDecision> enemy_update(const arena::Frame& frame);
    kernel::Result<arena::Subscription> round_subscription() const;
    kernel::Result<arena::RoundState> round_update(arena::Subscription subscription, const arena::Frame& frame);
    kernel::Result<arena::ScriptCheckpoint> arena_checkpoint();
    kernel::Result<void> restore_arena(const arena::ScriptCheckpoint& checkpoint);

private:
    struct Impl;
    explicit Runtime(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}
