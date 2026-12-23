#include "engine/assets/render_asset.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace maha::assets {
namespace {

using modules::Json;
using namespace contracts;

[[noreturn]] void invalid(std::string_view path, std::string_view message)
{
    throw modules::ValidationError("E_ASSET_RENDER", std::string(path), std::string(message));
}

const Json& array_at(const Json& data, std::string_view key)
{
    const auto& field = data.at(key);
    if (!field.is_array()) invalid(key, "Expected a cooked array");
    return field;
}

std::size_t index_of(const Json& value, std::size_t count, std::string_view path)
{
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() >= count) invalid(path, "Cooked index outside its array");
    return value.get<std::size_t>();
}

float finite_float(const Json& value, std::string_view path)
{
    if (!value.is_number()) invalid(path, "Expected a numeric field");
    const auto number = value.get<double>();
    if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max()) invalid(path, "Expected a finite float");
    return static_cast<float>(number);
}

template<std::size_t N>
std::array<float, N> vector_field(const Json& value, std::string_view path)
{
    if (!value.is_array() || value.size() != N) invalid(path, "Incorrect cooked vector size");
    std::array<float, N> result{};
    std::transform(value.begin(), value.end(), result.begin(), [&](const Json& entry) { return finite_float(entry, path); });
    return result;
}

std::optional<RenderTextureBinding> texture_binding(const Json& material, std::string_view field, std::size_t texture_count)
{
    const auto found = material.find(field);
    if (found == material.end()) return {};
    const auto& sampler = found->at("sampler");
    return RenderTextureBinding{
        static_cast<std::uint32_t>(index_of(found->at("texture"), texture_count, field)),
        static_cast<std::uint32_t>(index_of(found->at("uv"), 2, field)),
        sampler.at("min_filter").get<std::uint32_t>(),
        sampler.at("mag_filter").get<std::uint32_t>(),
        sampler.at("wrap_s").get<std::uint32_t>(),
        sampler.at("wrap_t").get<std::uint32_t>(),
    };
}

RenderMaterial load_material(const Json& material, std::size_t texture_count)
{
    const auto& common = material.at("common");
    const auto& textures = common.at("textures");
    const auto& alpha = common.at("alpha");
    const auto& pbr = material.at("variants").at("pbr");
    if (alpha.at("mode") != "MASK" && alpha.at("mode") != "OPAQUE") invalid("alpha", "Unsupported alpha mode");
    RenderMaterial result;
    result.base_color = vector_field<4>(common.at("base_color"), "base_color");
    result.emissive = vector_field<3>(common.at("emissive"), "emissive");
    result.metallic = finite_float(pbr.at("metallic"), "metallic");
    result.roughness = finite_float(pbr.at("roughness"), "roughness");
    result.alpha_mask = alpha.at("mode") == "MASK";
    result.alpha_cutoff = finite_float(alpha.at("cutoff"), "cutoff");
    result.double_sided = common.at("double_sided").get<bool>();
    result.cast_shadows = common.at("cast_shadows").get<bool>();
    result.receive_shadows = common.at("receive_shadows").get<bool>();
    result.base_color_texture = texture_binding(textures, "base_color", texture_count);
    result.normal_texture = texture_binding(textures, "normal", texture_count);
    result.emissive_texture = texture_binding(textures, "emissive", texture_count);
    result.occlusion_texture = texture_binding(textures, "occlusion", texture_count);
    result.metallic_roughness_texture = texture_binding(pbr, "metallic_roughness_texture", texture_count);
    if (result.normal_texture) result.normal_scale = finite_float(textures.at("normal").at("scale"), "normal/scale");
    if (result.occlusion_texture) result.occlusion_strength = finite_float(textures.at("occlusion").at("strength"), "occlusion/strength");
    const auto found = material.at("variants").find("toon");
    if (found != material.at("variants").end()) {
        RenderToonMaterial toon;
        for (const auto& threshold : array_at(*found, "bands")) {
            toon.thresholds.push_back(finite_float(threshold, "toon/bands"));
        }
        toon.shadow_color_linear = vector_field<3>(found->at("shadow_color"), "toon/shadow_color");
        toon.outline_width_px = finite_float(found->at("outline_width"), "toon/outline_width");
        result.toon = std::move(toon);
    }
    return result;
}

