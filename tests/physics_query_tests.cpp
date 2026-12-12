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
        {"fresh_epoch_after_reopen", restarted->entity.epoch}};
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
