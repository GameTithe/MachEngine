#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace maha::contracts {

struct PrimitiveVertex { float x, y, z; };

struct PrimitiveMeshView {
    std::span<const PrimitiveVertex> vertices;
    std::span<const std::uint16_t> indices;
};

inline std::optional<PrimitiveMeshView> primitive_mesh(std::string_view id)
{
    static constexpr std::array cube_vertices{
        PrimitiveVertex{-0.5F, -0.5F, -0.5F}, PrimitiveVertex{-0.5F, 0.5F, -0.5F},
        PrimitiveVertex{-0.5F, 0.5F, 0.5F}, PrimitiveVertex{-0.5F, -0.5F, 0.5F},
        PrimitiveVertex{0.5F, -0.5F, -0.5F}, PrimitiveVertex{0.5F, 0.5F, -0.5F},
        PrimitiveVertex{0.5F, 0.5F, 0.5F}, PrimitiveVertex{0.5F, -0.5F, 0.5F},
    };
    static constexpr std::array<std::uint16_t, 36> cube_indices{
        0, 1, 2, 0, 2, 3, 4, 6, 5, 4, 7, 6, 0, 4, 5, 0, 5, 1,
        1, 5, 6, 1, 6, 2, 2, 6, 7, 2, 7, 3, 3, 7, 4, 3, 4, 0,
    };
    static constexpr std::array triangle_vertices{
        PrimitiveVertex{0, -0.62F, -0.42F}, PrimitiveVertex{0, 0.55F, -0.36F},
        PrimitiveVertex{0, -0.24F, 0.65F},
    };
    static constexpr std::array<std::uint16_t, 3> triangle_indices{0, 1, 2};

    if (id == "builtin.cube") return PrimitiveMeshView{cube_vertices, cube_indices};
    if (id == "builtin.triangle") return PrimitiveMeshView{triangle_vertices, triangle_indices};
    return std::nullopt;
}

}
