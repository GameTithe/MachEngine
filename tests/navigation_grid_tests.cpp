#include "engine/script/api_registry.hpp"
#include "engine/script/runtime.hpp"
#include "modules/maha.move.character/motor.hpp"
#include "modules/maha.navigation.grid/grid.hpp"

#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace {
using namespace maha;
using namespace contracts::navigation;
using kernel::Vec3;
using nlohmann::json;

constexpr const char* actor_id = "71000000-0000-4000-8000-000000000001";
constexpr const char* wall_id = "71000000-0000-4000-8000-000000000003";
constexpr kernel::OwnerToken script_owner{51};
constexpr Vec3 start{-4, -2, 0};
constexpr Vec3 goal{4, -2, 0};
constexpr contracts::physics::QueryFilter static_obstacles{
    contracts::physics::layer_bit(contracts::physics::Layer::world_static), {}};

void check(bool condition, std::string_view message)
{
    if (!condition) throw std::runtime_error(std::string(message));
}

template<class T>
T take(kernel::Result<T> result)
{
    if (!result) throw std::runtime_error(result.error().code + " " + result.error().path + " " + result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

json vec(Vec3 value) { return {value.x, value.y, value.z}; }

json trace(const PathResult& result)
{
    auto points = json::array();
    for (auto point : result.points) points.push_back(vec(point));
    return {{"status", name(result.status)}, {"reason", name(result.reason)}, {"grid_revision", result.grid_revision},
        {"expanded_nodes", result.expanded_nodes}, {"truncated", result.truncated}, {"points", std::move(points)}};
}

struct Rig {
    movement::CharacterMotor motor;
    const kernel::Uuid player = take(kernel::Uuid::parse(actor_id));
    kernel::Handle actor;
    std::array<std::string, 4> selected{"maha.world", "maha.script.luau", "maha.navigation.grid", "maha.move.character"};
    std::array<script::MotorGrant, 1> grants{script::MotorGrant{"chase", player, script_owner}};

    explicit Rig(const std::filesystem::path& fixture)
    {
        take(motor.open_candidate(fixture));
        actor = take(motor.world()->resolve(player));
        take(motor.set_control_owner(actor, script_owner));
    }

    Vec3 foot() const { return take(motor.state(actor)).foot_position; }
};

void verify_segments(const physics::QueryWorld& query, Vec3 from, const PathResult& path)
{
    from.z = 0.005;
    for (auto point : path.points) {
        point.z = 0.005;
        check(take(query.capsule_clear(from, point, .35, 1.8, static_obstacles)), "Route contains an obstructed capsule segment");
        from = point;
    }
}

json native_paths(const std::filesystem::path& fixture)
{
    Rig rig(fixture);
    auto grid = take(navigation::Grid::create(*rig.motor.queries()));
    const auto detour = take(grid->find_path(start, goal));
    check(detour.status == Status::complete && detour.points.size() > 16
        && std::hypot(detour.points.back().x - goal.x, detour.points.back().y - goal.y) < 1e-8,
        "Native A* did not find the complete wall detour");
    check(trace(detour) == trace(take(grid->find_path(start, goal))), "A* tie-breaking or grid revision was unstable");
    verify_segments(*rig.motor.queries(), start, detour);
    const Vec3 moved_start{-3.86, -1.94, 0};
    const Vec3 moved_goal{4.22, -1.84, 0};
    const auto reused = take(grid->steer(moved_start, moved_goal, 3));
    auto cold = take(navigation::Grid::create(*rig.motor.queries()));
    auto expected = take(cold->steer(moved_start, moved_goal, 3));
    expected.path.grid_revision = detour.grid_revision;
    check(grid->search_count() == 1 && trace(reused.path) == trace(expected.path)
        && vec(reused.velocity_mps) == vec(expected.velocity_mps),
        "A cached route must steer from the current position to the precise moving goal");
    verify_segments(*rig.motor.queries(), moved_start, reused.path);
    take(grid->find_path(start, {4.75, -2, 0}));
    take(grid->find_path({-3.25, -2, 0}, goal));
    check(trace(take(grid->find_path(start, goal))) == trace(detour) && grid->search_count() == 3,
        "Searches must distinguish source and goal cells and reuse interleaved paths");

    auto divided = take(navigation::Grid::create(*rig.motor.queries(), {.origin_m = {-6, -3, 0}, .columns = 24, .rows = 8}));
    const auto no_path = take(divided->steer(start, goal, 5));
    check(no_path.path.status == Status::unreachable && no_path.path.reason == Reason::no_path
        && no_path.path.points.empty() && no_path.velocity_mps.x == 0 && no_path.velocity_mps.y == 0,
        "Unreachable path did not stop the character");
    check(trace(take(divided->find_path(start, goal))) == trace(no_path.path) && divided->search_count() == 1,
        "Unreachable routes must preserve the initial search evidence on reuse");
    const auto blocked = take(grid->find_path(start, {0, -2, 0}));
    check(blocked.status == Status::unreachable && blocked.reason == Reason::blocked_goal, "Blocked goal did not get a distinct reason");

    const Vec3 narrow_start{-3.75, -3.25, 0};
    const Vec3 narrow_goal{3.75, -3.25, 0};
    navigation::GridSettings narrow{.origin_m = {-4, -3.5, 0}, .columns = 16, .rows = 1};
    auto normal_capsule = take(navigation::Grid::create(*rig.motor.queries(), narrow));
    check(take(normal_capsule->find_path(narrow_start, narrow_goal)).reason == Reason::no_path,
        "Default capsule fit into a lane narrower than its radius");
    narrow.capsule_radius_m = .20;
    narrow.capsule_height_m = .40;
    auto spherical_capsule = take(navigation::Grid::create(*rig.motor.queries(), narrow));
    check(take(spherical_capsule->find_path(narrow_start, narrow_goal)).status == Status::complete,
        "A capsule with height equal to its diameter could not use the available lane");

    auto wide = take(navigation::Grid::create(*rig.motor.queries(), {.origin_m = {20, 20, 0}, .columns = 80, .rows = 80}));
    const auto expansions = take(wide->find_path({20.25, 20.25, 0}, {59.75, 59.75, 0}));
    check(expansions.status == Status::partial && expansions.reason == Reason::expansion_limit
        && expansions.expanded_nodes == 4096 && expansions.truncated && !expansions.points.empty(),
        "Expansion-budget path was not a bounded partial");
    verify_segments(*rig.motor.queries(), {20.25, 20.25, 0}, expansions);
    check(trace(take(wide->find_path({20.25, 20.25, 0}, {59.75, 59.75, 0}))) == trace(expansions)
        && wide->search_count() == 1, "Cached partial route changed expansion-limit evidence");
    auto long_grid = take(navigation::Grid::create(*rig.motor.queries(), {.origin_m = {20, -15, 0}, .columns = 320, .rows = 1}));
    const auto points = take(long_grid->find_path({20.25, -14.75, 0}, {179.75, -14.75, 0}));
    check(points.status == Status::partial && points.reason == Reason::point_limit
        && points.points.size() == 256 && points.truncated && points.points.back().x < 179.75,
        "Point-budget path did not stop at the safe 256-point prefix");
    verify_segments(*rig.motor.queries(), {20.25, -14.75, 0}, points);

    const auto wall = take(rig.motor.world()->resolve(take(kernel::Uuid::parse(wall_id))));
    take(rig.motor.world()->apply(std::array<world::Mutation, 1>{world::Move{wall, {0, 5, 0}}}));
    const auto before_revision = grid->search_count();
    const auto revised = take(grid->find_path(start, goal));
    check(grid->search_count() == before_revision + 1, "Changed static geometry reused a stale search");
    check(revised.status == Status::complete && revised.grid_revision != detour.grid_revision
        && revised.points.size() < detour.points.size(), "Static collider update did not invalidate the route cache");
    return {{"detour", trace(detour)}, {"unreachable", trace(no_path.path)}, {"blocked_goal", trace(blocked)},
        {"expansion_limit", trace(expansions)}, {"point_limit", trace(points)}, {"revised", trace(revised)}};
}

script::ModuleSource source(std::string code)
{
    return {"chase", std::move(code), "navigation_chase.luau", {}};
}

const auto chase = source(R"(--!strict
local actor = maha.entity("71000000-0000-4000-8000-000000000001")
local goal = {x = 4, y = -2, z = 0}
return {fixed_update = function()
    local x, y, z = maha.position(actor)
    local queried: PathResult = ctx.navigation.findPath({x = x, y = y, z = z}, goal)
    local staged: PathResult = ctx.navigation.moveToward(actor, goal, 5)
    assert(queried.status == staged.status)
    assert(queried.grid_revision == staged.grid_revision)
end}
)");

json lua_paths(const std::filesystem::path& fixture)
{
    Rig rig(fixture);
    auto grid = take(navigation::Grid::create(*rig.motor.queries()));
    const auto surface = take(script::build_api_surface(rig.selected));
    check(surface.declarations.find("PathResult") != std::string::npos
        && surface.declarations.find("declare ctx:") != std::string::npos, "Typed navigation surface missing");
    const auto selected_without_nav = std::array<std::string, 3>{"maha.world", "maha.script.luau", "maha.move.character"};
    check(take(script::build_api_surface(selected_without_nav)).declarations.find("declare ctx:") == std::string::npos,
        "Navigation bindings leaked into an unselected package");
    check(!script::Runtime::create(*rig.motor.world(), std::array{chase}, rig.selected), "Unconfigured navigation provider was accepted");
    auto runtime = take(script::Runtime::create(*rig.motor.world(), std::array{chase}, rig.selected, {}, {grid.get(), rig.grants}));
    take(runtime->start());
    const auto initial_revision = take(grid->find_path(start, goal)).grid_revision;
    const auto initial_searches = grid->search_count();
    double lowest = start.y;
    for (std::uint64_t tick = 1; tick <= 240; ++tick) {
        take(runtime->fixed_update());
        const auto intents = runtime->movement_intents();
        check(intents.size() == 1 && intents.front().owner.provider == script_owner
            && intents.front().owner.tick == tick, "Luau changed a Transform or sent an unowned/wrong-tick intent");
        take(rig.motor.step(tick, intents));
        take(runtime->post_physics());
        lowest = std::min(lowest, rig.foot().y);
    }
    const auto end = rig.foot();
    const auto searches = grid->search_count() - initial_searches;
    check(searches > 0 && searches < 120, "Moving Luau character repeated A* instead of reusing cell routes");
    check(std::hypot(end.x - goal.x, end.y - goal.y) < 0.08 && lowest < -3.35,
        "Real CharacterMotor did not follow the Lua detour to the goal");
    check(!runtime->navigation_trace().empty() && runtime->navigation_trace().back().status == Status::complete
        && runtime->navigation_trace().back().grid_revision == initial_revision,
        "Luau trace failed to preserve result/revision while the nonstatic actor moved");

    Rig trapped(fixture);
    auto divided = take(navigation::Grid::create(*trapped.motor.queries(), {.origin_m = {-6, -3, 0}, .columns = 24, .rows = 8}));
    auto waiting = take(script::Runtime::create(*trapped.motor.world(), std::array{chase}, trapped.selected,
        {}, {divided.get(), trapped.grants}));
    take(waiting->start());
    take(waiting->fixed_update());
    const auto stop = waiting->movement_intents();
    check(stop.size() == 1 && stop.front().velocity_mps.x == 0 && stop.front().velocity_mps.y == 0,
        "Actual Luau navigation emitted motion for an unreachable path");
    take(trapped.motor.step(1, stop));
    check(std::hypot(trapped.foot().x - start.x, trapped.foot().y - start.y) < 1e-6
        && waiting->navigation_trace().back().reason == Reason::no_path, "Unreachable trace was lost or motion slipped through");

    const auto malformed = source(R"(--!strict
return {fixed_update = function() ctx.navigation.findPath("bad point", {x=0,y=0,z=0}) end}
)");
    const auto compile_failed = script::Runtime::create(*rig.motor.world(), std::array{malformed}, rig.selected,
        {}, {grid.get(), rig.grants});
    check(!compile_failed && compile_failed.error().code == "E_SCRIPT_TYPE", "Strict Luau accepted an incorrect navigation argument");
    const auto throws = source(R"(--!strict
local actor = maha.entity("71000000-0000-4000-8000-000000000001")
return {fixed_update = function()
    ctx.character.setDesiredVelocity(actor, {x=5,y=0,z=0})
    error("cancel the callback")
end}
)");
    auto failing = take(script::Runtime::create(*rig.motor.world(), std::array{throws}, rig.selected, {}, {grid.get(), rig.grants}));
    take(failing->start());
    check(!failing->fixed_update() && failing->movement_intents().empty(), "Failed callback leaked its staged movement");
    auto no_grant = take(script::Runtime::create(*rig.motor.world(), std::array{throws}, rig.selected, {}, {grid.get(), {}}));
    take(no_grant->start());
    check(!no_grant->fixed_update() && no_grant->movement_intents().empty(), "Unowned Luau module could submit motor intents");

    auto wide = take(navigation::Grid::create(*rig.motor.queries(), {.origin_m = {20, 20, 0}, .columns = 80, .rows = 80}));
    auto long_grid = take(navigation::Grid::create(*rig.motor.queries(), {.origin_m = {20, -15, 0}, .columns = 320, .rows = 1}));
    const auto expansion = source(R"(--!strict
return {fixed_update = function()
    local p = ctx.navigation.findPath({x=20.25,y=20.25,z=0}, {x=59.75,y=59.75,z=0})
    assert(p.status == "partial" and p.reason == "expansion_limit" and p.truncated and p.expanded_nodes == 4096)
end}
)");
    const auto point_limit = source(R"(--!strict
return {fixed_update = function()
    local p = ctx.navigation.findPath({x=20.25,y=-14.75,z=0}, {x=179.75,y=-14.75,z=0})
    assert(p.status == "partial" and p.reason == "point_limit" and p.truncated and #p.points == 256)
end}
)");
    for (const auto& [provider, module] : {std::pair{wide.get(), &expansion}, std::pair{long_grid.get(), &point_limit}}) {
        auto partial = take(script::Runtime::create(*rig.motor.world(), std::span{module, 1}, rig.selected, {}, {provider, {}}));
        take(partial->start());
        take(partial->fixed_update());
        check(partial->navigation_trace().back().status == Status::partial, "Luau did not trace its partial result");
    }

    const auto post = source(R"(--!strict
local actor = maha.entity("71000000-0000-4000-8000-000000000001")
return {post_physics = function()
    ctx.character.setDesiredVelocity(actor, {x=1,y=0,z=0})
end}
)");
    Rig phased(fixture);
    auto phased_grid = take(navigation::Grid::create(*phased.motor.queries()));
    auto post_runtime = take(script::Runtime::create(*phased.motor.world(), std::array{post}, phased.selected,
        {}, {phased_grid.get(), phased.grants}));
    take(post_runtime->start());
    take(post_runtime->fixed_update());
    take(phased.motor.step(1, post_runtime->movement_intents()));
    take(post_runtime->post_physics());
    check(post_runtime->movement_intents().empty(), "Post-physics intent leaked into its already completed tick");
    take(post_runtime->fixed_update());
    const auto deferred = post_runtime->movement_intents();
    check(deferred.size() == 1 && deferred.front().owner.tick == 2, "Post-physics intent was lost before next tick");
    take(phased.motor.step(2, deferred));
    check(phased.foot().x > start.x, "Next-tick intent did not reach the real CharacterMotor");

    return {{"foot", vec(end)}, {"lowest_y", lowest}, {"grid_revision", initial_revision},
        {"path_requests", 480}, {"astar_searches", searches},
        {"trace_events", runtime->navigation_trace().size()}, {"unreachable_reason", name(waiting->navigation_trace().back().reason)},
        {"unreachable_velocity", vec(stop.front().velocity_mps)}, {"strict_type_error", compile_failed.error().code},
        {"failed_callback_rolled_back", true}, {"ownership_rejected", true}, {"partial_results_checked", true},
        {"post_physics_intent_tick", deferred.front().owner.tick}};
}

}

int main(int argc, char** argv)
try {
    check(argc == 3, "Expected navigation scene and evidence path");
    const auto report = nlohmann::json{{"native", native_paths(argv[1])}, {"luau", lua_paths(argv[1])}};
    std::ofstream output(argv[2], std::ios::binary | std::ios::trunc);
    output << report.dump(2) << '\n';
    output.close();
    check(output.good(), "Could not write navigation evidence");
    std::cout << report.at("luau").dump() << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
