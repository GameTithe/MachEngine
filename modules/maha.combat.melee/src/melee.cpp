#include "modules/maha.combat.melee/melee.hpp"

#include "engine/script/runtime.hpp"
#include "modules/maha.physics.jolt/adapter.hpp"
#include "maha/melee_rules_source.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace maha::combat {
namespace {

constexpr std::string_view rules_module = "melee_rules";
const std::array<std::string, 2> rule_modules{"maha.script.luau", std::string(module_id)};
constexpr std::uint64_t exact_tick_limit = (std::uint64_t{1} << 53) - 1;
constexpr std::size_t max_combatants = 256;

using kernel::Diagnostic;
using kernel::Handle;
using kernel::Result;
using kernel::Vec3;

Diagnostic fail(std::string_view code, std::string_view message, std::string path = {})
{
    return {std::string(code), std::string(message), std::move(path)};
}

struct Attack {
    std::uint64_t id;
    std::uint64_t start;
    Vec3 direction;
    std::vector<bool> hit;
};

struct Fighter {
    Participant authored;
    Handle handle;
    std::uint32_t health;
    std::uint64_t cooldown{};
    std::uint64_t immunity{};
    std::optional<Attack> attack;
};

struct PendingHit {
    std::size_t target;
    std::uint64_t attack;
    kernel::Uuid source;
    std::uint32_t damage;
};

std::uint64_t duration(const Rules& rules)
{
    return std::uint64_t(rules.windup_ticks) + rules.active_ticks + rules.recovery_ticks;
}

bool valid(const Rules& rules)
{
    return rules.damage > 0 && rules.damage <= maximum_damage && rules.active_ticks > 0
        && duration(rules) <= 36000 && rules.immunity_ticks <= 36000
        && std::isfinite(rules.reach_m) && rules.reach_m > 0 && rules.reach_m <= 10;
}

Result<void> validate(CombatDecision decision, const CombatFrame& frame)
{
    const bool ready = frame.health > 0 && frame.attack_pressed && !frame.attack_tick && frame.tick >= frame.cooldown_until;
    const bool active = frame.health > 0 && frame.attack_tick && frame.tick - *frame.attack_tick >= frame.windup_ticks
        && frame.tick - *frame.attack_tick < std::uint64_t(frame.windup_ticks) + frame.active_ticks;
    if ((decision.begin_attack && !ready) || (decision.strike && !active)) {
        return std::unexpected(fail("E_COMBAT_RULES", "Combat rule returned an action outside the permitted tick window"));
    }
    return {};
}

Result<Vec3> direction(const contracts::AimIntent& aim)
{
    if (!aim.ray || !aim.view_sample_id) return std::unexpected(fail("E_COMBAT_AIM", "Attack requires a current aim sample"));
    const auto source = aim.ray->origin_m;
    const auto heading = aim.ray->unit_direction;
    const auto unit = std::hypot(heading.x, heading.y, heading.z);
    const auto horizontal = std::hypot(heading.x, heading.y);
    if (!std::isfinite(source.x) || !std::isfinite(source.y) || !std::isfinite(source.z)
        || !std::isfinite(unit) || std::abs(unit - 1) > 1e-3 || horizontal < 1e-6) {
        return std::unexpected(fail("E_COMBAT_AIM", "Attack aim needs a finite normalized direction with a horizontal heading"));
    }
    return Vec3{heading.x / horizontal, heading.y / horizontal, 0};
}

}

struct Melee::Session {
    Session(world::PlayWorld& world, const physics::QueryWorld& physics, Rules rules)
        : world(world), physics(physics), rules(rules) {}

    world::PlayWorld& world;
    const physics::QueryWorld& physics;
    Rules rules;
    std::vector<Fighter> fighters;
    std::unique_ptr<script::Runtime> program;
    std::uint64_t tick{};
    std::uint64_t next_attack{};
    std::uint64_t rules_revision{};

    Result<void> check_tick(std::uint64_t fixed_tick) const
    {
        if (!program || fixed_tick != tick + 1 ||
            fixed_tick > exact_tick_limit - std::max(duration(rules), std::uint64_t(rules.immunity_ticks))) {
            return std::unexpected(fail("E_COMBAT_TICK", "Combat requires the next fixed tick and accepted rules"));
        }
        return {};
    }
};

