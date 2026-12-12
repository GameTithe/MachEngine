#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "engine/modules/catalog.hpp"

namespace maha::modules {

Json resolve(const Catalog& catalog, const Json& project);
std::string sha256(std::string_view bytes);
void replace_file_atomically(const std::filesystem::path& path, std::string_view bytes);
void publish_path_no_replace(const std::filesystem::path& source, const std::filesystem::path& destination);
void write_lock(const std::filesystem::path& path, const Json& lock);

} // namespace maha::modules
