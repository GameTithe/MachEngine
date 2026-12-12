#pragma once

#include "engine/contracts/render_snapshot.hpp"

#include <filesystem>
#include <nlohmann/json_fwd.hpp>

namespace maha::pbr {

inline constexpr std::string_view pbr_module = "maha.render.pbr";
inline constexpr std::string_view pbr_service = "render.style.pbr";
inline constexpr double minimum_roughness = 0.045;
inline constexpr double maximum_radiance = 65504.0;

struct DirectSample {
    kernel::Vec3 albedo;
    double metallic{};
    double roughness{0.5};
    kernel::Vec3 normal{0, 0, 1};
    kernel::Vec3 view{0, 0, 1};
    kernel::Vec3 light{0, 0, 1};
    double illuminance_lux{3.141592653589793};
};

[[nodiscard]] kernel::Result<kernel::Vec3> direct_reference(const DirectSample& sample);
[[nodiscard]] std::string_view pbr_shader_source() noexcept;

struct PbrConfiguration {
    contracts::RenderSceneLighting lighting;
    std::string ibl_key;
};

[[nodiscard]] kernel::Result<PbrConfiguration> configure(const nlohmann::json& project_settings,
    const std::filesystem::path& project_dir);

}
