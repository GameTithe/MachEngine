#include "modules/maha.animation/src/pose_detail.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <queue>
#include <set>
#include <string_view>

namespace maha::animation {
namespace {

using nlohmann::json;
using kernel::Diagnostic;
using kernel::Mat4;
using kernel::Vec4;

constexpr std::size_t max_nodes = 8192;
constexpr std::size_t max_joints = 128;
constexpr std::size_t max_keys = 1024 * 1024;

[[noreturn]] void fail(std::string code, std::string message)
{
    throw detail::diagnostic(std::move(code), std::move(message));
}

void require(bool condition, std::string_view message)
{
    if (!condition) fail("E_ANIMATION_DATA", std::string(message));
}

std::size_t index(const json& value, std::size_t limit)
{
    require(value.is_number_integer() && value >= 0, "Expected a nonnegative cooked index");
    const auto result = value.get<std::size_t>();
    require(result < limit, "Cooked index exceeds its table");
    return result;
}

double number(const json& value)
{
    require(value.is_number(), "Expected a cooked number");
    const auto result = value.get<double>();
    require(std::isfinite(result), "Cooked numbers must be finite");
    return result;
}

template<std::size_t Size>
std::array<double, Size> tuple(const json& value)
{
    require(value.is_array() && value.size() == Size, "Invalid animation tuple length");
    std::array<double, Size> result{};
    std::ranges::transform(value, result.begin(), number);
    return result;
}

kernel::Vec3 vec3(const json& value)
{
    const auto v = tuple<3>(value);
    return {v[0], v[1], v[2]};
}

kernel::Quat rotation(const json& value)
{
    const auto v = tuple<4>(value);
    const auto norm = std::hypot(std::hypot(v[0], v[1]), std::hypot(v[2], v[3]));
    require(std::abs(norm - 1) <= 1e-4, "Cooked rotation must be a unit quaternion");
    return {v[0] / norm, v[1] / norm, v[2] / norm, v[3] / norm};
}

Mat4 matrix(const json& value)
{
    require(value.is_array() && value.size() == 4, "Expected one affine row matrix");
    Mat4 result;
    std::ranges::transform(value, result.rows.begin(), tuple<4>);
    require(detail::finite_affine(result), "Expected a finite affine row matrix");
    return result;
}

bool same_matrix(const Mat4& left, const Mat4& right)
{
    for (std::size_t row = 0; row < left.rows.size(); ++row) {
        for (std::size_t column = 0; column < left.rows[row].size(); ++column) {
            const auto l = left.rows[row][column];
            const auto r = right.rows[row][column];
            if (std::abs(l - r) > 1e-5 * std::max({1.0, std::abs(l), std::abs(r)})) return false;
        }
    }
    return true;
}

const json& animation(const json& asset)
{
    require(asset.at("schema_version") == 1, "Unsupported cooked asset version");
    const auto& result = asset.at("animation");
    require(result.at("schema_version") == 1, "Unsupported cooked animation version");
    if (result.at("motion") != "in_place") fail("E_ANIMATION_OWNERSHIP", "Animation cannot own the character Transform");
    return result;
}

std::string skeleton(const json& animation)
{
    auto hash = animation.at("skeleton_sha256").get<std::string>();
    require(hash.size() == 64 && std::ranges::all_of(hash, [](char digit) {
        return (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f');
    }), "Invalid cooked skeleton identity");
    return hash;
}

Channel channel(const json& value)
{
    if (value == "translation") return Channel::translation;
    if (value == "rotation") return Channel::rotation;
    if (value == "scale") return Channel::scale;
    fail("E_ANIMATION_CHANNEL", "Only translation, rotation and scale are supported");
}

Interpolation interpolation(const json& value)
{
    if (value == "LINEAR") return Interpolation::linear;
    if (value == "STEP") return Interpolation::step;
    fail("E_ANIMATION_INTERPOLATION", "Only LINEAR and STEP animation tracks are supported");
}

}

kernel::Result<Rig> Rig::from_cooked(const json& asset, std::size_t skin_index)
{
    try {
        Rig result;
        // Cooked skins that predate clips still supply a bind pose.
        if (asset.contains("animation")) result.skeleton_ = skeleton(animation(asset));
        const auto& nodes = asset.at("nodes");
        require(nodes.is_array() && !nodes.empty() && nodes.size() <= max_nodes, "Invalid cooked node table");
        std::vector<std::vector<std::size_t>> children(nodes.size());
        std::queue<std::size_t> ready;
        for (std::size_t id = 0; id < nodes.size(); ++id) {
            const auto& entry = nodes[id];
            Node node{matrix(entry.at("local")), std::nullopt, std::nullopt};
            if (const auto parent = entry.find("parent"); parent != entry.end()) {
                node.parent = index(*parent, nodes.size());
                children[*node.parent].push_back(id);
            } else {
                ready.push(id);
            }
            if (const auto rest = entry.find("rest_trs"); rest != entry.end()) {
                node.rest = kernel::Transform{vec3(rest->at("translation")), rotation(rest->at("rotation")), vec3(rest->at("scale"))};
                const auto rebuilt = detail::compose(*node.rest);
                require(rebuilt && same_matrix(*rebuilt, node.local), "Rest TRS disagrees with the cooked node matrix");
            }
            result.nodes_.push_back(std::move(node));
        }
        while (!ready.empty()) {
            const auto node = ready.front();
            ready.pop();
            result.parent_first_.push_back(node);
            for (const auto child : children[node]) ready.push(child);
        }
        require(result.parent_first_.size() == result.nodes_.size(), "Cooked node hierarchy contains a cycle");

        const auto& skins = asset.at("skins");
        require(skins.is_array() && skin_index < skins.size(), "Selected skin is absent from the cooked mesh");
        const auto& skin = skins[skin_index];
        const auto& joints = skin.at("joints");
        const auto& inverse_bind = skin.at("inverse_bind");
        require(joints.is_array() && !joints.empty() && joints.size() <= max_joints
            && inverse_bind.is_array() && inverse_bind.size() == joints.size(), "Invalid cooked skin joints or inverse binds");
        std::set<std::size_t> unique;
        for (std::size_t slot = 0; slot < joints.size(); ++slot) {
            const auto joint = index(joints[slot], nodes.size());
            require(unique.insert(joint).second, "Cooked skin contains a duplicate joint");
            auto bind = matrix(inverse_bind[slot]);
            require(kernel::inverse(bind).has_value(), "Cooked skin inverse bind is singular");
            result.joints_.push_back(joint);
            result.inverse_bind_.push_back(std::move(bind));
        }
        return result;
    } catch (const Diagnostic& error) {
        return std::unexpected(error);
    } catch (const json::exception&) {
        return std::unexpected(detail::diagnostic("E_ANIMATION_DATA", "Invalid cooked rig layout"));
    }
}

kernel::Result<Clip> Clip::from_cooked(const json& asset, std::size_t clip_index)
{
    try {
        const auto& cooked = animation(asset);
        const auto& clips = cooked.at("clips");
        require(clips.is_array() && clip_index < clips.size(), "Selected clip is absent from the cooked mesh");
        const auto& entry = clips[clip_index];
        Clip result;
        result.skeleton_ = skeleton(cooked);
        result.name_ = entry.at("name").get<std::string>();
        result.duration_ = number(entry.at("duration_seconds"));
        require(!result.name_.empty(), "Cooked clip needs a name");
        const auto& tracks = entry.at("tracks");
        require(tracks.is_array() && !tracks.empty() && tracks.size() <= max_nodes, "Invalid cooked clip track table");
        const auto& nodes = asset.at("nodes");
        require(nodes.is_array() && !nodes.empty() && nodes.size() <= max_nodes, "Invalid cooked node table");
        std::set<std::pair<std::size_t, Channel>> seen;
        std::size_t key_count{};
        double end{};

        for (const auto& value : tracks) {
            Track track;
            track.node = index(value.at("node"), nodes.size());
            track.channel = channel(value.at("channel"));
            track.interpolation = interpolation(value.at("interpolation"));
            require(seen.emplace(track.node, track.channel).second, "Cooked clip has duplicate node/channel tracks");
            require(nodes[track.node].contains("rest_trs"), "Cooked animation track targets a matrix-only node");
            const auto& times = value.at("times");
            const auto& keys = value.at("keys");
            require(times.is_array() && keys.is_array() && !times.empty() && times.size() == keys.size()
                && times.size() <= max_keys - key_count, "Invalid cooked animation key counts");
            key_count += times.size();
            for (std::size_t item = 0; item < times.size(); ++item) {
                const auto timestamp = number(times[item]);
                require(timestamp >= 0 && (item == 0 || timestamp > track.times.back()), "Animation timestamps must strictly increase");
                track.times.push_back(timestamp);
                if (track.channel == Channel::rotation) {
                    const auto q = rotation(keys[item]);
                    track.keys.push_back({q.x, q.y, q.z, q.w});
                } else {
                    const auto v = vec3(keys[item]);
                    track.keys.push_back({v.x, v.y, v.z, 0});
                }
            }
            end = std::max(end, track.times.back());
            result.tracks_.push_back(std::move(track));
        }
        require(result.duration_ == end, "Cooked clip duration does not match its tracks");
        return result;
    } catch (const Diagnostic& error) {
        return std::unexpected(error);
    } catch (const json::exception&) {
        return std::unexpected(detail::diagnostic("E_ANIMATION_DATA", "Invalid cooked clip layout"));
    }
}

}
