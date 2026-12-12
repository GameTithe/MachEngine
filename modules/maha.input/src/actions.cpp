#include "engine/input/actions.hpp"
#include "engine/kernel/fixed_clock.hpp"
#include "engine/modules/module_host.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <vector>

namespace maha::input {
namespace {

using contracts::AxisPair;
using kernel::Diagnostic;
using nlohmann::json;

std::unexpected<Diagnostic> failure(std::string code, std::string message, std::string path = {})
{
    return std::unexpected(Diagnostic{std::move(code), std::move(message), std::move(path)});
}

enum class Shape { unknown, button, axis, delta };

struct ControlProvider {
    ControlMode mode;
    std::string_view module;
    std::string_view service;
};

constexpr std::array control_providers{
    ControlProvider{ControlMode::look, "maha.control.look", "control.intent.look"},
    ControlProvider{ControlMode::orbit, "maha.control.orbit", "control.intent.orbit"},
    ControlProvider{ControlMode::top_down, "maha.control.top_down", "control.intent.top_down"},
};

bool active_input(const modules::ModuleHost& host)
{
    const auto owner = host.owner_of("maha.input");
    return owner && host.invoke(owner, action_service);
}

bool listed(std::string_view key, std::initializer_list<std::string_view> choices)
{
    return std::ranges::find(choices, key) != choices.end();
}

Shape shape(Device device, std::string_view control)
{
    switch (device) {
    case Device::keyboard:
        return listed(control, {"W", "A", "S", "D", "UP", "DOWN", "LEFT", "RIGHT", "SPACE", "SHIFT", "E"})
            ? Shape::button : Shape::unknown;
    case Device::mouse:
        if (listed(control, {"DX", "DY"})) return Shape::delta;
        return listed(control, {"LEFT", "RIGHT", "MIDDLE"}) ? Shape::button : Shape::unknown;
    case Device::gamepad:
        if (listed(control, {"LX", "LY", "RX", "RY"})) return Shape::axis;
        return listed(control, {"A", "B", "X", "Y", "LB", "RB", "START"}) ? Shape::button : Shape::unknown;
    }
    return Shape::unknown;
}

std::optional<Device> parse_device(std::string_view name)
{
    if (name == "keyboard") return Device::keyboard;
    if (name == "mouse") return Device::mouse;
    if (name == "gamepad") return Device::gamepad;
    return std::nullopt;
}

std::optional<Action> parse_action(std::string_view name)
{
    if (name == "move") return Action::move;
    if (name == "look") return Action::look;
    if (name == "attack") return Action::attack;
    if (name == "dodge") return Action::dodge;
    if (name == "interact") return Action::interact;
    return std::nullopt;
}

bool digital(Action action) { return action >= Action::attack; }
std::size_t button_index(Action action)
{
    return static_cast<std::size_t>(action) - static_cast<std::size_t>(Action::attack);
}

bool has_fields(const json& object, std::initializer_list<std::string_view> keys)
{
    return object.is_object() && object.size() == keys.size() &&
        std::ranges::all_of(keys, [&](auto key) { return object.contains(key); });
}

bool finite(AxisPair pair) { return std::isfinite(pair.x) && std::isfinite(pair.y); }

AxisPair direction(AxisPair vector, double dead_zone)
{
    const auto magnitude = std::hypot(vector.x, vector.y);
    if (magnitude <= dead_zone) return {};
    const auto scale = (std::min(magnitude, 1.0) - dead_zone) / ((1.0 - dead_zone) * magnitude);
    return {scale * vector.x, scale * vector.y};
}

bool valid_sample(Shape type, double value)
{
    if (!std::isfinite(value)) return false;
    switch (type) {
    case Shape::button: return value == 0 || value == 1;
    case Shape::axis: return value >= -1 && value <= 1;
    case Shape::delta: return std::abs(value) <= 1'000'000;
    case Shape::unknown: return false;
    }
    return false;
}

std::optional<contracts::AimRay> unproject(const contracts::ViewSample& view, AxisPair pixel)
{
    if (view.id == 0 || view.width == 0 || view.height == 0 || !finite(pixel)
        || pixel.x < 0 || pixel.y < 0 || pixel.x > view.width || pixel.y > view.height) {
        return std::nullopt;
    }
    const auto inverse = kernel::inverse(view.unjittered_view_projection);
    if (!inverse) return std::nullopt;
    const double x = 2.0 * pixel.x / view.width - 1.0;
    const double y = 1.0 - 2.0 * pixel.y / view.height;
    const auto a = kernel::Vec4{x, y, 0, 1} * *inverse;
    const auto b = kernel::Vec4{x, y, 1, 1} * *inverse;
    if (!std::isfinite(a.w) || !std::isfinite(b.w) || a.w == 0 || b.w == 0) return std::nullopt;
    const kernel::Vec3 near{a.x / a.w, a.y / a.w, a.z / a.w};
    const kernel::Vec3 delta{b.x / b.w - near.x, b.y / b.w - near.y, b.z / b.w - near.z};
    const auto length = std::hypot(delta.x, delta.y, delta.z);
    if (length == 0 || !std::isfinite(length)) return std::nullopt;
    return contracts::AimRay{near, {delta.x / length, delta.y / length, delta.z / length}};
}

}

kernel::Result<void> ActionMapper::configure(const json& mapping)
{
    if (!has_fields(mapping, {"schema_version", "move_dead_zone", "look_dead_zone",
                            "mouse_rad_per_pixel", "pad_rad_per_second", "bindings"})
        || !mapping["schema_version"].is_number_integer() || mapping["schema_version"] != 1
        || !mapping["bindings"].is_array() || mapping["bindings"].empty()
        || mapping["bindings"].size() > 128) {
        return failure("E_INPUT_MAPPING", "Invalid action mapping format", "/");
    }
    for (const auto key : {"move_dead_zone", "look_dead_zone", "mouse_rad_per_pixel", "pad_rad_per_second"}) {
        const auto& value = mapping[key];
        if (!value.is_number() || !std::isfinite(value.get<double>())) {
            return failure("E_INPUT_MAPPING", "Expected finite input setting", std::string("/") + key);
        }
    }
    const auto move_dead_zone = mapping["move_dead_zone"].get<double>();
    const auto look_dead_zone = mapping["look_dead_zone"].get<double>();
    const auto mouse_sensitivity = mapping["mouse_rad_per_pixel"].get<double>();
    const auto pad_sensitivity = mapping["pad_rad_per_second"].get<double>();
    if (move_dead_zone < 0 || move_dead_zone >= 1 || look_dead_zone < 0 || look_dead_zone >= 1
        || mouse_sensitivity < 0 || mouse_sensitivity > 10 || pad_sensitivity < 0 || pad_sensitivity > 100) {
        return failure("E_INPUT_MAPPING", "Input dead zone or sensitivity is out of range", "/");
    }
    std::map<Source, Binding> prepared;
    for (std::size_t i = 0; i < mapping["bindings"].size(); ++i) {
        const auto& item = mapping["bindings"][i];
        const auto path = "/bindings/" + std::to_string(i);
        if (!has_fields(item, {"device", "control", "action", "weight"})
            || !item["device"].is_string() || !item["control"].is_string() || !item["action"].is_string()
            || !item["weight"].is_array() || item["weight"].size() != 2
            || !item["weight"][0].is_number() || !item["weight"][1].is_number()) {
            return failure("E_INPUT_MAPPING", "Invalid action binding fields", path);
        }
        const auto device = parse_device(item["device"].get_ref<const std::string&>());
        const auto action = parse_action(item["action"].get_ref<const std::string&>());
        const auto control = item["control"].get<std::string>();
        const auto physical = device ? shape(*device, control) : Shape::unknown;
        if (physical == Shape::unknown || !action || (digital(*action) && physical != Shape::button)
            || (*action == Action::move && physical == Shape::delta)) {
            return failure("E_INPUT_MAPPING", "Unregistered action or incompatible input source", path);
        }
        const AxisPair weight{item["weight"][0].get<double>(), item["weight"][1].get<double>()};
        if (!finite(weight) || std::abs(weight.x) > 1 || std::abs(weight.y) > 1
            || (digital(*action) && (weight.x != 1 || weight.y != 0))) {
            return failure("E_INPUT_MAPPING", "Invalid binding weight", path + "/weight");
        }
        if (!prepared.emplace(Source{*device, control}, Binding{*action, weight, physical == Shape::delta}).second) {
            return failure("E_INPUT_MAPPING", "Input source has more than one binding", path);
        }
    }
    release_held();
    bindings_.swap(prepared);
    move_dead_zone_ = move_dead_zone;
    look_dead_zone_ = look_dead_zone;
    mouse_rad_per_pixel_ = mouse_sensitivity;
    pad_rad_per_second_ = pad_sensitivity;
    return {};
}

kernel::Result<void> ActionMapper::configure(const modules::ModuleHost& host, const json& mapping)
{
    if (!active_input(host)) return failure("E_INPUT_PROVIDER", "Input module is not active", "maha.input");
    return configure(mapping);
}

kernel::Result<void> ActionMapper::push(Device device, std::string_view control, double value)
{
    const auto physical = shape(device, control);
    const auto found = bindings_.find(Source{device, std::string(control)});
    if (!valid_sample(physical, value)) {
        return failure("E_INPUT_SAMPLE", "Invalid device sample", std::string(control));
    }
    if (!active() || found == bindings_.end()) return {};
    auto& binding = found->second;
    if (binding.transient) {
        const auto combined = binding.value + value;
        if (!valid_sample(physical, combined)) {
            return failure("E_INPUT_SAMPLE", "Mouse delta exceeds the per-tick bound", std::string(control));
        }
        binding.value = combined;
    } else {
        binding.value = value;
    }
    if (digital(binding.action)) refresh_buttons();
    return {};
}

kernel::Result<void> ActionMapper::record_cursor(contracts::CursorSample sample)
{
    if (!finite(sample.pixel) || sample.view_sample_id == 0) {
        return failure("E_INPUT_SAMPLE", "Cursor sample must carry a valid last-presented view ID");
    }
    if (active()) cursor_ = sample;
    return {};
}

void ActionMapper::set_context(bool focused, bool ui_capture)
{
    const auto was_active = active();
    focused_ = focused;
    ui_capture_ = ui_capture;
    if (was_active && !active()) release_held();
}

kernel::Result<ActionFrame> ActionMapper::next_tick(std::uint64_t tick)
{
    if (last_tick_ && tick <= *last_tick_) return failure("E_INPUT_TICK", "Input frames require increasing tick IDs");
    last_tick_ = tick;
    AxisPair move{}, pad_move{}, mouse_look{}, pad_look{};
    for (auto& [source, binding] : bindings_) {
        AxisPair* axis{};
        if (binding.action == Action::move) axis = source.device == Device::gamepad ? &pad_move : &move;
        if (binding.action == Action::look) axis = binding.transient ? &mouse_look : &pad_look;
        if (axis) {
            axis->x += binding.value * binding.weight.x;
            axis->y += binding.value * binding.weight.y;
        }
        if (binding.transient) binding.value = 0;
    }
    pad_move = direction(pad_move, move_dead_zone_);
    pad_look = direction(pad_look, look_dead_zone_);
    const auto pad_radians = pad_rad_per_second_ / kernel::FixedClock::ticks_per_second;
    ActionFrame frame{
        tick, focused_, ui_capture_, direction({move.x + pad_move.x, move.y + pad_move.y}, 0),
        {mouse_look.x * mouse_rad_per_pixel_ + pad_look.x * pad_radians,
         mouse_look.y * mouse_rad_per_pixel_ + pad_look.y * pad_radians},
        cursor_, buttons_[0], buttons_[1], buttons_[2],
    };
    for (auto& button : buttons_) button.pressed = button.released = false;
    return frame;
}

void ActionMapper::release_held()
{
    for (auto& [source, binding] : bindings_) binding.value = 0;
    for (auto& button : buttons_) {
        button.released = button.released || button.held;
        button.held = button.pressed = false;
    }
    cursor_.reset();
}

void ActionMapper::refresh_buttons()
{
    std::array<bool, 3> new_states{};
    for (const auto& [source, binding] : bindings_) {
        if (digital(binding.action) && binding.value >= 0.5) new_states[button_index(binding.action)] = true;
    }
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        auto& button = buttons_[i];
        button.pressed = button.pressed || (!button.held && new_states[i]);
        button.released = button.released || (button.held && !new_states[i]);
        button.held = new_states[i];
    }
}

