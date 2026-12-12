#include "engine/input/actions.hpp"
#include "engine/modules/module_host.hpp"
#include "modules/maha.aim.camera_ray/camera_ray.hpp"
#include "modules/maha.camera.first_person/first_person.hpp"
#include "modules/maha.move.character/motor.hpp"

#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <type_traits>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dassets();
ModuleDefinition RegisterModule_maha_dworld();
ModuleDefinition RegisterModule_maha_dphysics_djolt();
ModuleDefinition RegisterModule_maha_dmove_dcharacter();
ModuleDefinition RegisterModule_maha_dinput();
ModuleDefinition RegisterModule_maha_dcontrol_dlook();
ModuleDefinition RegisterModule_maha_dcamera_dfirst_uperson();
ModuleDefinition RegisterModule_maha_daim_dcamera_uray();
}

namespace {

using namespace maha;
using kernel::Vec3;
using nlohmann::json;

constexpr std::string_view player_id = "60000000-0000-4000-8000-000000000001";
constexpr std::string_view look_module = "maha.control.look";
constexpr std::array<std::string_view, 8> module_ids{
    "maha.assets", "maha.world", "maha.physics.jolt", "maha.input", look_module,
    "maha.move.character", camera::first_person_module, aim::camera_ray_module,
};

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
void rejected(const kernel::Result<T>& result, std::string_view code)
{
    check(!result && result.error().code == code, code);
}

bool near(double left, double right) { return std::abs(left - right) <= 1e-8; }

bool near(Vec3 left, Vec3 right)
{
    return near(left.x, right.x) && near(left.y, right.y) && near(left.z, right.z);
}

json vector(Vec3 value) { return {value.x, value.y, value.z}; }

input::Device decode_device(std::string_view name)
{
    if (name == "keyboard") return input::Device::keyboard;
    if (name == "mouse") return input::Device::mouse;
    if (name == "gamepad") return input::Device::gamepad;
    throw std::runtime_error("Unexpected camera replay device");
}

json replay(const modules::ModuleHost& host, const std::filesystem::path& scene, const json& fixture, const json& run)
{
    movement::CharacterMotor motor;
    take(motor.open_candidate(scene));
    const auto player = take(kernel::Uuid::parse(player_id));
    const auto target = take(motor.world()->resolve(player));
    take(motor.set_control_owner(target, host.owner_of(look_module)));
    input::ActionMapper actions;
    take(actions.configure(host, fixture.at("mapping")));
    input::ControlRoster controls;
    take(controls.replace(host, std::array{input::ControlScope{player, look_module, 5}}));
    input::Orientation orientation;
    const auto& samples = run.at("samples");
    const auto& expected = fixture.at("expected_angles_rad");
    check(!samples.empty() && samples.size() == expected.size(), "Camera replay must define expected angles for each tick");
    auto frames = json::array();
    const camera::FirstPersonSettings settings{};
    for (std::size_t index = 0; index < samples.size(); ++index) {
        const auto tick = static_cast<std::uint64_t>(index + 1);
        for (const auto& sample : samples[index]) {
            take(actions.push(decode_device(sample[0].get<std::string>()), sample[1].get<std::string>(), sample[2].get<double>()));
        }
        const auto frame = take(actions.next_tick(tick));
        const auto intents = take(controls.evaluate(host, player, frame, orientation));
        orientation = {intents.look.yaw_rad, intents.look.pitch_rad};
        const auto yaw = expected[index][0].get<double>();
        const auto pitch = expected[index][1].get<double>();
        check(near(orientation.yaw_rad, yaw) && near(orientation.pitch_rad, pitch), "Camera replay accumulated incorrect look angles");
        take(motor.step(tick, std::array{intents.move}));
        const auto view_id = 100 + tick;
        const auto first = take(camera::make_first_person_view(host, motor, target, intents.look, settings, view_id, 961, 641));
        const auto wide = take(camera::make_first_person_view(host, motor, target, intents.look, settings, view_id + 100, 1920, 480));
        const auto ray = take(aim::center_view_ray(host, first.view.sample));
        const auto wide_ray = take(aim::center_view_ray(host, wide.view.sample));
        const auto& view = first.view.description;
        const auto& visibility = first.visibility;
        const auto state = take(motor.state(target));
        const Vec3 expected_eye{state.foot_position.x, state.foot_position.y, state.foot_position.z + settings.eye_height_m};
        const Vec3 expected_direction{std::cos(yaw) * std::cos(pitch), std::sin(yaw) * std::cos(pitch), -std::sin(pitch)};
        const double horizontal = std::hypot(ray.unit_direction.x, ray.unit_direction.y);
        const Vec3 move_from_ray{5 * ray.unit_direction.x / horizontal, 5 * ray.unit_direction.y / horizontal, 0};
        check(view.target == target && view.view_id == view_id && first.view.sample.id == view_id,
            "First-person sample did not identify its camera and target");
        check(near(view.position_m, expected_eye), "First-person eye did not follow the completed tick's CharacterMotor foot");
        check(near(ray.unit_direction, expected_direction) && near(wide_ray.unit_direction, expected_direction),
            "Reticle ray disagreed with look angles or changed with aspect ratio");
        const auto rotation = take(kernel::local_matrix(kernel::Transform{.rotation = view.rotation}));
        const auto& forward = rotation.rows[0];
        check(near(ray.unit_direction, {forward[0], forward[1], forward[2]}), "ViewDescription rotation does not face the reticle ray");
        check(near(ray.origin_m, {expected_eye.x + view.near_m * ray.unit_direction.x,
            expected_eye.y + view.near_m * ray.unit_direction.y, expected_eye.z + view.near_m * ray.unit_direction.z}),
            "Reticle ray did not start on the current unjittered near plane");
        check(near(intents.move.velocity_mps, move_from_ray), "Movement basis and the reticle ray disagree");
        check(visibility.target == target && visibility.view_id == view_id && visibility.hide_head_for_owner
            && visibility.show_head_in_world && visibility.cast_head_shadow, "Head visibility leaked beyond its owner view");
        check(wide.visibility.view_id != visibility.view_id, "Visibility must follow the presented view identity");
        frames.push_back({{"tick", tick}, {"view_id", view_id}, {"yaw_rad", yaw}, {"pitch_rad", pitch},
            {"foot_m", vector(state.foot_position)}, {"eye_m", vector(view.position_m)}, {"move_mps", vector(intents.move.velocity_mps)},
            {"ray_origin_m", vector(ray.origin_m)}, {"ray_direction", vector(ray.unit_direction)},
            {"owner_head_hidden", visibility.hide_head_for_owner}, {"world_head_visible", visibility.show_head_in_world},
            {"head_shadow", visibility.cast_head_shadow}});
    }
    return frames;
}

json validate_ownership(modules::ModuleHost& host, std::span<const std::string> selection, const std::filesystem::path& scene)
{
    movement::CharacterMotor motor;
    take(motor.open_candidate(scene));
    const auto player = take(kernel::Uuid::parse(player_id));
    const auto target = take(motor.world()->resolve(player));
    const auto owner = host.owner_of(look_module);
    take(motor.set_control_owner(target, owner));
    take(motor.step(1));
    const contracts::LookIntent look{{player, owner, 1}, 4 * std::numbers::pi + 0.25, 4.0};
    const camera::FirstPersonSettings settings{};
    const auto sample = [&](kernel::Handle entity, const contracts::LookIntent& intent) {
        return camera::make_first_person_view(host, motor, entity, intent, settings, 3, 961, 641);
    };
    const auto clamped = take(sample(target, look));
    const auto ray = take(aim::center_view_ray(host, clamped.view.sample));
    constexpr double pitch_limit = std::numbers::pi / 2.0 - 0.01;
    check(near(ray.unit_direction, camera::forward_from_angles(0.25, pitch_limit)), "Look angles were not normalized and clamped");
    auto invalid = look;
    invalid.owner.provider = host.owner_of(camera::first_person_module);
    rejected(sample(target, invalid), "E_CAMERA_OWNER");
    invalid = look;
    invalid.owner.player = take(kernel::Uuid::parse("60000000-0000-4000-8000-000000000002"));
    rejected(sample(target, invalid), "E_CAMERA_OWNER");
    invalid = look;
    invalid.owner.tick = 0;
    rejected(sample(target, invalid), "E_CAMERA_TICK");
    invalid = look;
    invalid.pitch_rad = std::numeric_limits<double>::infinity();
    rejected(sample(target, invalid), "E_CAMERA_ANGLES");
    check(!camera::make_first_person_view(host, motor, target, look, settings, 3, 0, 641), "Zero-width viewport has a valid camera");
    take(motor.destroy(target));
    const auto deleted = sample(target, look);
    rejected(deleted, "E_STALE_HANDLE");
    take(motor.open_candidate(scene));
    const auto reopened = take(motor.world()->resolve(player));
    check(reopened.epoch != target.epoch, "Reopened scene did not get a new World epoch");
    const auto wrong_world = sample(target, look);
    rejected(wrong_world, "E_STALE_HANDLE");
    host.stop();
    rejected(sample(reopened, look), "E_CAMERA_PROVIDER");
    rejected(aim::center_view_ray(host, clamped.view.sample), "E_AIM_PROVIDER");
    check(host.start(selection), "Camera providers could not restart");
    const auto retired_owner = sample(reopened, look);
    rejected(retired_owner, "E_CAMERA_OWNER");
    return {{"clamped_direction", vector(ray.unit_direction)}, {"deleted_target", deleted.error().code},
        {"old_world_target", wrong_world.error().code}, {"retired_look_owner", retired_owner.error().code}};
}

}

