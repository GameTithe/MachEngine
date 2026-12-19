#pragma once

#include <array>
#include <algorithm>
#include <string_view>

namespace maha::modules {

inline constexpr std::array<std::string_view, 6> action_profiles{
    "action.first_person.pbr", "action.first_person.toon",
    "action.third_person.pbr", "action.third_person.toon",
    "action.top_down.pbr", "action.top_down.toon"};

constexpr bool is_action_profile(std::string_view id) noexcept
{
    return std::ranges::find(action_profiles, id) != action_profiles.end();
}

constexpr bool is_scene_profile(std::string_view id) noexcept
{
    return id == "foundation.primitive" || is_action_profile(id);
}

}