void register_control_service(modules::ModuleContext& context, ControlMode mode)
{
    const auto provider = std::ranges::find(control_providers, mode, &ControlProvider::mode);
    if (provider == control_providers.end()) throw std::invalid_argument("Unregistered control mode");
    context.service(std::string(provider->service), [cancellation = context.cancellation()] {
        if (cancellation.stop_requested()) throw std::logic_error("Control session has stopped");
    });
}

kernel::Result<void> ControlRoster::replace(std::span<const ControlAssignment> assignments)
{
    std::map<std::array<std::uint8_t, 16>, ControlAssignment> candidate;
    for (const auto& assignment : assignments) {
        if (!assignment.owner || assignment.mode < ControlMode::look || assignment.mode > ControlMode::top_down
            || !std::isfinite(assignment.speed_mps) || assignment.speed_mps < 0) {
            return failure("E_CONTROL_ASSIGNMENT", "Invalid provider ownership, mode or speed", assignment.player.str());
        }
        if (!candidate.try_emplace(assignment.player.bytes, assignment).second) {
            return failure("E_CONTROL_SCOPE", "More than one control provider in player scope", assignment.player.str());
        }
    }
    assignments_.swap(candidate);
    return {};
}

kernel::Result<void> ControlRoster::replace(const modules::ModuleHost& host, std::span<const ControlScope> scopes)
{
    if (!active_input(host)) return failure("E_INPUT_PROVIDER", "Input module is not active", "maha.input");
    std::vector<ControlAssignment> candidate;
    candidate.reserve(scopes.size());
    for (const auto& scope : scopes) {
        const auto provider = std::ranges::find(control_providers, scope.provider, &ControlProvider::module);
        if (provider == control_providers.end()) {
            return failure("E_CONTROL_PROVIDER", "Unregistered control provider", std::string(scope.provider));
        }
        const auto owner = host.owner_of(provider->module);
        if (!owner || !host.invoke(owner, provider->service)) {
            return failure("E_CONTROL_PROVIDER", "Selected control provider is not active", std::string(scope.provider));
        }
        candidate.push_back({scope.player, owner, provider->mode, scope.speed_mps, scope.world_aligned});
    }
    return replace(candidate);
}

