#pragma once

#include "engine/kernel/kernel.hpp"

namespace maha::contracts::movement {

struct MotorSettings {
    double max_slope_radians = 0.7853981633974483;
    double step_height = 0.3;
    double ground_snap_distance = 0.2;
};

struct AuthoredMotor {
    kernel::Uuid entity;
    MotorSettings settings;
    double radius_m;
    double height_m;
};

enum class GroundState { on_ground, on_steep_ground, not_supported, in_air };

struct CharacterState {
    kernel::Handle entity;
    kernel::Vec3 foot_position;
    kernel::Vec3 velocity_mps;
    GroundState ground_state{GroundState::in_air};
    std::uint64_t tick{};
};

}
