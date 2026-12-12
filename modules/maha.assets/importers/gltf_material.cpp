#include "modules/maha.assets/importers/gltf_detail.hpp"
#include "modules/maha.assets/importers/texture.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace maha::assets::detail {
namespace {

constexpr std::string_view material_path = "/materials";

bool unit(double value)
{
    return std::isfinite(value) && value >= 0 && value <= 1;
}

template<std::size_t N>
std::array<float, N> unit_values(const float (&values)[N], std::string_view label)
{
    std::array<float, N> result{};
    std::ranges::copy(values, result.begin());
    if (!std::ranges::all_of(result, unit)) fail("E_ASSET_MATERIAL", label, "Material channels must be in [0, 1]");
    return result;
}

bool wrap_mode(cgltf_wrap_mode mode)
{
    return mode == cgltf_wrap_mode_repeat || mode == cgltf_wrap_mode_mirrored_repeat || mode == cgltf_wrap_mode_clamp_to_edge;
}

bool min_filter(cgltf_filter_type filter)
{
    return filter == cgltf_filter_type_undefined || filter == cgltf_filter_type_nearest || filter == cgltf_filter_type_linear
        || filter == cgltf_filter_type_nearest_mipmap_nearest || filter == cgltf_filter_type_linear_mipmap_nearest
        || filter == cgltf_filter_type_nearest_mipmap_linear || filter == cgltf_filter_type_linear_mipmap_linear;
}

class Textures {
public:
    Textures(const cgltf_data& data, Inputs& inputs, ImportedAsset& output)
        : data_(data), inputs_(inputs), output_(output) {}

    Json binding(const cgltf_texture_view& view, TextureRole role)
    {
        const auto& texture = *view.texture;
        if (!texture.image || view.texcoord < 0 || view.texcoord > 1 || view.has_transform) {
            fail("E_ASSET_TEXTURE", material_path, "Texture needs a core PNG/JPEG image and TEXCOORD_0 or TEXCOORD_1");
        }
        const auto image_index = cgltf_image_index(&data_, texture.image);
        const auto key = std::make_pair(image_index, role);
        auto existing = decoded_.find(key);
        if (existing == decoded_.end()) {
            const auto& image = *texture.image;
            const auto image_label = std::string("/images/") + std::to_string(image_index);
            std::string_view mime = image.mime_type ? image.mime_type : "";
            std::string_view bytes;
            if (image.uri && !image.buffer_view) {
                std::string_view uri_mime;
                bytes = inputs_.uri(image.uri, &uri_mime);
                if (!uri_mime.empty()) {
                    if (!mime.empty() && mime != uri_mime) fail("E_ASSET_TEXTURE", image_label, "Image media types disagree");
                    mime = uri_mime;
                }
            } else if (image.buffer_view && !image.uri && !mime.empty()) {
                const auto& view = *image.buffer_view;
                const auto* start = reinterpret_cast<const char*>(cgltf_buffer_view_data(&view));
                if (!start) fail("E_ASSET_TEXTURE", image_label, "Image view has no buffer");
                bytes = std::string_view(start, view.size);
            } else {
                fail("E_ASSET_TEXTURE", image_label, "Expected either an image URI or a typed image buffer view");
            }
            auto cooked = cook_texture(bytes, mime, role, image_label, output_.pixels);
            cooked["image_index"] = image_index;
            existing = decoded_.emplace(key, descriptions_.size()).first;
            descriptions_.push_back(std::move(cooked));
        }
        Json result = {{"texture", existing->second}, {"uv", view.texcoord}};
        if (texture.sampler) {
            const auto& sampler = *texture.sampler;
            if (!wrap_mode(sampler.wrap_s) || !wrap_mode(sampler.wrap_t) || !min_filter(sampler.min_filter)
                || (sampler.mag_filter != cgltf_filter_type_undefined && sampler.mag_filter != cgltf_filter_type_nearest
                    && sampler.mag_filter != cgltf_filter_type_linear)) {
                fail("E_ASSET_TEXTURE", material_path, "Invalid texture sampler");
            }
            result["sampler"] = {{"wrap_s", sampler.wrap_s}, {"wrap_t", sampler.wrap_t},
                {"min_filter", sampler.min_filter}, {"mag_filter", sampler.mag_filter}};
        } else {
            result["sampler"] = {{"wrap_s", cgltf_wrap_mode_repeat}, {"wrap_t", cgltf_wrap_mode_repeat},
                {"min_filter", cgltf_filter_type_undefined}, {"mag_filter", cgltf_filter_type_undefined}};
        }
        if (role == TextureRole::normal) {
            if (!std::isfinite(view.scale)) fail("E_ASSET_MATERIAL", material_path, "Normal scale must be finite");
            result["scale"] = view.scale;
        }
        if (role == TextureRole::occlusion) {
            if (!unit(view.scale)) fail("E_ASSET_MATERIAL", material_path, "Occlusion strength must be in [0, 1]");
            result["strength"] = view.scale;
        }
        return result;
    }

