#include "apps/player/combat_session.hpp"

#include "engine/assets/ready.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace maha::runtime {
namespace {

using modules::Json;
using modules::ValidationError;
constexpr std::string_view config_path = "/settings/combat";

template<class Value>
Value require(kernel::Result<Value> result)
{
    if (!result) throw ValidationError(result.error().code, result.error().path, result.error().message);
    if constexpr (!std::is_void_v<Value>) return std::move(*result);
}

[[noreturn]] void invalid(std::string_view message)
{
    throw ValidationError("E_COMBAT_CONFIG", std::string(config_path), std::string(message));
}

void fields(const Json& object, std::initializer_list<std::string_view> allowed)
{
    if (!object.is_object()) invalid("Expected an object for melee settings");
    for (const auto& [key, value] : object.items()) {
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end()) invalid("Unknown melee setting: " + key);
    }
}

std::uint32_t count(const Json& value)
{
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > std::numeric_limits<std::uint32_t>::max()) {
        invalid("Expected an unsigned 32-bit melee setting");
    }
    return value.get<std::uint32_t>();
}

combat::Rules rules_from(const Json& object)
{
    fields(object, {"damage", "windup_ticks", "active_ticks", "recovery_ticks", "immunity_ticks", "reach_m"});
    combat::Rules rules;
    if (object.contains("damage")) rules.damage = count(object.at("damage"));
    if (object.contains("windup_ticks")) rules.windup_ticks = count(object.at("windup_ticks"));
    if (object.contains("active_ticks")) rules.active_ticks = count(object.at("active_ticks"));
    if (object.contains("recovery_ticks")) rules.recovery_ticks = count(object.at("recovery_ticks"));
    if (object.contains("immunity_ticks")) rules.immunity_ticks = count(object.at("immunity_ticks"));
    if (object.contains("reach_m")) {
        if (!object.at("reach_m").is_number()) invalid("Expected numeric attack reach");
        rules.reach_m = object.at("reach_m").get<double>();
    }
    return rules;
}

std::vector<combat::Participant> participants(const Json& data, const kernel::Uuid& player, kernel::OwnerToken owner,
    std::optional<CombatSession::Opponent> opponent)
{
    if (!data.is_array() || data.empty() || data.size() > 256) invalid("Expected a bounded actor list");
    std::vector<combat::Participant> result;
    for (const auto& entry : data) {
        fields(entry, {"id", "health"});
        if (!entry.contains("id") || !entry.at("id").is_string() || !entry.contains("health")) {
            invalid("Melee actors require a UUID and health");
        }
        const auto id = require(kernel::Uuid::parse(entry.at("id").get<std::string>()));
        const auto controller = id == player ? owner
            : opponent && id == opponent->entity ? opponent->controller : kernel::OwnerToken{};
        result.push_back({id, controller, count(entry.at("health"))});
    }
    if (std::ranges::find(result, player, &combat::Participant::entity) == result.end()) {
        invalid("The controlled character must be listed as a melee actor");
    }
    if (opponent && std::ranges::find(result, opponent->entity, &combat::Participant::entity) == result.end()) {
        invalid("The controlled opponent must be listed as a melee actor");
    }
    return result;
}

}

