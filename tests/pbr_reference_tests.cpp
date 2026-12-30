#include "engine/modules/resolver.hpp"
#include "engine/platform/win32/window.hpp"
#include "engine/render/dx12_renderer.hpp"
#include "modules/maha.render.pbr/ibl.hpp"
#include "tools/ibl_cook/cook.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <numbers>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "dx12_test.hpp"

namespace {

using namespace maha;
using namespace maha::contracts;
using kernel::Vec3;
using modules::Json;
namespace fs = std::filesystem;

using Rgb8 = std::array<std::uint8_t, 3>;
using Pixel4 = std::array<std::uint8_t, 4>;
constexpr unsigned width = 320, height = 240;

void require(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<class T>
T checked(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message + " " + result.error().path);
    return std::move(*result);
}

void checked(kernel::Result<void> result)
{
    if (!result) throw std::runtime_error(result.error().code + ": " + result.error().message);
}

template<class T>
std::string rejected(const kernel::Result<T>& result, std::string_view code)
{
    require(!result, "Accepted invalid PBR input");
    require(result.error().code == code, "Expected " + std::string(code) + ", got " + result.error().code);
    return result.error().code;
}

std::string read(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    require(static_cast<bool>(stream), "Reading PBR fixture/artifact failed");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

Vec3 vector(const Json& value)
{
    return {value.at(0).get<double>(), value.at(1).get<double>(), value.at(2).get<double>()};
}

Vec3 unit(Vec3 value)
{
    const auto length = std::hypot(value.x, value.y, value.z);
    return {value.x / length, value.y / length, value.z / length};
}

double srgb_decode(std::uint8_t value)
{
    const double encoded = value / 255.0;
    return encoded <= 0.04045 ? encoded / 12.92 : std::pow((encoded + 0.055) / 1.055, 2.4);
}

std::uint8_t capture_channel(double linear, double ev)
{
    const double exposed = std::min(linear, pbr::maximum_radiance) * std::exp2(ev);
    const double tone = exposed / (1 + exposed);
    const double srgb = tone <= 0.0031308 ? 12.92 * tone : 1.055 * std::pow(tone, 1 / 2.4) - 0.055;
    return static_cast<std::uint8_t>(std::round(255 * srgb));
}

std::vector<Rgb8> bitmap(const fs::path& path)
{
    BITMAPFILEHEADER header{};
    BITMAPINFOHEADER info{};
    std::ifstream file(path, std::ios::binary);
    file.read(reinterpret_cast<char*>(&header), sizeof(header));
    file.read(reinterpret_cast<char*>(&info), sizeof(info));
    require(file.good() && header.bfType == 0x4d42 && info.biWidth == width && info.biHeight == -static_cast<LONG>(height) &&
        info.biBitCount == 32, "Expected the PBR capture to be a top-down BGRA bitmap");
    file.seekg(header.bfOffBits);
    std::vector<Rgb8> result;
    result.reserve(width * height);
    for (unsigned i = 0; i < width * height; ++i) {
        Pixel4 bgra{};
        file.read(reinterpret_cast<char*>(bgra.data()), bgra.size());
        require(file.good(), "Truncated PBR bitmap");
        result.push_back({bgra[2], bgra[1], bgra[0]});
    }
    return result;
}

struct Swatch {
    std::string name;
    RenderMaterial material;
    Vec3 albedo;
    Vec3 normal{0, 0, 1};
    double roughness{}, metallic{};
    bool reversed{}, clipped{};
};

struct Chart {
    RenderSnapshot snapshot;
    std::shared_ptr<RenderAsset> asset = std::make_shared<RenderAsset>();
    std::vector<Swatch> swatches;
};

std::pair<unsigned, unsigned> pixel(std::size_t tile) {
    return {40 + 80 * static_cast<unsigned>(tile % 4), 40 + 80 * static_cast<unsigned>(tile / 4)};
}

Vec3 point(std::size_t tile)
{
    const auto [x, y] = pixel(tile);
    return {(2 * (x + 0.5) / width) - 1, 1 - (2 * (y + 0.5) / height), 0.5};
}

void tile(Chart& result, Swatch swatch)
{
    const auto xy = point(result.swatches.size());
    RenderPrimitive primitive;
    primitive.material = static_cast<std::uint32_t>(result.asset->materials.size());
    constexpr float half_width = 0.18F;
    constexpr float half_height = 0.24F;
    const auto x = static_cast<float>(xy.x), y = static_cast<float>(xy.y), z = static_cast<float>(xy.z);
    primitive.vertices = {{{x - half_width, y - half_height, z}}, {{x - half_width, y + half_height, z}},
        {{x + half_width, y + half_height, z}}, {{x + half_width, y - half_height, z}}};
    primitive.indices = swatch.reversed ? std::vector<std::uint32_t>{0, 2, 1, 0, 3, 2} :
        std::vector<std::uint32_t>{0, 1, 2, 0, 2, 3};
    if (swatch.reversed) {
        swatch.material.double_sided = true;
        for (auto& vertex : primitive.vertices) vertex.normal = {0, 0, -1};
    }
    swatch.material.cast_shadows = false;
    swatch.material.receive_shadows = false;
    result.asset->materials.push_back(swatch.material);
    result.snapshot.mesh_draws.push_back({result.asset, primitive.material});
    result.asset->primitives.push_back(std::move(primitive));
    result.swatches.push_back(std::move(swatch));
}

RenderTexture tex(Pixel4 values, bool srgb) { return {srgb, {{1, 1, {values.begin(), values.end()}}}}; }

Swatch standard(std::string name, Vec3 albedo, double roughness, double metallic)
{
    RenderMaterial material;
    material.base_color = {static_cast<float>(albedo.x), static_cast<float>(albedo.y), static_cast<float>(albedo.z), 1};
    material.metallic = static_cast<float>(metallic);
    material.roughness = static_cast<float>(roughness);
    return {std::move(name), material, albedo, {0, 0, 1}, roughness, metallic};
}

Chart make_chart(const Json& fixture, const RenderSceneLighting& settings)
{
    Chart chart;
    chart.asset->content_id = "fixture.pbr-chart";
    chart.snapshot.lighting = settings;
    chart.snapshot.lighting.eye_m = vector(fixture.at("scene_eye_m"));
    const auto base = vector(fixture.at("base_color_linear"));
    const auto srgb = fixture.at("texture_rgba").get<Pixel4>();
    const auto factors = fixture.at("metallic_roughness_rgba").get<Pixel4>();
    const auto positive = fixture.at("normal_positive_rgba").get<Pixel4>();
    const auto negative = fixture.at("normal_negative_rgba").get<Pixel4>();
    auto cutout = srgb;
    cutout[3] = 0;
    chart.asset->textures = {tex(srgb, true), tex(factors, false), tex(positive, false), tex(negative, false), tex(cutout, true)};
    for (const auto metallic : fixture.at("metallic").get<std::vector<double>>()) {
        for (const auto roughness : fixture.at("roughness").get<std::vector<double>>()) {
            tile(chart, standard("material-" + std::to_string(metallic) + "-" + std::to_string(roughness), base, roughness, metallic));
        }
    }
    auto color_sample = standard("srgb-and-linear-gb", {1, 1, 1}, 1, 1);
    color_sample.material.base_color_texture = RenderTextureBinding{0, 0};
    color_sample.material.metallic_roughness_texture = RenderTextureBinding{1, 0};
    color_sample.albedo = {srgb_decode(srgb[0]), srgb_decode(srgb[1]), srgb_decode(srgb[2])};
    color_sample.roughness = factors[1] / 255.0;
    color_sample.metallic = factors[2] / 255.0;
    tile(chart, color_sample);
    for (unsigned i = 0; i < 2; ++i) {
        auto normal_sample = standard(i == 0 ? "normal-positive-x" : "normal-negative-x", base, 0.7, 0);
        normal_sample.material.normal_texture = RenderTextureBinding{2 + i, 0};
        const auto normal = i == 0 ? positive : negative;
        normal_sample.normal = unit({2 * normal[0] / 255.0 - 1, 2 * normal[1] / 255.0 - 1, 2 * normal[2] / 255.0 - 1});
        tile(chart, normal_sample);
    }
    auto rear = standard("double-sided-back-face", base, 0.5, 0);
    rear.reversed = true;
    tile(chart, rear);
    auto mask = standard("linear-alpha-mask", base, 0.5, 0);
    mask.material.base_color_texture = RenderTextureBinding{4, 0};
    mask.material.alpha_mask = true;
    mask.clipped = true;
    tile(chart, mask);
    return chart;
}

Json compare_direct(const Chart& chart, const RenderSceneLighting& lighting, const std::vector<Rgb8>& image, unsigned tolerance)
{
    Json result = Json::array();
    const auto eye = chart.snapshot.lighting.eye_m;
    for (std::size_t i = 0; i < chart.swatches.size(); ++i) {
        const auto& swatch = chart.swatches.at(i);
        const auto [px, py] = pixel(i);
        const auto actual = image.at(py * width + px);
        if (swatch.clipped) {
            require(actual == image.front(), "Linear alpha-mask cutout covered the background");
            result.push_back({{"name", swatch.name}, {"background_rgb8", actual}});
            continue;
        }
        const auto location = point(i);
        const auto expected = checked(pbr::direct_reference({swatch.albedo, swatch.metallic, swatch.roughness, swatch.normal,
            {eye.x - location.x, eye.y - location.y, eye.z - location.z}, lighting.light_direction, lighting.light_lux}));
        const Rgb8 encoded{capture_channel(expected.x, lighting.exposure_ev), capture_channel(expected.y, lighting.exposure_ev),
            capture_channel(expected.z, lighting.exposure_ev)};
        int error = 0;
        for (std::size_t channel = 0; channel < encoded.size(); ++channel) {
            error = std::max(error, std::abs(static_cast<int>(actual[channel]) - encoded[channel]));
        }
        const Json measurement{{"name", swatch.name}, {"roughness", swatch.roughness}, {"metallic", swatch.metallic},
            {"cpu_rgb8", encoded}, {"actual_rgb8", actual}, {"max_channel_error", error}};
        require(error <= static_cast<int>(tolerance), "GPU direct BRDF mismatch " + measurement.dump());
        result.push_back(measurement);
    }
    return result;
}

double white_reflectance(double metallic, double roughness)
{
    constexpr unsigned subdivisions = 128;
    double sum = 0;
    for (unsigned i = 0; i < subdivisions; ++i) {
        const double z = (i + 0.5) / subdivisions;
        const auto sample = checked(pbr::direct_reference({{1, 1, 1}, metallic, roughness, {0, 0, 1},
            {0, 0, 1}, {std::sqrt(1 - z * z), 0, z}, 1}));
        sum += sample.x;
    }
    return sum * 2 * std::numbers::pi / subdivisions;
}

Json cache_checks(const fs::path& source, const fs::path& artifact, const fs::path& folder)
{
    const auto bytes = read(source);
    const auto record = Json::parse(read(artifact));
    const auto& inputs = record.at("inputs");
    const auto& settings = inputs.at("settings");
    const auto key = record.at("cache_key").get<std::string>();
    const auto shader = pbr::pbr_shader_source();
    const auto layout = pbr::ibl_layout();
    require(pbr::ibl_key(bytes, shader, layout, settings) == key, "Source, shader or layout identity was not bound into the cook key");
    const auto shader_key = pbr::ibl_key(bytes, std::string(shader) + "\n", layout, settings);
    const auto layout_key = pbr::ibl_key(bytes, shader, std::string(layout) + ":changed", settings);
    require(shader_key != key && layout_key != key && shader_key != layout_key, "PBR shader/layout invalidation produced a stale identity");

    auto stale = record;
    stale["inputs"]["layout_sha256"] = modules::sha256(std::string(layout) + ":changed");
    stale["cache_key"] = layout_key;
    modules::replace_file_atomically(folder / "stale-ibl.json", stale.dump());
    const auto stale_error = rejected(pbr::load_ibl(folder / "stale-ibl.json"), "E_PBR_IBL_STALE");
    auto corrupt = record;
    corrupt["payload"]["irradiance"][0]["faces"][0][0][2] = -1;
    modules::replace_file_atomically(folder / "corrupt-ibl.json", corrupt.dump());
    const auto corrupt_error = rejected(pbr::load_ibl(folder / "corrupt-ibl.json"), "E_PBR_IBL_INVALID");

    auto changed = Json::parse(bytes);
    changed["pixels"][0][0] = 3;
    const auto changed_path = folder / "changed-room.json";
    modules::replace_file_atomically(changed_path, changed.dump());
    const auto changed_result = checked(pbr::cook_ibl(changed_path, artifact.parent_path(),
        pbr::IblCookSettings{settings.at("diffuse_size"), settings.at("specular_size"), settings.at("lut_size"), settings.at("samples")}));
    require(changed_result.at("cache_key") != key, "Changed environment was not recooked");
    changed["pixels"][0][0] = -0.01;
    modules::replace_file_atomically(folder / "invalid-room.json", changed.dump());
    const auto invalid_error = rejected(pbr::cook_ibl(folder / "invalid-room.json", artifact.parent_path()), "E_PBR_ENVIRONMENT");
    const auto original = checked(pbr::load_ibl(artifact));
    require(original.key == key && Json::parse(read(artifact)) == record, "A failed cook or candidate modified the original IBL");
    return {{"original", key}, {"changed_source", changed_result.at("cache_key")}, {"changed_shader", shader_key},
        {"changed_layout", layout_key}, {"invalid_environment", invalid_error}, {"stale_layout", stale_error}, {"corrupt", corrupt_error}};
}

std::array<double, 2> lut_at(const RenderIbl& ibl, double u, double v)
{
    const double x = std::clamp(u * ibl.brdf_width - 0.5, 0.0, static_cast<double>(ibl.brdf_width - 1));
    const double y = std::clamp(v * ibl.brdf_height - 0.5, 0.0, static_cast<double>(ibl.brdf_height - 1));
    const auto ix = static_cast<std::uint32_t>(x), iy = static_cast<std::uint32_t>(y);
    const auto nx = std::min(ix + 1, ibl.brdf_width - 1), ny = std::min(iy + 1, ibl.brdf_height - 1);
    const auto at = [&](unsigned col, unsigned row, unsigned channel) { return ibl.brdf_rg.at(row * ibl.brdf_width + col)[channel]; };
    std::array<double, 2> result{};
    for (unsigned i = 0; i < result.size(); ++i) {
        result[i] = std::lerp(std::lerp(at(ix, iy, i), at(nx, iy, i), x - ix),
            std::lerp(at(ix, ny, i), at(nx, ny, i), x - ix), y - iy);
    }
    return result;
}

Json compare_ibl(const Chart& chart, const RenderIbl& ibl, const std::vector<Rgb8>& image, const Vec3 sky, unsigned tolerance)
{
    Json result = Json::array();
    const auto eye = chart.snapshot.lighting.eye_m;
    for (std::size_t i = 0; i < 6; ++i) {
        const auto& swatch = chart.swatches.at(i);
        const auto location = point(i);
        const auto view = unit({eye.x - location.x, eye.y - location.y, eye.z - location.z});
        const auto brdf = lut_at(ibl, view.z, std::max(swatch.roughness, pbr::minimum_roughness));
        const auto channel = [&](double sky_radiance, double albedo) {
            const double f0 = std::lerp(0.04, albedo, swatch.metallic);
            const double specular = std::clamp(brdf[0] * f0 + brdf[1], 0.0, 1.0);
            const double diffuse = albedo * (1 - swatch.metallic) * (1 - specular);
            return capture_channel(sky_radiance * (diffuse + specular), 0);
        };
        const Rgb8 expected{channel(sky.x, swatch.albedo.x), channel(sky.y, swatch.albedo.y), channel(sky.z, swatch.albedo.z)};
        const auto [px, py] = pixel(i);
        const auto actual = image.at(py * width + px);
        for (std::size_t c = 0; c < expected.size(); ++c) {
            require(std::abs(static_cast<int>(expected[c]) - actual[c]) <= static_cast<int>(tolerance), "Split-sum GPU IBL differed from the CPU reference");
        }
        result.push_back({{"name", swatch.name}, {"cpu_rgb8", expected}, {"actual_rgb8", actual}});
    }
    return result;
}

Json verify_shadow(render::Dx12Renderer& renderer, Chart& chart, const fs::path& folder)
{
    auto shadow_scene = chart.snapshot;
    shadow_scene.mesh_draws.resize(1);
    shadow_scene.lighting.light_direction = {0, 0, 1};
    chart.asset->materials[0].receive_shadows = true;
    chart.asset->materials[0].roughness = 0.6F;
    checked(renderer.draw(shadow_scene, false));
    checked(renderer.capture_bmp(folder / "light-without-blocker.bmp"));
    const auto [px, py] = pixel(0);
    const auto before = bitmap(folder / "light-without-blocker.bmp").at(py * width + px);

    auto blocker = std::make_shared<RenderAsset>();
    blocker->content_id = "fixture.pbr-shadow-blocker";
    blocker->primitives.push_back(chart.asset->primitives.at(0));
    for (auto& vertex : blocker->primitives.front().vertices) vertex.position[2] += 0.25F;
    blocker->materials.emplace_back();
    blocker->materials.front().double_sided = true;
    shadow_scene.mesh_draws.push_back(RenderMeshDraw{.asset = blocker, .visible = false});
    checked(renderer.draw(shadow_scene, false));
    checked(renderer.capture_bmp(folder / "light-with-blocker.bmp"));
    const auto after = bitmap(folder / "light-with-blocker.bmp").at(py * width + px);
    require(after[0] + 12 < before[0], "A shadow-only blocker did not attenuate direct PBR illuminance");
    return {{"unblocked_rgb8", before}, {"blocked_rgb8", after}};
}

Json run(const fs::path& fixture, const fs::path& source, const fs::path& artifact, const fs::path& folder)
{
    const auto layout = Json::parse(read(fixture));
    Json energy = Json::array();
    for (const double metallic : {0.0, 1.0}) {
        for (const double roughness : {0.5, 1.0}) {
            const auto reflectance = white_reflectance(metallic, roughness);
            require(reflectance >= 0 && reflectance <= 1.02, "White furnace energy is out of range");
            energy.push_back({{"metallic", metallic}, {"roughness", roughness}, {"reflected_fraction", reflectance}});
        }
    }
    pbr::DirectSample reference{{0.5, 0.5, 0.5}, 0, 1, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, 1};
    const auto one_lux = checked(pbr::direct_reference(reference));
    const auto closed_form = (0.5 * 0.96 + 0.01) / std::numbers::pi;
    require(std::abs(one_lux.x - closed_form) < 1e-12, "Measured directional illumination did not use lux and Lambertian normalization");
    reference.illuminance_lux = 2;
    require(std::abs(checked(pbr::direct_reference(reference)).x - 2 * one_lux.x) < 1e-12, "Lux scaling is nonlinear");
    reference.roughness = std::numeric_limits<double>::quiet_NaN();
    rejected(pbr::direct_reference(reference), "E_PBR_MATERIAL");
    reference.roughness = 0;
    reference.light.x = std::numeric_limits<double>::infinity();
    rejected(pbr::direct_reference(reference), "E_PBR_DIRECTION");

    Json settings{{"pbr", {{"light_lux", layout.at("light_lux")}, {"light_direction", layout.at("light_direction")}}}};
    const auto direct = checked(pbr::configure(settings, folder));
    require(direct.ibl_key == "black", "PBR without environment must use deterministic black lighting");
    const auto relative = fs::relative(artifact, folder).generic_u8string();
    Json environment{{"pbr", {{"ibl", std::string(relative.begin(), relative.end())}, {"light_lux", 0}}}};
    const auto ambient = checked(pbr::configure(environment, folder));
    const auto sky = vector(Json::parse(read(source)).at("pixels").at(0));
    require(ambient.lighting.ibl->prefiltered.size() > 1 && !ambient.lighting.ibl->brdf_rg.empty(), "Cooked GPU IBL missing mip levels or split-sum LUT");
    for (const auto& level : ambient.lighting.ibl->prefiltered) {
        for (const auto& face : level.faces) {
            for (const auto& pixel : face) require(std::abs(pixel[0] - sky.x) < 1e-6, "Constant radiance changed during prefilter");
        }
    }

    auto chart = make_chart(layout, direct.lighting);
    auto window = checked(platform::Window::create(L"MachEngine PBR reference chart", width, height, false));
    auto renderer = checked(maha::dx12_test::create_renderer(window.native_handle(), width, height, true));
    const auto graph = render::scene_render_graph();
    checked(renderer.install_style_pipeline(graph, {pbr::pbr_shader_source(), {}, true, false}));
    checked(renderer.draw(chart.snapshot, false));
    checked(renderer.capture_bmp(folder / "direct-chart.bmp"));
    const auto tolerance = layout.at("channel_tolerance").get<unsigned>();
    const auto direct_checks = compare_direct(chart, direct.lighting, bitmap(folder / "direct-chart.bmp"), tolerance);
    auto exposed = chart.snapshot;
    exposed.lighting.exposure_ev = 1;
    checked(renderer.draw(exposed, false));
    checked(renderer.capture_bmp(folder / "exposure-chart.bmp"));
    const auto exposure_checks = compare_direct(chart, exposed.lighting, bitmap(folder / "exposure-chart.bmp"), tolerance);

    auto environment_frame = chart.snapshot;
    environment_frame.lighting.ibl = ambient.lighting.ibl;
    environment_frame.lighting.light_lux = 0;
    checked(renderer.draw(environment_frame, false));
    checked(renderer.capture_bmp(folder / "ibl-chart.bmp"));
    const auto ibl_checks = compare_ibl(chart, *ambient.lighting.ibl, bitmap(folder / "ibl-chart.bmp"), sky, tolerance);
    const auto before = renderer.stats();
    const auto rejected_shader = rejected(renderer.install_style_pipeline(graph, {"invalid HLSL", {}, true, false}), "E_DX12_SHADER");
    auto invalid = chart.snapshot;
    invalid.lighting.ibl.reset();
    const auto missing_frame = rejected(renderer.draw(invalid, false), "E_RENDER_IBL");
    const auto missing_asset = rejected(pbr::configure(Json{{"pbr", {{"ibl", "missing.json"}}}}, folder), "E_PBR_IBL_MISSING");
    const auto invalid_exposure = rejected(pbr::configure(Json{{"pbr", {{"exposure_ev", 17}}}}, folder), "E_PBR_SETTINGS");
    auto bad_asset = std::make_shared<RenderAsset>(*chart.asset);
    bad_asset->content_id = "fixture.invalid-pbr-material";
    bad_asset->materials.at(0).roughness = -0.01F;
    invalid = chart.snapshot;
    invalid.mesh_draws[0].asset = bad_asset;
    const auto out_of_range = rejected(renderer.draw(invalid, false), "E_RENDER_MATERIAL");
    bad_asset->materials.at(0).roughness = std::numeric_limits<float>::quiet_NaN();
    const auto not_finite = rejected(renderer.draw(invalid, false), "E_RENDER_MATERIAL");
    bad_asset->materials.at(0).roughness = std::numeric_limits<float>::infinity();
    rejected(renderer.draw(invalid, false), "E_RENDER_MATERIAL");
    checked(renderer.capture_bmp(folder / "retained-chart.bmp"));
    const auto retained = read(folder / "retained-chart.bmp");
    require(retained == read(folder / "ibl-chart.bmp") && renderer.stats().pipeline_generation == before.pipeline_generation &&
        renderer.stats().submitted_frames == before.submitted_frames, "Invalid PBR candidate replaced the previous pipeline or its submitted frame");

    const auto shadow = verify_shadow(renderer, chart, folder);
    checked(renderer.wait_idle());
    const auto stats = renderer.stats();
    const auto errors = renderer.validation_errors();
    require(errors.empty() && stats.debug_layer, "DX12 reported PBR validation errors or did not enable its debug layer");
    return {{"status", "passed"}, {"gpu", {{"adapter", stats.adapter}, {"errors", errors.size()},
        {"debug_layer", stats.debug_layer}, {"scene_frames", stats.scene_frames}}},
        {"cpu", {{"one_lux", one_lux.x}, {"white_furnace", std::move(energy)}}},
        {"direct", direct_checks}, {"exposure", exposure_checks}, {"ibl", ibl_checks}, {"shadow", shadow},
        {"cache", cache_checks(source, artifact, folder)},
        {"negative", {{"missing_environment", missing_asset}, {"missing_binding", missing_frame},
            {"material_range", out_of_range}, {"material_nan_inf", not_finite}, {"exposure_range", invalid_exposure},
            {"compile_failure", rejected_shader}, {"retained_sha256", modules::sha256(retained)}}}};
}

}

int wmain(int argc, wchar_t** argv)
{
    try {
        require(argc == 5, "Expected chart fixture, source environment, cooked environment and bundle directory");
        std::cout << run(argv[1], argv[2], argv[3], argv[4]).dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
