#include "modules/maha.animation/src/pose_detail.hpp"

#include "engine/kernel/fixed_clock.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace maha::animation {
namespace detail {

bool finite_affine(const kernel::Mat4& matrix)
{
    for (const auto& row : matrix.rows) {
        if (!std::ranges::all_of(row, [](double value) { return std::isfinite(value); })) return false;
    }
    return matrix.rows[0][3] == 0 && matrix.rows[1][3] == 0
        && matrix.rows[2][3] == 0 && matrix.rows[3][3] == 1;
}

kernel::Diagnostic diagnostic(std::string code, std::string message, std::string path)
{
    return {std::move(code), std::move(message), std::move(path)};
}

kernel::Result<kernel::Mat4> compose(const kernel::Transform& transform)
{
    auto output = kernel::local_matrix({transform.translation, transform.rotation});
    if (!output) return output;
    const std::array scale{transform.scale.x, transform.scale.y, transform.scale.z};
    for (std::size_t row = 0; row < scale.size(); ++row) {
        for (std::size_t column = 0; column < scale.size(); ++column) {
            output->rows[row][column] *= scale[row];
        }
    }
    if (!finite_affine(*output)) return std::unexpected(diagnostic("E_ANIMATION_DATA", "Animated local matrix is not finite"));
    return output;
}

}

namespace {

using kernel::Vec4;
using detail::diagnostic;

Vec4 blend(Vec4 a, Vec4 b, double amount)
{
    return {std::lerp(a.x, b.x, amount), std::lerp(a.y, b.y, amount),
        std::lerp(a.z, b.z, amount), std::lerp(a.w, b.w, amount)};
}

Vec4 slerp(Vec4 first, Vec4 second, double amount)
{
    auto dot = first.x * second.x + first.y * second.y + first.z * second.z + first.w * second.w;
    if (dot < 0) {
        second = {-second.x, -second.y, -second.z, -second.w};
        dot = -dot;
    }
    dot = std::clamp(dot, 0.0, 1.0);
    Vec4 result;
    if (dot > 0.9995) {
        result = blend(first, second, amount);
    } else {
        const double angle = std::acos(dot);
        const double denominator = std::sin(angle);
        const double left = std::sin((1 - amount) * angle) / denominator;
        const double right = std::sin(amount * angle) / denominator;
        result = {left * first.x + right * second.x, left * first.y + right * second.y,
            left * first.z + right * second.z, left * first.w + right * second.w};
    }
    const auto norm = std::hypot(std::hypot(result.x, result.y), std::hypot(result.z, result.w));
    return {result.x / norm, result.y / norm, result.z / norm, result.w / norm};
}

Vec4 track_value(Channel channel, Interpolation interpolation, std::span<const double> times,
    std::span<const Vec4> keys, double seconds)
{
    const auto next = std::ranges::upper_bound(times, seconds);
    if (next == times.begin()) return keys.front();
    if (next == times.end()) return keys.back();
    const auto right = static_cast<std::size_t>(next - times.begin());
    const auto left = right - 1;
    if (interpolation == Interpolation::step) return keys[left];
    const auto fraction = (seconds - times[left]) / (times[right] - times[left]);
    return channel == Channel::rotation ? slerp(keys[left], keys[right], fraction)
        : blend(keys[left], keys[right], fraction);
}

}

Animator::Animator(Rig rig) : rig_(std::move(rig)) {}

