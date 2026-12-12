#include "modules/maha.move.character/motor.hpp"
#include "modules/maha.physics.jolt/adapter.hpp"
#include "engine/modules/module_host.hpp"

#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dinput();
ModuleDefinition RegisterModule_maha_dcontrol_dlook();
}

namespace {
using namespace maha;
using contracts::MoveIntent;
using contracts::movement::CharacterState;
using contracts::movement::GroundState;
using kernel::Vec3;
using movement::CharacterMotor;
using nlohmann::json;

constexpr std::string_view player_id = "60000000-0000-4000-8000-000000000001";
constexpr std::string_view hurtbox_id = "60000000-0000-4000-8000-000000000002";
constexpr contracts::physics::QueryFilter attack{contracts::physics::attack_layers, {}};

void check(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<class T>
T take(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + " " + result.error().path + ": " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

json vector(Vec3 value) { return {value.x, value.y, value.z}; }
bool near(double actual, double expected, double tolerance = 0.05)
{
    return std::abs(actual - expected) <= tolerance;
}

json read_scene(const std::filesystem::path& file)
{
    std::ifstream input(file, std::ios::binary);
    check(static_cast<bool>(input), "Character fixture could not be opened");
    return json::parse(input);
}

json& actor(json& fixture)
{
    for (auto& entity : fixture.at("entities")) {
        if (entity.at("id").get_ref<const std::string&>() == player_id) return entity.at("components");
    }
    throw std::runtime_error("Character fixture has no test actor");
}

struct Rig {
    CharacterMotor motor;
    const kernel::Uuid uuid = take(kernel::Uuid::parse(player_id));
    kernel::Handle entity;
    kernel::OwnerToken owner;
    std::uint64_t tick{};

    Rig(json fixture, kernel::OwnerToken control_owner, double lane = 0) : owner(control_owner)
    {
        actor(fixture).at("transform").at("translation")[1] = lane;
        take(motor.open_candidate(take(world::AuthoringWorld::from_json(fixture))));
        entity = take(motor.world()->resolve(uuid));
        take(motor.set_control_owner(entity, owner));
    }

    MoveIntent intent(std::uint64_t at, double speed) const
    {
        return {{uuid, owner, at}, {speed, 0, 0}};
    }

    CharacterState sample() const { return take(motor.state(entity)); }

    CharacterState advance(std::uint64_t ticks, double speed, json* frames = nullptr)
    {
        for (std::uint64_t i = 0; i < ticks; ++i) {
            const std::array requests{intent(++tick, speed)};
            take(motor.step(tick, requests));
            if (frames) {
                const auto current = sample();
                frames->push_back({{"tick", tick}, {"foot_m", vector(current.foot_position)},
                    {"ground_state", static_cast<int>(current.ground_state)}});
            }
        }
        return sample();
    }
};

void motion_and_ownership(const json& fixture, kernel::OwnerToken owner, json& evidence)
{
    Rig rig{fixture, owner};
    const auto original = rig.sample();
    check(near(original.foot_position.z, 0) && original.tick == 0, "Starting position is not measured at the feet");
    const kernel::OwnerToken outsider{owner.value + 1};
    check(rig.motor.set_control_owner(rig.entity, owner).has_value() && !rig.motor.set_control_owner(rig.entity, outsider),
        "A competing provider replaced the active control owner");
    const auto wrong = MoveIntent{{rig.uuid, outsider, 1}, {5, 0, 0}};
    check(!rig.motor.step(1, std::array{wrong}) && rig.sample().tick == 0,
        "An unrelated control owner could change the character");
    const auto double_write = std::array{rig.intent(1, 5), rig.intent(1, 4)};
    check(!rig.motor.step(1, double_write) && rig.sample().tick == 0,
        "Two intents wrote the same owner and tick");
    const std::array<world::Mutation, 1> direct{world::Move{rig.entity, {1, 0, 0}}};
    check(!rig.motor.world()->apply(direct), "Direct world movement bypassed the registered motor");
    const auto flat = rig.advance(60, 5);
    check(near(flat.foot_position.x, 5, 0.09) && near(flat.foot_position.y, 0)
        && near(flat.foot_position.z, 0) && near(flat.velocity_mps.x, 5, 0.12)
        && flat.ground_state == GroundState::on_ground && flat.tick == 60,
        "The motor did not reach the expected flat-ground state after 60 ticks");
    check(!rig.motor.step(60, std::array{rig.intent(60, 5)}), "A motor advanced the same tick twice");
    const auto eye = take(rig.motor.eye_position(rig.entity, 1.6));
    check(near(eye.x, flat.foot_position.x) && near(eye.z - flat.foot_position.z, 1.6),
        "The eye did not derive from the actual foot position");
    const auto position = take(rig.motor.world()->position(rig.entity));
    check(near(position.x, flat.foot_position.x) && near(position.z, flat.foot_position.z),
        "The motor and committed world positions diverged");

    const auto old_overlaps = take(rig.motor.queries()->overlap_sphere({0, 0, 0.9}, 0.7, attack, 1));
    const Vec3 new_center{flat.foot_position.x, flat.foot_position.y, flat.foot_position.z + 0.9};
    const auto overlaps = take(rig.motor.queries()->overlap_sphere(new_center, 0.7, attack, 1));
    check(old_overlaps.entities.empty() && overlaps.entities.size() == 1
        && overlaps.entities.front() == rig.entity && !overlaps.truncated,
        "The Character query proxy and child Hurtboxes did not follow one owner");
    const auto excluded = contracts::physics::QueryFilter{attack.layers, rig.entity};
    check(take(rig.motor.queries()->overlap_sphere(new_center, 0.7, excluded, 1)).entities.empty(),
        "Excluding the owner did not exclude the Character proxy and Hurtboxes");

    const auto wall = rig.advance(12, 20);
    check(wall.tick == 72 && wall.foot_position.x > 5.25 && wall.foot_position.x < 5.62
        && near(wall.foot_position.z, 0) && near(wall.velocity_mps.x, 0, 0.3),
        "A 20 m/s dash crossed the thin wall or stopped before it");
    const auto hurtbox = take(rig.motor.world()->resolve(take(kernel::Uuid::parse(hurtbox_id))));
    const Vec3 dash_center{wall.foot_position.x, wall.foot_position.y, wall.foot_position.z + 0.9};
    take(rig.motor.destroy(rig.entity));
    check(!rig.motor.state(rig.entity) && !rig.motor.world()->position(hurtbox)
        && take(rig.motor.queries()->overlap_sphere(dash_center, 0.8, attack, 1)).entities.empty(),
        "Removed character left a live state, child handle, or collision proxy");
    evidence["flat"] = {{"tick", flat.tick}, {"foot_m", vector(flat.foot_position)}, {"velocity_mps", vector(flat.velocity_mps)}};
    evidence["dash_wall"] = {{"tick", wall.tick}, {"foot_m", vector(wall.foot_position)}, {"velocity_mps", vector(wall.velocity_mps)}};
    evidence["query_proxy"] = {{"owner", rig.uuid.str()}, {"overlap_count", overlaps.entities.size()},
        {"old_pose_empty", true}, {"self_excluded", true}, {"deleted_proxy_empty", true}};
}

void slopes_and_steps(const json& fixture, kernel::OwnerToken owner, json& evidence)
{
    Rig low{fixture, owner, 6};
    Rig high{fixture, owner, 12};
    const auto low_result = low.advance(30, 5);
    auto high_frames = json::array();
    const auto high_result = high.advance(30, 5, &high_frames);
    evidence["step_029_m"] = vector(low_result.foot_position);
    evidence["step_031_m"] = vector(high_result.foot_position);
    evidence["step_031_frames"] = high_frames;
    std::cout << "Step feet " << evidence.at("step_029_m").dump() << " " << evidence.at("step_031_m").dump() << '\n';

    Rig below{fixture, owner, -6};
    Rig boundary{fixture, owner, -18};
    Rig above{fixture, owner, -12};
    const auto below_result = below.advance(30, 5);
    const auto boundary_result = boundary.advance(30, 5);
    const auto above_result = above.advance(30, 5);
    evidence["slope_44_deg"] = vector(below_result.foot_position);
    evidence["slope_45_deg"] = vector(boundary_result.foot_position);
    evidence["slope_46_deg"] = vector(above_result.foot_position);
    std::cout << "Slope feet " << evidence.at("slope_44_deg").dump() << " "
        << evidence.at("slope_45_deg").dump() << " " << evidence.at("slope_46_deg").dump() << '\n';
    if (!(low_result.foot_position.x > 1.2 && low_result.foot_position.z > 0.24
        && high_result.foot_position.x < 0.95 && high_result.foot_position.z < 0.12)) {
        throw std::runtime_error("The 0.3 m step limit did not separate the low and high stairs\n" + high_frames.dump());
    }
    check(below_result.foot_position.z > 0.52 && boundary_result.foot_position.z > 0.42
        && above_result.foot_position.z < 0.25, "The 45 degree boundary did not separate supported from steep slopes");
}

void candidate_failure(const json& fixture, kernel::OwnerToken owner, const std::filesystem::path& output, json& evidence)
{
    Rig active{fixture, owner};
    const auto before = active.advance(5, 5);
    const auto world = active.motor.world();
    auto invalid = fixture;
    actor(invalid).at("character_motor")["step_height"] = -0.1;
    const auto invalid_path = output.parent_path() / ("motor-invalid-" + kernel::Uuid::generate().str() + ".json");
    {
        std::ofstream staged(invalid_path, std::ios::binary);
        staged << invalid.dump(2) << '\n';
        check(static_cast<bool>(staged), "Could not stage invalid candidate scene");
    }
    const auto rejected = active.motor.open_candidate(invalid_path);
    std::filesystem::remove(invalid_path);
    const auto after = active.sample();
    check(!rejected && active.motor.world() == world && before.tick == after.tick
        && near(before.foot_position.x, after.foot_position.x, 1e-6),
        "Invalid candidate changed the active character session");
    const auto overlaps = take(active.motor.queries()->overlap_sphere({after.foot_position.x, 0, 0.9}, 0.8, attack, 2));
    check(overlaps.entities.size() == 1 && overlaps.entities.front() == active.entity,
        "Candidate failure changed the active collision owner");
    evidence["failed_candidate"] = {{"diagnostic", rejected.error().code}, {"tick", after.tick},
        {"foot_m", vector(after.foot_position)}, {"owner", active.uuid.str()}};
}

}

int main(int argc, char** argv)
try {
    check(argc == 3, "The character fixture and report paths are required");
    const auto fixture = read_scene(argv[1]);
    const std::array definitions{maha::modules::RegisterModule_maha_dinput(), maha::modules::RegisterModule_maha_dcontrol_dlook()};
    const std::array<std::string, 2> selected{"maha.input", "maha.control.look"};
    maha::modules::ModuleHost host{definitions};
    check(host.start(selected), "The input and player control providers could not start");
    const auto owner = host.owner_of("maha.control.look");
    check(static_cast<bool>(owner), "The active control provider has no owner");
    json evidence = {{"status", "passed"}, {"tick_rate", 60}};
    motion_and_ownership(fixture, owner, evidence);
    slopes_and_steps(fixture, owner, evidence);
    candidate_failure(fixture, owner, argv[2], evidence);
    std::ofstream output(argv[2], std::ios::binary);
    output << evidence.dump(2) << '\n';
    check(static_cast<bool>(output), "Could not write the character motor evidence");
    std::cout << "CharacterVirtual movement, query proxy, ownership and recovery passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
