#include "engine/camera/view.hpp"
#include "engine/input/actions.hpp"
#include "engine/kernel/fixed_clock.hpp"
#include "engine/modules/catalog.hpp"
#include "engine/script/api_registry.hpp"
#include "modules/maha.combat.melee/melee.hpp"
#include "modules/maha.move.character/motor.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using maha::combat::AttackRequest;
using maha::combat::EventKind;
using maha::combat::Melee;
using maha::kernel::Uuid;
using maha::modules::Json;

constexpr std::string_view player_id = "60000000-0000-4000-8000-000000000001";
constexpr std::string_view enemy_id = "60000000-0000-4000-8000-000000000020";
const std::vector<std::string> modules{"maha.world", "maha.script.luau", "maha.input", "maha.control.look",
    "maha.physics.jolt", "maha.move.character", "maha.animation", "maha.combat.melee", "maha.navigation.grid"};

void require(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<class T>
T get(maha::kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

template<class T>
void reject(const maha::kernel::Result<T>& result, std::string_view code)
{
    require(!result && result.error().code == code, "Expected " + std::string(code));
}

Json read(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    require(static_cast<bool>(file), "Cannot open test fixture");
    return Json::parse(file);
}

Json xyz(maha::kernel::Vec3 point) { return {point.x, point.y, point.z}; }

struct Actors {
    maha::kernel::OwnerToken owner{23};
    Uuid player{get(Uuid::parse(player_id))};
    Uuid enemy{get(Uuid::parse(enemy_id))};
    std::array<maha::combat::Participant, 2> roster{{{player, owner, 100}, {enemy, owner, 30}}};
};

std::unique_ptr<Melee> open(maha::movement::CharacterMotor& motor, const Actors& actors)
{
    auto melee = get(Melee::open(*motor.world(), *motor.queries(), actors.roster, modules));
    get(melee->replace_rules(maha::combat::default_rules(), 1));
    return melee;
}

AttackRequest press(maha::kernel::Handle actor, const Uuid& id, maha::kernel::OwnerToken owner, std::uint64_t tick)
{
    return {actor, {{id, owner, tick}, tick, maha::contracts::AimRay{{}, {1, 0, 0}}, true}};
}

void check_failed_candidates(Melee& melee)
{
    constexpr std::string_view bad_type = "--!strict\nlocal broken: number = 'invalid'\nreturn {}";
    constexpr std::string_view unrelated_api = "--!strict\nlocal find = ctx.navigation.findPath\nreturn {}";
    constexpr std::string_view bad_call = "--!strict\nreturn { combat_update = function(frame: CombatFrame): CombatDecision\n"
        "  error('reject candidate')\nend }\n";
    constexpr std::string_view out_of_window = "--!strict\nreturn { combat_update = function(frame: CombatFrame): CombatDecision\n"
        "  return { begin_attack = false, strike = true }\nend }\n";
    reject(melee.replace_rules(bad_type, 2), "E_SCRIPT_TYPE");
    reject(melee.replace_rules(unrelated_api, 2), "E_SCRIPT_TYPE");
    reject(melee.replace_rules(bad_call, 2), "E_COMBAT_SCRIPT");
    reject(melee.replace_rules(out_of_window, 2), "E_COMBAT_RULES");
    require(melee.rules_revision() == 1 && melee.tick() == 2, "Candidate affected an accepted live revision");
}

Json replay(const std::filesystem::path& scene, const Json& actions, const Json& mapping, const Json& model, unsigned cadence)
{
    using namespace maha;
    const Actors actors;
    movement::CharacterMotor motor;
    get(motor.open_candidate(scene));
    const auto actor = get(motor.world()->resolve(actors.player));
    const auto enemy = get(motor.world()->resolve(actors.enemy));
    get(motor.set_control_owner(actor, actors.owner));
    auto melee = open(motor, actors);
    input::ActionMapper mapper;
    get(mapper.configure(mapping));
    input::ControlRoster control;
    get(control.replace(std::array{input::ControlAssignment{actors.player, actors.owner, input::ControlMode::look, 4.0, true}}));
    const auto clip = std::make_shared<animation::Clip>(get(animation::Clip::from_cooked(model, 0)));
    animation::Animator animator(get(animation::Rig::from_cooked(model)));
    const combat::AnimationBinding binding{actors.player, animator, clip, {}, {}};
    kernel::FixedClock fixed;
    std::size_t replay_position{};
    Json events = Json::array();
    Json timeline = Json::array();
    double movement_x{};
    unsigned animation_reads{};
    for (unsigned frame = 1; frame <= cadence; ++frame) {
        const auto boundary = frame * kernel::FixedClock::ticks_per_second / cadence;
        while (fixed.ticks() < boundary) {
            get(fixed.step(1));
            const auto tick = fixed.ticks();
            while (replay_position < actions.size() && actions.at(replay_position).at("tick") == tick) {
                const auto& event = actions.at(replay_position++);
                const auto key = event.at("key").get<std::string>();
                get(mapper.push(key == "LEFT" ? input::Device::mouse : input::Device::keyboard,
                    key, event.at("down").get<bool>() ? 1.0 : 0.0));
            }
            auto action = get(mapper.next_tick(tick));
            const auto view = get(camera::make_perspective_view(get(motor.eye_position(actor, 1.62)),
                0, 0, {}, actor, tick, 960, 640));
            const auto intent = get(control.evaluate(actors.player, actors.owner, action, {}, &view.sample));
            get(motor.step(tick, std::array{intent.move}));
            if (tick == 3) check_failed_candidates(*melee);

            if (tick == 6) {
                auto stale = press(actor, actors.player, actors.owner, tick);
                ++stale.attacker.generation;
                reject(melee->step(tick, std::array{stale}), "E_COMBAT_STALE");
                auto wrong_owner = press(actor, actors.player, {24}, tick);
                reject(melee->step(tick, std::array{wrong_owner}), "E_COMBAT_AUTHORITY");
                require(melee->tick() == 5, "Rejected request advanced the combat clock");
            }
            std::vector<AttackRequest> attempts;
            if (intent.aim.attack_requested) {
                attempts.push_back({actor, intent.aim});
            }
            if (tick == 52) attempts.push_back(press(enemy, actors.enemy, actors.owner, tick));
            const auto frame_events = get(melee->step(tick, attempts));
            get(combat::animate(binding, frame_events));
            for (const auto& event : frame_events) {
                events.push_back({{"tick", event.tick}, {"type", combat::event_name(event.kind)}, {"attack", event.attack_instance_id},
                    {"source", event.source.str()}, {"target", event.target ? Json(event.target->str()) : Json(nullptr)}, {"damage", event.damage}});
            }
            const auto feet = get(motor.state(actor)).foot_position;
            movement_x = feet.x;
            const auto state = melee->snapshot();
            timeline.push_back({{"tick", tick}, {"target_health", state.at(1).health}, {"cooldown_until", state.at(0).cooldown_until},
                {"position", xyz(feet)}});
        }
        auto sample = get(animator.sample(fixed.ticks()));
        auto draw = get(motor.world()->capture(fixed.ticks(), 0, 1.5));
        require(sample.fixed_tick == draw.tick, "Pose and renderer snapshot sampled different fixed ticks");
        ++animation_reads;
    }
    require(animation_reads == cadence && replay_position == actions.size() && movement_x > 0.01,
        "Did not consume replay or movement at the requested presentation cadence");
    const auto final = melee->snapshot();
    require(final.at(0).health == 100 && final.at(0).cooldown_until == 67 && final.at(1).health == 0,
        "Unexpected health/cooldown after three attacks");
    require(events.size() == 7, "Expected three accepted attacks, three hits, and one death");
    const std::array<int, 7> expected_ticks{1, 7, 23, 29, 45, 51, 51};
    for (std::size_t i = 0; i < events.size(); ++i) require(events.at(i).at("tick") == expected_ticks[i], "Wrong combat event tick");
    for (const auto& event : events) {
        const auto type = event.at("type");
        if (type == "hit") require(event.at("target").get<std::string>() == enemy_id
            && event.at("damage") == 10, "Duplicate or incorrect hit");
    }
    require(events.back().at("type") == "death" && events.back().at("target").get<std::string>() == enemy_id,
        "Death did not follow the lethal hit");
    return {{"events", std::move(events)}, {"timeline", std::move(timeline)}, {"rules_revision", melee->rules_revision()}};
}

void stale_world(const std::filesystem::path& scene)
{
    const Actors actors;
    maha::movement::CharacterMotor motor;
    get(motor.open_candidate(scene));
    const auto old = get(motor.world()->resolve(actors.player));
    get(motor.open_candidate(scene));
    const auto fresh = get(motor.world()->resolve(actors.player));
    require(old.epoch != fresh.epoch, "World replacement did not change the generation epoch");
    auto melee = open(motor, actors);
    reject(melee->step(1, std::array{press(old, actors.player, actors.owner, 1)}), "E_COMBAT_STALE");
    require(melee->tick() == 0, "Old world attack changed the current tick");
}

void ground_aim()
{
    using maha::kernel::Vec3;
    const Actors actors;
    const auto cursor = press({}, actors.player, actors.owner, 7).aim;
    const Vec3 feet{2, 3, 0};
    const auto side = maha::combat::aim_at_ground(cursor, feet, {2, 5, 0.2});
    require(side.attack_requested && side.view_sample_id == cursor.view_sample_id && side.owner.tick == 7 && side.ray
        && side.ray->origin_m.x == 2 && side.ray->origin_m.y == 3 && side.ray->unit_direction.x == 0
        && side.ray->unit_direction.y == 1 && side.ray->unit_direction.z == 0,
        "Cursor melee did not use the actor-to-ground heading");
    require(!maha::combat::aim_at_ground(cursor, feet, feet).attack_requested,
        "Clicking directly underneath the actor produced an invalid melee direction");
}

}

int wmain(int argc, wchar_t** argv)
{
    try {
        require(argc == 5, "Expected scene, replay, action mapping, and cooked animation");
        const auto actions = read(argv[2]), mapping = read(argv[3]), cooked = read(argv[4]);
        const auto api = get(maha::script::build_api_surface(modules));
        require(api.metadata.at("callbacks").at(0).at("name") == "combat_update", "Combat Luau callback is missing from public metadata");
        const std::vector<std::string> no_combat{"maha.world", "maha.script.luau"};
        require(!get(maha::script::build_api_surface(no_combat)).metadata.contains("callbacks"),
            "Unselected combat API was exported");
        stale_world(argv[1]);
        ground_aim();
        const auto at_60 = replay(argv[1], actions, mapping, cooked, 60);
        require(replay(argv[1], actions, mapping, cooked, 30) == at_60, "30 FPS changed fixed-tick replay");
        require(replay(argv[1], actions, mapping, cooked, 144) == at_60, "144 FPS changed fixed-tick replay");
        std::cout << Json{{"status", "passed"}, {"fixed_hz", 60}, {"presentation_fps", {30, 60, 144}},
            {"public_api_sha256", api.sha256}, {"replay", at_60},
            {"checks", {{"stale_epoch_and_generation", "passed"}, {"wrong_owner", "passed"}, {"candidate_recovery", "passed"},
                {"damage_once_and_death", "passed"}, {"fixed_tick_transform_and_aim_replay", "passed"},
                {"top_down_ground_heading", "passed"}}}}.dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
