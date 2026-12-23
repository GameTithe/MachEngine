#pragma once

#include "engine/assets/ready.hpp"

#include <filesystem>
#include <functional>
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

struct ReimportRequest {
    std::filesystem::path project;
    std::filesystem::path source;
    std::optional<std::string> asset_id;
    std::optional<std::filesystem::path> variants;
    std::optional<std::string> style;
    std::optional<std::string> target;
    std::optional<std::string> expected_key;
    std::optional<std::string> expected_source;
    std::optional<std::string> expected_variants;
};

using CookValidator = std::function<void(const ReadyAsset&)>;

modules::Json cook(const CookRequest& request);
modules::Json list_cooked_assets(const std::filesystem::path& project);
modules::Json reimport(const ReimportRequest& request, const CookValidator& validate);
modules::Json roundtrip_scene(const std::filesystem::path& project, const std::filesystem::path& source);

}
