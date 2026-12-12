#pragma once

#include "engine/modules/catalog.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace maha::assets {

struct ImportedAsset {
    modules::Json document;
    std::string pixels;
    modules::Json dependencies;
};

ImportedAsset import_gltf(const std::filesystem::path& root, const std::filesystem::path& source,
    std::string_view bytes, const modules::Json& variants, std::string_view style);

std::string path_text(const std::filesystem::path& path);
std::filesystem::path project_file(const std::filesystem::path& root, const std::filesystem::path& file);
std::string read_file(const std::filesystem::path& file, std::uintmax_t limit);

}