Melee::Melee(std::unique_ptr<Session> session) : session_(std::move(session)) {}
Melee::~Melee() = default;

Result<std::unique_ptr<Melee>> Melee::open(world::PlayWorld& world, const physics::QueryWorld& physics,
    std::span<const Participant> participants, std::span<const std::string> selected_modules, Rules rules)
{
    if (!valid(rules) || participants.empty() || participants.size() > max_combatants) {
        return std::unexpected(fail("E_COMBAT_CONFIG", "Invalid melee rules or participant count"));
    }
    for (const auto& module : rule_modules) {
        if (std::ranges::find(selected_modules, module) == selected_modules.end()) {
            return std::unexpected(fail("E_COMBAT_MODULE", "Melee requires both the Luau and combat providers", module));
        }
    }
    auto session = std::make_unique<Session>(world, physics, rules);
    for (const auto& participant : participants) {
        auto handle = world.resolve(participant.entity);
        if (!handle || !participant.health || participant.health > 10000) {
            return std::unexpected(fail("E_COMBAT_ACTOR", "Combat participant must exist and have positive bounded health", participant.entity.str()));
        }
        session->fighters.push_back({participant, *handle, participant.health});
    }
    const auto compare = [](const Fighter& a, const Fighter& b) { return a.authored.entity.bytes < b.authored.entity.bytes; };
    std::ranges::sort(session->fighters, compare);
    if (std::ranges::adjacent_find(session->fighters, [](const auto& a, const auto& b) {
        return a.authored.entity == b.authored.entity;
    }) != session->fighters.end()) {
        return std::unexpected(fail("E_COMBAT_ACTOR", "Combat participant UUID is duplicated"));
    }
    return std::unique_ptr<Melee>(new Melee(std::move(session)));
}

Result<void> Melee::replace_rules(std::string_view source, std::uint64_t revision)
{
    auto& session = *session_;
    if (!revision || (session.program && revision <= session.rules_revision)) {
        return std::unexpected(fail("E_COMBAT_REVISION", "Combat script candidate revision is stale"));
    }
    const script::ModuleSource module{std::string(rules_module), std::string(source), "melee.luau", {}};
    const auto& rules = session.rules;
    const auto active_tick = std::uint64_t(rules.windup_ticks) + 1;
    const auto make = [&] { return script::Runtime::create(session.world, std::span(&module, 1), rule_modules); };
    auto probe = make();
    if (!probe) return std::unexpected(std::move(probe.error()));
    const std::array<CombatFrame, 4> probes{{
        {1, 100, true, {}, 0, rules.windup_ticks, rules.active_ticks},
        {active_tick, 100, false, 1, duration(rules) + 1, rules.windup_ticks, rules.active_ticks},
        {active_tick + rules.active_ticks, 100, false, 1, duration(rules) + 1, rules.windup_ticks, rules.active_ticks},
        {1, 0, true, {}, 0, rules.windup_ticks, rules.active_ticks},
    }};
    for (const auto& frame : probes) {
        auto decision = (*probe)->combat_update(rules_module, frame);
        if (!decision) return std::unexpected(std::move(decision.error()));
        if (auto checked = validate(*decision, frame); !checked) return checked;
    }
    // Candidate probes use a separate VM so their private Lua state never enters play.
    auto candidate = make();
    if (!candidate) return std::unexpected(std::move(candidate.error()));
    session.program = std::move(*candidate);
    session.rules_revision = revision;
    return {};
}

Result<void> Melee::step_inactive(std::uint64_t fixed_tick)
{
    auto& session = *session_;
    if (auto checked = session.check_tick(fixed_tick); !checked) return checked;
    // Keep the restored checkpoint intact until the first resumed tick, then cancel pending strikes.
    for (auto& fighter : session.fighters) {
        if (!fighter.attack) continue;
        fighter.attack.reset();
        fighter.cooldown = 0;
    }
    session.tick = fixed_tick;
    return {};
}

