#pragma once

#include "engine/world/world.hpp"

#include <functional>

namespace maha::physics {

class QueryWorld {
public:
    explicit QueryWorld(const world::PlayWorld& world);
    ~QueryWorld();
    QueryWorld(const QueryWorld&) = delete;
    QueryWorld& operator=(const QueryWorld&) = delete;

    kernel::Result<contracts::physics::BodyHandle> add(const contracts::physics::AuthoredBody& body);
    kernel::Result<void> remove(contracts::physics::BodyHandle body);
    kernel::Result<void> validate(contracts::physics::BodyHandle body) const;
    kernel::Result<std::optional<contracts::physics::QueryHit>> raycast(
        kernel::Vec3 origin, kernel::Vec3 direction, double distance, contracts::physics::QueryFilter filter) const;
    kernel::Result<std::optional<contracts::physics::QueryHit>> sweep_sphere(
        kernel::Vec3 center, double radius, kernel::Vec3 displacement, contracts::physics::QueryFilter filter) const;
    kernel::Result<contracts::physics::OverlapResult> overlap_sphere(
        kernel::Vec3 center, double radius, contracts::physics::QueryFilter filter, std::size_t max_results) const;
    kernel::Result<bool> capsule_clear(kernel::Vec3 start_foot, kernel::Vec3 end_foot,
        double radius, double height, contracts::physics::QueryFilter filter) const;
    kernel::Result<std::uint64_t> static_geometry_revision() const;
    std::uint64_t world_epoch() const;

private:
    friend class maha::movement::CharacterMotor;

    struct CharacterDrive {
        contracts::physics::BodyHandle body;
        kernel::Vec3 velocity_mps;
    };
    using CharacterCommit = std::function<kernel::Result<void>(std::span<const contracts::movement::CharacterState>)>;

    kernel::Result<contracts::physics::BodyHandle> attach_character(
        kernel::Handle entity, const contracts::movement::AuthoredMotor& setup);
    kernel::Result<void> drive_characters(std::span<const CharacterDrive> drives, std::uint64_t tick,
        const CharacterCommit& commit);
    kernel::Result<void> synchronize();

    struct State;
    std::unique_ptr<State> state_;
};

class Scene {
public:
    Scene();
    ~Scene();
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    kernel::Result<void> open_candidate(const std::filesystem::path& path);
    kernel::Result<void> open_candidate(const world::AuthoringWorld& authored);
    world::PlayWorld* world();
    const world::PlayWorld* world() const;
    QueryWorld* queries();
    const QueryWorld* queries() const;

private:
    struct Session;
    std::unique_ptr<Session> active_;
};

}
