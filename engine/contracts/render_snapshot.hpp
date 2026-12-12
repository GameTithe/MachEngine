#pragma once

#include "engine/kernel/kernel.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace maha::contracts {

inline constexpr std::string_view cube_mesh = "builtin.cube";
inline constexpr std::string_view triangle_mesh = "builtin.triangle";

struct DrawInstance {
    std::string mesh;
    kernel::Mat4 world = kernel::Mat4::identity();
    std::array<float, 4> color{1, 1, 1, 1};
};

struct RenderSnapshot {
    std::vector<DrawInstance> draws;
    kernel::Mat4 view_projection = kernel::Mat4::identity();
    std::uint64_t tick{};
    std::uint64_t world_epoch{};
    std::uint64_t project_revision{};
};

}
