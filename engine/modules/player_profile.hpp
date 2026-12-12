#pragma once

#include <string_view>

namespace maha::modules {

constexpr bool is_action_profile(std::string_view id) noexcept
{
    return id == "action.first_person.pbr" || id == "action.first_person.toon" ||
        id == "action.third_person.pbr" || id == "action.third_person.toon" ||
        id == "action.top_down.pbr" || id == "action.top_down.toon";
}

constexpr bool is_scene_profile(std::string_view id) noexcept
{
    return id == "foundation.primitive" || is_action_profile(id);
}

}