CombatSession::CombatSession(world::PlayWorld& world, const physics::QueryWorld& queries, const kernel::Uuid& player,
    kernel::OwnerToken controller, std::span<const std::string> modules, const modules::Json& config,
    const std::filesystem::path& project, std::optional<Opponent> opponent)
    : player_(player)
{
    fields(config, {"actors", "rules", "script", "gameplay", "animation", "effects"});
    if (!config.contains("actors")) invalid("Melee settings require actors");
    const auto roster = participants(config.at("actors"), player, controller, opponent);
    rules_ = config.contains("rules") ? rules_from(config.at("rules")) : combat::Rules{};
    auto script = combat::default_rules();
    if (config.contains("script")) {
        if (!config.at("script").is_string()) invalid("Expected Luau source as a string");
        script = config.at("script").get_ref<const std::string&>();
    }
    if (config.contains("animation")) {
        const auto& settings = config.at("animation");
        fields(settings, {"asset_id", "skin", "attack_clip", "motion_set"});
        if (!settings.contains("asset_id") || !settings.at("asset_id").is_string()) invalid("Melee animation requires a cooked asset ID");
        const auto id = require(kernel::Uuid::parse(settings.at("asset_id").get<std::string>()));
        const auto ready = assets::read_ready_asset(project, id);
        if (!ready) invalid("Melee animation asset is not ready");
        if (settings.contains("skin")) skin_ = count(settings.at("skin"));
        const auto attack = settings.contains("attack_clip") ? count(settings.at("attack_clip")) : 0;
        auto rig = require(animation::Rig::from_cooked(ready->metadata, skin_));
        skeleton_sha256_ = rig.skeleton_sha256();
        visual_.emplace(std::move(rig));
        if (settings.contains("motion_set")) {
            motions_ = assets::player_motion(ready->metadata, settings, *visual_);
            require(visual_->on_event(0, motions_->clips[1], animation::Playback::loop));
        } else {
            attack_clip_ = std::make_shared<animation::Clip>(require(animation::Clip::from_cooked(ready->metadata, attack)));
            auto probe = *visual_;
            require(probe.on_event(0, attack_clip_, animation::Playback::once));
            require(probe.sample(0));
        }
    }
    melee_ = require(combat::Melee::open(world, queries, roster, modules, rules_));
    require(melee_->replace_rules(script, 1));
}

std::vector<combat::Event> CombatSession::step(std::uint64_t tick, kernel::Handle actor, const std::optional<contracts::AimIntent>& aim,
    std::optional<combat::TargetAttack> targeted)
{
    std::optional<combat::AttackRequest> request;
    if (aim && aim->attack_requested) request.emplace(combat::AttackRequest{actor, *aim});
    const auto attacks = request ? std::span(&*request, 1) : std::span<combat::AttackRequest>{};
    const auto targets = targeted ? std::span(&*targeted, 1) : std::span<combat::TargetAttack>{};
    auto events = require(melee_->step(tick, attacks, targets));
    if (motions_) {
        const auto attack = std::ranges::any_of(events, [&](const auto& event) {
            return event.kind == combat::EventKind::attack_started && event.source == player_;
        });
        if (attack && aim && aim->ray) {
            const auto direction = aim->ray->unit_direction;
            attack_yaw_ = std::atan2(direction.y, direction.x);
        }
        update_motion(tick, attack);
    } else if (visual_) require(combat::animate({player_, *visual_, attack_clip_, {}, {}}, events));
    constexpr auto history_limit = 4096;
    for (auto& event : events) {
        if (event.kind == combat::EventKind::attack_started && event.source == player_) attack_playing_ = true;
        if (history_.size() == history_limit) {
            history_.pop_front();
            ++dropped_events_;
        }
        history_.push_back(event);
    }
    return events;
}

void CombatSession::locomotion(const contracts::movement::CharacterState& state)
{
    const auto& v = state.velocity_mps;
    const auto speed = std::hypot(v.x, v.y);
    // A little hysteresis keeps a blocked motor from alternating clips every tick.
    if (state.ground_state == contracts::movement::GroundState::in_air &&
        (current_clip_ == 4 || std::abs(v.z) > .2)) desired_clip_ = 4;
    else if (speed > (desired_clip_ == 3 ? 2.65 : 3.0)) desired_clip_ = 3;
    else if (speed > (desired_clip_ == 2 ? .06 : .14)) desired_clip_ = 2;
    else desired_clip_ = 1;
}

void CombatSession::update_motion(std::uint64_t tick, bool attack)
{
    pose_tick_ = tick;
    std::optional<animation::ClipTiming> timing;
    if (attack) {
        // Both direct and retargeted strikes in motion_lib mark first contact at frame 8.
        timing = {8, rules_.windup_ticks, rules_.windup_ticks + rules_.active_ticks + rules_.recovery_ticks};
        attack_end_ = tick + timing->duration_ticks;
    } else if (tick < attack_end_ || current_clip_ == desired_clip_) return;
    current_clip_ = attack ? 0 : desired_clip_;
    require(visual_->on_event(tick, motions_->clips[current_clip_],
        attack || current_clip_ == 4 ? animation::Playback::once : animation::Playback::loop,
        animation::Motion::in_place, attack ? 3 : 6, timing));
}

void CombatSession::finish_motion(std::uint64_t tick)
{
    if (!motions_) return;
    // After a win, only the presentation clock can advance. Combat remains checkpointable.
    desired_clip_ = 1;
    if (current_clip_ == 0 && tick >= attack_end_) update_motion(attack_end_, false);
    update_motion(tick, false);
}

