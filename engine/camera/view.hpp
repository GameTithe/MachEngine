#pragma once

#include "engine/contracts/game_intent.hpp"

#include <numbers>

namespace maha::camera {

enum class ProjectionKind { perspective };

struct PerspectiveLens {
    double vertical_fov_rad{std::numbers::pi / 3};
    double near_m{0.1};
    double far_m{200};
};

struct ViewDescription {
    kernel::Vec3 position_m;
    kernel::Quat rotation;
    ProjectionKind projection_kind{ProjectionKind::perspective};
    double vertical_fov_rad{};
    double near_m{};
    double far_m{};
    std::optional<kernel::Handle> target;
    std::uint64_t view_id{};
};

struct CameraView {
    ViewDescription description;
    contracts::ViewSample sample;
};

kernel::Vec3 forward_from_angles(double yaw_rad, double pitch_rad);
kernel::Result<CameraView> make_perspective_view(kernel::Vec3 position_m, double yaw_rad, double pitch_rad,
    const PerspectiveLens& lens, std::optional<kernel::Handle> target, std::uint64_t view_id,
    std::uint32_t width, std::uint32_t height);
kernel::Result<contracts::AimRay> view_ray(const contracts::ViewSample& view, contracts::AxisPair pixel);

}
