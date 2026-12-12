#include "tools/ibl_cook/cook.hpp"

#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <fstream>
#include <numbers>

namespace maha::pbr {
namespace {

using kernel::Vec3;
using modules::Json;
using modules::ValidationError;
namespace fs = std::filesystem;

constexpr double pi = std::numbers::pi;
constexpr std::size_t max_source_bytes = 32 * 1024 * 1024;

std::string path_text(const fs::path& path)
{
    const auto text = path.u8string();
    return {text.begin(), text.end()};
}

Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator*(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 unit(Vec3 value) { return value * (1 / std::sqrt(dot(value, value))); }
Vec3 reflect_light(Vec3 half, Vec3 view) { return half * (2 * dot(half, view)) + view * -1; }

struct Basis {
    Vec3 u, v, normal;

    Vec3 world(Vec3 direction) const { return u * direction.x + v * direction.y + normal * direction.z; }
};

Basis around(Vec3 n)
{
    const Vec3 axis = std::abs(n.z) < 0.99 ? Vec3{0, 0, 1} : Vec3{0, 1, 0};
    const auto u = unit(cross(axis, n));
    return {u, cross(n, u), n};
}

std::string read_source(const fs::path& path)
{
    const auto size = fs::file_size(path);
    if (size == 0 || size > max_source_bytes) throw std::invalid_argument("Environment source size is out of range");
    std::ifstream stream(path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) ||
        stream.peek() != std::char_traits<char>::eof()) throw std::invalid_argument("Environment source changed while reading");
    return bytes;
}

struct LatLong {
    int width, height;
    std::vector<Vec3> radiance;

