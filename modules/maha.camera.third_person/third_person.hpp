#pragma once

#include "engine/camera/view.hpp"
#include "engine/contracts/game_intent.hpp"
#include "engine/contracts/physics_query.hpp"

namespace maha::modules { class ModuleHost; }
namespace maha::movement { class CharacterMotor; }

namespace maha::camera {

struct ThirdPersonSettings {
    kernel::Vec3 pivot_offset_m{0, 0, 1.4};
    PerspectiveLens lens{};
    double arm_length_m{4};
    double minimum_arm_m{0.25};
    double collision_radius_m{0.15};
    double skin_m{0.02};
    double recovery_seconds{0.20};
};

struct ThirdPersonFrame {
    CameraView view;
    double arm_length_m;
    std::optional<contracts::physics::QueryHit> obstruction;
    bool below_preferred_minimum;
};

class ThirdPersonCamera {
public:
    explicit ThirdPersonCamera(ThirdPersonSettings settings = {});
    kernel::Result<ThirdPersonFrame> update(const modules::ModuleHost& host, const movement::CharacterMotor& motor,
        kernel::Handle target, const contracts::LookIntent& look, std::uint64_t view_id,
        std::uint32_t width, std::uint32_t height);

private:
    struct ArmState {
        kernel::Handle target;
        std::uint64_t tick;
        double length_m;
        double shoulder_m;
    };
    ThirdPersonSettings settings_;
    std::optional<ArmState> arm_;
};

}