double CombatSession::facing(double aim_yaw) const
{
    if (!motions_ || current_clip_ != 0 || pose_tick_ >= attack_end_) return aim_yaw;
    const auto remaining = attack_end_ - pose_tick_;
    if (remaining >= rules_.recovery_ticks) return attack_yaw_;
    const auto t = 1. - double(remaining) / rules_.recovery_ticks;
    const auto angle = std::remainder(aim_yaw - attack_yaw_, 2. * std::numbers::pi);
    return attack_yaw_ + angle * t * t * (3. - 2. * t);
}

void CombatSession::step_inactive(std::uint64_t tick)
{
    require(melee_->step_inactive(tick));
    if (motions_) update_motion(tick, false);
    attack_playing_ = false;
}

std::optional<contracts::ActorRenderPose> CombatSession::render_pose(std::uint64_t render_tick) const
{
    if (!visual_ || (!attack_playing_ && !motions_)) return std::nullopt;
    auto pose = require(visual_->sample(motions_ ? pose_tick_ : melee_->tick()));
    return contracts::ActorRenderPose{player_, skin_, skeleton_sha256_, std::make_shared<const contracts::RenderPose>(
        contracts::RenderPose{render_tick, std::move(pose.joint_palette)}),
        motions_ ? std::optional{motions_->hand} : std::nullopt};
}

std::vector<combat::Status> CombatSession::fighters() const { return melee_->snapshot(); }

#ifdef MAHA_DEVELOPMENT_OVERLAY
combat::CombatCheckpoint CombatSession::checkpoint(std::span<combat::FighterCheckpoint> fighters) const
{
    return require(melee_->checkpoint(fighters));
}

void CombatSession::restore(const combat::CombatCheckpoint& checkpoint, std::span<const combat::FighterCheckpoint> fighters,
    bool combat_enabled)
{
    require(melee_->restore(checkpoint, fighters));
    pose_tick_ = melee_->tick();
    const auto player = std::ranges::find(fighters, player_, &combat::FighterCheckpoint::entity);
    if (combat_enabled && visual_ && player != fighters.end() && player->attack_id) {
        const combat::Event active{player->attack_start, player->attack_id, player_, {}, combat::EventKind::attack_started};
        if (motions_) {
            attack_yaw_ = std::atan2(player->direction.y, player->direction.x);
            update_motion(player->attack_start, true);
            update_motion(melee_->tick(), false);
        } else require(combat::animate({player_, *visual_, attack_clip_, {}, {}}, std::span(&active, 1)));
        attack_playing_ = true;
    }
}
#endif

Json CombatSession::snapshot() const
{
    Json events = Json::array();
    for (const auto& event : history_) {
        events.push_back({{"tick", event.tick}, {"attack_instance_id", event.attack_instance_id},
            {"source", event.source.str()}, {"target", event.target ? Json(event.target->str()) : Json(nullptr)},
            {"kind", combat::event_name(event.kind)}, {"damage", event.damage}});
    }
    Json actors = Json::array();
    for (const auto& actor : melee_->snapshot()) {
        actors.push_back({{"id", actor.entity.str()}, {"health", actor.health}, {"cooldown_until", actor.cooldown_until},
            {"immune_until", actor.immune_until}, {"attack_instance_id", actor.attack_instance ? Json(*actor.attack_instance) : Json(nullptr)}});
    }
    Json result{{"damage", rules_.damage}, {"tick", melee_->tick()}, {"rules_revision", melee_->rules_revision()}, {"actors", std::move(actors)},
        {"events", std::move(events)}, {"dropped_events", dropped_events_}};
    if (visual_) {
        const auto pose = require(visual_->sample(motions_ ? pose_tick_ : melee_->tick()));
        Json palette = Json::array();
        for (const auto& joint : pose.joint_palette) palette.push_back(joint.rows);
        result["visual_pose"] = {{"tick", pose.fixed_tick}, {"joint_palette", std::move(palette)}};
        if (motions_) {
            result["visual_pose"]["clip"] = motions_->clips[current_clip_]->name();
            result["visual_pose"]["hand_joint"] = motions_->hand;
        }
    }
    return result;
}

}
