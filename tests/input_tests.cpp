#include "engine/input/actions.hpp"
#include "engine/modules/module_host.hpp"

#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace maha::modules {
ModuleDefinition RegisterModule_maha_dinput();
ModuleDefinition RegisterModule_maha_dcontrol_dlook();
ModuleDefinition RegisterModule_maha_dcontrol_dorbit();
ModuleDefinition RegisterModule_maha_dcontrol_dtop_udown();
}

namespace {

using namespace maha;
using namespace maha::input;
using nlohmann::json;

void check(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

bool near(double a, double b) { return std::abs(a - b) < 1e-12; }

json read(const char* path)
{
    std::ifstream file(path);
    check(file.good(), "input fixture could not be read");
    return json::parse(file);
}

Device device(const json& value)
{
    if (value == "keyboard") return Device::keyboard;
    if (value == "mouse") return Device::mouse;
    if (value == "gamepad") return Device::gamepad;
    throw std::runtime_error("invalid replay input");
}

void replay(const json& mapping, const json& fixture)
{
    const auto& sight = fixture.at("view");
    const contracts::ViewSample view{sight.at("id"), sight.at("width"), sight.at("height"), kernel::Mat4::identity()};
    const auto player = kernel::Uuid::generate();
    const kernel::OwnerToken owner{1};
    const ControlAssignment scope{player, owner, ControlMode::top_down, 5, true};
    ControlRoster roster;
    check(roster.replace(std::array{scope}).has_value(), "replay control owner was rejected");
    for (const auto& run : fixture.at("runs")) {
        ActionMapper mapper;
        check(mapper.configure(mapping).has_value(), "valid mapping rejected");
        for (const auto& event : run.at("events")) {
            check(mapper.push(device(event[0]), event[1].get<std::string>(), event[2].get<double>()).has_value(),
                "device replay event was rejected");
        }
        const auto& pixel = sight.at("cursor");
        check(mapper.record_cursor({view.id, {pixel[0], pixel[1]}}).has_value(), "recorded view was rejected");
        const auto tick = run["action_ticks"][0].get<std::uint64_t>();
        const auto frame = mapper.next_tick(tick).value();
        const auto& expected = run.at("expected");
        check(near(frame.move.x, expected["move"][0]) && near(frame.move.y, expected["move"][1])
              && near(std::hypot(frame.move.x, frame.move.y), 1), "movement controls did not normalize equally");
        check(near(frame.look_radians.x, expected["look"][0]) && near(frame.look_radians.y, expected["look"][1]),
            "look sensitivity did not map device to radians");
        check(frame.attack.held && frame.attack.pressed == expected["first_attack_pressed"],
            "replay did not produce the expected attack edge");
        const auto intents = roster.evaluate(player, owner, frame, {0.25, 0.1}, &view).value();
        const auto& controls = fixture.at("control_expected");
        check(intents.move.owner.tick == tick && intents.move.owner.provider == owner
            && near(intents.move.velocity_mps.x, controls.at("velocity_mps")[0])
            && near(intents.move.velocity_mps.y, controls.at("velocity_mps")[1])
            && near(intents.look.yaw_rad, controls.at("yaw_rad")), "recorded control intent changed");
        check(intents.aim.view_sample_id == view.id && intents.aim.attack_requested && intents.aim.ray
            && near(intents.aim.ray->origin_m.x, controls.at("aim_origin_m")[0])
            && near(intents.aim.ray->origin_m.y, controls.at("aim_origin_m")[1])
            && near(intents.aim.ray->unit_direction.z, 1), "recorded aim did not retain its ViewSample");
        check(!mapper.next_tick(tick), "engine consumed the same input tick twice");
        const auto next = mapper.next_tick(run["action_ticks"][1].get<std::uint64_t>()).value();
        check(next.attack.held && !next.attack.pressed && !next.attack.released, "pressed edge repeated on later tick");
    }
}

void device_edges(const json& mapping)
{
    ActionMapper mapper;
    check(mapper.configure(mapping).has_value(), "valid mapping rejected");
    check(mapper.push(Device::mouse, "LEFT", 1).has_value(), "mouse trigger failed");
    check(mapper.push(Device::gamepad, "X", 1).has_value(), "pad trigger failed");
    check(mapper.push(Device::mouse, "LEFT", 0).has_value(), "mouse release failed");
    auto first = mapper.next_tick(1).value();
    check(first.attack.held && first.attack.pressed && !first.attack.released,
        "releasing a second device dropped an action which was still held");
    check(mapper.push(Device::gamepad, "X", 0).has_value(), "pad release failed");
    auto released = mapper.next_tick(2).value();
    check(!released.attack.held && released.attack.released, "action release was not latched");
    check(!mapper.next_tick(3)->attack.released, "release edge repeated on later tick");

    check(mapper.push(Device::mouse, "LEFT", 1).has_value() &&
          mapper.push(Device::mouse, "LEFT", 0).has_value(), "quick click failed");
    const auto tap = mapper.next_tick(4).value();
    check(!tap.attack.held && tap.attack.pressed && tap.attack.released,
        "press and release in the same tick lost an edge");

    check(mapper.push(Device::keyboard, "W", 1).has_value(), "keyboard sample failed");
    auto broken = mapping;
    broken["bindings"][0]["action"] = "unknown";
    const auto rejected = mapper.configure(broken);
    check(!rejected && rejected.error().code == "E_INPUT_MAPPING" && mapper.next_tick(5)->move.x == 1,
        "bad mapping replaced the last valid mapping or active samples");
    broken = mapping;
    broken["bindings"].push_back(broken["bindings"][0]);
    check(!mapper.configure(broken), "duplicate device binding was accepted");

    check(mapper.push(Device::mouse, "LEFT", 1).has_value(), "mouse press failed");
    check(mapper.push(Device::mouse, "DX", 20).has_value(), "mouse delta failed");
    check(mapper.record_cursor({31, {40, 50}}).has_value(), "valid cursor sample rejected");
    mapper.set_context(false, false);
    const auto unfocused = mapper.next_tick(6).value();
    check(!unfocused.focused && unfocused.move.x == 0 && unfocused.look_radians.x == 0
          && !unfocused.attack.held && !unfocused.attack.pressed && unfocused.attack.released
          && !unfocused.cursor, "focus loss leaked old input into the new frame");
    check(mapper.push(Device::keyboard, "W", 1).has_value(), "unfocused sample returned an error");
    mapper.set_context(true, false);
    check(mapper.next_tick(7)->move.x == 0, "focus restoration reintroduced previously held input");

    check(mapper.push(Device::gamepad, "RX", 0.04).has_value(), "pad look sample failed");
    check(mapper.next_tick(8)->look_radians.x == 0, "look dead zone failed");
    check(!mapper.record_cursor({0, {1, 2}}), "cursor without a view sample ID was accepted");

    check(mapper.push(Device::gamepad, "LY", 1).has_value() &&
          mapper.push(Device::gamepad, "X", 1).has_value() &&
          mapper.record_cursor({32, {50, 60}}).has_value(), "could not prime UI capture test");
    mapper.set_context(true, true);
    check(mapper.push(Device::mouse, "DX", 10).has_value(), "captured sample returned an error");
    const auto captured = mapper.next_tick(9).value();
    check(captured.focused && captured.ui_capture && captured.move.x == 0 && captured.look_radians.x == 0 &&
          !captured.attack.held && !captured.attack.pressed && captured.attack.released && !captured.cursor,
        "UI capture leaked gameplay input");
    mapper.set_context(true, false);
    const auto resumed = mapper.next_tick(10).value();
    check(resumed.move.x == 0 && resumed.look_radians.x == 0 && !resumed.attack.held && !resumed.attack.released,
        "leaving UI capture reintroduced input or repeated a release");
}

void intent(const json& mapping)
{
    const auto player = kernel::Uuid::generate();
    const auto visitor = kernel::Uuid::generate();
    const kernel::OwnerToken first{1}, second{2};
    const ControlAssignment main_scope{player, first, ControlMode::top_down, 5, true};
    const ControlAssignment guest_scope{visitor, second, ControlMode::orbit, 5, false};
    ControlRoster roster;
    check(roster.replace(std::array{main_scope, guest_scope}).has_value(), "independent control scopes were rejected");
    auto duplicate = guest_scope;
    duplicate.player = player;
    const auto rejected = roster.replace(std::array{main_scope, duplicate});
    check(!rejected && rejected.error().code == "E_CONTROL_SCOPE", "duplicate control scope was accepted");

    ActionMapper mapper;
    check(mapper.configure(mapping).has_value(), "intent mapping failed");
    check(mapper.push(Device::keyboard, "W", 1).has_value() &&
          mapper.push(Device::mouse, "LEFT", 1).has_value() &&
          mapper.push(Device::mouse, "DX", 10).has_value() &&
          mapper.record_cursor({15, {100, 225}}).has_value(), "could not record intent actions");
    const auto frame = mapper.next_tick(20).value();
    const auto view = contracts::ViewSample{15, 400, 300, kernel::Mat4::identity()};
    auto mismatched_view = view;
    mismatched_view.id = 16;
    const auto top_down = roster.evaluate(player, first, frame, {std::numbers::pi / 2, -1}, &view).value();
    check(top_down.move.owner.player == player && top_down.move.owner.provider == first && top_down.move.owner.tick == 20
          && near(top_down.move.velocity_mps.x, 5) && near(top_down.move.velocity_mps.y, 0),
        "world-aligned movement lost tick, owner, or meters per second");
    check(top_down.aim.view_sample_id == 15 && top_down.aim.attack_requested && top_down.aim.ray
          && near(top_down.aim.ray->origin_m.x, -0.5) && near(top_down.aim.ray->origin_m.y, -0.5)
          && near(top_down.aim.ray->unit_direction.z, 1),
        "recorded cursor was not unprojected from its exact unjittered view sample");
    const auto wrong_view = roster.evaluate(player, first, frame, {}, &mismatched_view).value().aim;
    check(!wrong_view.ray && !wrong_view.attack_requested, "cursor was used with the wrong rendered view");
    check(!roster.evaluate(player, second, frame, {}, &view), "a different provider wrote player scope");

    const auto orbit = roster.evaluate(visitor, second, frame, {}, &view).value();
    check(near(orbit.look.yaw_rad, 0.1) && near(orbit.move.velocity_mps.x, 5 * std::cos(0.1))
          && near(orbit.move.velocity_mps.y, 5 * std::sin(0.1)) && orbit.aim.ray
          && near(orbit.aim.ray->origin_m.x, 0) && near(orbit.aim.ray->origin_m.y, 0),
        "orbit did not use look radians and camera-relative movement");
    const ControlAssignment look_scope{visitor, second, ControlMode::look, 5, false};
    check(roster.replace(std::array{main_scope, look_scope}).has_value(), "look provider could not claim scope");
    const auto look = roster.evaluate(visitor, second, frame, {0, 10}, &view).value();
    check(look.look.pitch_rad < std::numbers::pi / 2 && near(look.look.yaw_rad, 0.1),
        "look provider failed to clamp pitch or apply yaw");

    auto captured = frame;
    captured.ui_capture = true;
    const auto blocked = roster.evaluate(player, first, captured, {}, &view).value();
    check(!blocked.aim.ray && !blocked.aim.attack_requested && blocked.move.velocity_mps.x == 0,
        "UI-captured frame generated gameplay intents");

    const auto types = selected_luau_metadata(std::array<std::string, 2>{"maha.input", "maha.control.orbit"});
    check(types.size() == 2 && types[0]["types"].contains("ActionFrame") && types[1]["module"] == "maha.control.orbit"
          && types[1]["types"].contains("AimIntent"), "input metadata exposed an unselected control module");
}

void hosted_controls(const json& mapping)
{
    using namespace maha::modules;
    const std::array modules{
        RegisterModule_maha_dinput(), RegisterModule_maha_dcontrol_dlook(),
        RegisterModule_maha_dcontrol_dorbit(), RegisterModule_maha_dcontrol_dtop_udown()};
    const std::array<std::string, 4> order{
        "maha.input", "maha.control.look", "maha.control.orbit", "maha.control.top_down"};
    ModuleHost host{modules};
    const auto player = kernel::Uuid::generate();
    const ControlScope look{player, "maha.control.look"};
    const ControlScope orbit{player, "maha.control.orbit"};
    const ControlScope top_down{player, "maha.control.top_down", 5, true};
    ActionMapper mapper;
    ControlRoster roster;
    check(!mapper.configure(host, mapping) && !roster.replace(host, std::array{look}),
        "unstarted modules provided action mapping or owned an intent");
    check(host.start(order) && mapper.configure(host, mapping).has_value(), "selected input did not start");
    check(mapper.push(Device::keyboard, "W", 1).has_value()
        && mapper.push(Device::mouse, "DX", 5).has_value()
        && mapper.record_cursor({31, {100, 225}}).has_value(), "could not record hosted frame");
    const auto frame = mapper.next_tick(1).value();
    const contracts::ViewSample view{31, 400, 300, kernel::Mat4::identity()};

    for (const auto& scope : {look, orbit, top_down}) {
        check(roster.replace(host, std::array{scope}).has_value(), "could not bind a selected control provider");
        const auto result = roster.evaluate(host, player, frame, {}, &view).value();
        check(result.move.owner.provider == host.owner_of(scope.provider) && result.move.owner.tick == 1
            && result.aim.view_sample_id == view.id && result.aim.ray.has_value(),
            "typed control was not attributed to the active module and view");
    }
    check(!roster.replace(host, std::array{look, orbit}), "two active providers claimed the same player");
    const auto kept = roster.evaluate(host, player, frame, {}, &view).value();
    check(kept.move.owner.provider == host.owner_of(top_down.provider), "rejected claim replaced the last valid owner");

    host.stop();
    check(!roster.evaluate(host, player, frame, {}, &view), "stopped player owner still emitted an intent");
    check(host.start(order), "could not restart selected input modules");
    check(!roster.evaluate(host, player, frame, {}, &view), "previous module generation still owned the intent");
    check(roster.replace(host, std::array{top_down}).has_value() &&
        roster.evaluate(host, player, frame, {}, &view).has_value(), "new owner could not rebind after restart");
}

}

int main(int argc, char** argv)
{
    try {
        check(argc == 3, "mapping and replay paths are required");
        const auto mapping = read(argv[1]);
        replay(mapping, read(argv[2]));
        device_edges(mapping);
        intent(mapping);
        hosted_controls(mapping);
        std::cout << "Action replay, input ownership, focus/UI capture, and unjittered aim passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
