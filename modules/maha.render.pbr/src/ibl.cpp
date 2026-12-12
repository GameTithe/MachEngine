#include "modules/maha.render.pbr/ibl.hpp"

#include "engine/modules/resolver.hpp"
#include "engine/render/render_graph.hpp"

#include <algorithm>
#include <bit>
#include <fstream>

namespace maha::pbr {
namespace {

using modules::Json;
using modules::ValidationError;

std::string path_text(const std::filesystem::path& path)
{
    const auto value = path.u8string();
    return {value.begin(), value.end()};
}

bool valid_hash(std::string_view value)
{
    return value.size() == 64 && std::ranges::all_of(value, [](char c) {
        return (c >= 'a' && c <= 'f') || (c >= '0' && c <= '9');
    });
}

template<std::size_t Size>
std::array<float, Size> texel(const Json& value, float max_value)
{
    if (!value.is_array() || value.size() != Size) throw std::invalid_argument("Incorrect IBL component count");
    std::array<float, Size> result{};
    for (std::size_t i = 0; i < Size; ++i) {
        const auto number = value.at(i).get<double>();
        if (!(number >= 0 && number <= max_value)) throw std::invalid_argument("IBL texels must be finite and in range");
        result[i] = static_cast<float>(number);
    }
    return result;
}

std::uint32_t size_value(const Json& cluster, std::string_view field, std::uint32_t limit)
{
    const auto& value = cluster.at(field);
    if (!value.is_number_integer() || value < 1 || value > limit) throw std::invalid_argument("IBL dimensions exceed the supported range");
    return value.get<std::uint32_t>();
}

std::vector<contracts::RenderCubeMip> cube(const Json& value, bool prefiltered)
{
    if (!value.is_array() || value.empty() || value.size() > (prefiltered ? 7 : 1)) {
        throw std::invalid_argument("Invalid IBL cube mip count");
    }
    std::vector<contracts::RenderCubeMip> result;
    for (const auto& entry : value) {
        contracts::RenderCubeMip mip{.size = size_value(entry, "size", 64)};
        if (std::popcount(mip.size) != 1 || (!result.empty() &&
            (result.back().size == 1 || mip.size != result.back().size / 2))) {
            throw std::invalid_argument("IBL cube mips must halve a power-of-two edge size");
        }
        const auto& faces = entry.at("faces");
        if (!faces.is_array() || faces.size() != mip.faces.size()) throw std::invalid_argument("IBL cube needs six faces");
        for (std::size_t i = 0; i < mip.faces.size(); ++i) {
            const auto& face = faces.at(i);
            if (!face.is_array() || face.size() != mip.size * mip.size) throw std::invalid_argument("Wrong IBL cube face dimensions");
            auto& output = mip.faces[i];
            output.reserve(face.size());
            for (const auto& pixel : face) {
                const auto color = texel<4>(pixel, static_cast<float>(maximum_radiance));
                if (color[3] != 1) throw std::invalid_argument("IBL cube opacity must be one");
                output.push_back(color);
            }
        }
        result.push_back(std::move(mip));
    }
    if (prefiltered && result.back().size != 1) throw std::invalid_argument("IBL cube must reach a 1x1 specular mip");
    return result;
}

std::shared_ptr<const contracts::RenderIbl> decode(const Json& payload)
{
    auto result = std::make_shared<contracts::RenderIbl>();
    result->irradiance = cube(payload.at("irradiance"), false);
    result->prefiltered = cube(payload.at("prefiltered"), true);
    const auto& lut = payload.at("brdf");
    result->brdf_width = size_value(lut, "width", 128);
    result->brdf_height = size_value(lut, "height", 128);
    const auto& pixels = lut.at("pixels");
    if (!pixels.is_array() || pixels.size() != result->brdf_width * result->brdf_height) {
        throw std::invalid_argument("Wrong IBL BRDF LUT dimensions");
    }
    result->brdf_rg.reserve(pixels.size());
    for (const auto& pixel : pixels) {
        const auto value = texel<2>(pixel, 1.0F);
        if (value[0] + value[1] > 1.00001F) throw std::invalid_argument("BRDF LUT exceeds the energy bound");
        result->brdf_rg.push_back(value);
    }
    return result;
}

}

std::string_view ibl_layout() noexcept { return render::scene_style_layout_signature; }

Json ibl_cache_inputs(std::string_view source, std::string_view shader, std::string_view layout, const Json& settings)
{
    return {{"algorithm", ibl_algorithm}, {"source_sha256", modules::sha256(source)},
        {"shader_sha256", modules::sha256(shader)}, {"layout_sha256", modules::sha256(layout)}, {"settings", settings}};
}

std::string ibl_key(std::string_view source, std::string_view shader, std::string_view layout, const Json& settings)
{
    return modules::sha256(ibl_cache_inputs(source, shader, layout, settings).dump());
}

kernel::Result<IblArtifact> load_ibl(const std::filesystem::path& file)
{
    try {
        std::error_code error;
        const auto size = std::filesystem::file_size(file, error);
        if (error) return std::unexpected(kernel::Diagnostic{"E_PBR_IBL_MISSING", "Configured IBL is unavailable", path_text(file)});
        if (size == 0 || size > max_ibl_artifact_bytes) throw std::invalid_argument("IBL artifact size is out of range");
        std::ifstream stream(file, std::ios::binary);
        if (!stream) return std::unexpected(kernel::Diagnostic{"E_PBR_IBL_MISSING", "Cannot open configured IBL", path_text(file)});
        std::string bytes(static_cast<std::size_t>(size), '\0');
        if (!stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) ||
            stream.peek() != std::char_traits<char>::eof()) throw std::invalid_argument("IBL changed while reading");
        const auto document = Json::parse(bytes);
        const auto& inputs = document.at("inputs");
        const auto& payload = document.at("payload");
        const auto key = document.at("cache_key").get<std::string>();
        if (document.at("schema_version") != 1 || inputs.at("algorithm").get_ref<const std::string&>() != ibl_algorithm ||
            !valid_hash(inputs.at("source_sha256").get_ref<const std::string&>()) || !inputs.at("settings").is_object() ||
            key != modules::sha256(inputs.dump()) || document.at("payload_sha256") != modules::sha256(payload.dump())) {
            throw std::invalid_argument("IBL cache identity or payload digest is invalid");
        }
        if (inputs.at("shader_sha256") != modules::sha256(pbr_shader_source()) ||
            inputs.at("layout_sha256") != modules::sha256(ibl_layout())) {
            return std::unexpected(kernel::Diagnostic{"E_PBR_IBL_STALE", "Cooked IBL shader or layout has changed", path_text(file)});
        }
        return IblArtifact{decode(payload), key};
    } catch (const std::exception& error) {
        return std::unexpected(kernel::Diagnostic{"E_PBR_IBL_INVALID", error.what(), path_text(file)});
    }
}

}