int main(int argc, char** argv)
try {
    check(argc == 4, "Character scene, replay fixture and report paths are required");
    const auto scene = std::filesystem::path(argv[1]);
    std::ifstream input(argv[2], std::ios::binary);
    check(static_cast<bool>(input), "First-person replay fixture could not be opened");
    const auto fixture = json::parse(input);
    check(fixture.at("schema_version") == 1, "Invalid camera replay schema");
    const std::array definitions{
        modules::RegisterModule_maha_dassets(), modules::RegisterModule_maha_dworld(),
        modules::RegisterModule_maha_dphysics_djolt(), modules::RegisterModule_maha_dinput(),
        modules::RegisterModule_maha_dcontrol_dlook(), modules::RegisterModule_maha_dmove_dcharacter(),
        modules::RegisterModule_maha_dcamera_dfirst_uperson(), modules::RegisterModule_maha_daim_dcamera_uray(),
    };
    const std::vector<std::string> selection(module_ids.begin(), module_ids.end());
    modules::ModuleHost host{definitions};
    check(host.start(selection), "First-person camera graph did not start");
    auto runs = json::object();
    for (const auto& run : fixture.at("runs")) {
        runs[run.at("name").get<std::string>()] = replay(host, scene, fixture, run);
    }
    const auto& keyboard = runs.at("keyboard_mouse");
    const auto& pad = runs.at("gamepad");
    for (std::size_t index = 0; index < keyboard.size(); ++index) {
        for (const auto component : {"move_mps", "ray_direction", "eye_m"}) {
            for (int axis = 0; axis < 3; ++axis) {
                check(near(keyboard[index][component][axis].get<double>(), pad[index][component][axis].get<double>()),
                    "Mouse and gamepad replays disagree");
            }
        }
    }
    const auto ownership = validate_ownership(host, selection, scene);
    std::ofstream output(argv[3], std::ios::binary);
    output << json{{"status", "passed"}, {"tick_rate", 60}, {"module_ids", selection}, {"replay", runs},
        {"ownership", ownership}}.dump(2) << '\n';
    check(static_cast<bool>(output), "Could not write first-person camera evidence");
    std::cout << "First-person eye, movement, center ray and ownership contracts passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