    Json finish() { return std::move(descriptions_); }

private:
    const cgltf_data& data_;
    Inputs& inputs_;
    ImportedAsset& output_;
    std::map<std::pair<std::size_t, TextureRole>, std::size_t> decoded_;
    Json descriptions_ = Json::array();
};

Json material(const cgltf_material& source, Textures& textures, std::string_view label)
{
    if (source.alpha_mode != cgltf_alpha_mode_opaque && source.alpha_mode != cgltf_alpha_mode_mask) {
        fail("E_ASSET_MATERIAL", label, "Only OPAQUE and MASK materials are supported");
    }
    if (source.unlit || source.has_pbr_specular_glossiness || source.has_clearcoat || source.has_transmission
        || source.has_volume || source.has_ior || source.has_specular || source.has_sheen || source.has_emissive_strength
        || source.has_iridescence || source.has_diffuse_transmission || source.has_anisotropy || source.has_dispersion) {
        fail("E_ASSET_MATERIAL", label, "Material uses a shading model outside the cook contract");
    }
    if (!std::isfinite(source.alpha_cutoff) || source.alpha_cutoff < 0) {
        fail("E_ASSET_MATERIAL", label, "Alpha cutoff must be finite and nonnegative");
    }

    auto pbr = source.pbr_metallic_roughness;
    if (!source.has_pbr_metallic_roughness) {
        std::ranges::fill(pbr.base_color_factor, 1.0F);
        pbr.metallic_factor = 1;
        pbr.roughness_factor = 1;
    }
    if (!unit(pbr.metallic_factor) || !unit(pbr.roughness_factor)) {
        fail("E_ASSET_MATERIAL", label, "Metallic and roughness factors must be in [0, 1]");
    }
    Json sampled = Json::object();
    const std::array<std::pair<TextureRole, const cgltf_texture_view*>, 5> views{
        std::pair{TextureRole::base_color, &pbr.base_color_texture},
        std::pair{TextureRole::emissive, &source.emissive_texture},
        std::pair{TextureRole::normal, &source.normal_texture},
        std::pair{TextureRole::metallic_roughness, &pbr.metallic_roughness_texture},
        std::pair{TextureRole::occlusion, &source.occlusion_texture},
    };
    const std::array names{"base_color", "emissive", "normal", "metallic_roughness", "occlusion"};
    for (std::size_t index = 0; index < views.size(); ++index) {
        const auto [role, view] = views[index];
        if (view->texture) sampled[names[index]] = textures.binding(*view, role);
    }
    Json variants = {{"pbr", {{"metallic", pbr.metallic_factor}, {"roughness", pbr.roughness_factor}}}};
    if (sampled.contains("metallic_roughness")) {
        variants["pbr"]["metallic_roughness_texture"] = std::move(sampled["metallic_roughness"]);
        sampled.erase("metallic_roughness");
    }
    return {
        {"common", {{"base_color", unit_values(pbr.base_color_factor, label)},
            {"emissive", unit_values(source.emissive_factor, label)},
            {"alpha", {{"mode", source.alpha_mode == cgltf_alpha_mode_mask ? "MASK" : "OPAQUE"}, {"cutoff", source.alpha_cutoff}}},
            {"double_sided", static_cast<bool>(source.double_sided)}, {"cast_shadows", true}, {"receive_shadows", true},
            {"textures", std::move(sampled)}}},
        {"variants", std::move(variants)},
    };
}

void add_variants(Json& materials, const Json& source, std::size_t default_index)
{
    for (const auto& entry : source.at("materials")) {
        const auto index = entry.at("index").is_null() ? default_index : entry.at("index").get<std::size_t>();
        if (index >= materials.size() || (!entry.at("index").is_null() && index == default_index)
            || materials[index].at("variants").contains("toon")) {
            fail("E_ASSET_STYLE", material_path, "Toon override has an unknown or duplicate material index");
        }
        const auto& toon = entry.at("toon");
        const auto& thresholds = toon.at("bands");
        if (thresholds.empty() || thresholds.size() > 7) {
            fail("E_ASSET_STYLE", material_path, "Toon requires one to seven thresholds");
        }
        float previous = 0;
        for (const auto& threshold : thresholds) {
            const auto value = threshold.get<double>();
            if (!(value > 0 && value < 1)) fail("E_ASSET_STYLE", material_path, "Toon bands must stay within (0, 1)");
            const auto gpu_value = static_cast<float>(value);
            if (!(gpu_value > previous && gpu_value < 1)) {
                fail("E_ASSET_STYLE", material_path, "Toon bands must stay distinct within (0, 1) in GPU precision");
            }
            previous = gpu_value;
        }
        for (const auto& channel : toon.at("shadow_color")) {
            if (!unit(channel.get<double>())) fail("E_ASSET_STYLE", material_path, "Toon shadow color must be linear [0, 1]");
        }
        const auto outline_width = toon.at("outline_width").get<double>();
        if (!(outline_width >= 0 && outline_width <= 8)) fail("E_ASSET_STYLE", material_path, "Toon outlines use [0, 8] pixels");
        materials[index]["variants"]["toon"] = toon;
    }
}

} // namespace