Result<std::vector<Event>> Melee::step(std::uint64_t fixed_tick, std::span<const AttackRequest> requests,
    std::span<const TargetAttack> targeted)
{
    auto& session = *session_;
    const auto& rules = session.rules;
    const auto lock_ticks = duration(rules);
    if (auto checked = session.check_tick(fixed_tick); !checked) return std::unexpected(std::move(checked.error()));
    auto staged = session.fighters;
    std::vector<std::optional<Vec3>> presses(staged.size());
    std::vector<bool> received(staged.size());
    const auto accept = [&](Handle attacker, const contracts::IntentOwner& owner) -> Result<std::size_t> {
        const auto found = std::ranges::find(staged, attacker, &Fighter::handle);
        if (found == staged.end() || !session.world.world_transform(attacker)) {
            return std::unexpected(fail("E_COMBAT_STALE", "Attack refers to a stale or unknown world handle"));
        }
        const auto index = static_cast<std::size_t>(found - staged.begin());
        if (received[index] || owner.tick != fixed_tick || owner.player != found->authored.entity
            || !found->authored.controller || owner.provider != found->authored.controller) {
            return std::unexpected(fail("E_COMBAT_AUTHORITY", "Attack aim does not belong to the controlled actor and current tick"));
        }
        received[index] = true;
        return index;
    };
    for (const auto& request : requests) {
        const auto index = accept(request.attacker, request.aim.owner);
        if (!index) return std::unexpected(index.error());
        if (request.aim.attack_requested) {
            auto heading = direction(request.aim);
            if (!heading) return std::unexpected(std::move(heading.error()));
            presses[*index] = *heading;
        }
    }
    for (const auto& request : targeted) {
        const auto index = accept(request.attacker, request.owner);
        if (!index) return std::unexpected(index.error());
        const auto target = std::ranges::find(staged, request.target, &Fighter::handle);
        const auto target_transform = session.world.world_transform(request.target);
        if (target == staged.end() || !target_transform) {
            return std::unexpected(fail("E_COMBAT_STALE", "Targeted attack refers to a stale or unknown target"));
        }
        const auto source_transform = session.world.world_transform(request.attacker);
        if (!source_transform) return std::unexpected(source_transform.error());
        const auto delta_x = target_transform->rows[3][0] - source_transform->rows[3][0];
        const auto delta_y = target_transform->rows[3][1] - source_transform->rows[3][1];
        const auto distance = std::hypot(delta_x, delta_y);
        if (!std::isfinite(distance)) return std::unexpected(fail("E_COMBAT_AIM", "Targeted attack requires a finite heading"));
        if (distance >= 1e-6 && target->health) {
            presses[*index] = Vec3{delta_x / distance, delta_y / distance, 0};
        }
    }

    auto next_attack = session.next_attack;
    std::vector<Event> events;
    std::vector<PendingHit> hits;
    for (std::size_t index = 0; index < staged.size(); ++index) {
        auto& fighter = staged[index];
        if (!fighter.health) continue;
        if (fighter.attack && fixed_tick >= fighter.cooldown) fighter.attack.reset();
        const auto transform = session.world.world_transform(fighter.handle);
        if (!transform) return std::unexpected(fail("E_COMBAT_STALE", "A living participant left its World", fighter.authored.entity.str()));
        const CombatFrame frame{fixed_tick, fighter.health, presses[index].has_value(),
            fighter.attack ? std::optional(fighter.attack->start) : std::nullopt, fighter.cooldown,
            rules.windup_ticks, rules.active_ticks};
        auto decision = session.program->combat_update(rules_module, frame);
        if (!decision) return std::unexpected(std::move(decision.error()));
        if (auto checked = validate(*decision, frame); !checked) return std::unexpected(std::move(checked.error()));
        bool strike = decision->strike;

        if (decision->begin_attack) {
            if (next_attack == std::numeric_limits<std::uint64_t>::max()) {
                return std::unexpected(fail("E_COMBAT_LIMIT", "Attack instance IDs are exhausted"));
            }
            fighter.cooldown = fixed_tick + lock_ticks;
            fighter.attack.emplace(Attack{++next_attack, fixed_tick, *presses[index], std::vector<bool>(staged.size())});
            events.push_back({fixed_tick, next_attack, fighter.authored.entity, {}, EventKind::attack_started, 0});
            if (rules.windup_ticks == 0) {
                const CombatFrame immediate{fixed_tick, fighter.health, false, fixed_tick, fighter.cooldown, 0, rules.active_ticks};
                const auto phase = session.program->combat_update(rules_module, immediate);
                if (!phase) return std::unexpected(phase.error());
                if (auto checked = validate(*phase, immediate); !checked) return std::unexpected(std::move(checked.error()));
                strike = phase->strike;
            }
        }
        if (!strike) continue;
        auto& attack = *fighter.attack;
        const double radius = rules.reach_m * 0.5;
        const auto& feet = transform->rows[3];
        const Vec3 center{feet[0] + radius * attack.direction.x, feet[1] + radius * attack.direction.y, feet[2] + 0.9};
        using namespace contracts::physics;
        auto overlaps = session.physics.overlap_sphere(center, radius, {attack_layers, fighter.handle}, max_overlap_results);
        if (!overlaps) return std::unexpected(std::move(overlaps.error()));
        if (overlaps->truncated) return std::unexpected(fail("E_COMBAT_TRUNCATED", "Attack overlap exceeded the result limit"));

        for (const auto hit : overlaps->entities) {
            const auto target = std::ranges::find(staged, hit, &Fighter::handle);
            if (target == staged.end() || target == staged.begin() + index || !target->health || fixed_tick < target->immunity) continue;
            const auto target_index = static_cast<std::size_t>(target - staged.begin());
            if (attack.hit[target_index]) continue;
            attack.hit[target_index] = true;
            hits.push_back({target_index, attack.id, fighter.authored.entity, std::min(rules.damage, target->health)});
        }
    }

    // Settle after collection so damage and immunity cannot suppress another strike from this tick.
    std::vector<Event> deaths;
    for (const auto& hit : hits) {
        auto& target = staged[hit.target];
        const auto damage = std::min(hit.damage, target.health);
        target.health -= damage;
        target.immunity = fixed_tick + rules.immunity_ticks;
        events.push_back({fixed_tick, hit.attack, hit.source, target.authored.entity, EventKind::hit, damage});
        if (damage && !target.health) {
            deaths.push_back({fixed_tick, hit.attack, hit.source, target.authored.entity, EventKind::death, 0});
        }
    }
    for (auto& fighter : staged) {
        if (!fighter.health) fighter.attack.reset();
    }
    events.insert(events.end(), deaths.begin(), deaths.end());
    session.fighters = std::move(staged);
    session.next_attack = next_attack;
    session.tick = fixed_tick;
    return events;
}