kernel::Result<void> Animator::on_event(std::uint64_t fixed_tick, std::shared_ptr<const Clip> clip,
    Playback playback, Motion motion, unsigned blend_ticks, std::optional<ClipTiming> timing)
{
    if (motion != Motion::in_place) {
        return std::unexpected(diagnostic("E_ANIMATION_OWNERSHIP", "Character Transform belongs to the movement motor"));
    }
    if (playback != Playback::once && playback != Playback::loop) {
        return std::unexpected(diagnostic("E_ANIMATION_EVENT", "Unknown animation playback mode"));
    }
    if (clip_ && fixed_tick < started_tick_) {
        return std::unexpected(diagnostic("E_ANIMATION_TICK", "Gameplay animation event arrived out of tick order"));
    }
    if (!clip || clip->skeleton_ != rig_.skeleton_
        || !std::ranges::all_of(clip->tracks_, [this](const auto& track) {
            return track.node < rig_.nodes_.size() && rig_.nodes_[track.node].rest.has_value();
        })) {
        return std::unexpected(diagnostic("E_ANIMATION_SKELETON", "Clip does not match the active rig"));
    }
    if (timing && (playback != Playback::once || timing->event_tick >= timing->duration_ticks ||
        timing->source_tick >= clip->duration_ * kernel::FixedClock::ticks_per_second)) {
        return std::unexpected(diagnostic("E_ANIMATION_TIMING", "Contact must be inside a one-shot clip"));
    }
    // Freeze the outgoing local pose, including an interrupted fade. Blending skin matrices can shear limbs.
    blend_ticks = clip_ ? blend_ticks : 0;
    transition_ = blend_ticks ? local_pose(fixed_tick) : Locals{};
    blend_ticks_ = timing ? std::min(blend_ticks, timing->event_tick) : blend_ticks;
    timing_ = timing;
    clip_ = std::move(clip);
    started_tick_ = fixed_tick;
    playback_ = playback;
    return {};
}

Animator::Locals Animator::local_pose(std::uint64_t fixed_tick) const
{
    Locals animated(rig_.nodes_.size());
    if (clip_) {
        const auto elapsed_ticks = fixed_tick - started_tick_;
        constexpr double rate = kernel::FixedClock::ticks_per_second;
        double seconds = static_cast<double>(elapsed_ticks) / rate;
        if (timing_) {
            const auto [marker, event, end] = *timing_;
            const auto tick = double(std::min<std::uint64_t>(elapsed_ticks, end));
            const double contact = marker / rate;
            seconds = tick < event ? contact * (tick / event) :
                std::lerp(contact, clip_->duration_, (tick - event) / (end - event));
        } else if (playback_ == Playback::loop && clip_->duration_ > 0) {
            seconds = std::fmod(static_cast<double>(elapsed_ticks), clip_->duration_ * rate) / rate;
        }
        for (const auto& track : clip_->tracks_) {
            auto& transform = animated[track.node];
            if (!transform) transform = rig_.nodes_[track.node].rest;
            const auto value = track_value(track.channel, track.interpolation, track.times, track.keys, seconds);
            switch (track.channel) {
            case Channel::translation: transform->translation = {value.x, value.y, value.z}; break;
            case Channel::rotation: transform->rotation = {value.x, value.y, value.z, value.w}; break;
            case Channel::scale: transform->scale = {value.x, value.y, value.z}; break;
            }
        }
    }

    if (fixed_tick - started_tick_ < blend_ticks_) {
        const double t = double(fixed_tick - started_tick_) / blend_ticks_;
        const double u = t * t * (3. - 2. * t);
        const auto mix = [u](kernel::Vec3 a, kernel::Vec3 b) {
            return kernel::Vec3{std::lerp(a.x,b.x,u), std::lerp(a.y,b.y,u), std::lerp(a.z,b.z,u)};
        };
        for (std::size_t i = 0; i < animated.size(); ++i) {
            if (!transition_[i] && !animated[i]) continue;
            const auto& rest = *rig_.nodes_[i].rest;
            const auto& from = transition_[i] ? *transition_[i] : rest;
            const auto& to = animated[i] ? *animated[i] : rest;
            const auto a = from.rotation, b = to.rotation;
            const auto q = slerp({a.x,a.y,a.z,a.w}, {b.x,b.y,b.z,b.w}, u);
            animated[i] = kernel::Transform{mix(from.translation, to.translation),
                {q.x,q.y,q.z,q.w}, mix(from.scale, to.scale)};
        }
    }
    return animated;
}