Json cook_materials(const cgltf_data& data, Inputs& inputs, const Json& variants, std::string_view style, ImportedAsset& output)
{
    std::vector<bool> used(data.materials_count + 1);
    for (std::size_t mesh = 0; mesh < data.meshes_count; ++mesh) {
        for (std::size_t part = 0; part < data.meshes[mesh].primitives_count; ++part) {
            const auto* link = data.meshes[mesh].primitives[part].material;
            used[link ? cgltf_material_index(&data, link) : data.materials_count] = true;
        }
    }

    Textures textures(data, inputs, output);
    Json materials = Json::array();
    for (std::size_t index = 0; index < data.materials_count; ++index) {
        materials.push_back(material(data.materials[index], textures, "/materials/" + std::to_string(index)));
    }
    if (used.back()) {
        cgltf_material default_source{};
        default_source.alpha_mode = cgltf_alpha_mode_opaque;
        default_source.alpha_cutoff = 0.5F;
        materials.push_back(material(default_source, textures, "/materials/default"));
    }

    add_variants(materials, variants, data.materials_count);
    Json missing = Json::array();
    for (std::size_t index = 0; index < materials.size(); ++index) {
        if (used[index] && !materials[index].at("variants").contains(style)) {
            missing.push_back(index == data.materials_count ? Json(nullptr) : Json(index));
        }
    }
    if (!missing.empty()) fail("E_ASSET_STYLE", material_path, "Missing requested " + std::string(style) + " variants: " + missing.dump());

    output.document["textures"] = textures.finish();
    output.document["style"] = style;
    return materials;
}

} // namespace maha::assets::detail