RenderTexture load_texture(const Json& data, const std::string& pixels)
{
    const auto& transfer = data.at("transfer");
    if (transfer != "srgb_rgb_linear_alpha" && transfer != "linear") invalid("transfer", "Unknown texture transfer");
    RenderTexture result{transfer == "srgb_rgb_linear_alpha", {}};
    const auto& descriptions = array_at(data, "mips");
    if (descriptions.empty() || descriptions.size() > 15) invalid("mips", "Invalid mip count");
    for (const auto& mip : descriptions) {
        const auto width = index_of(mip.at("width"), 16'385, "width");
        const auto height = index_of(mip.at("height"), 16'385, "height");
        const auto offset = index_of(mip.at("offset"), pixels.size(), "offset");
        const auto bytes = width * height * 4;
        if (width == 0 || height == 0 || mip.at("size") != bytes || bytes > pixels.size() - offset) {
            invalid("mips", "Cooked texture byte range does not match its dimensions");
        }
        const auto* start = reinterpret_cast<const std::uint8_t*>(pixels.data() + offset);
        result.mips.push_back({static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), {start, start + bytes}});
    }
    return result;
}

RenderPrimitive load_primitive(const Json& data, std::size_t material_count)
{
    RenderPrimitive result;
    result.material = static_cast<std::uint32_t>(index_of(data.at("material"), material_count, "material"));
    const auto& vertices = array_at(data, "vertices");
    const auto& indices = array_at(data, "indices");
    if (vertices.empty() || indices.empty() || indices.size() % 3 || vertices.size() > std::numeric_limits<std::uint32_t>::max()) {
        invalid("mesh", "Expected indexed triangles");
    }
    result.skinned = data.contains("skin");
    if (result.skinned && (array_at(data.at("skin"), "joints").size() != vertices.size()
        || array_at(data.at("skin"), "weights").size() != vertices.size())) invalid("skin", "Missing per-vertex skin influences");
    result.vertices.reserve(vertices.size());
    result.indices.reserve(indices.size());
    for (const auto& index : indices) result.indices.push_back(static_cast<std::uint32_t>(index_of(index, vertices.size(), "indices")));
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const auto& source = vertices[i];
        RenderVertex vertex;
        vertex.position = vector_field<3>(source.at("position"), "position");
        vertex.normal = vector_field<3>(source.at("normal"), "normal");
        if (source.contains("tangent")) vertex.tangent = vector_field<4>(source.at("tangent"), "tangent");
        if (source.contains("color")) vertex.color = vector_field<4>(source.at("color"), "color");
        if (source.contains("uv")) {
            const auto& uv = source.at("uv");
            if (uv.contains("0")) vertex.uv0 = vector_field<2>(uv.at("0"), "uv/0");
            if (uv.contains("1")) vertex.uv1 = vector_field<2>(uv.at("1"), "uv/1");
        }
        if (result.skinned) {
            const auto& skin = data.at("skin");
            const auto& joints = skin.at("joints")[i];
            if (!joints.is_array() || joints.size() != 4) invalid("skin/joints", "Expected four joint indices");
            for (std::size_t joint = 0; joint < 4; ++joint) {
                vertex.joints[joint] = static_cast<std::uint32_t>(index_of(joints[joint], 128, "skin/joints"));
            }
            vertex.weights = vector_field<4>(skin.at("weights")[i], "skin/weights");
        }
        result.vertices.push_back(vertex);
    }
    return result;
}

struct MeshSpan {
    std::uint32_t first{};
    std::uint32_t end{};
};