kernel::Result<contracts::ControlIntents> ControlRoster::evaluate(
    const kernel::Uuid& player, kernel::OwnerToken owner, const ActionFrame& frame,
    Orientation orientation, const contracts::ViewSample* recorded_view) const
{
    const auto selected = assignments_.find(player.bytes);
    if (selected == assignments_.end() || owner != selected->second.owner) {
        return failure("E_CONTROL_SCOPE", "Control provider does not own player scope", player.str());
    }
    const auto& assignment = selected->second;
    if (!std::isfinite(orientation.yaw_rad) || !std::isfinite(orientation.pitch_rad)
        || !finite(frame.move) || !finite(frame.look_radians)) {
        return failure("E_CONTROL_INPUT", "Invalid action frame or orientation", player.str());
    }
    const bool active = frame.focused && !frame.ui_capture;
    const bool top_down = assignment.mode == ControlMode::top_down;
    const auto delta = active && !top_down ? frame.look_radians : AxisPair{};
    const auto yaw = std::remainder(orientation.yaw_rad + delta.x, 2 * std::numbers::pi);
    constexpr double pitch_limit = std::numbers::pi / 2 - 0.01;
    const auto pitch = std::clamp(orientation.pitch_rad + delta.y, -pitch_limit, pitch_limit);
    if (!std::isfinite(yaw) || !std::isfinite(pitch)) return failure("E_CONTROL_INPUT", "Invalid resulting orientation");

    const contracts::IntentOwner intent_owner{player, owner, frame.tick};
    contracts::ControlIntents intents{
        {intent_owner, {}}, {intent_owner, yaw, pitch}, {intent_owner, 0, std::nullopt, false},
    };
    if (!active) return intents;
    const auto move = direction(frame.move, 0);
    const auto basis_yaw = top_down && assignment.world_aligned ? 0.0 : yaw;
    const auto cosine = std::cos(basis_yaw), sine = std::sin(basis_yaw);
    intents.move.velocity_mps = {
        assignment.speed_mps * (cosine * move.x - sine * move.y),
        assignment.speed_mps * (sine * move.x + cosine * move.y),
        0,
    };
    if (recorded_view) {
        std::optional<AxisPair> pixel;
        if (!top_down) {
            pixel = AxisPair{recorded_view->width / 2.0, recorded_view->height / 2.0};
        } else if (frame.cursor && frame.cursor->view_sample_id == recorded_view->id) {
            pixel = frame.cursor->pixel;
        }
        if (pixel) {
            intents.aim.view_sample_id = recorded_view->id;
            intents.aim.ray = unproject(*recorded_view, *pixel);
            intents.aim.attack_requested = intents.aim.ray.has_value() && frame.attack.pressed;
        }
    }
    return intents;
}

