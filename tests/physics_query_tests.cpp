#include "modules/maha.physics.jolt/adapter.hpp"

#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace {

using namespace maha;
using namespace contracts::physics;
using kernel::Vec3;
using nlohmann::json;

constexpr QueryFilter camera{camera_layers, {}};
constexpr QueryFilter attack{attack_layers, {}};

void check(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<class T>
T require(kernel::Result<T> value)
{
    if (!value) throw std::runtime_error(value.error().code + " " + value.error().path + " " + value.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*value);
}

template<class T>
void rejected(kernel::Result<T> result, std::string_view code)
{
    if (result) throw std::runtime_error("Unexpected success for " + std::string(code));
    check(result.error().code == code, result.error().code + " instead of " + std::string(code)
        + " at " + result.error().path);
}

kernel::Uuid uuid(std::string_view suffix)
{
    return require(kernel::Uuid::parse(std::string("10000000-0000-4000-8000-0000000000") + std::string(suffix)));
}

bool near(double actual, double expected) { return std::abs(actual - expected) < 1e-4; }

void same(Vec3 actual, Vec3 expected, std::string_view message)
{
    check(near(actual.x, expected.x) && near(actual.y, expected.y) && near(actual.z, expected.z), message);
}

std::string read(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    check(static_cast<bool>(input), "Cannot open fixture");
    return {std::istreambuf_iterator<char>(input), {}};
}

class CandidateFile {
public:
    explicit CandidateFile(const world::AuthoringWorld& authored)
        : path(std::filesystem::current_path() / ("physics-candidate-" + kernel::Uuid::generate().str() + ".json"))
    {
        require(authored.save(path));
    }

    ~CandidateFile()
    {
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }

    const std::filesystem::path path;
};

json test_live_transforms(const world::AuthoringWorld& authored)
{
    auto play = authored.create_play_world();
    const auto bodies = require(authored.collider_bodies());
    physics::QueryWorld queries(*play);
    const auto wall_body = require(queries.add(bodies.front()));
    for (const auto& body : std::span(bodies).subspan(1)) require(queries.add(body));
    const auto wall = require(play->resolve(uuid("01")));
    const auto parent = require(play->resolve(uuid("09")));
    const auto other_owner = require(play->resolve(uuid("10")));
    const QueryFilter static_layer{layer_bit(Layer::world_static), {}};

    require(play->apply(std::array<world::Mutation, 1>{world::Move{wall, {2, 2, 0}}}));
    const auto ray = require(queries.raycast({0, 5, 3}, {1, 0, 0}, 10, static_layer));
    check(ray && ray->entity == wall && near(ray->distance, 5.75), "Raycast must follow a moved live Collider");
    same(ray->position, {5.75, 5, 3}, "Moving a rotated box must preserve its rotated local offset");
    check(!require(queries.raycast({0, 3, 3}, {1, 0, 0}, 10, static_layer)), "Raycast hit the old authored position");

    require(play->apply(std::array<world::Mutation, 1>{world::Move{wall, {0, 2, 0}}}));
    const auto sweep = require(queries.sweep_sphere({0, 7, 3}, 0.5, {10, 0, 0}, static_layer));
    check(sweep && sweep->entity == wall && near(sweep->distance, 5.25), "Sweep must refresh a changed Collider");
    check(require(queries.overlap_sphere({6, 5, 3}, 0.1, static_layer, 1)).entities.empty(),
        "Overlap hit the old live position");
    check(require(queries.overlap_sphere({6, 7, 3}, 0.1, static_layer, 1)).entities == std::vector{wall},
        "Overlap missed the moved live position");
    require(queries.validate(wall_body));

    require(play->apply(std::array<world::Mutation, 1>{world::Move{parent, {3, 1, 0}}}));
    const auto moved_owner = require(queries.overlap_sphere({3, 11, 0.8}, 0.6, attack, 1));
    check(moved_owner.entities == std::vector{parent} && !moved_owner.truncated,
        "Overlap must refresh the Character and its child Hurtboxes and keep one damage owner");
    check(require(queries.overlap_sphere({0, 10, 0.8}, 0.6, attack, 2)).entities == std::vector{other_owner},
        "Old parent location retained a ghost Hurtbox");
    const auto child = require(queries.raycast({1, 11, 0.8}, {1, 0, 0}, 4,
        {layer_bit(Layer::hurtbox), other_owner}));
    check(child && child->entity == parent && near(child->distance, 1.55),
        "Child Hurtbox must follow its live parent without losing owner mapping");

    physics::QueryWorld late_queries(*play);
    require(late_queries.add(bodies.front()));
    const auto late = require(late_queries.raycast({0, 7, 3}, {1, 0, 0}, 10, static_layer));
    check(late && late->entity == wall && near(late->distance, 5.75),
        "Adding an authored body must use the existing live transform");

    require(play->apply(std::array<world::Mutation, 2>{
        world::Move{parent, {0, 2, 0}}, world::Move{wall, {1e20, 0, 0}}}));
    rejected(queries.overlap_sphere({3, 13, 0.8}, 0.6, attack, 1), "E_PHYSICS_TRANSFORM");
    require(play->apply(std::array<world::Mutation, 1>{world::Move{wall, {-1e20, 0, 0}}}));
    check(require(queries.overlap_sphere({3, 13, 0.8}, 0.6, attack, 1)).entities == std::vector{parent},
        "A repaired live transform must allow the next query to finish synchronizing");
    require(play->apply(std::array<world::Mutation, 1>{world::Move{wall, {6, 0, 0}}}));
    const auto repaired = require(queries.raycast({0, 7, 3}, {1, 0, 0}, 10, static_layer));
    check(repaired && repaired->entity == wall && near(repaired->distance, 5.75),
        "Repaired Collider must retain its original body and owner");
    require(queries.validate(wall_body));

    require(play->destroy(wall));
    check(!require(queries.raycast({0, 7, 3}, {1, 0, 0}, 10, static_layer)),
        "Removed live Collider must no longer register a hit");
    rejected(queries.remove(wall_body), "E_STALE_HANDLE");
    return {{"moved_wall_ray_metres", ray->distance}, {"moved_wall_sweep_metres", sweep->distance},
        {"moved_child_ray_metres", child->distance}, {"moved_child_owner", uuid("09").str()}};
}

json run(const std::filesystem::path& fixture)
{
    const auto original = read(fixture);
    const auto authored = require(world::AuthoringWorld::load(fixture));
    check(require(world::AuthoringWorld::from_json(authored.to_json())).to_json() == authored.to_json(),
        "Authored collider data did not round trip");

    physics::Scene scene;
    require(scene.open_candidate(fixture));
    const auto* active_world = scene.world();
    const auto* active_queries = scene.queries();
    const auto wall = require(active_world->resolve(uuid("01")));
    const auto trigger = require(active_world->resolve(uuid("02")));
    const auto dynamic = require(active_world->resolve(uuid("03")));
    const auto owner_first = require(active_world->resolve(uuid("09")));
    const auto owner_second = require(active_world->resolve(uuid("10")));

    const auto ray = require(active_queries->raycast({0, 3, 3}, {1, 0, 0}, 10, camera));
    check(ray && ray->entity == wall && near(ray->distance, 3.75), "Rotated, offset box must be the first camera hit");
    same(ray->position, {3.75, 3, 3}, "Basis or metres lost the expected hit position");
    same(ray->normal, {-1, 0, 0}, "Ray surface normal is not in the Maha basis");
    const auto sweep = require(active_queries->sweep_sphere({0, 3, 3}, 0.5, {10, 0, 0}, camera));
    check(sweep && sweep->entity == wall && near(sweep->distance, 3.25), "Sphere sweep must hit between endpoints");
    same(sweep->position, {3.75, 3, 3}, "Sweep must report contact point on the wall");
    same(sweep->normal, {-1, 0, 0}, "Sweep surface normal points away from the obstacle");
    const auto triggered = require(active_queries->raycast({0, 3, 3}, {1, 0, 0}, 10, {all_layers, {}}));
    check(triggered && triggered->entity == trigger, "Camera mask must exclude trigger collisions");
    const auto dynamic_hit = require(active_queries->raycast({5, 3, 3}, {1, 0, 0}, 2, camera));
    check(dynamic_hit && dynamic_hit->entity == dynamic && near(dynamic_hit->distance, 0.5),
        "Camera mask must include dynamic bodies");
    check(!require(active_queries->raycast({0, 3, 3}, {1, 0, 0}, 10, attack)),
        "Attack mask must exclude WorldStatic and WorldDynamic");

    const auto overlap = require(active_queries->overlap_sphere({0, 10, 0.8}, 2, attack, 2));
    check(overlap.entities == std::vector{owner_first, owner_second} && !overlap.truncated,
        "Overlap must deduplicate by owner and sort before applying the limit");
    const auto truncated = require(active_queries->overlap_sphere({0, 10, 0.8}, 2, attack, 1));
    check(truncated.entities == std::vector{owner_first} && truncated.truncated,
        "Truncation must report an omitted unique owner");
    const auto other = require(active_queries->overlap_sphere({0, 10, 0.8}, 2,
        {attack_layers, owner_first}, 1));
    check(other.entities == std::vector{owner_second} && !other.truncated,
        "Excluding an owner must exclude its Character and all its Hurtboxes");
    const auto point = require(active_queries->overlap_sphere({0, 10, 0.8}, 0,
        {layer_bit(Layer::character), {}}, 2));
    check(point.entities == overlap.entities && !point.truncated, "A zero-radius overlap must query the actual point");
    const auto tie = require(active_queries->raycast({-2, 10, 0.8}, {1, 0, 0}, 4,
        {layer_bit(Layer::character), {}}));
    check(tie && tie->entity == owner_first, "Equal distance must choose stable owner UUID");
    const auto hurtbox = require(active_queries->raycast({-2, 10, 0.8}, {1, 0, 0}, 4,
        {layer_bit(Layer::hurtbox), owner_second}));
    check(hurtbox && hurtbox->entity == owner_first, "A Hurtbox ray must return the damage owner");

    rejected(active_queries->raycast({}, {2, 0, 0}, 1, camera), "E_PHYSICS_QUERY");
    rejected(active_queries->raycast({}, {1, 0, 0}, -1, camera), "E_PHYSICS_QUERY");
    rejected(active_queries->raycast({}, {1, 0, 0}, 1, {64, {}}), "E_PHYSICS_LAYER");
    rejected(active_queries->overlap_sphere({}, 1, {0, {}}, 1), "E_PHYSICS_LAYER");
    rejected(active_queries->overlap_sphere({}, 1, attack, 1025), "E_PHYSICS_QUERY");
    rejected(active_queries->sweep_sphere({}, std::numeric_limits<double>::quiet_NaN(), {1, 0, 0}, camera),
        "E_PHYSICS_QUERY");

    auto isolated = authored.create_play_world();
    physics::QueryWorld queries(*isolated);
    const auto bodies = require(authored.collider_bodies());
    const auto retired = require(queries.add(bodies.front()));
    require(queries.remove(retired));
    const auto reused = require(queries.add(bodies.front()));
    check(retired.value.index == reused.value.index && retired.value.generation != reused.value.generation,
        "Expected a recycled body slot with a new generation");
    rejected(queries.validate(retired), "E_STALE_HANDLE");
    require(queries.validate(reused));
    rejected(active_queries->validate(reused), "E_STALE_HANDLE");
    rejected(active_queries->overlap_sphere({}, 1, {all_layers, require(isolated->resolve(uuid("01")))}, 1),
        "E_STALE_HANDLE");
    require(isolated->destroy(require(isolated->resolve(uuid("01")))));
    rejected(queries.validate(reused), "E_STALE_HANDLE");
    check(!require(queries.raycast({0, 3, 3}, {1, 0, 0}, 10, camera)), "Deleted Entity still has a query hit");

    const auto candidate = authored.to_json();
    auto invalid_collider = candidate;
    invalid_collider["entities"][1]["components"]["collider"]["radius"] = -0.25;
    const CandidateFile file(require(world::AuthoringWorld::from_json(invalid_collider)));
    const auto candidate_bytes = read(file.path);
    rejected(scene.open_candidate(file.path), "E_PHYSICS_SHAPE");
    check(read(file.path) == candidate_bytes, "Candidate scene file changed during preview");
    auto invalid_mass = candidate;
    invalid_mass["entities"][2]["components"]["collider"]["radius"] = 1e15;
    rejected(scene.open_candidate(require(world::AuthoringWorld::from_json(invalid_mass))), "E_PHYSICS_SHAPE");
    auto invalid_scale = candidate;
    invalid_scale["entities"][4]["components"]["transform"]["scale"] = {1, 2, 1};
    rejected(scene.open_candidate(require(world::AuthoringWorld::from_json(invalid_scale))), "E_PHYSICS_SCALE");
    auto orphan = candidate;
    orphan["entities"][5]["parent"] = nullptr;
    rejected(scene.open_candidate(require(world::AuthoringWorld::from_json(orphan))), "E_PHYSICS_OWNER");
    check(scene.world() == active_world && scene.queries() == active_queries, "Rejected candidate replaced active world");
    check(require(scene.world()->resolve(uuid("01"))) == wall && read(fixture) == original,
        "Rejected candidate changed active Entity identity or authored bytes");
    const auto after = require(scene.queries()->raycast({0, 3, 3}, {1, 0, 0}, 10, camera));
    check(after && after->entity == wall && near(after->distance, ray->distance),
        "Rejected candidate changed active physics query result");
    require(scene.open_candidate(authored));
    rejected(scene.world()->position(wall), "E_STALE_HANDLE");
    const auto restarted = require(scene.queries()->raycast({0, 3, 3}, {1, 0, 0}, 10, camera));
    check(restarted && near(restarted->distance, ray->distance), "Clean authored scene failed to reopen");

    return {{"ray_metres", ray->distance}, {"sweep_metres", sweep->distance},
        {"attack_owner_uuids", {uuid("09").str(), uuid("10").str()}},
        {"attack_limit_one_truncated", truncated.truncated}, {"candidate_kept_active_hit", after->distance},
        {"fresh_epoch_after_reopen", restarted->entity.epoch}, {"live_transforms", test_live_transforms(authored)}};
}

}

int main(int argc, char** argv)
try {
    check(argc == 2, "Expected exactly one physics scene fixture");
    const auto trace = run(argv[1]);
    std::cout << trace.dump() << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
