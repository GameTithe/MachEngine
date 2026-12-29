#pragma once

#include <cstdint>
#include <string_view>

namespace maha::gameplay {

inline constexpr std::string_view luau_frame = "{ tick: number, health: number, cooldown_ticks: number, move_x: number, "
    "move_y: number, attack_pressed: boolean, attack_held: boolean, dash_pressed: boolean, interact_pressed: boolean }";
inline constexpr std::string_view luau_decision = "{ speed_scale: number, attack: boolean, dash: boolean, slash: boolean }";
inline constexpr std::string_view default_source = R"(--!strict
local function gameplay_update(frame: GameplayFrame): GameplayDecision
    return {speed_scale = 1, attack = frame.attack_pressed, dash = frame.dash_pressed, slash = false}
end

return {gameplay_update = gameplay_update}
)";

struct Frame {
    std::uint64_t tick{};
    std::uint32_t health{};
    std::uint64_t cooldown_ticks{};
    double move_x{}, move_y{};
    bool attack_pressed{}, attack_held{}, dash_pressed{}, interact_pressed{};
};

struct Decision {
    double speed_scale{1};
    bool attack{}, dash{}, slash{};
};

}
