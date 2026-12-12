#include "modules/maha.render.pbr/pbr.hpp"

#include "modules/maha.render.pbr/ibl.hpp"
#include "shader.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <nlohmann/json.hpp>

namespace maha::pbr {
namespace {

using kernel::Vec3;
using Json = nlohmann::json;

double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

std::optional<Vec3> unit(Vec3 value)
{
    const double length = std::hypot(value.x, value.y, value.z);
    if (!std::isfinite(length) || length <= 1e-8) return std::nullopt;
    return Vec3{value.x / length, value.y / length, value.z / length};
}

bool in_range(double value, double upper) { return value >= 0 && value <= upper; }

std::shared_ptr<const contracts::RenderIbl> black_environment()
{
    static const auto environment = [] {
        auto value = std::make_shared<contracts::RenderIbl>();
        contracts::RenderCubeMip black{.size = 1};
        for (auto& face : black.faces) face.push_back({0, 0, 0, 1});
        value->irradiance.push_back(black);
        value->prefiltered.push_back(black);
        value->brdf_width = value->brdf_height = 1;
        value->brdf_rg.push_back({0, 0});
        return value;
    }();
    return environment;
}

kernel::Diagnostic setting_error(std::string property, std::string message)
{
    return {"E_PBR_SETTINGS", std::move(message), "settings.pbr." + property};
}

bool in_project(const std::filesystem::path& file, const std::filesystem::path& root)
{
    const auto relative = file.lexically_relative(root);
    return !relative.empty() && relative != "." && !relative.is_absolute() && *relative.begin() != "..";
}

}

kernel::Result<Vec3> direct_reference(const DirectSample& sample)
{
    if (!in_range(sample.albedo.x, 1) || !in_range(sample.albedo.y, 1) || !in_range(sample.albedo.z, 1) ||
        !in_range(sample.metallic, 1) || !in_range(sample.roughness, 1) || !in_range(sample.illuminance_lux, maximum_radiance)) {
        return std::unexpected(kernel::Diagnostic{"E_PBR_MATERIAL", "PBR factors and illuminance must be finite and in range"});
    }
    const auto normal = unit(sample.normal);
    const auto view = unit(sample.view);
    const auto light = unit(sample.light);
    if (!normal || !view || !light) {
        return std::unexpected(kernel::Diagnostic{"E_PBR_DIRECTION", "PBR direction must be finite and nonzero"});
    }
    const auto n = *normal;
    const auto v = *view;
    const auto l = *light;
    const double nl = std::clamp(dot(n, l), 0.0, 1.0);
    if (nl == 0 || sample.illuminance_lux == 0) return Vec3{};
    const auto h = unit({v.x + l.x, v.y + l.y, v.z + l.z}).value_or(n);
    const double nv = std::clamp(dot(n, v), 1e-4, 1.0);
    const double nh = std::clamp(dot(n, h), 0.0, 1.0);
    const double cosine = std::clamp(dot(l, h), 0.0, 1.0);
    const double roughness = std::max(sample.roughness, minimum_roughness);
    const double alpha = roughness * roughness;
    const double alpha2 = alpha * alpha;
    const double denominator = 1 - nh * nh + nh * nh * alpha2;
    const double distribution = alpha2 / (std::numbers::pi * denominator * denominator);
    const double masking = 0.5 / std::max(nl * std::sqrt(std::lerp(alpha2, 1.0, nv * nv)) +
        nv * std::sqrt(std::lerp(alpha2, 1.0, nl * nl)), 1e-8);
    const double fresnel_weight = std::pow(1 - cosine, 5);
    const auto evaluate = [&](double albedo) {
        const double f0 = std::lerp(0.04, albedo, sample.metallic);
        const double f = std::lerp(f0, 1.0, fresnel_weight);
        const double diffuse = albedo * (1 - sample.metallic) * (1 - f) / std::numbers::pi;
        return (diffuse + distribution * masking * f) * sample.illuminance_lux * nl;
    };
    return Vec3{evaluate(sample.albedo.x), evaluate(sample.albedo.y), evaluate(sample.albedo.z)};
}

std::string_view pbr_shader_source() noexcept { return pbr_material_source; }

kernel::Result<PbrConfiguration> configure(const Json& project_settings, const std::filesystem::path& project_dir)
{
    PbrConfiguration value;
    value.lighting.light_direction = *unit({-0.4, -0.3, 1});
    value.lighting.light_lux = std::numbers::pi_v<float>;
    value.lighting.exposure_ev = 0;
    value.lighting.ibl = black_environment();
    value.ibl_key = "black";
    if (!project_settings.is_object()) return std::unexpected(setting_error("", "Expected project settings object"));
    const auto setting = project_settings.find("pbr");
    if (setting == project_settings.end()) return value;
    if (!setting->is_object()) return std::unexpected(setting_error("", "Expected PBR settings object"));
    for (const auto& [name, field] : setting->items()) {
        if (name == "light_lux") {
            if (!field.is_number() || !in_range(field.get<double>(), maximum_radiance)) {
                return std::unexpected(setting_error(name, "Expected a finite illuminance in lux between 0 and 65504"));
            }
            value.lighting.light_lux = field.get<float>();
        } else if (name == "exposure_ev") {
            if (!field.is_number() || !in_range(field.get<double>() + 16, 32)) {
                return std::unexpected(setting_error(name, "Expected a finite exposure between -16 and 16 EV"));
            }
            value.lighting.exposure_ev = field.get<float>();
        } else if (name == "light_direction") {
            if (!field.is_array() || field.size() != 3 || !std::ranges::all_of(field, &Json::is_number)) {
                return std::unexpected(setting_error(name, "Expected three numbers pointing toward the directional light"));
            }
            const auto direction = unit({field.at(0).get<double>(), field.at(1).get<double>(), field.at(2).get<double>()});
            if (!direction) return std::unexpected(setting_error(name, "Expected a finite nonzero light direction"));
            value.lighting.light_direction = *direction;
        } else if (name != "ibl") {
            return std::unexpected(setting_error(name, "Unsupported PBR setting"));
        }
    }
    if (const auto file = setting->find("ibl"); file != setting->end()) {
        if (!file->is_string() || file->get_ref<const std::string&>().empty()) {
            return std::unexpected(setting_error("ibl", "Expected a project-relative cooked IBL path"));
        }
        const auto& text = file->get_ref<const std::string&>();
        const std::filesystem::path path{std::u8string(text.begin(), text.end())};
        if (path.has_root_path()) return std::unexpected(setting_error("ibl", "Expected a project-relative cooked IBL path"));
        std::error_code error;
        const auto root = std::filesystem::weakly_canonical(project_dir, error);
        if (error) return std::unexpected(setting_error("ibl", "Cannot resolve the project folder"));
        const auto resolved = std::filesystem::weakly_canonical(root / path, error);
        if (error || !in_project(resolved, root)) return std::unexpected(setting_error("ibl", "IBL path must stay inside the project folder"));
        auto artifact = load_ibl(resolved);
        if (!artifact) return std::unexpected(artifact.error());
        value.lighting.ibl = std::move(artifact->lighting);
        value.ibl_key = std::move(artifact->key);
    }
    return value;
}

}