std::vector<Status> Melee::snapshot() const
{
    std::vector<Status> output;
    output.reserve(session_->fighters.size());
    for (const auto& fighter : session_->fighters) {
        output.push_back({fighter.authored.entity, fighter.health, fighter.cooldown, fighter.immunity,
            fighter.attack ? std::optional(fighter.attack->id) : std::nullopt});
    }
    return output;
}

Result<CombatCheckpoint> Melee::checkpoint(std::span<FighterCheckpoint> fighters) const
{
    static_assert(max_combatants == std::tuple_size_v<decltype(FighterCheckpoint::hit)> * 64);
    if (fighters.size() != session_->fighters.size()) {
        return std::unexpected(fail("E_COMBAT_STATE", "Checkpoint requires the complete roster"));
    }
    for (std::size_t i = 0; i < fighters.size(); ++i) {
        const auto& actor = session_->fighters[i];
        auto& value = fighters[i];
        value = {actor.authored.entity, actor.health, actor.cooldown, actor.immunity};
        if (!actor.attack) continue;
        value.attack_id = actor.attack->id;
        value.attack_start = actor.attack->start;
        value.direction = actor.attack->direction;
        for (std::size_t target = 0; target < fighters.size(); ++target) {
            if (actor.attack->hit[target]) value.hit[target / 64] |= std::uint64_t{1} << (target % 64);
        }
    }
    return CombatCheckpoint{1, session_->tick, session_->next_attack, session_->rules};
}

