#pragma once

#include "engine/contracts/game_intent.hpp"

#include <array>
#include <compare>
#include <map>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>

namespace maha::modules {
class ModuleContext;
class ModuleHost;
}

namespace maha::input {

inline constexpr auto action_service = "input.actions";

enum class Device { keyboard, mouse, gamepad };
enum class Action { move, look, attack, dodge, interact };

struct ButtonState {
    bool held{};
    bool pressed{};
    bool released{};
};

struct ActionFrame {
    std::uint64_t tick{};
    bool focused{true};
    bool ui_capture{};
    contracts::AxisPair move;
    contracts::AxisPair look_radians;
    std::optional<contracts::CursorSample> cursor;
    ButtonState attack;
    ButtonState dodge;
    ButtonState interact;
};

class ActionMapper {
public:
    kernel::Result<void> configure(const nlohmann::json& mapping);
    kernel::Result<void> configure(const modules::ModuleHost& host, const nlohmann::json& mapping);
    kernel::Result<void> push(Device device, std::string_view control, double value);
    kernel::Result<void> record_cursor(contracts::CursorSample sample);
    void set_context(bool focused, bool ui_capture);
    kernel::Result<ActionFrame> next_tick(std::uint64_t tick);

private:
    struct Source {
        Device device;
        std::string control;
        auto operator<=>(const Source&) const = default;
    };

    struct Binding {
        Action action;
        contracts::AxisPair weight;
        bool transient{};
        double value{};
    };

    void release_held();
    void refresh_buttons();
    bool active() const { return focused_ && !ui_capture_; }

    std::map<Source, Binding> bindings_;
    std::array<ButtonState, 3> buttons_{};
    std::optional<std::uint64_t> last_tick_;
    std::optional<contracts::CursorSample> cursor_;
    double move_dead_zone_{};
    double look_dead_zone_{};
    double mouse_rad_per_pixel_{};
    double pad_rad_per_second_{};
    bool focused_{true};
    bool ui_capture_{};
};

enum class ControlMode { look, orbit, top_down };

void register_control_service(modules::ModuleContext& context, ControlMode mode);

struct ControlScope {
    kernel::Uuid player;
    std::string_view provider;
    double speed_mps{5.0};
    bool world_aligned{};
};

struct ControlAssignment {
    kernel::Uuid player;
    kernel::OwnerToken owner;
    ControlMode mode{};
    double speed_mps{5.0};
    bool world_aligned{};
};

struct Orientation {
    double yaw_rad{};
    double pitch_rad{};
};

class ControlRoster {
public:
    kernel::Result<void> replace(std::span<const ControlAssignment> assignments);
    kernel::Result<void> replace(const modules::ModuleHost& host, std::span<const ControlScope> scopes);
    kernel::Result<contracts::ControlIntents> evaluate(
        const kernel::Uuid& player, kernel::OwnerToken owner, const ActionFrame& frame,
        Orientation orientation, const contracts::ViewSample* recorded_view = nullptr) const;
    kernel::Result<contracts::ControlIntents> evaluate(
        const modules::ModuleHost& host, const kernel::Uuid& player, const ActionFrame& frame,
        Orientation orientation, const contracts::ViewSample* recorded_view = nullptr) const;

private:
    std::map<std::array<std::uint8_t, 16>, ControlAssignment> assignments_;
};

nlohmann::json selected_luau_metadata(std::span<const std::string> selected_modules);

}
