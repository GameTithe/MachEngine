#include "engine/save/arena_codec.hpp"

#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <set>
#include <vector>

namespace maha::save::detail {
namespace {

using modules::Json;
constexpr std::uint64_t max_tick = (std::uint64_t{1} << 53) - 36'001;
constexpr std::string_view owners[]{"maha.world", "maha.move.character", "maha.combat.melee",
    "maha.ai.basic", "game.rules.arena", "maha.script.luau", "maha.physics.jolt"};
constexpr std::string_view switch_owner = "maha.interaction.switch";

[[noreturn]] void fail(const char* code, const char* message)
{
    throw modules::ValidationError(code, "state.persist", message);
}

void check(bool valid)
{
    if (!valid) fail("E_SAVE_SCHEMA", "Malformed or inconsistent arena state");
}

std::uint64_t number(const Json& value, std::uint64_t maximum = max_tick)
{
    check(value.is_number_unsigned() && value.get<std::uint64_t>() <= maximum);
    return value.get<std::uint64_t>();
}

unsigned count(const Json& value, unsigned maximum = 36'000)
{
    return static_cast<unsigned>(number(value, maximum));
}

double scalar(const Json& value)
{
    check(value.is_number());
    const auto result = value.get<double>();
    check(std::isfinite(result) && std::abs(result) <= 1'000'000);
    return result;
}

Json xyz(kernel::Vec3 value) { return {value.x, value.y, value.z}; }
kernel::Vec3 vector(const Json& value)
{
    check(value.is_array() && value.size() == 3);
    return {scalar(value[0]), scalar(value[1]), scalar(value[2])};
}

kernel::Uuid uuid(const Json& value)
{
    const auto& id = value.get_ref<const std::string&>();
    const auto parsed = kernel::Uuid::parse(id);
    check(parsed && parsed->str() == id && *parsed != kernel::Uuid{});
    return *parsed;
}

void check_hash(std::string_view value)
{
    check(value.size() == 64 && value.find_first_not_of("0123456789abcdef") == value.npos);
}

Json actors(const arena::Checkpoint& state)
{
    auto result = Json::array();
    for (const auto& actor : state.fighters) {
        auto contacts = Json::array();
        for (std::size_t i = 0; i < state.fighters.size(); ++i) {
            if (actor.hit[0] & (1ull << i)) contacts.push_back(state.fighters[i].entity.str());
        }
        check((actor.hit[0] & ~3ull) == 0 && !actor.hit[1] && !actor.hit[2] && !actor.hit[3]);
        const bool player = actor.entity == state.player;
        check(player || actor.entity == state.enemy);
        result.push_back({{"id", actor.entity.str()}, {"role", player ? "player" : "enemy"},
            {"position", xyz(player ? state.player_position : state.enemy_position)}, {"health", actor.health},
            {"cooldown_until", actor.cooldown_until}, {"immune_until", actor.immune_until},
            {"attack_id", actor.attack_id}, {"attack_start", actor.attack_start},
            {"direction", xyz(actor.direction)}, {"hit_ids", std::move(contacts)}});
    }
    return result;
}

Json payload(const arena::Checkpoint& state)
{
    check(state.version == arena::Checkpoint::schema && state.switches.valid());
    auto active = Json::array();
    for (std::size_t i = 0; i < state.switches.count; ++i) {
        const auto& id = state.switches.entities[i];
        check(id != state.player && id != state.enemy);
        active.push_back(id.str());
    }
    const auto& rules = state.combat.rules;
    return {{"schema", state.version}, {"tick", state.tick}, {"scene_sha256", std::string(state.scene_hash.data(), 64)},
        {"actors", actors(state)}, {"active_switches", std::move(active)},
        {"camera", {{"yaw", state.yaw}, {"pitch", state.pitch}, {"zoom", state.zoom}}},
        {"dash", {{"ticks", state.dash_ticks}, {"remaining", state.dash_remaining}, {"velocity", xyz(state.dash_velocity)}}},
        {"arena", {{"schema", state.script.version}, {"tick", state.script.tick}, {"phase", arena::name(state.script.round)},
                   {"enemy", arena::name(state.enemy_state)}, {"heartbeat_remaining", state.script.heartbeat_remaining},
                   {"active_until", state.script.active_until}}},
        {"combat", {{"schema", state.combat.version}, {"tick", state.combat.tick}, {"last_attack", state.combat.last_attack},
                    {"damage", rules.damage}, {"windup_ticks", rules.windup_ticks}, {"active_ticks", rules.active_ticks},
                    {"recovery_ticks", rules.recovery_ticks}, {"immunity_ticks", rules.immunity_ticks}, {"reach_m", rules.reach_m}}}};
}

void read_actors(arena::Checkpoint& state, const Json& actors)
{
    check(actors.is_array() && actors.size() == state.fighters.size());
    const auto& rules = state.combat.rules;
    const auto duration = rules.windup_ticks + rules.active_ticks + rules.recovery_ticks;
    check(duration <= 36'000);
    for (std::size_t i = 0; i < state.fighters.size(); ++i) {
        state.fighters[i].entity = uuid(actors[i].at("id"));
    }
    check(state.fighters[0].entity.bytes < state.fighters[1].entity.bytes);
    for (std::size_t i = 0; i < state.fighters.size(); ++i) {
        const auto& value = actors[i];
        auto& actor = state.fighters[i];
        const bool player = value.at("role") == "player";
        check(player || value.at("role") == "enemy");
        auto& role = player ? state.player : state.enemy;
        check(role == kernel::Uuid{});
        role = actor.entity;
        (player ? state.player_position : state.enemy_position) = vector(value.at("position"));
        actor.health = count(value.at("health"), 10'000);
        actor.cooldown_until = number(value.at("cooldown_until"), state.combat.tick + duration);
        actor.immune_until = number(value.at("immune_until"), state.combat.tick + rules.immunity_ticks);
        actor.attack_id = number(value.at("attack_id"), state.combat.last_attack);
        actor.attack_start = number(value.at("attack_start"), state.combat.tick);
        actor.direction = vector(value.at("direction"));
        const auto& hit = value.at("hit_ids");
        check(hit.is_array() && hit.size() <= 1);
        if (!hit.empty()) {
            check(actor.attack_id && uuid(hit[0]) == state.fighters[1 - i].entity);
            actor.hit[0] = 1ull << (1 - i);
        }
        if (actor.attack_id) {
            check(actor.health && actor.attack_start && actor.attack_start + duration == actor.cooldown_until &&
                actor.cooldown_until > state.combat.tick && actor.direction.z == 0 &&
                std::abs(std::hypot(actor.direction.x, actor.direction.y) - 1) < 1e-6 &&
                actor.attack_id != state.fighters[1 - i].attack_id);
        } else {
            check(!actor.attack_start && (!actor.health || actor.cooldown_until <= state.combat.tick));
        }
    }
}

arena::Checkpoint read_payload(const Json& data)
{
    arena::Checkpoint state;
    const auto& round = data.at("arena");
    const auto& combat = data.at("combat");
    if (number(data.at("schema")) != arena::Checkpoint::schema || number(round.at("schema")) != state.script.version ||
        number(combat.at("schema")) != state.combat.version) fail("E_SAVE_VERSION", "Unsupported arena state version");
    state.version = arena::Checkpoint::schema;
    const auto& scene = data.at("scene_sha256").get_ref<const std::string&>();
    check_hash(scene);
    std::copy(scene.begin(), scene.end(), state.scene_hash.begin());
    state.tick = number(data.at("tick"));
    state.script.tick = number(round.at("tick"), state.tick);
    state.script.heartbeat_remaining = number(round.at("heartbeat_remaining"), 60);
    state.script.active_until = number(round.at("active_until"), state.script.tick + 36'000);
    for (auto value : {arena::RoundState::playing, arena::RoundState::lost, arena::RoundState::won, arena::RoundState::restarting}) {
        if (round.at("phase").get_ref<const std::string&>() == arena::name(value)) state.script.round = value;
    }
    for (auto value : {arena::EnemyState::idle, arena::EnemyState::attack, arena::EnemyState::chase,
                       arena::EnemyState::recover, arena::EnemyState::dead}) {
        if (round.at("enemy").get_ref<const std::string&>() == arena::name(value)) state.enemy_state = value;
    }
    state.combat.tick = number(combat.at("tick"), state.script.tick);
    state.combat.last_attack = number(combat.at("last_attack"), state.combat.tick * 2);
    check(state.combat.tick && state.script.heartbeat_remaining &&
          (state.script.round != arena::RoundState::playing || state.combat.tick == state.script.tick));
    auto& rules = state.combat.rules;
    rules.damage = count(combat.at("damage"), combat::maximum_damage);
    rules.windup_ticks = count(combat.at("windup_ticks"));
    rules.active_ticks = count(combat.at("active_ticks"));
    rules.recovery_ticks = count(combat.at("recovery_ticks"));
    rules.immunity_ticks = count(combat.at("immunity_ticks"));
    rules.reach_m = scalar(combat.at("reach_m"));
    check(rules.damage && rules.active_ticks && rules.reach_m > 0 && rules.reach_m <= 10);
    read_actors(state, data.at("actors"));
    const auto& switches = data.at("active_switches");
    check(switches.is_array() && switches.size() <= arena::SwitchCheckpoint::capacity);
    for (const auto& id : switches) state.switches.entities[state.switches.count++] = uuid(id);
    const auto& camera = data.at("camera");
    state.yaw = scalar(camera.at("yaw"));
    state.pitch = scalar(camera.at("pitch"));
    state.zoom = scalar(camera.at("zoom"));
    check(std::abs(state.pitch) <= std::numbers::pi / 2 && state.zoom > 0 && state.zoom <= 100);
    const auto& dash = data.at("dash");
    state.dash_ticks = number(dash.at("ticks"), state.script.tick);
    state.dash_remaining = count(dash.at("remaining"), 12);
    state.dash_velocity = vector(dash.at("velocity"));
    check(state.dash_velocity.z == 0 && std::hypot(state.dash_velocity.x, state.dash_velocity.y) <= 20.001);
    check(payload(state) == data);
    return state;
}

void verify_modules(const Build& build, const Json& modules, bool active_switches)
{
    check(modules.is_object() && modules.size() <= 128);
    const auto require_owner = [&](std::string_view owner) {
        if (!modules.contains(owner) || !build.versions.contains(std::string(owner)) ||
            modules.at(owner).at("version") != build.versions.at(std::string(owner)) ||
            number(modules.at(owner).at("state_schema")) != 1) {
            fail("E_SAVE_MODULE", "Required gameplay module or state version is unavailable. Restore it to use this save");
        }
    };
    for (auto owner : owners) require_owner(owner);
    if (active_switches) require_owner(switch_owner);
    for (const auto& [id, module] : modules.items()) {
        check(!id.empty() && id.size() < 128 && module.is_object() && module.size() == 2 &&
              module.at("version").is_string() && !module.at("version").get_ref<const std::string&>().empty());
        if (number(module.at("state_schema")) && std::ranges::find(owners, id) == std::end(owners) &&
            !(active_switches && id == switch_owner)) {
            fail("E_SAVE_MODULE", "Save contains unrecognized module state. Preserve it for a compatible build");
        }
    }
}

}

std::string encode(const Build& build, const arena::Checkpoint& state)
{
    auto versions = Json::object();
    if (state.switches.count && !build.versions.contains(std::string(switch_owner)))
        fail("E_SAVE_MODULE", "Active switches require the interaction module");
    for (const auto& [id, version] : build.versions) {
        const bool owner = std::ranges::find(owners, id) != std::end(owners) || (state.switches.count && id == switch_owner);
        versions[id] = {{"version", version}, {"state_schema", owner ? 1 : 0}};
    }
    Json envelope{{"format", Slot::format}, {"game_id", build.project.str()}, {"game_build", build.artifact_sha256},
                  {"modules", std::move(versions)}, {"payload", payload(state)}};
    envelope["sha256"] = modules::sha256(envelope.dump());
    auto bytes = envelope.dump() + '\n';
    if (bytes.size() > Slot::max_bytes) fail("E_SAVE_SIZE", "Save exceeds slot size limit");
    return bytes;
}

Result decode(const Build& build, std::string_view bytes)
try {
    if (bytes.size() > Slot::max_bytes) fail("E_SAVE_SIZE", "Save exceeds slot size limit");
    std::vector<std::set<std::string>> keys;
    auto envelope = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        check(depth <= 16);
        if (event == Json::parse_event_t::object_start) keys.emplace_back();
        if (event == Json::parse_event_t::key) check(keys.back().insert(value.get<std::string>()).second);
        if (event == Json::parse_event_t::object_end) keys.pop_back();
        return true;
    });
    check(envelope.is_object() && envelope.size() == 6);
    const auto format = number(envelope.at("format"));
    if (format != 1 && format != Slot::format) fail("E_SAVE_VERSION", "Unsupported save format");
    const auto digest = envelope.at("sha256");
    envelope.erase("sha256");
    if (digest != modules::sha256(envelope.dump())) fail("E_SAVE_HASH", "Save integrity check failed");
    if (uuid(envelope.at("game_id")) != build.project) fail("E_SAVE_GAME", "Save belongs to another project");
    check_hash(envelope.at("game_build").get_ref<const std::string&>());
    check_hash(build.artifact_sha256);
    auto& data = envelope.at("payload");
    if (format == 1) {
        // v1 used an absolute deadline. Upgrade in memory only, keeping the original until the next explicit save.
        auto& round = data.at("arena");
        const auto due = number(round.at("heartbeat_due"), max_tick + 60);
        const auto tick = number(round.at("tick"));
        check(due > tick && due - tick <= 60 && !round.contains("heartbeat_remaining"));
        round.erase("heartbeat_due");
        round["heartbeat_remaining"] = due - tick;
    }
    const bool old_payload = number(data.at("schema")) == 1;
    if (old_payload) {
        check(!data.contains("active_switches"));
        data["schema"] = arena::Checkpoint::schema;
        data["active_switches"] = Json::array();
    }
    const auto state = read_payload(data);
    verify_modules(build, envelope.at("modules"), state.switches.count != 0);
    return {state, format != Slot::format || old_payload};
} catch (const Json::exception&) {
    fail("E_SAVE_SCHEMA", "Malformed save file");
}

}
