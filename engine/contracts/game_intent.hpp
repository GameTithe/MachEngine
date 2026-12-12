#pragma once

#include "engine/kernel/kernel.hpp"

#include <cstdint>
#include <optional>

namespace maha::contracts {

struct AxisPair {
    double x{};
    double y{};
};

struct CursorSample {
    std::uint64_t view_sample_id{};
    AxisPair pixel;
};

struct ViewSample {
    std::uint64_t id{};
    std::uint32_t width{};
    std::uint32_t height{};
    kernel::Mat4 unjittered_view_projection = kernel::Mat4::identity();
};

struct IntentOwner {
    kernel::Uuid player;
    kernel::OwnerToken provider;
    std::uint64_t tick{};
};

struct MoveIntent {
    IntentOwner owner;
    kernel::Vec3 velocity_mps;
};

struct LookIntent {
    IntentOwner owner;
    double yaw_rad{};
    double pitch_rad{};
};

struct AimRay {
    kernel::Vec3 origin_m;
    kernel::Vec3 unit_direction;
};

struct AimIntent {
    IntentOwner owner;
    std::uint64_t view_sample_id{};
    std::optional<AimRay> ray;
    bool attack_requested{};
};

struct ControlIntents {
    MoveIntent move;
    LookIntent look;
    AimIntent aim;
};

}
