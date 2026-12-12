#pragma once

#include "engine/modules/catalog.hpp"

#include <filesystem>
#include <optional>
#include <string>

namespace maha::assets {

struct CookRequest {
    std::filesystem::path project;
    std::filesystem::path source;
    std::filesystem::path variants;
    std::optional<std::string> asset_id;
    std::optional<std::string> initial_asset_id;
    std::string style = "pbr";
    std::string target = "windows-x64";
};

modules::Json cook(const CookRequest& request);
modules::Json roundtrip_scene(const std::filesystem::path& project, const std::filesystem::path& source);

}