    Vec3 sample(Vec3 direction) const
    {
        const double s = (std::atan2(direction.y, direction.x) / (2 * pi) + 0.5) * width - 0.5;
        const double t = (std::acos(std::clamp(direction.z, -1.0, 1.0)) / pi) * height - 0.5;
        const auto x = static_cast<int>(std::floor(s));
        const auto y = static_cast<int>(std::floor(t));
        const auto at = [&](int column, int row) {
            const auto wrapped = (column + width) % width;
            return radiance.at(static_cast<std::size_t>(std::clamp(row, 0, height - 1)) * width + wrapped);
        };
        const double u = s - x;
        const double v = t - y;
        const auto top = at(x, y) * (1 - u) + at(x + 1, y) * u;
        const auto bottom = at(x, y + 1) * (1 - u) + at(x + 1, y + 1) * u;
        return top * (1 - v) + bottom * v;
    }
};

int dimension(const Json& input, std::string_view name)
{
    const auto& value = input.at(name);
    if (!value.is_number_integer() || value < 1 || value > 2048) throw std::invalid_argument("Environment dimensions out of range");
    return value.get<int>();
}

LatLong read_environment(std::string_view bytes)
{
    const auto input = Json::parse(bytes);
    if (input.at("schema_version") != 1 || input.at("format") != "latlong-linear-rgb") {
        throw std::invalid_argument("Expected schema 1 linear RGB lat-long environment");
    }
    LatLong environment{dimension(input, "width"), dimension(input, "height"), {}};
    const auto& pixels = input.at("pixels");
    if (!pixels.is_array() || pixels.size() != static_cast<std::size_t>(environment.width * environment.height)) {
        throw std::invalid_argument("Environment pixel count does not match its dimensions");
    }
    environment.radiance.reserve(pixels.size());
    for (const auto& pixel : pixels) {
        if (!pixel.is_array() || pixel.size() != 3) throw std::invalid_argument("Expected three linear radiance channels");
        std::array<double, 3> rgb{};
        for (std::size_t i = 0; i < rgb.size(); ++i) {
            rgb[i] = pixel.at(i).get<double>();
            if (!(rgb[i] >= 0 && rgb[i] <= maximum_radiance)) throw std::invalid_argument("Environment radiance must be finite and nonnegative");
        }
        environment.radiance.emplace_back(rgb[0], rgb[1], rgb[2]);
    }
    return environment;
}

std::array<double, 2> sequence(std::uint32_t i, std::uint32_t count)
{
    std::uint32_t bits = 0;
    for (std::uint32_t value = i, place = 1u << 31; value != 0; value >>= 1, place >>= 1) {
        if (value & 1u) bits |= place;
    }
    return {static_cast<double>(i) / count, static_cast<double>(bits) / 4294967296.0};
}

Vec3 hemisphere(double azimuth, double cosine)
{
    const double sine = std::sqrt(std::max(0.0, 1 - cosine * cosine));
    return {std::cos(azimuth) * sine, std::sin(azimuth) * sine, cosine};
}

Vec3 ggx(std::array<double, 2> point, double alpha2)
{
    return hemisphere(2 * pi * point[0], std::sqrt((1 - point[1]) / (1 + (alpha2 - 1) * point[1])));
}

Vec3 cube_direction(std::size_t face, std::uint32_t x, std::uint32_t y, std::uint32_t size)
{
    const double u = 2 * (x + 0.5) / size - 1;
    const double v = 2 * (y + 0.5) / size - 1;
    const std::array<Vec3, 6> rays{{{1, -v, -u}, {-1, -v, u}, {u, 1, v},
        {u, -1, -v}, {u, -v, 1}, {-u, -v, -1}}};
    return unit(rays.at(face));
}

template<class Integrate>
Json cube(std::uint32_t size, Integrate integrate)
{
    Json faces = Json::array();
    for (std::size_t face = 0; face < 6; ++face) {
        Json pixels = Json::array();
        for (std::uint32_t y = 0; y < size; ++y) {
            for (std::uint32_t x = 0; x < size; ++x) {
                const auto rgb = integrate(cube_direction(face, x, y, size));
                const auto hdr = [](double channel) { return static_cast<float>(std::clamp(channel, 0.0, maximum_radiance)); };
                pixels.push_back({hdr(rgb.x), hdr(rgb.y), hdr(rgb.z), 1});
            }
        }
        faces.push_back(std::move(pixels));
    }
    return {{"size", size}, {"faces", std::move(faces)}};
}

Json diffuse(const LatLong& environment, std::uint32_t size, std::uint32_t count)
{
    return cube(size, [&](Vec3 n) {
        const auto basis = around(n);
        Vec3 sum{};
        // Cosine-weighted sampling stores irradiance divided by pi for the Lambert term.
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto p = sequence(i, count);
            sum = sum + environment.sample(basis.world(hemisphere(2 * pi * p[0], std::sqrt(1 - p[1]))));
        }
        return sum * (1.0 / count);
    });
}

Json prefilter(const LatLong& environment, std::uint32_t size, std::uint32_t count)
{
    const auto mip_count = std::bit_width(size);
    Json mips = Json::array();
    for (unsigned mip = 0; mip < mip_count; ++mip) {
        const double roughness = mip == 0 ? 0 : static_cast<double>(mip) / (mip_count - 1);
        const double alpha2 = std::pow(roughness, 4);
        mips.push_back(cube(size >> mip, [&](Vec3 n) {
            if (mip == 0) return environment.sample(n);
            const auto basis = around(n);
            Vec3 sum{};
            double weight = 0;
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto l = reflect_light(basis.world(ggx(sequence(i, count), alpha2)), n);
                const double cosine = std::max(0.0, dot(n, l));
                if (cosine == 0) continue;
                sum = sum + environment.sample(l) * cosine;
                weight += cosine;
            }
            return sum * (1 / weight);
        }));
    }
    return mips;
}

