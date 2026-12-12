#include "engine/input/actions.hpp"
#include "engine/modules/module_host.hpp"
#include "modules/maha.aim.cursor_ground/cursor_ground.hpp"
#include "modules/maha.camera.top_down/top_down.hpp"
#include "modules/maha.move.character/motor.hpp"

#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dassets();
ModuleDefinition RegisterModule_maha_dworld();
ModuleDefinition RegisterModule_maha_dinput();
ModuleDefinition RegisterModule_maha_dcontrol_dtop_udown();
ModuleDefinition RegisterModule_maha_dphysics_djolt();
ModuleDefinition RegisterModule_maha_dmove_dcharacter();
ModuleDefinition RegisterModule_maha_dcamera_dtop_udown();
ModuleDefinition RegisterModule_maha_daim_dcursor_uground();
}

namespace {
using namespace maha;

void check(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<class T>
T take(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

bool near(double a, double b) { return std::abs(a - b) < 0.001; }

nlohmann::json coordinates(kernel::Vec3 value) { return {value.x, value.y, value.z}; }

}

int main(int argc, char** argv)
try {
    check(argc == 3, "Expected the character fixture and top-down report paths");
    using namespace modules;
    const std::array definitions{
        RegisterModule_maha_dassets(), RegisterModule_maha_dworld(), RegisterModule_maha_dinput(),
        RegisterModule_maha_dcontrol_dtop_udown(), RegisterModule_maha_dphysics_djolt(),
        RegisterModule_maha_dmove_dcharacter(), RegisterModule_maha_dcamera_dtop_udown(),
        RegisterModule_maha_daim_dcursor_uground()};
    const std::array<std::string, 8> active{
        "maha.assets", "maha.world", "maha.input", "maha.control.top_down", "maha.physics.jolt",
        "maha.move.character", "maha.camera.top_down", aim::cursor_ground_module};
    ModuleHost host{definitions};
    check(host.start(active), "The selected top-down camera modules could not start");
    movement::CharacterMotor motor;
    take(motor.open_candidate(argv[1]));
    const auto player = take(kernel::Uuid::parse("60000000-0000-4000-8000-000000000001"));
    const auto actor = take(motor.world()->resolve(player));
    take(motor.set_control_owner(actor, host.owner_of("maha.control.top_down")));

    input::ControlRoster controls;
    take(controls.replace(host, std::array{input::ControlScope{player, "maha.control.top_down", 5, true}}));
    input::ActionFrame frame;
    frame.focused = true;
    frame.tick = 1;
    frame.attack.pressed = true;
    frame.cursor = contracts::CursorSample{41, {480, 320}};
    const auto intents = take(controls.evaluate(host, player, frame, {}));
    take(motor.step(1, std::array{intents.move}));

    const camera::TopDownSettings settings;
    const auto shown = take(camera::make_top_down_view(host, motor, actor, intents.look, settings, 12, 41, 960, 640));
    const auto close = take(camera::make_top_down_view(host, motor, actor, intents.look, settings, 0, 42, 960, 640));
    const auto far = take(camera::make_top_down_view(host, motor, actor, intents.look, settings, 100, 43, 960, 640));
    check(shown.view.sample.id == 41 && shown.view.description.target == actor
        && near(shown.distance_m, 12) && near(close.distance_m, settings.minimum_distance_m)
        && near(far.distance_m, settings.maximum_distance_m)
        && close.view.description.position_m.z < shown.view.description.position_m.z
        && far.view.description.position_m.z > shown.view.description.position_m.z,
        "Top-down zoom did not preserve the target and respect distance bounds");
    auto invalid_zoom = settings;
    invalid_zoom.minimum_distance_m = invalid_zoom.maximum_distance_m + 1;
    check(!camera::make_top_down_view(host, motor, actor, intents.look, invalid_zoom, 12, 44, 960, 640),
        "Inverted zoom limits were accepted");

    const auto hit = take(aim::cursor_ground_aim(host, motor, actor, intents.look.owner, frame, &shown.view.sample));
    check(hit.intent.view_sample_id == 41 && hit.intent.ray && hit.point_m && !hit.using_previous
        && hit.intent.attack_requested && near(hit.point_m->x, 1 / std::sqrt(3.0))
        && near(hit.point_m->y, 0) && near(hit.point_m->z, 0),
        "Recorded cursor did not produce the expected physical ground aim");
    const auto mismatch = take(aim::cursor_ground_aim(
        host, motor, actor, intents.look.owner, frame, &far.view.sample, {}, hit.point_m));
    check(!mismatch.intent.ray && !mismatch.point_m && !mismatch.intent.attack_requested,
        "Cursor was consumed using a different ViewSample");
    frame.ui_capture = true;
    const auto captured = take(aim::cursor_ground_aim(
        host, motor, actor, intents.look.owner, frame, &shown.view.sample, {}, hit.point_m));
    check(!captured.intent.ray && !captured.point_m && !captured.intent.attack_requested,
        "UI-captured input produced a ground aim");
    frame.ui_capture = false;

    const auto missed_view = take(camera::make_perspective_view({0, 0, 100}, 0, 0, {}, actor, 41, 960, 640));
    const auto missed = take(aim::cursor_ground_aim(
        host, motor, actor, intents.look.owner, frame, &missed_view.sample, {}, hit.point_m));
    check(missed.intent.ray && missed.using_previous && missed.point_m && !missed.intent.attack_requested
        && near(missed.point_m->x, hit.point_m->x), "Ground miss did not retain only the last display point");
    aim::CursorGroundSettings no_fallback;
    no_fallback.keep_last_valid = false;
    const auto cleared = take(aim::cursor_ground_aim(
        host, motor, actor, intents.look.owner, frame, &missed_view.sample, no_fallback, hit.point_m));
    check(!cleared.point_m && !cleared.intent.attack_requested, "Disabled fallback retained an old ground point");
    ModuleHost without_aim{definitions};
    check(without_aim.start(std::span{active}.first(active.size() - 1)), "Top-down camera did not start independently of aim");
    const auto inactive_aim = aim::cursor_ground_aim(without_aim, motor, actor, intents.look.owner, frame, &shown.view.sample);
    check(!inactive_aim && inactive_aim.error().code == "E_AIM_PROVIDER", "An unselected aim provider accepted the view sample");
    take(motor.destroy(actor));
    check(!camera::make_top_down_view(host, motor, actor, intents.look, settings, 12, 45, 960, 640),
        "Deleted target still produced a top-down view");

    const nlohmann::json evidence{
        {"status", "passed"}, {"aim_provider", aim::cursor_ground_module}, {"view_sample_id", shown.view.sample.id}, {"action_tick", frame.tick},
        {"cursor_px", {480, 320}}, {"zoom_m", {close.distance_m, shown.distance_m, far.distance_m}},
        {"ground_hit_m", coordinates(*hit.point_m)}, {"ground_ray", coordinates(hit.intent.ray->unit_direction)},
        {"attack_on_hit", hit.intent.attack_requested}, {"attack_on_miss", missed.intent.attack_requested},
        {"attack_when_ui_captures", captured.intent.attack_requested}};
    std::ofstream report(argv[2], std::ios::binary);
    report << evidence.dump(2) << '\n';
    check(static_cast<bool>(report), "Could not write top-down camera evidence");
    std::cout << "Top-down zoom, recorded cursor, Jolt ground hit and UI suppression passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
