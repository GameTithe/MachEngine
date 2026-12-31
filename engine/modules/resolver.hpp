#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "engine/modules/catalog.hpp"

namespace maha::modules {

struct CameraBindings {
    std::string_view camera;
    std::string_view control;
    std::string_view aim;
};

std::optional<CameraBindings> camera_binding_requirements(std::string_view provider);
Json resolve(const Catalog& catalog, const Json& project);
std::string sha256(std::string_view bytes);
std::string sha256_file(const std::filesystem::path& file);
void replace_file_atomically(const std::filesystem::path& path, std::string_view bytes);
void create_file_atomically(const std::filesystem::path& path, std::string_view bytes);
void publish_path_no_replace(const std::filesystem::path& source, const std::filesystem::path& destination);
void write_lock(const std::filesystem::path& path, const Json& lock);

} // namespace maha::modules
