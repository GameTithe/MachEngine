#pragma once

#include "engine/contracts/game_intent.hpp"

namespace maha::input { struct ActionFrame; }
namespace maha::modules { class ModuleHost; }
namespace maha::movement { class CharacterMotor; }

namespace maha::aim {

inline constexpr auto cursor_ground_module = "maha.aim.cursor_ground";
inline constexpr auto cursor_ground_service = "aim.query.cursor_ground";

struct CursorGroundSettings {
    double max_distance_m{200};
    bool keep_last_valid{true};
};

struct GroundAim {
    contracts::AimIntent intent;
    std::optional<kernel::Vec3> point_m;
    bool using_previous{};
};

kernel::Result<GroundAim> cursor_ground_aim(const modules::ModuleHost& host,
    const movement::CharacterMotor& motor, kernel::Handle target, const contracts::IntentOwner& owner,
    const input::ActionFrame& frame, const contracts::ViewSample* recorded_view,
    const CursorGroundSettings& settings = {}, std::optional<kernel::Vec3> previous_point = {});

}
