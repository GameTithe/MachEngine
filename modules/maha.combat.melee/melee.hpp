#pragma once

#include "engine/contracts/animation_pose.hpp"
#include "engine/contracts/melee_combat.hpp"

#include <memory>
#include <span>
#include <string_view>

namespace maha::world { class PlayWorld; }
namespace maha::physics { class QueryWorld; }

namespace maha::combat {

class Melee {
public:
    static kernel::Result<std::unique_ptr<Melee>> open(world::PlayWorld& world, const physics::QueryWorld& physics,
        std::span<const Participant> participants, std::span<const std::string> selected_modules, Rules rules = {});
    ~Melee();

    kernel::Result<void> replace_rules(std::string_view source, std::uint64_t revision);
    kernel::Result<std::vector<Event>> step(std::uint64_t fixed_tick, std::span<const AttackRequest> requests = {},
        std::span<const TargetAttack> targeted = {});
    kernel::Result<void> step_inactive(std::uint64_t fixed_tick);
    std::vector<Status> snapshot() const;
    kernel::Result<CombatCheckpoint> checkpoint(std::span<FighterCheckpoint> fighters) const;
    kernel::Result<void> restore(const CombatCheckpoint& state, std::span<const FighterCheckpoint> fighters);
    std::uint64_t tick() const;
    std::uint64_t rules_revision() const;

private:
    struct Session;
    explicit Melee(std::unique_ptr<Session> session);
    std::unique_ptr<Session> session_;
};

std::string_view default_rules();
std::string_view event_name(EventKind kind);
contracts::AimIntent aim_at_ground(contracts::AimIntent aim, kernel::Vec3 feet, kernel::Vec3 point);

struct AnimationBinding {
    kernel::Uuid actor;
    animation::Animator& animator;
    std::shared_ptr<const animation::Clip> attack;
    std::shared_ptr<const animation::Clip> hit;
    std::shared_ptr<const animation::Clip> death;
};

kernel::Result<void> animate(const AnimationBinding& binding, std::span<const Event> events);

}
