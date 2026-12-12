#include "modules/maha.assets/importers/gltf_detail.hpp"

#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>

namespace maha::assets::detail {
namespace {

Json translation(const float* source)
{
    const auto value = kernel::gltf_to_world({source[0], source[1], source[2]});
    return {value.x, value.y, value.z};
}

Json rotation(const float* source, std::string_view path)
{
    const double length = std::hypot(std::hypot(source[0], source[1]), std::hypot(source[2], source[3]));
    if (!std::isfinite(length) || std::abs(length - 1) > 0.0001) {
        fail("E_ANIMATION_DATA", path, "Rotation key or rest rotation must be a unit quaternion");
    }
    // Rotation axes are axial vectors, so the reflected basis also reverses their signs.
    const auto axis = kernel::gltf_to_world({source[0], source[1], source[2]});
    return {-axis.x / length, -axis.y / length, -axis.z / length, static_cast<double>(source[3]) / length};
}

Json scale(const float* source)
{
    return {source[2], source[0], source[1]};
}

std::string_view interpolation(cgltf_interpolation_type value, std::string_view path)
{
    if (value == cgltf_interpolation_type_linear) return "LINEAR";
    if (value == cgltf_interpolation_type_step) return "STEP";
    fail("E_ANIMATION_INTERPOLATION", path, "Only LINEAR and STEP are supported");
}

std::string_view channel(cgltf_animation_path_type value, std::string_view path)
{
    if (value == cgltf_animation_path_type_translation) return "translation";
    if (value == cgltf_animation_path_type_rotation) return "rotation";
    if (value == cgltf_animation_path_type_scale) return "scale";
    fail("E_ANIMATION_CHANNEL", path, "Only translation, rotation and scale channels are supported");
}

void float_accessor(const cgltf_accessor* accessor, cgltf_type type, std::string_view path)
{
    if (!accessor || accessor->type != type || accessor->component_type != cgltf_component_type_r_32f
        || accessor->normalized || !accessor->count) {
        fail("E_ANIMATION_DATA", path, "Expected float timestamps or TRS keyframes");
    }
}

Json key(cgltf_animation_path_type type, const float* source, std::string_view path)
{
    switch (type) {
    case cgltf_animation_path_type_translation: return translation(source);
    case cgltf_animation_path_type_rotation: return rotation(source, path);
    case cgltf_animation_path_type_scale: return scale(source);
    default: fail("E_ANIMATION_CHANNEL", path, "Unsupported animation channel");
    }
}

std::string skeleton_hash(const Json& nodes, const Json& skins)
{
    Json hierarchy = Json::array();
    for (const auto& node : nodes) {
        Json entry{{"local", node.at("local")}};
        if (node.contains("parent")) entry["parent"] = node.at("parent");
        if (node.contains("rest_trs")) entry["rest_trs"] = node.at("rest_trs");
        hierarchy.push_back(std::move(entry));
    }
    return modules::sha256(Json{{"nodes", std::move(hierarchy)}, {"skins", skins}}.dump());
}

}

Json rest_transform(const cgltf_node& node, std::string_view path)
{
    constexpr std::array<float, 3> no_translation{0, 0, 0};
    constexpr std::array<float, 3> unit_scale{1, 1, 1};
    constexpr std::array<float, 4> no_rotation{0, 0, 0, 1};
    return {
        {"translation", translation(node.has_translation ? node.translation : no_translation.data())},
        {"rotation", rotation(node.has_rotation ? node.rotation : no_rotation.data(), path)},
        {"scale", scale(node.has_scale ? node.scale : unit_scale.data())},
    };
}

void validate_animation_modes(const cgltf_data& data)
{
    if (!data.animations_count) return;
    try {
        // cgltf defaults unknown interpolation strings to LINEAR.
        const auto source = Json::parse(data.json, data.json + data.json_size);
        const auto& animations = source.at("animations");
        for (std::size_t clip = 0; clip < animations.size(); ++clip) {
            const auto& samplers = animations.at(clip).at("samplers");
            for (std::size_t track = 0; track < samplers.size(); ++track) {
                const auto& sampler = samplers.at(track);
                if (!sampler.contains("interpolation")) continue;
                const auto& method = sampler.at("interpolation");
                if (method != "LINEAR" && method != "STEP") {
                    fail("E_ANIMATION_INTERPOLATION",
                        "/animations/" + std::to_string(clip) + "/samplers/" + std::to_string(track),
                        "Only LINEAR and STEP are supported");
                }
            }
        }
    } catch (const Json::exception&) {
        fail("E_ANIMATION_DATA", "/animations", "Cannot validate animation sampler layout");
    }
}

Json cook_animation(const cgltf_data& data, const Json& nodes, const Json& skins)
{
    if (data.animations_count > 1024) fail("E_ANIMATION_DATA", "/animations", "Too many animation clips");
    Json clips = Json::array();
    std::size_t total_keys{};
    for (std::size_t index = 0; index < data.animations_count; ++index) {
        const auto& clip = data.animations[index];
        const auto path = std::string("/animations/") + std::to_string(index);
        if (!clip.channels_count || clip.channels_count > 8192) fail("E_ANIMATION_DATA", path, "Invalid animation channel count");
        Json tracks = Json::array();
        std::set<std::pair<std::size_t, cgltf_animation_path_type>> used;
        double duration{};
        for (std::size_t part = 0; part < clip.channels_count; ++part) {
            const auto& track = clip.channels[part];
            const auto label = path + "/channels/" + std::to_string(part);
            if (!track.sampler || !track.target_node) fail("E_ANIMATION_CHANNEL", label, "Animation needs a sampler and target node");
            const auto node = cgltf_node_index(&data, track.target_node);
            if (track.target_node->has_matrix || !used.emplace(node, track.target_path).second) {
                fail("E_ANIMATION_CHANNEL", label, "Animation needs a distinct TRS target on a TRS node");
            }
            const auto semantic = channel(track.target_path, label);
            const auto& sampler = *track.sampler;
            const auto method = interpolation(sampler.interpolation, label);
            const bool is_rotation = track.target_path == cgltf_animation_path_type_rotation;
            float_accessor(sampler.input, cgltf_type_scalar, label);
            float_accessor(sampler.output, is_rotation ? cgltf_type_vec4 : cgltf_type_vec3, label);
            if (sampler.input->count != sampler.output->count || sampler.input->count > max_elements - total_keys) {
                fail("E_ANIMATION_DATA", label, "Invalid animation keyframe count");
            }
            total_keys += sampler.input->count;
            const auto times = values(*sampler.input, label);
            const auto keys = values(*sampler.output, label);
            if (!sampler.input->has_min || !sampler.input->has_max
                || sampler.input->min[0] != times.front() || sampler.input->max[0] != times.back()) {
                fail("E_ANIMATION_DATA", label, "Animation timestamp bounds must match its first and last key");
            }
            Json points = Json::array();
            for (std::size_t i = 0; i < times.size(); ++i) {
                if (times[i] < 0 || (i && times[i] <= times[i - 1])) {
                    fail("E_ANIMATION_DATA", label, "Animation key times must strictly increase from a nonnegative time");
                }
                points.push_back(key(track.target_path, keys.data() + i * (is_rotation ? 4 : 3), label));
            }
            duration = std::max(duration, static_cast<double>(times.back()));
            tracks.push_back({{"node", node}, {"channel", semantic}, {"interpolation", method}, {"times", times},
                {"keys", std::move(points)}});
        }
        const auto name = clip.name && *clip.name ? std::string(clip.name) : "clip-" + std::to_string(index);
        clips.push_back({{"name", name}, {"duration_seconds", duration}, {"tracks", std::move(tracks)}});
    }
    return {
        {"schema_version", 1}, {"motion", "in_place"}, {"skeleton_sha256", skeleton_hash(nodes, skins)},
        {"clips", std::move(clips)},
    };
}

}
