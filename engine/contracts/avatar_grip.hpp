#pragma once

#include <array>
#include <string_view>

namespace maha::contracts {

// presets/arena/combatant.gltf has a bent arm with a forward glove. Newly generated
// 1.8 m A-pose meshes use a resting grip instead. Both are editable in the scene.
inline constexpr std::string_view arena_avatar = "74000000-0000-4000-8000-000000000001";
inline constexpr std::array<double,4> default_weapon_rotation{0,0.3826834324,0,0.9238795325};
// The generated hand closes along +Y. The weapon mesh is authored along +Z.
inline constexpr std::array<double,4> animated_weapon_rotation{-0.7071067811865476,0,0,0.7071067811865476};
inline constexpr std::array<double,3> weapon_origin(std::string_view avatar)
{
    return avatar == arena_avatar ? std::array{0.375,0.32,0.925} : std::array{0.02,0.48,0.70};
}

}
