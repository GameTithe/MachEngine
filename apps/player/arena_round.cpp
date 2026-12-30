#include "apps/player/arena_round.hpp"
#ifdef MAHA_DEVELOPMENT_OVERLAY
#include "engine/contracts/arena_checkpoint.hpp"
#endif

#include "engine/modules/module_host.hpp"
#include "modules/game.rules.arena/program.hpp"
#include "modules/maha.ai.basic/program.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <locale>
#include <sstream>

namespace maha::runtime {
namespace {

using modules::Json;
using modules::ValidationError;
constexpr auto setting = "/settings/arena";

template<class Value>
Value require(kernel::Result<Value> result)
{
    if (!result) throw ValidationError(result.error().code, result.error().path, result.error().message);
    if constexpr (!std::is_void_v<Value>) return std::move(*result);
}

double configured_number(const Json& config, const char* key, double fallback, double maximum)
{
    if (!config.contains(key)) return fallback;
    const auto& value = config.at(key);
    if (!value.is_number() || !std::isfinite(value.get<double>()) || value.get<double>() <= 0 || value.get<double>() > maximum) {
        throw ValidationError("E_ARENA_CONFIG", std::string(setting) + '/' + key, "Arena value must be finite and within range");
    }
    return value.get<double>();
}

script::ModuleSource actor_source(const ArenaSettings& settings, const combat::Rules& rules)
{
    std::ostringstream code;
    code.imbue(std::locale::classic());
    code.precision(17);
    code << "--!strict\nreturn { enemy = \"" << settings.enemy.str() << "\", detection = " << settings.detection_m
         << ", speed = " << settings.chase_speed_mps << ", reach = " << rules.reach_m
         << std::boolalpha << ", combat_enabled = " << settings.combat_enabled
         << ", navigation_enabled = " << settings.navigation_enabled
         << ", windup = " << rules.windup_ticks << ", active = " << rules.active_ticks << " }\n";
    return {"arena_actor", code.str(), "arena_actor.luau", {}};
}

Json vector(kernel::Vec3 value) { return {value.x, value.y, value.z}; }

}

ArenaSettings ArenaSettings::read(const Json& request, bool use_replay)
{
    const auto& config = request.at("arena");
    if (!config.is_object() || !config.contains("enemy") || !config.at("enemy").is_string()) {
        throw ValidationError("E_ARENA_CONFIG", setting, "Arena requires the enemy Character UUID");
    }
    for (const auto& [key, value] : config.items()) {
        if (key != "enemy" && key != "detection_m" && key != "chase_speed_mps" && key != "replays") {
            throw ValidationError("E_ARENA_CONFIG", setting, "Unknown arena field: " + key);
        }
    }
    auto result = ArenaSettings{require(kernel::Uuid::parse(config.at("enemy").get_ref<const std::string&>())),
        configured_number(config, "detection_m", 8, 30), configured_number(config, "chase_speed_mps", 3, 32), {}};
    if (const auto options = request.find("module_settings"); options != request.end()) {
        if (!options->is_object()) {
            throw ValidationError("E_SETTINGS", "/settings/module_settings", "Expected module settings to be an object");
        }
        const auto enabled = [&](const char* key) {
            const auto field = options->find(key);
            if (field == options->end()) return true;
            if (!field->is_boolean()) {
                throw ValidationError("E_SETTINGS", std::string("/settings/module_settings/") + key, "Expected a boolean");
            }
            return field->get<bool>();
        };
        result.combat_enabled = enabled("combat_enabled");
        result.navigation_enabled = enabled("navigation_enabled");
    }
    if (use_replay && config.contains("replays")) {
        const auto& value = config.at("replays");
        if (!request.value("headless", false) || !value.is_array() || value.empty() || value.size() > 64
            || request.contains("character_replay")) {
            throw ValidationError("E_ARENA_CONFIG", setting, "Arena replay requires one to 64 headless round input tapes");
        }
        result.replays = value;
    }
    return result;
}

ArenaRound::ArenaRound(const ArenaSettings& settings, const world::AuthoringWorld& authoring,
    movement::CharacterMotor& motor, const kernel::Uuid& player, kernel::OwnerToken controller,
    const modules::ModuleHost& host, std::span<const std::string> modules, const Json& combat_config,
    const std::filesystem::path& project)
    : motor_(motor), player_(player), enemy_(settings.enemy), player_handle_(require(motor.world()->resolve(player))),
      enemy_handle_(require(motor.world()->resolve(enemy_))), enemy_owner_(host.owner_of(arena::enemy_module)),
      combat_(*motor.world(), *motor.queries(), player_, controller, modules, combat_config, project,
        CombatSession::Opponent{enemy_, enemy_owner_}),
      combat_enabled_(settings.combat_enabled), navigation_enabled_(settings.navigation_enabled)
{
    if (enemy_ == player_ || !host.invoke(enemy_owner_, "ai.behavior")
        || !host.invoke(host.owner_of(arena::rules_module), "rules.main")
        || !host.invoke(host.owner_of("maha.navigation.grid"), "navigation.path")
        || !host.invoke(host.owner_of(combat::module_id), "combat.melee")) {
        throw ValidationError("E_ARENA_PROVIDER", setting, "Arena requires a distinct enemy and active rules, AI, navigation and combat");
    }
    const auto motors = require(authoring.character_motors());
    const auto authored_enemy = std::ranges::find(motors, enemy_, &contracts::movement::AuthoredMotor::entity);
    if (authored_enemy == motors.end() || motors.size() != 2 || combat_.fighters().size() != 2) {
        throw ValidationError("E_ARENA_CONFIG", setting, "Arena requires one player and one enemy with motor and combat components");
    }
    require(motor_.set_control_owner(enemy_handle_, enemy_owner_));
    navigation_ = require(navigation::Grid::create(*motor_.queries(),
        {.capsule_radius_m = authored_enemy->radius_m, .capsule_height_m = authored_enemy->height_m}));
    const std::array scripts{actor_source(settings, combat_.rules()),
        script::ModuleSource{std::string(arena::enemy_script), std::string(arena::enemy_program()), "enemy.luau", {"arena_actor"}},
        script::ModuleSource{std::string(arena::rules_script), std::string(arena::round_program()), "round.luau", {}}};
    const std::array grants{script::MotorGrant{std::string(arena::enemy_script), enemy_, enemy_owner_}};
    script_ = require(script::Runtime::create(*motor_.world(), scripts, modules, {}, {navigation_.get(), grants}));
    require(script_->start());
    subscription_ = require(script_->round_subscription());
    transitions_.push_back({{"tick", 0}, {"round", arena::name(state_)}, {"enemy", arena::name(enemy_state_)}});
}

arena::Frame ArenaRound::frame(bool restart) const
{
    const auto fighters = combat_.fighters();
    const auto player = std::ranges::find(fighters, player_, &combat::Status::entity);
    const auto enemy = std::ranges::find(fighters, enemy_, &combat::Status::entity);
    return {tick(), player->health, enemy->health, enemy->cooldown_until, restart,
        require(motor_.state(player_handle_)).foot_position, require(motor_.state(enemy_handle_)).foot_position};
}

std::vector<contracts::MoveIntent> ArenaRound::before_motor()
{
    require(script_->fixed_update());
    const auto decision = require(script_->enemy_update(frame(false)));
    if (enemy_state_ != decision.state && transitions_.size() < 1024) {
        transitions_.push_back({{"tick", tick()}, {"enemy", arena::name(decision.state)}});
    }
    enemy_state_ = decision.state;
    attacking_ = decision.attack && state_ == arena::RoundState::playing;
    return script_->movement_intents();
}

std::vector<combat::Event> ArenaRound::after_motor(const std::optional<contracts::AimIntent>& aim, bool restart)
{
    std::vector<combat::Event> events;
    if (state_ == arena::RoundState::playing) {
        if (combat_enabled_) {
            std::optional<combat::TargetAttack> intent;
            if (attacking_) intent = combat::TargetAttack{enemy_handle_, player_handle_, {enemy_, enemy_owner_, tick()}};
            events = combat_.step(tick(), player_handle_, aim, intent);
        } else {
            combat_.step_inactive(tick());
        }
    } else combat_.finish_motion(tick());
    require(script_->post_physics());
    const auto next = require(script_->round_update(subscription_, frame(restart)));
    if (next != state_) transitions_.push_back({{"tick", tick()}, {"round", arena::name(next)}});
    state_ = next;
    return events;
}

RetiredArena ArenaRound::retire()
{
    const auto pending = script_->pending_timers();
    require(script_->stop());
    return {player_handle_, subscription_, pending, script_->pending_timers(), !script_->round_subscription()};
}

Json ArenaRound::reject_retired(const RetiredArena& previous)
{
    const auto stale_handle = motor_.world()->world_transform(previous.actor);
    const auto stale_callback = script_->round_update(previous.subscription, frame(false));
    if (stale_handle || stale_callback || !previous.callback_unsubscribed || previous.timers_after_stop != 0
        || stale_callback.error().code != "E_ARENA_CALLBACK" || previous.subscription.world_epoch == subscription_.world_epoch) {
        throw ValidationError("E_ARENA_RESTART", setting, "A retired world resource survived the restart");
    }
    return {{"previous_epoch", previous.subscription.world_epoch}, {"new_epoch", subscription_.world_epoch},
        {"old_handle", stale_handle.error().code}, {"old_callback", stale_callback.error().code},
        {"removed_timers", previous.timers_before_stop}, {"old_timers_remaining", previous.timers_after_stop},
        {"old_subscription_removed", previous.callback_unsubscribed}};
}

Json ArenaRound::baseline() const
{
    const auto snapshot = frame(false);
    return {{"world_epoch", subscription_.world_epoch}, {"round", arena::name(state_)}, {"tick", tick()},
        {"player_health", snapshot.player_health}, {"enemy_health", snapshot.enemy_health},
        {"player_position", vector(snapshot.player_position)}, {"enemy_position", vector(snapshot.enemy_position)},
        {"timers", script_->pending_timers()}, {"subscriptions", script_->round_subscription() ? 1 : 0}};
}

Json ArenaRound::evidence() const
{
    auto record = baseline();
    record["combat_enabled"] = combat_enabled_;
    record["navigation_enabled"] = navigation_enabled_;
    record["transitions"] = transitions_;
    record["combat"] = combat_.snapshot();
    auto paths = Json::array();
    for (const auto& path : script_->navigation_trace()) {
        paths.push_back({{"tick", path.tick}, {"status", contracts::navigation::name(path.status)},
            {"start", vector(path.start)}, {"goal", vector(path.goal)}, {"grid_revision", path.grid_revision}});
    }
    record["navigation"] = std::move(paths);
    return record;
}

#ifdef MAHA_DEVELOPMENT_OVERLAY
void ArenaRound::checkpoint(arena::Checkpoint& state) const
{
    const auto actors = frame(false);
    state.player = player_;
    state.enemy = enemy_;
    state.player_position = actors.player_position;
    state.enemy_position = actors.enemy_position;
    state.script = require(script_->arena_checkpoint());
    state.enemy_state = enemy_state_;
    state.combat = combat_.checkpoint(state.fighters);
    if (state.script.round != state_ || state.script.tick != actors.tick ||
        (state_ == arena::RoundState::playing && state.combat.tick != actors.tick)) {
        throw ValidationError("E_ARENA_STATE", setting, "Gameplay systems are not at a common tick boundary");
    }
}

void ArenaRound::restore(const arena::Checkpoint& state)
{
    if (state.player != player_ || state.enemy != enemy_ || state.script.tick > state.tick ||
        state.combat.tick > state.script.tick || arena::name(state.enemy_state).empty() ||
        (state.script.round == arena::RoundState::playing && state.combat.tick != state.script.tick)) {
        throw ValidationError("E_ARENA_STATE", setting, "Incompatible arena IDs, phase or clocks");
    }
    combat_.restore(state.combat, state.fighters, combat_enabled_);
    require(script_->restore_arena(state.script));
    state_ = state.script.round;
    if (state_ != arena::RoundState::playing) combat_.finish_motion(tick());
    enemy_state_ = state.enemy_state;
    transitions_ = Json::array({{{"tick", tick()}, {"round", arena::name(state_)},
                                {"enemy", arena::name(enemy_state_)}, {"restored", true}}});
}

contracts::RenderDebugOverlay ArenaRound::debug_overlay() const
{
    const auto fighters = combat_.fighters();
    const auto player = std::ranges::find(fighters, player_, &combat::Status::entity);
    const auto enemy = std::ranges::find(fighters, enemy_, &combat::Status::entity);
    const auto now = tick();
    const auto remaining = player->cooldown_until > now ? player->cooldown_until - now : 0;
    return {now, player->health, enemy->health, static_cast<unsigned>(remaining), std::string(arena::name(state_))};
}
#endif

}
