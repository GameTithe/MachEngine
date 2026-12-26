#pragma once

#include "engine/kernel/kernel.hpp"
#include "engine/modules/catalog.hpp"

#include <filesystem>
#include <optional>
#include <string>

namespace maha::assets {

inline constexpr std::uintmax_t max_ready_bytes = 64 * 1024;
inline constexpr std::uintmax_t max_metadata_bytes = 128 * 1024 * 1024;
inline constexpr std::uintmax_t max_pixels_bytes = 128 * 1024 * 1024;

struct ReadyAsset {
    modules::Json record;
    modules::Json metadata;
    std::string pixels;
};

std::string path_text(const std::filesystem::path& path);
bool ordinary_path(const std::filesystem::path& path, bool directory);
bool digest_text(std::string_view value);
std::string read_file(const std::filesystem::path& path, std::uintmax_t limit);

std::optional<ReadyAsset> read_ready_asset(const std::filesystem::path& project, kernel::Uuid id);

}
