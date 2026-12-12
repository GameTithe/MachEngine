#include "apps/player/combat_session.hpp"

#include <algorithm>
#include <limits>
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

std::vector<combat::Participant> participants(const Json& data, const kernel::Uuid& player, kernel::OwnerToken owner)
{
    if (!data.is_array() || data.empty() || data.size() > 256) invalid("Expected a bounded actor list");
    std::vector<combat::Participant> result;
    for (const auto& entry : data) {
        fields(entry, {"id", "health"});
        if (!entry.contains("id") || !entry.at("id").is_string() || !entry.contains("health")) {
            invalid("Melee actors require a UUID and health");
        }
        const auto id = require(kernel::Uuid::parse(entry.at("id").get<std::string>()));
        result.push_back({id, id == player ? owner : kernel::OwnerToken{}, count(entry.at("health"))});
    }
    if (std::ranges::find(result, player, &combat::Participant::entity) == result.end()) {
        invalid("The controlled character must be listed as a melee actor");
    }
    return result;
}

}

CombatSession::CombatSession(world::PlayWorld& world, const physics::QueryWorld& queries, const kernel::Uuid& player,
    kernel::OwnerToken controller, std::span<const std::string> modules, const modules::Json& config)
    : player_(player)
{
    fields(config, {"actors", "rules", "script", "animation"});
    if (!config.contains("actors")) invalid("Melee settings require actors");
    const auto roster = participants(config.at("actors"), player, controller);
    const auto settings = config.contains("rules") ? rules_from(config.at("rules")) : combat::Rules{};
    auto script = combat::default_rules();
    if (config.contains("script")) {
        if (!config.at("script").is_string()) invalid("Expected Luau source as a string");
        script = config.at("script").get_ref<const std::string&>();
    }
    if (config.contains("animation")) {
        const auto& cooked = config.at("animation");
        visual_.emplace(require(animation::Rig::from_cooked(cooked)));
        attack_clip_ = std::make_shared<animation::Clip>(require(animation::Clip::from_cooked(cooked, 0)));
        auto probe = *visual_;
        require(probe.on_event(0, attack_clip_, animation::Playback::once));
        require(probe.sample(0));
    }
    melee_ = require(combat::Melee::open(world, queries, roster, modules, settings));
    require(melee_->replace_rules(script, 1));
}

void CombatSession::step(std::uint64_t tick, kernel::Handle actor, const std::optional<contracts::AimIntent>& aim)
{
    std::optional<combat::AttackRequest> request;
    if (aim && aim->attack_requested) request.emplace(combat::AttackRequest{actor, *aim});
    auto events = require(melee_->step(tick, request ? std::span<const combat::AttackRequest>(&*request, 1)
                                                   : std::span<const combat::AttackRequest>()));
    if (visual_) require(combat::animate({player_, *visual_, attack_clip_, {}, {}}, events));
    constexpr auto history_limit = 4096;
    for (auto& event : events) {
        if (history_.size() == history_limit) {
            history_.pop_front();
            ++dropped_events_;
        }
        history_.push_back(std::move(event));
    }
}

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
    Json result{{"tick", melee_->tick()}, {"rules_revision", melee_->rules_revision()}, {"actors", std::move(actors)},
        {"events", std::move(events)}, {"dropped_events", dropped_events_}};
    if (visual_) {
        const auto pose = require(visual_->sample(melee_->tick()));
        Json palette = Json::array();
        for (const auto& joint : pose.joint_palette) palette.push_back(joint.rows);
        result["visual_pose"] = {{"tick", pose.fixed_tick}, {"joint_palette", std::move(palette)}};
    }
    return result;
}

}
