#pragma once

#include "engine/world/world.hpp"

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

private:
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
    const QueryWorld* queries() const;

private:
    struct Session;
    std::unique_ptr<Session> active_;
};

}