Result<void> Melee::restore(const CombatCheckpoint& state, std::span<const FighterCheckpoint> fighters)
{
    const auto& rules = session_->rules;
    if (!session_->program || session_->tick || state.version != 1 || !state.tick ||
        state.tick > exact_tick_limit - 36000 || state.last_attack > state.tick * fighters.size() ||
        fighters.size() != session_->fighters.size() || state.rules.active_ticks != rules.active_ticks ||
        state.rules.windup_ticks != rules.windup_ticks || state.rules.recovery_ticks != rules.recovery_ticks ||
        state.rules.immunity_ticks != rules.immunity_ticks || state.rules.reach_m != rules.reach_m) {
        return std::unexpected(fail("E_COMBAT_STATE", "Incompatible combat checkpoint, roster or timing"));
    }
    auto staged = session_->fighters;
    for (std::size_t i = 0; i < fighters.size(); ++i) {
        const auto& saved = fighters[i];
        auto& actor = staged[i];
        if (saved.entity != actor.authored.entity || saved.health > actor.authored.health ||
            saved.cooldown_until > state.tick + duration(rules) ||
            saved.immune_until > state.tick + rules.immunity_ticks) {
            return std::unexpected(fail("E_COMBAT_STATE", "Incompatible fighter", saved.entity.str()));
        }
        actor.health = saved.health;
        actor.cooldown = saved.cooldown_until;
        actor.immunity = saved.immune_until;
        if (!saved.attack_id) continue;
        const auto& direction = saved.direction;
        if (!actor.health || saved.attack_id > state.last_attack || !saved.attack_start ||
            saved.attack_start > state.tick || saved.cooldown_until <= state.tick ||
            saved.attack_start + duration(rules) != saved.cooldown_until ||
            direction.z != 0 || !std::isfinite(direction.x) || !std::isfinite(direction.y) ||
            std::abs(std::hypot(direction.x, direction.y) - 1) > 1e-6 ||
            std::ranges::count(fighters, saved.attack_id, &FighterCheckpoint::attack_id) != 1) {
            return std::unexpected(fail("E_COMBAT_STATE", "Invalid active attack", saved.entity.str()));
        }
        actor.attack.emplace(Attack{saved.attack_id, saved.attack_start, direction, std::vector<bool>(staged.size())});
        for (std::size_t target = 0; target < max_combatants; ++target) {
            if (!(saved.hit[target / 64] & (std::uint64_t{1} << (target % 64)))) continue;
            if (target >= staged.size() || target == i) {
                return std::unexpected(fail("E_COMBAT_STATE", "Invalid attack contacts", saved.entity.str()));
            }
            actor.attack->hit[target] = true;
        }
    }
    session_->fighters = std::move(staged);
    session_->tick = state.tick;
    session_->next_attack = state.last_attack;
    return {};
}

std::uint64_t Melee::tick() const { return session_->tick; }
std::uint64_t Melee::rules_revision() const { return session_->rules_revision; }

std::string_view default_rules() { return detail::rules_source; }

contracts::AimIntent aim_at_ground(contracts::AimIntent aim, Vec3 feet, Vec3 point)
{
    const auto x = point.x - feet.x;
    const auto y = point.y - feet.y;
    const auto length = std::hypot(x, y);
    if (!aim.attack_requested || !aim.ray || !aim.view_sample_id || !std::isfinite(length) || length < 1e-6) {
        aim.attack_requested = false;
        return aim;
    }
    aim.ray = contracts::AimRay{feet, {x / length, y / length, 0}};
    return aim;
}

std::string_view event_name(EventKind kind)
{
    switch (kind) {
    case EventKind::attack_started: return "attack_started";
    case EventKind::hit: return "hit";
    case EventKind::death: return "death";
    }
    return {};
}

Result<void> animate(const AnimationBinding& binding, std::span<const Event> events)
{
    for (const auto& event : events) {
        std::shared_ptr<const animation::Clip> clip;
        if (event.kind == EventKind::attack_started && event.source == binding.actor) clip = binding.attack;
        if (event.kind == EventKind::hit && event.target == binding.actor) clip = binding.hit;
        if (event.kind == EventKind::death && event.target == binding.actor) clip = binding.death;
        if (clip) {
            auto accepted = binding.animator.on_event(event.tick, std::move(clip), animation::Playback::once);
            if (!accepted) return accepted;
        }
    }
    return {};
}

}
