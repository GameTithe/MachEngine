#pragma once

#include "engine/modules/catalog.hpp"

#include <string>
#include <string_view>

namespace maha::assets {

enum class TextureRole { base_color, emissive, normal, metallic_roughness, occlusion };

modules::Json cook_texture(std::string_view encoded, std::string_view mime_type, TextureRole role,
    std::string_view source, std::string& pixels);

}
