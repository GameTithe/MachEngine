#pragma once

#include "engine/contracts/game_intent.hpp"

namespace maha::modules { class ModuleHost; }

namespace maha::aim {

inline constexpr auto camera_ray_module = "maha.aim.camera_ray";
inline constexpr auto camera_ray_service = "aim.query.camera_ray";

kernel::Result<contracts::AimRay> center_view_ray(const modules::ModuleHost& host, const contracts::ViewSample& view);

}
