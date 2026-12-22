#pragma once

#include "engine/modules/catalog.hpp"

#include <cmath>

namespace maha::commands {

inline constexpr double minimum_movement_speed = 0.01;
inline constexpr double maximum_movement_speed = 32.0;
inline constexpr double default_action_movement_speed = 5.0;
// Older projects without this setting already launch at 1 m/s, including action projects.
inline constexpr double fallback_movement_speed = 1.0;

inline bool valid_movement_speed(const modules::Json& value)
{
    if (!value.is_number()) return false;
    const auto speed = value.get<double>();
    return std::isfinite(speed) && speed >= minimum_movement_speed && speed <= maximum_movement_speed;
}

inline double configured_movement_speed(const modules::Json& settings)
{
    const auto speed = settings.find("movement_speed");
    if (speed == settings.end()) return fallback_movement_speed;
    if (!valid_movement_speed(*speed)) {
        throw modules::ValidationError("E_SETTINGS", "/settings/movement_speed", "Expected a number from 0.01 to 32 m/s");
    }
    return speed->get<double>();
}

}