kernel::Result<PosePalette> Animator::sample(std::uint64_t fixed_tick, std::span<const Socket> sockets) const
{
    if (clip_ && fixed_tick < started_tick_) {
        return std::unexpected(diagnostic("E_ANIMATION_TICK", "Cannot sample before the current gameplay event"));
    }
    const auto animated = local_pose(fixed_tick);
    PosePalette output;
    output.fixed_tick = fixed_tick;
    output.node_globals.resize(rig_.nodes_.size());
    for (const auto index : rig_.parent_first_) {
        const auto& node = rig_.nodes_[index];
        auto local = animated[index] ? detail::compose(*animated[index]) : kernel::Result<kernel::Mat4>(node.local);
        if (!local) return std::unexpected(std::move(local.error()));
        auto& global = output.node_globals[index];
        global = node.parent ? *local * output.node_globals[*node.parent] : *local;
        if (!detail::finite_affine(global)) return std::unexpected(diagnostic("E_ANIMATION_DATA", "Animated hierarchy overflow"));
    }
    output.joint_palette.reserve(rig_.joints_.size());
    for (std::size_t slot = 0; slot < rig_.joints_.size(); ++slot) {
        // Row vectors enter bind space before applying the asset-space joint pose.
        auto joint = rig_.inverse_bind_[slot] * output.node_globals[rig_.joints_[slot]];
        if (!detail::finite_affine(joint)) return std::unexpected(diagnostic("E_ANIMATION_DATA", "Joint palette overflow"));
        output.joint_palette.push_back(std::move(joint));
    }
    std::set<std::string_view> names;
    output.sockets.reserve(sockets.size());
    for (const auto& socket : sockets) {
        if (socket.name.empty() || !names.insert(socket.name).second || socket.node >= output.node_globals.size()
            || !detail::finite_affine(socket.local)) {
            return std::unexpected(diagnostic("E_ANIMATION_SOCKET", "Invalid or duplicate asset socket", socket.name));
        }
        auto transform = socket.local * output.node_globals[socket.node];
        if (!detail::finite_affine(transform)) return std::unexpected(diagnostic("E_ANIMATION_SOCKET", "Socket transform overflow", socket.name));
        output.sockets.push_back({socket.name, std::move(transform)});
    }
    return output;
}

kernel::Result<kernel::Vec3> skin_position(kernel::Vec3 position, const SkinInfluences& influences,
    std::span<const kernel::Mat4> palette)
{
    kernel::Vec3 result{};
    double sum{};
    for (std::size_t index = 0; index < influences.weights.size(); ++index) {
        const auto joint = influences.joints[index];
        const auto weight = influences.weights[index];
        if (joint >= palette.size() || !std::isfinite(weight) || weight < 0 || weight > 1) {
            return std::unexpected(diagnostic("E_ANIMATION_WEIGHT", "Invalid joint index or skin weight"));
        }
        if (weight == 0) continue;
        for (std::size_t earlier = 0; earlier < index; ++earlier) {
            if (influences.joints[earlier] == joint && influences.weights[earlier] > 0) {
                return std::unexpected(diagnostic("E_ANIMATION_WEIGHT", "Weighted joint is duplicated"));
            }
        }
        const auto moved = Vec4{position.x, position.y, position.z, 1} * palette[joint];
        result.x += weight * moved.x;
        result.y += weight * moved.y;
        result.z += weight * moved.z;
        sum += weight;
    }
    if (std::abs(sum - 1) > 1e-4 || !std::isfinite(result.x) || !std::isfinite(result.y) || !std::isfinite(result.z)) {
        return std::unexpected(diagnostic("E_ANIMATION_WEIGHT", "Skin position needs finite data and normalized weights"));
    }
    return kernel::Vec3{result.x / sum, result.y / sum, result.z / sum};
}

}