std::vector<RenderPart> select_parts(const Json& cooked, std::span<const MeshSpan> meshes, RenderAsset& geometry)
{
    const auto& nodes = array_at(cooked, "nodes");
    const auto& scenes = array_at(cooked, "scenes");
    const auto& skins = array_at(cooked, "skins");
    std::vector<RenderPart> parts;
    std::map<std::uint32_t, std::uint32_t> rigid_variants;
    const auto rigid_primitive = [&](std::uint32_t primitive) {
        if (!geometry.primitives[primitive].skinned) return primitive;
        auto [entry, inserted] = rigid_variants.try_emplace(primitive, static_cast<std::uint32_t>(geometry.primitives.size()));
        if (inserted) {
            auto rigid = geometry.primitives[primitive];
            rigid.skinned = false;
            geometry.primitives.push_back(std::move(rigid));
        }
        return entry->second;
    };
    if (nodes.empty() && scenes.empty()) {
        const auto count = geometry.primitives.size();
        for (std::uint32_t i = 0; i < count; ++i) parts.push_back({rigid_primitive(i)});
        return parts;
    }

    std::vector<std::vector<std::size_t>> children(nodes.size());
    std::vector<std::size_t> visible_roots;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].contains("parent")) children[index_of(nodes[i].at("parent"), nodes.size(), "parent")].push_back(i);
        else if (scenes.empty()) visible_roots.push_back(i);
    }
    if (!scenes.empty()) {
        const auto default_scene = cooked.contains("default_scene")
            ? index_of(cooked.at("default_scene"), scenes.size(), "default_scene") : 0;
        for (const auto& root : array_at(scenes[default_scene], "roots")) {
            visible_roots.push_back(index_of(root, nodes.size(), "root"));
        }
    }

    geometry.node_head_masks.resize(nodes.size());
    std::vector<bool> visited(nodes.size());
    std::vector<std::pair<std::size_t, kernel::Mat4>> pending;
    for (const auto root : visible_roots) pending.emplace_back(root, kernel::Mat4::identity());
    for (std::size_t queue_index = 0; queue_index < pending.size(); ++queue_index) {
        const auto [index, parent_transform] = pending[queue_index];
        if (visited[index]) invalid("nodes", "Cooked scene contains a redundant or cyclic node reference");
        visited[index] = true;
        const auto& node = nodes[index];
        const auto& local = array_at(node, "local");
        if (local.size() != 4) invalid("nodes/local", "Expected a row-major transform");
        kernel::Mat4 transform;
        for (std::size_t row = 0; row < 4; ++row) {
            const auto values = vector_field<4>(local[row], "nodes/local");
            std::copy(values.begin(), values.end(), transform.rows[row].begin());
        }
        const auto world = transform * parent_transform;
        for (const auto child : children[index]) pending.emplace_back(child, world);
        if (!node.contains("mesh")) continue;
        const auto range = meshes[index_of(node.at("mesh"), meshes.size(), "nodes/mesh")];
        std::optional<std::size_t> skin;
        if (node.contains("skin")) skin = index_of(node.at("skin"), skins.size(), "nodes/skin");
        auto& head = geometry.node_head_masks[index];
        head.whole_mesh = node.value("head_mesh", false);
        if (skin && node.contains("head_joint")) {
            head.joint = static_cast<std::uint32_t>(index_of(node.at("head_joint"),
                array_at(skins[*skin], "joints").size(), "nodes/head_joint"));
        }
        for (auto primitive = range.first; primitive < range.end; ++primitive) {
            if (skin && !geometry.primitives[primitive].skinned) invalid("nodes/skin", "Skinned node has no primitive influences");
            parts.push_back({skin ? primitive : rigid_primitive(primitive), index, world, skin});
        }
    }
    return parts;
}

}

CookedRenderAsset load_render_asset(const ReadyAsset& ready)
{
    const auto id = ready.record.at("asset_id").get<std::string>();
    try {
        auto asset = std::make_shared<contracts::RenderAsset>();
        asset->content_id = ready.record.at("asset_sha256").get<std::string>() + ":" + ready.record.at("pixels_sha256").get<std::string>();
        for (const auto& texture : array_at(ready.metadata, "textures")) asset->textures.push_back(load_texture(texture, ready.pixels));
        for (const auto& material : array_at(ready.metadata, "materials")) {
            asset->materials.push_back(load_material(material, asset->textures.size()));
        }
        std::vector<MeshSpan> meshes;
        for (const auto& mesh : array_at(ready.metadata, "meshes")) {
            const auto first = static_cast<std::uint32_t>(asset->primitives.size());
            for (const auto& primitive : array_at(mesh, "primitives")) {
                asset->primitives.push_back(load_primitive(primitive, asset->materials.size()));
            }
            meshes.push_back({first, static_cast<std::uint32_t>(asset->primitives.size())});
        }
        auto parts = select_parts(ready.metadata, meshes, *asset);
        if (parts.empty()) invalid("meshes", "Selected cooked scene contains no drawable meshes");
        return {std::move(asset), std::move(parts)};
    } catch (const Json::exception& error) {
        invalid(id, error.what());
    }
}

}