std::array<float, 2> integrate_brdf(double nv, double roughness, std::uint32_t count)
{
    const Vec3 view{std::sqrt(1 - nv * nv), 0, nv};
    const double alpha2 = std::pow(std::max(roughness, minimum_roughness), 4);
    double scale = 0;
    double bias = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto half = ggx(sequence(i, count), alpha2);
        const auto light = reflect_light(half, view);
        const double nl = light.z;
        const double vh = dot(view, half);
        if (nl <= 0 || vh <= 0) continue;
        const double smith_v = nl * std::sqrt(std::lerp(alpha2, 1.0, nv * nv));
        const double smith_l = nv * std::sqrt(std::lerp(alpha2, 1.0, std::min(nl * nl, 1.0)));
        const double weight = 2 * nl * vh / (half.z * (smith_v + smith_l));
        const double f = std::pow(1 - std::min(vh, 1.0), 5);
        scale += weight * (1 - f);
        bias += weight * f;
    }
    const double normalization = std::max(static_cast<double>(count), scale + bias);
    return {static_cast<float>(scale / normalization), static_cast<float>(bias / normalization)};
}

Json brdf_lut(std::uint32_t size, std::uint32_t count)
{
    Json pixels = Json::array();
    for (std::uint32_t y = 0; y < size; ++y) {
        for (std::uint32_t x = 0; x < size; ++x) pixels.push_back(integrate_brdf((x + 0.5) / size, (y + 0.5) / size, count));
    }
    return {{"width", size}, {"height", size}, {"pixels", std::move(pixels)}};
}

Json encode_settings(const IblCookSettings& settings)
{
    const auto supported_edge = [](std::uint32_t value, std::uint32_t maximum) {
        return value <= maximum && std::has_single_bit(value);
    };
    if (!supported_edge(settings.diffuse_size, 64) || !supported_edge(settings.specular_size, 64) ||
        !supported_edge(settings.lut_size, 128) || settings.samples < 16 || settings.samples > 1024) {
        throw std::invalid_argument("IBL dimensions must be supported powers of two, with 16 to 1024 samples");
    }
    return {{"diffuse_size", settings.diffuse_size}, {"specular_size", settings.specular_size},
        {"lut_size", settings.lut_size}, {"samples", settings.samples}};
}

}

kernel::Result<Json> cook_ibl(const fs::path& source, const fs::path& cache_dir, const IblCookSettings& settings)
{
    try {
        const auto encoded_settings = encode_settings(settings);
        const auto bytes = read_source(source);
        const auto environment = read_environment(bytes);
        const auto inputs = ibl_cache_inputs(bytes, pbr_shader_source(), ibl_layout(), encoded_settings);
        const auto key = modules::sha256(inputs.dump());
        const auto object = cache_dir / (key + ".json");
        bool cache_hit = false;
        if (fs::exists(object)) {
            auto previous = load_ibl(object);
            if (!previous || previous->key != key) {
                return std::unexpected(kernel::Diagnostic{"E_PBR_IBL_CACHE", "Existing IBL cache object failed verification", path_text(object)});
            }
            cache_hit = true;
        } else {
            const Json payload{{"irradiance", Json::array({diffuse(environment, settings.diffuse_size, settings.samples)})},
                {"prefiltered", prefilter(environment, settings.specular_size, settings.samples)},
                {"brdf", brdf_lut(settings.lut_size, settings.samples)}};
            const Json document{{"schema_version", 1}, {"cache_key", key}, {"inputs", inputs},
                {"payload_sha256", modules::sha256(payload.dump())}, {"payload", payload}};
            const auto serialized = document.dump() + '\n';
            if (serialized.size() > max_ibl_artifact_bytes) throw std::invalid_argument("Cooked IBL artifact exceeds the size limit");
            fs::create_directories(cache_dir);
            modules::replace_file_atomically(object, serialized);
        }
        return Json{{"cache_key", key}, {"artifact", path_text(fs::absolute(object))}, {"cache_hit", cache_hit}, {"inputs", inputs}};
    } catch (const std::invalid_argument& error) {
        return std::unexpected(kernel::Diagnostic{"E_PBR_ENVIRONMENT", error.what(), path_text(source)});
    } catch (const Json::exception& error) {
        return std::unexpected(kernel::Diagnostic{"E_PBR_ENVIRONMENT", error.what(), path_text(source)});
    } catch (const std::exception& error) {
        return std::unexpected(kernel::Diagnostic{"E_PBR_IBL_COOK", error.what(), path_text(source)});
    }
}

}
