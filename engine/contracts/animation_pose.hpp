#pragma once

#include "engine/kernel/kernel.hpp"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace maha::animation {

enum class Channel { translation, rotation, scale };
enum class Interpolation { linear, step };
enum class Playback { once, loop };
enum class Motion { in_place, root_motion };

struct Socket {
    std::string name;
    std::size_t node{};
    kernel::Mat4 local = kernel::Mat4::identity();
};

struct SocketPose {
    std::string name;
    kernel::Mat4 asset_space;
};

struct PosePalette {
    std::uint64_t fixed_tick{};
    std::vector<kernel::Mat4> node_globals;
    std::vector<kernel::Mat4> joint_palette;
    std::vector<SocketPose> sockets;
};

struct SkinInfluences {
    std::array<std::size_t, 4> joints{};
    std::array<double, 4> weights{};
};

class Rig {
public:
    static kernel::Result<Rig> from_cooked(const nlohmann::json& asset, std::size_t skin = 0);
    const std::string& skeleton_sha256() const noexcept { return skeleton_; }

private:
    struct Node {
        kernel::Mat4 local;
        std::optional<kernel::Transform> rest;
        std::optional<std::size_t> parent;
    };

    Rig() = default;
    std::vector<Node> nodes_;
    std::vector<std::size_t> parent_first_;
    std::vector<std::size_t> joints_;
    std::vector<kernel::Mat4> inverse_bind_;
    std::string skeleton_;

    friend class Animator;
};

class Clip {
public:
    static kernel::Result<Clip> from_cooked(const nlohmann::json& asset, std::size_t clip);
    const std::string& name() const noexcept { return name_; }
    double duration_seconds() const noexcept { return duration_; }

private:
    struct Track {
        std::size_t node{};
        Channel channel{};
        Interpolation interpolation{};
        std::vector<double> times;
        std::vector<kernel::Vec4> keys;
    };

    Clip() = default;
    std::string name_;
    std::string skeleton_;
    double duration_{};
    std::vector<Track> tracks_;

    friend class Animator;
};

// Match a contact in an authored one-shot clip to an event on the game clock.
struct ClipTiming {
    unsigned source_tick;
    unsigned event_tick;
    unsigned duration_ticks;
};

class Animator {
public:
    explicit Animator(Rig rig);

    kernel::Result<void> on_event(std::uint64_t fixed_tick, std::shared_ptr<const Clip> clip,
        Playback playback, Motion motion = Motion::in_place, unsigned blend_ticks = 0,
        std::optional<ClipTiming> timing = {});
    kernel::Result<PosePalette> sample(std::uint64_t fixed_tick, std::span<const Socket> sockets = {}) const;

private:
    using Locals = std::vector<std::optional<kernel::Transform>>;
    Locals local_pose(std::uint64_t fixed_tick) const;
    Locals transition_;
    unsigned blend_ticks_{};
    std::optional<ClipTiming> timing_;
    Rig rig_;
    std::shared_ptr<const Clip> clip_;
    std::uint64_t started_tick_{};
    Playback playback_ = Playback::once;
};

kernel::Result<kernel::Vec3> skin_position(kernel::Vec3 position, const SkinInfluences& influences,
    std::span<const kernel::Mat4> joint_palette);

}
