#pragma once

#include "modules/maha.render.pbr/ibl.hpp"

#include <nlohmann/json.hpp>

namespace maha::pbr {

struct IblCookSettings {
    std::uint32_t diffuse_size{8};
    std::uint32_t specular_size{32};
    std::uint32_t lut_size{32};
    std::uint32_t samples{256};
};

[[nodiscard]] kernel::Result<nlohmann::json> cook_ibl(const std::filesystem::path& source,
    const std::filesystem::path& cache_dir, const IblCookSettings& settings = {});

}
