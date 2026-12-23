#pragma once

#include "engine/contracts/character_motor.hpp"
#include "engine/contracts/physics_query.hpp"
#include "engine/contracts/render_snapshot.hpp"
#include "engine/world/assets.hpp"

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <variant>

#include <nlohmann/json.hpp>

namespace maha::movement { class CharacterMotor; }

namespace maha::world {

struct MeshRenderer {
    AssetId mesh;
    std::array<double, 4> color;
};

struct SceneEntity {
    kernel::Uuid id;
    std::optional<kernel::Uuid> parent;
    kernel::Transform transform;
    std::optional<MeshRenderer> mesh_renderer;
    std::optional<contracts::physics::Collider> collider;
    std::optional<contracts::movement::MotorSettings> character_motor;
    std::string name{};
};

struct SceneCamera {
    kernel::Vec3 eye;
    kernel::Vec3 direction;
    kernel::Vec3 up;
    double fov_degrees{};
    double near_plane{};
    double far_plane{};
};

struct Move {
    kernel::Handle entity;
    kernel::Vec3 delta;
};

struct Spawn {
    kernel::Uuid id;
    kernel::Vec3 position;
};

using Mutation = std::variant<Move, Spawn>;

class PlayWorld;

class AuthoringWorld {
public:
    static kernel::Result<AuthoringWorld> load(const std::filesystem::path& path, const AssetResolver& resolve = {});
    static kernel::Result<AuthoringWorld> from_json(const nlohmann::json& document, const AssetResolver& resolve = {});

    nlohmann::json to_json() const;
    kernel::Result<void> save(const std::filesystem::path& path) const;
    std::unique_ptr<PlayWorld> create_play_world() const;
    bool has_colliders() const;
    bool has_character_motors() const;
    kernel::Result<std::vector<contracts::physics::AuthoredBody>> collider_bodies() const;
    kernel::Result<std::vector<contracts::movement::AuthoredMotor>> character_motors() const;

private:
    friend class PlayWorld;
    SceneCamera camera_;
    std::vector<SceneEntity> entities_;
};

class PlayWorld {
public:
    ~PlayWorld();
    PlayWorld(const PlayWorld&) = delete;
    PlayWorld& operator=(const PlayWorld&) = delete;

    kernel::Result<kernel::Handle> resolve(const kernel::Uuid& id) const;
    kernel::Result<kernel::Vec3> position(kernel::Handle entity) const;
    kernel::Result<kernel::Mat4> world_transform(kernel::Handle entity) const;
    std::uint64_t epoch() const;
    std::uint64_t transform_revision() const;
    kernel::Result<void> destroy(kernel::Handle entity);
    kernel::Result<void> apply(std::span<const Mutation> mutations);

    kernel::Result<contracts::RenderSnapshot> capture(
        std::uint64_t tick, std::uint64_t project_revision, double aspect) const;
    nlohmann::json state(std::uint64_t tick, std::uint64_t project_revision) const;

private:
    friend class AuthoringWorld;
    friend class maha::movement::CharacterMotor;
    explicit PlayWorld(const AuthoringWorld& authoring);
    kernel::Result<void> commit_character_feet(std::span<const contracts::movement::CharacterState> characters);
    kernel::Result<void> destroy_character(kernel::Handle entity);

    struct State;
    std::unique_ptr<State> state_;
};

}
