#include "modules/maha.camera.third_person/third_person.hpp"

#include "engine/input/actions.hpp"
#include "engine/modules/module_host.hpp"
#include "modules/maha.move.character/motor.hpp"

#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dassets();
ModuleDefinition RegisterModule_maha_dworld();
ModuleDefinition RegisterModule_maha_dphysics_djolt();
ModuleDefinition RegisterModule_maha_dinput();
ModuleDefinition RegisterModule_maha_dcontrol_dorbit();
ModuleDefinition RegisterModule_maha_dmove_dcharacter();
ModuleDefinition RegisterModule_maha_dcamera_dthird_uperson();
}

namespace {

using namespace maha;
using camera::ThirdPersonCamera;
using camera::ThirdPersonFrame;
using kernel::Vec3;
using nlohmann::json;

constexpr std::string_view player_id = "70000000-0000-4000-8000-000000000001";
constexpr std::string_view side_wall_id = "70000000-0000-4000-8000-000000000010";
constexpr std::string_view ceiling_id = "70000000-0000-4000-8000-000000000014";
constexpr std::uint32_t width = 960;
constexpr std::uint32_t height = 640;

void check(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<class T>
T take(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + " " + result.error().path + " " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

template<class T>
void reject(kernel::Result<T> result, std::string_view code)
{
    check(!result && result.error().code == code, result ? "unexpected success" : result.error().code + " " + result.error().message);
}

bool near(double actual, double expected, double tolerance = 0.005)
{
    return std::abs(actual - expected) < tolerance;
}

json vec(Vec3 value) { return {value.x, value.y, value.z}; }

struct Rig {
    const std::array<modules::ModuleDefinition, 7> definitions{
        modules::RegisterModule_maha_dassets(), modules::RegisterModule_maha_dworld(),
        modules::RegisterModule_maha_dphysics_djolt(), modules::RegisterModule_maha_dinput(),
        modules::RegisterModule_maha_dcontrol_dorbit(), modules::RegisterModule_maha_dmove_dcharacter(),
        modules::RegisterModule_maha_dcamera_dthird_uperson()};
    modules::ModuleHost host{definitions};
    movement::CharacterMotor motor;
    input::ControlRoster controls;
    const kernel::Uuid player = take(kernel::Uuid::parse(player_id));
    kernel::Handle target{};
    kernel::Handle wall{};
    kernel::Handle ceiling{};
    std::uint64_t tick{};
    std::uint64_t next_view_id{1};

    explicit Rig(const std::filesystem::path& fixture)
    {
        const std::array<std::string, 7> selected{"maha.assets", "maha.world", "maha.physics.jolt",
            "maha.input", "maha.control.orbit", "maha.move.character", "maha.camera.third_person"};
        check(host.start(selected), "Actual orbit and physics providers did not start");
        take(motor.open_candidate(fixture));
        target = take(motor.world()->resolve(player));
        wall = take(motor.world()->resolve(take(kernel::Uuid::parse(side_wall_id))));
        ceiling = take(motor.world()->resolve(take(kernel::Uuid::parse(ceiling_id))));
        take(motor.set_control_owner(target, host.owner_of("maha.control.orbit")));
        take(controls.replace(host, std::array{input::ControlScope{player, "maha.control.orbit"}}));
        advance();
    }

    void advance() { take(motor.step(++tick)); }

    contracts::ControlIntents controls_at(input::Orientation orientation, contracts::AxisPair look_delta = {}) const
    {
        const input::ActionFrame frame{.tick = tick, .move = {1, 0}, .look_radians = look_delta};
        return take(controls.evaluate(host, player, frame, orientation));
    }

    ThirdPersonFrame view(ThirdPersonCamera& camera, const contracts::LookIntent& look)
    {
        return take(camera.update(host, motor, target, look, next_view_id++, width, height));
    }

    void move_wall(double y)
    {
        const auto position = take(motor.world()->position(wall));
        take(motor.world()->apply(std::array<world::Mutation, 1>{world::Move{wall, {0, y - position.y, 0}}}));
    }

    void clear_eye(const ThirdPersonFrame& frame) const
    {
        const auto overlap = take(motor.queries()->overlap_sphere(frame.view.description.position_m, 0.15,
            {contracts::physics::camera_layers, target}, 1));
        check(overlap.entities.empty() && !overlap.truncated, "Published camera volume penetrates a real obstacle");
    }
};

json exercise_shoulder(const std::filesystem::path& fixture)
{
    Rig rig(fixture);
    ThirdPersonCamera camera({.pivot_offset_m = {0, 0.75, 1.4}});
    const auto look = rig.controls_at({std::numbers::pi, 0.22}).look;
    const auto clipped = rig.view(camera, look);
    check(clipped.obstruction && clipped.obstruction->entity == rig.wall
        && near(clipped.view.description.position_m.y, -0.43) && near(clipped.arm_length_m, 4),
        "Arena shoulder entered a wall instead of shortening its lateral offset");
    rig.clear_eye(clipped);

    const auto turning = rig.controls_at({std::numbers::pi, 0.22}, {0.1, 0.03}).look;
    const auto turned = rig.view(camera, turning);
    const auto ray = take(camera::view_ray(turned.view.sample, {width / 2.0, height / 2.0}));
    const auto forward = camera::forward_from_angles(turning.yaw_rad, turning.pitch_rad);
    check(turned.obstruction && turned.obstruction->entity == rig.ceiling && turned.arm_length_m < 4,
        "Shoulder collision masked the camera arm's ceiling hit");
    check(near(ray.unit_direction.x, forward.x)
        && near(ray.unit_direction.y, forward.y) && near(ray.unit_direction.z, forward.z),
        "Clipping the shoulder changed the orbit aim during mouse look");
    rig.clear_eye(turned);

    const auto grazing = rig.view(camera, rig.controls_at({std::numbers::pi - 0.5, 0.22}).look);
    check(grazing.obstruction && grazing.obstruction->entity == rig.wall && grazing.below_preferred_minimum,
        "A wall touching both the shoulder and the arm must retract both");
    rig.clear_eye(grazing);

    rig.move_wall(-0.39);
    const auto across = rig.view(camera, look);
    check(across.obstruction && near(across.view.description.position_m.y, -0.02),
        "Shoulder passed through a thin wall with its endpoint in the clear");
    rig.clear_eye(across);
    rig.move_wall(-6);
    const auto same_tick = rig.view(camera, look);
    check(!same_tick.obstruction && near(same_tick.view.description.position_m.y, across.view.description.position_m.y, 1e-8),
        "Shoulder recovered twice within one tick");
    rig.advance();
    const auto recovering = rig.view(camera, rig.controls_at({std::numbers::pi, 0.22}).look);
    const auto expected = 0.75 - (0.75 - 0.02) * std::exp(-1.0 / (60 * 0.20));
    check(near(recovering.view.description.position_m.y, -expected), "Shoulder recovery did not use fixed time");
    rig.clear_eye(recovering);
    for (int tick = 0; tick < 60; ++tick) rig.advance();
    const auto restored = rig.view(camera, rig.controls_at({std::numbers::pi, 0.22}).look);
    check(near(restored.view.description.position_m.y, -0.75) && restored.arm_length_m > 3.95,
        "Shoulder and arm did not recover after the wall cleared");
    rig.clear_eye(restored);
    return {{"clipped_eye_m", vec(clipped.view.description.position_m)}, {"turning_aim", vec(ray.unit_direction)},
        {"grazing_arm_m", grazing.arm_length_m}, {"thin_wall_eye_m", vec(across.view.description.position_m)},
        {"recovering_eye_m", vec(recovering.view.description.position_m)}, {"restored_eye_m", vec(restored.view.description.position_m)}};
}

json exercise(const std::filesystem::path& fixture)
{
    const auto shoulder = exercise_shoulder(fixture);
    Rig rig(fixture);
    ThirdPersonCamera open_camera;
    const auto open = rig.view(open_camera, rig.controls_at({0, 0}).look);
    check(near(open.arm_length_m, 4) && !open.obstruction, "Unobstructed corridor lost its full arm");
    check(near(open.view.description.position_m.x, -4), "Yaw zero must put the camera behind the character");

    ThirdPersonCamera orbit_camera;
    const auto orbit = rig.controls_at({0, 0}, {std::numbers::pi / 2, 0});
    check(near(orbit.move.velocity_mps.x, 0) && near(orbit.move.velocity_mps.y, 5),
        "Orbit moved the camera basis out of sync with this tick's control intent");
    const auto wall = rig.view(orbit_camera, orbit.look);
    check(wall.obstruction && wall.obstruction->entity == rig.wall && near(wall.arm_length_m, 0.43)
        && near(wall.view.description.position_m.y, -0.43), "Real Jolt wall did not retract the arm at its expected contact");
    rig.clear_eye(wall);
    const auto ray = take(camera::view_ray(wall.view.sample, {width / 2.0, height / 2.0}));
    check(near(ray.unit_direction.x, 0) && near(ray.unit_direction.y, 1) && near(ray.unit_direction.z, 0)
        && std::abs(ray.origin_m.y - wall.view.description.position_m.y) <= 0.105,
        "Center aim ray must come from the clipped view and match its orbit direction");

    ThirdPersonCamera ceiling_camera;
    const auto ceiling_look = rig.controls_at({0, std::numbers::pi / 4}).look;
    const auto ceiling = rig.view(ceiling_camera, ceiling_look);
    const auto expected_ceiling_arm = (2.5 - 1.4 - 0.15) * std::sqrt(2.0) - 0.02;
    check(ceiling.obstruction && ceiling.obstruction->entity == rig.ceiling
        && near(ceiling.arm_length_m, expected_ceiling_arm) && ceiling.obstruction->normal.z < -0.99,
        "Upward camera arm failed the real Jolt ceiling sweep");
    rig.clear_eye(ceiling);

    rig.move_wall(-6);
    const auto same_tick = rig.view(orbit_camera, orbit.look);
    check(near(same_tick.arm_length_m, wall.arm_length_m, 1e-8),
        "Rendering twice in the same fixed tick advanced recovery");
    rig.advance();
    auto current_look = rig.controls_at({std::numbers::pi / 2, 0}).look;
    const auto recovering = rig.view(orbit_camera, current_look);
    const auto expected_recovered = 4 - (4 - wall.arm_length_m) * std::exp(-1.0 / (60 * 0.20));
    check(!recovering.obstruction && near(recovering.arm_length_m, expected_recovered),
        "Unblocked arm did not recover by the fixed-time exponential rule");
    rig.clear_eye(recovering);
    for (int tick = 0; tick < 60; ++tick) rig.advance();
    current_look = rig.controls_at({std::numbers::pi / 2, 0}).look;
    const auto restored = rig.view(orbit_camera, current_look);
    check(restored.arm_length_m > 3.95 && restored.arm_length_m <= 4, "Arm did not approach its configured length");

    rig.move_wall(-0.8);
    const auto reblocked = rig.view(orbit_camera, current_look);
    check(near(reblocked.arm_length_m, wall.arm_length_m), "A wall entering a recovered arm must retract it immediately");
    rig.clear_eye(reblocked);

    rig.move_wall(-0.38);
    const auto tight = rig.view(orbit_camera, current_look);
    check(tight.below_preferred_minimum && tight.arm_length_m < 0.035,
        "Preferred minimum arm length caused penetration in a narrow gap");
    rig.clear_eye(tight);
    rig.move_wall(-0.28);
    reject(orbit_camera.update(rig.host, rig.motor, rig.target, current_look, rig.next_view_id++, width, height),
        "E_CAMERA_OBSTRUCTED");
    rig.move_wall(-0.8);

    auto wrong_tick = current_look;
    --wrong_tick.owner.tick;
    reject(orbit_camera.update(rig.host, rig.motor, rig.target, wrong_tick, rig.next_view_id++, width, height),
        "E_CAMERA_TICK");
    auto wrong_owner = current_look;
    wrong_owner.owner.provider = {};
    reject(orbit_camera.update(rig.host, rig.motor, rig.target, wrong_owner, rig.next_view_id++, width, height),
        "E_CAMERA_CONTROL");

    const std::array no_physics_definitions{modules::RegisterModule_maha_dinput(), modules::RegisterModule_maha_dcontrol_dorbit()};
    modules::ModuleHost no_physics{no_physics_definitions};
    check(no_physics.start(std::array<std::string, 2>{"maha.input", "maha.control.orbit"}),
        "Missing-query scenario did not activate the orbit control");
    auto hosted_orbit = current_look;
    hosted_orbit.owner.provider = no_physics.owner_of("maha.control.orbit");
    reject(orbit_camera.update(no_physics, rig.motor, rig.target, hosted_orbit, rig.next_view_id++, width, height),
        "E_CAMERA_QUERY");

    modules::ModuleHost no_camera{rig.definitions};
    check(no_camera.start(std::array<std::string, 6>{"maha.assets", "maha.world", "maha.physics.jolt",
        "maha.input", "maha.control.orbit", "maha.move.character"}), "Orbit and physics could not start without a camera");
    hosted_orbit.owner.provider = no_camera.owner_of("maha.control.orbit");
    reject(orbit_camera.update(no_camera, rig.motor, rig.target, hosted_orbit, rig.next_view_id++, width, height),
        "E_CAMERA_PROVIDER");

    take(rig.motor.destroy(rig.target));
    reject(orbit_camera.update(rig.host, rig.motor, rig.target, current_look, rig.next_view_id++, width, height),
        "E_STALE_HANDLE");

    return {{"open_arm_m", open.arm_length_m}, {"wall_arm_m", wall.arm_length_m},
        {"ceiling_arm_m", ceiling.arm_length_m}, {"recovering_arm_m", recovering.arm_length_m},
        {"restored_arm_m", restored.arm_length_m}, {"reblocked_arm_m", reblocked.arm_length_m},
        {"tight_arm_m", tight.arm_length_m}, {"arena_shoulder", shoulder},
        {"wall_view_id", wall.view.sample.id}, {"wall_eye_m", vec(wall.view.description.position_m)},
        {"wall_aim_direction", vec(ray.unit_direction)}, {"ceiling_contact_m", vec(ceiling.obstruction->position)},
        {"occupied_pivot", "E_CAMERA_OBSTRUCTED"}, {"missing_provider", "E_CAMERA_QUERY"}, {"retired_target", "E_STALE_HANDLE"}};
}

}

int main(int argc, char** argv)
try {
    check(argc == 2 || argc == 3, "Expected third-person fixture path and optional report path");
    const auto trace = exercise(argv[1]);
    if (argc == 3) {
        std::ofstream report(argv[2], std::ios::binary | std::ios::trunc);
        report << trace.dump(2) << '\n';
        report.close();
        check(report.good(), "Failed to write the third-person query report");
    }
    std::cout << trace.dump() << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
