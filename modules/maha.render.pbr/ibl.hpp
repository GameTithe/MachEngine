#pragma once

#include "modules/maha.render.pbr/pbr.hpp"

#include <nlohmann/json_fwd.hpp>

namespace maha::pbr {

inline constexpr std::string_view ibl_algorithm = "maha.ibl.latlong-ggx-smith.v1";
inline constexpr std::size_t max_ibl_artifact_bytes = 16 * 1024 * 1024;

struct IblArtifact {
    std::shared_ptr<const contracts::RenderIbl> lighting;
    std::string key;
};

[[nodiscard]] std::string_view ibl_layout() noexcept;
[[nodiscard]] nlohmann::json ibl_cache_inputs(std::string_view source, std::string_view shader,
    std::string_view layout, const nlohmann::json& settings);
[[nodiscard]] std::string ibl_key(std::string_view source, std::string_view shader, std::string_view layout,
    const nlohmann::json& settings);
[[nodiscard]] kernel::Result<IblArtifact> load_ibl(const std::filesystem::path& file);

}
