#pragma once

#include "engine/camera/view.hpp"

namespace maha::modules { class ModuleHost; }
namespace maha::movement { class CharacterMotor; }

namespace maha::camera {

inline constexpr std::string_view top_down_module = "maha.camera.top_down";
inline constexpr std::string_view top_down_camera_service = "camera.strategy.top_down";

struct TopDownSettings {
    PerspectiveLens lens;
    double pitch_rad{std::numbers::pi / 3};
    double pivot_height_m{1.0};
    double minimum_distance_m{4.0};
    double maximum_distance_m{24.0};
};

struct TopDownView {
    CameraView view;
    double distance_m{};
};

kernel::Result<TopDownView> make_top_down_view(const modules::ModuleHost& host,
    const movement::CharacterMotor& motor, kernel::Handle target, const contracts::LookIntent& look,
    const TopDownSettings& settings, double requested_distance_m, std::uint64_t view_id,
    std::uint32_t width, std::uint32_t height);

}