kernel::Result<contracts::ControlIntents> ControlRoster::evaluate(
    const modules::ModuleHost& host, const kernel::Uuid& player, const ActionFrame& frame,
    Orientation orientation, const contracts::ViewSample* recorded_view) const
{
    const auto selected = assignments_.find(player.bytes);
    if (selected == assignments_.end()) return failure("E_CONTROL_SCOPE", "Player has no control owner", player.str());
    const auto& assignment = selected->second;
    const auto provider = std::ranges::find(control_providers, assignment.mode, &ControlProvider::mode);
    if (provider == control_providers.end() || host.owner_of(provider->module) != assignment.owner ||
        !host.invoke(assignment.owner, provider->service)) {
        return failure("E_CONTROL_SCOPE", "Control owner is no longer active", player.str());
    }
    return evaluate(player, assignment.owner, frame, orientation, recorded_view);
}

json selected_luau_metadata(std::span<const std::string> selected_modules)
{
    json result = json::array();
    for (auto module : {"maha.input", "maha.control.look", "maha.control.orbit", "maha.control.top_down"}) {
        if (std::ranges::find(selected_modules, module) == selected_modules.end()) continue;
        if (std::string_view(module) == "maha.input") {
            result.push_back({{"module", module}, {"types", {
                {"ActionFrame", "{tick: number, focused: boolean, uiCapture: boolean, move: {x: number, y: number}, "
                                "lookRadians: {x: number, y: number}, cursor: {viewSampleId: number, x: number, y: number}?, "
                                "attack: {held: boolean, pressed: boolean, released: boolean}, dodge: {held: boolean, pressed: boolean, released: boolean}, "
                                "interact: {held: boolean, pressed: boolean, released: boolean}}"},
            }}});
        } else {
            result.push_back({{"module", module}, {"types", {
                {"MoveIntent", "{tick: number, playerId: string, owner: string, velocityMps: {x: number, y: number, z: number}}"},
                {"LookIntent", "{tick: number, playerId: string, owner: string, yawRad: number, pitchRad: number}"},
                {"AimIntent", "{tick: number, playerId: string, owner: string, viewSampleId: number, "
                              "ray: {originM: {x: number, y: number, z: number}, unitDirection: {x: number, y: number, z: number}}?, "
                              "attackRequested: boolean}"},
            }}});
        }
    }
    return result;
}

}
