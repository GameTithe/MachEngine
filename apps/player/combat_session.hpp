#pragma once

#include "engine/modules/catalog.hpp"
#include "modules/maha.combat.melee/melee.hpp"

#include <deque>

namespace maha::runtime {

class CombatSession {
public:
    CombatSession(world::PlayWorld& world, const physics::QueryWorld& queries, const kernel::Uuid& player,
        kernel::OwnerToken controller, std::span<const std::string> modules, const modules::Json& config);

    void step(std::uint64_t tick, kernel::Handle actor, const std::optional<contracts::AimIntent>& aim);
    modules::Json snapshot() const;

private:
    std::unique_ptr<combat::Melee> melee_;
    kernel::Uuid player_;
    std::optional<animation::Animator> visual_;
    std::shared_ptr<const animation::Clip> attack_clip_;
    std::deque<combat::Event> history_;
    std::uint64_t dropped_events_{};
};

}
