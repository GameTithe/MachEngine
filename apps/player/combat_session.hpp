#pragma once

#include "engine/contracts/render_snapshot.hpp"
#include "engine/modules/catalog.hpp"
#include "modules/maha.combat.melee/melee.hpp"

#include <deque>
#include <filesystem>

namespace maha::runtime {

class CombatSession {
public:
    struct Opponent {
        kernel::Uuid entity;
        kernel::OwnerToken controller;
    };

    CombatSession(world::PlayWorld& world, const physics::QueryWorld& queries, const kernel::Uuid& player,
        kernel::OwnerToken controller, std::span<const std::string> modules, const modules::Json& config,
        const std::filesystem::path& project, std::optional<Opponent> opponent = {});

    std::vector<combat::Event> step(std::uint64_t tick, kernel::Handle actor, const std::optional<contracts::AimIntent>& aim,
        std::optional<combat::TargetAttack> targeted = {});
    void step_inactive(std::uint64_t tick);
    std::optional<contracts::ActorRenderPose> render_pose(std::uint64_t render_tick) const;
    std::vector<combat::Status> fighters() const;
    const combat::Rules& rules() const { return rules_; }
    modules::Json snapshot() const;
#ifdef MAHA_DEVELOPMENT_OVERLAY
    combat::CombatCheckpoint checkpoint(std::span<combat::FighterCheckpoint> fighters) const;
    void restore(const combat::CombatCheckpoint& checkpoint, std::span<const combat::FighterCheckpoint> fighters,
        bool combat_enabled);
#endif

private:
    combat::Rules rules_;
    std::unique_ptr<combat::Melee> melee_;
    kernel::Uuid player_;
    std::optional<animation::Animator> visual_;
    std::shared_ptr<const animation::Clip> attack_clip_;
    std::string skeleton_sha256_;
    std::size_t skin_{};
    bool attack_playing_{};
    std::deque<combat::Event> history_;
    std::uint64_t dropped_events_{};
};

}
