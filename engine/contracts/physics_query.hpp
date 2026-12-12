#pragma once

#include "engine/kernel/kernel.hpp"

#include <cstddef>
#include <variant>

namespace maha::contracts::physics {

enum class Layer : std::uint8_t { world_static, world_dynamic, character, hurtbox, trigger };
using LayerMask = std::uint8_t;

constexpr LayerMask layer_bit(Layer layer)
{
    const auto index = static_cast<unsigned>(layer);
    return index <= static_cast<unsigned>(Layer::trigger) ? static_cast<LayerMask>(1u << index) : 0;
}

constexpr LayerMask camera_layers = layer_bit(Layer::world_static) | layer_bit(Layer::world_dynamic);
constexpr LayerMask attack_layers = layer_bit(Layer::character) | layer_bit(Layer::hurtbox);
constexpr LayerMask all_layers = camera_layers | attack_layers | layer_bit(Layer::trigger);
constexpr std::size_t max_overlap_results = 1024;

struct Box { kernel::Vec3 half_extents; };
struct Sphere { double radius; };
struct Capsule { double radius; double total_height; };
using Shape = std::variant<Box, Sphere, Capsule>;

struct Collider {
    Layer layer;
    kernel::Vec3 local_offset;
    bool is_trigger;
    Shape shape;
};

struct AuthoredBody {
    kernel::Uuid entity;
    kernel::Uuid owner;
    kernel::Mat4 world_transform;
    Collider collider;
};

struct BodyHandle {
    kernel::Handle value;
    friend bool operator==(BodyHandle, BodyHandle) = default;
};

struct QueryFilter {
    LayerMask layers;
    std::optional<kernel::Handle> excluded_owner;
};

struct QueryHit {
    kernel::Handle entity;
    kernel::Vec3 position;
    kernel::Vec3 normal;
    double distance;
};

struct OverlapResult {
    std::vector<kernel::Handle> entities;
    bool truncated{};
};

}
