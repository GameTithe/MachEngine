#include "modules/maha.navigation.grid/grid.hpp"

#include "engine/kernel/fixed_clock.hpp"
#include "modules/maha.physics.jolt/adapter.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <optional>
#include <queue>
#include <tuple>
#include <utility>

namespace maha::navigation {
namespace {

using namespace contracts::navigation;
using kernel::Result;
using kernel::Vec3;

constexpr std::size_t max_cells = 65'536;
constexpr double floor_tolerance_m = 0.05;
constexpr double floor_clearance_m = 0.005;
constexpr double waypoint_tolerance_m = 1e-5;
constexpr int unknown = -1;
constexpr int infinity = std::numeric_limits<int>::max();
constexpr contracts::physics::QueryFilter static_obstacles{
    contracts::physics::layer_bit(contracts::physics::Layer::world_static), {}};
constexpr std::array dx{1, -1, 0, 0};
constexpr std::array dy{0, 0, 1, -1};
std::atomic<std::uint64_t> next_revision{1};

bool finite(Vec3 point)
{
    return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
}

double distance_xy(Vec3 first, Vec3 second)
{
    return std::hypot(first.x - second.x, first.y - second.y);
}

std::unexpected<kernel::Diagnostic> fail(std::string code, std::string message)
{
    return std::unexpected(kernel::Diagnostic{std::move(code), std::move(message), {}});
}

struct Candidate {
    int f;
    int index;
    int g;
};

struct WorseCandidate {
    bool operator()(const Candidate& left, const Candidate& right) const
    {
        return std::pair{left.f, left.index} > std::pair{right.f, right.index};
    }
};

}

struct Grid::State {
    struct Cell {
        int occupied{unknown};
        std::array<int, 4> clear_edges{unknown, unknown, unknown, unknown};
    };

    struct Route {
        struct Step {
            int cell;
            bool verified{};
        };
        int from{unknown}, to{unknown};
        Status status{};
        Reason reason{};
        std::size_t expanded{};
        std::vector<Step> steps;
    };

    State(const physics::QueryWorld& physics, GridSettings settings)
        : physics(physics), settings(settings), columns(static_cast<int>(settings.columns)),
          rows(static_cast<int>(settings.rows)), cells(static_cast<std::size_t>(columns) * rows) {}

    Result<void> refresh()
    {
        const auto revision = physics.static_geometry_revision();
        if (!revision) return std::unexpected(revision.error());
        if (!geometry_revision || *geometry_revision != *revision) {
            std::ranges::fill(cells, Cell{});
            for (auto& route : routes) route.from = unknown;
            geometry_revision = *revision;
            grid_revision = next_revision.fetch_add(1, std::memory_order_relaxed);
        }
        return {};
    }

    std::optional<int> index(Vec3 position) const
    {
        const auto x = std::floor((position.x - settings.origin_m.x) / settings.cell_m);
        const auto y = std::floor((position.y - settings.origin_m.y) / settings.cell_m);
        if (!(x >= 0 && x < columns && y >= 0 && y < rows)
            || std::abs(position.z - settings.origin_m.z) > floor_tolerance_m) return std::nullopt;
        return static_cast<int>(x) + static_cast<int>(y) * columns;
    }

    Vec3 center(int index) const
    {
        return {settings.origin_m.x + (index % columns + 0.5) * settings.cell_m,
            settings.origin_m.y + (index / columns + 0.5) * settings.cell_m, settings.origin_m.z};
    }

    int heuristic(int index, int goal) const
    {
        return std::abs(index % columns - goal % columns) + std::abs(index / columns - goal / columns);
    }

    Result<bool> clear(Vec3 start, Vec3 end) const
    {
        // Lift the clearance capsule off the floor without changing the published waypoint height.
        start.z = end.z = settings.origin_m.z + floor_clearance_m;
        return physics.capsule_clear(start, end, settings.capsule_radius_m, settings.capsule_height_m, static_obstacles);
    }

    Result<bool> open(int index)
    {
        auto& cell = cells[index];
        if (cell.occupied == unknown) {
            const auto point = center(index);
            const auto result = clear(point, point);
            if (!result) return std::unexpected(result.error());
            cell.occupied = !*result;
        }
        return cell.occupied == 0;
    }

    Result<bool> edge(int from, int to, int direction)
    {
        auto& value = cells[from].clear_edges[direction];
        if (value == unknown) {
            const auto result = clear(center(from), center(to));
            if (!result) return std::unexpected(result.error());
            value = *result;
            cells[to].clear_edges[direction ^ 1] = value;
        }
        return value != 0;
    }

    PathResult unreachable(Reason reason, std::size_t expanded = 0) const
    {
        return {Status::unreachable, {}, grid_revision, reason, expanded, false};
    }

    Result<PathResult> assemble(Vec3 start, Vec3 goal, Route& route) const
    {
        const auto status = route.status;
        PathResult result{status, {}, grid_revision, route.reason, route.expanded, status == Status::partial};
        if (status == Status::unreachable) return result;
        result.points.reserve(std::min(max_points, route.steps.size() + 2));
        auto previous = start;
        const auto add = [&](Vec3 point, bool* verified = nullptr) -> Result<bool> {
            if (distance_xy(previous, point) <= waypoint_tolerance_m && std::abs(previous.z - point.z) <= waypoint_tolerance_m) {
                return true;
            }
            if (result.points.size() == max_points) {
                result.status = Status::partial;
                result.reason = Reason::point_limit;
                result.truncated = true;
                return false;
            }
            if (!verified || !*verified) {
                const auto segment = clear(previous, point);
                if (!segment) return std::unexpected(segment.error());
                if (!*segment) {
                    result = unreachable(Reason::no_path, route.expanded);
                    return false;
                }
                if (verified) *verified = true;
            }
            result.points.push_back(point);
            previous = point;
            return true;
        };

        if (status == Status::complete || !route.steps.empty()) {
            const auto next = route.steps.empty() ? goal : center(route.steps.front().cell);
            const auto direct = clear(start, next);
            if (!direct) return std::unexpected(direct.error());
            if (!*direct) {
                const auto appended = add(center(route.from));
                if (!appended) return std::unexpected(appended.error());
                if (!*appended) return result;
            }
        }
        // Only consecutive cell centers have fixed endpoints. A skipped waypoint breaks that guarantee.
        bool at_center = false;
        for (auto& step : route.steps) {
            const auto size = result.points.size();
            const auto appended = add(center(step.cell), at_center ? &step.verified : nullptr);
            if (!appended) return std::unexpected(appended.error());
            if (!*appended) return result;
            at_center = result.points.size() != size;
        }
        if (status == Status::complete) {
            const auto appended = add(goal);
            if (!appended) return std::unexpected(appended.error());
        }
        return result;
    }

    const physics::QueryWorld& physics;
    GridSettings settings;
    int columns;
    int rows;
    std::vector<Cell> cells;
    std::array<Route, 16> routes;
    std::size_t next_route{};
    std::uint64_t searches{};
    std::optional<std::uint64_t> geometry_revision;
    std::uint64_t grid_revision{};
};

Grid::Grid(const physics::QueryWorld& physics, GridSettings settings) : state_(std::make_unique<State>(physics, settings)) {}
Grid::~Grid() = default;

Result<std::unique_ptr<Grid>> Grid::create(const physics::QueryWorld& physics, GridSettings settings)
{
    if (!finite(settings.origin_m) || !std::isfinite(settings.cell_m) || settings.cell_m <= 0
        || !std::isfinite(settings.capsule_radius_m) || settings.capsule_radius_m <= 0
        || !std::isfinite(settings.capsule_height_m) || settings.capsule_height_m < 2 * settings.capsule_radius_m
        || settings.columns == 0 || settings.rows == 0
        || static_cast<std::uint64_t>(settings.columns) * settings.rows > max_cells) {
        return fail("E_NAVIGATION_SETTINGS", "Invalid planar navigation grid or capsule dimensions");
    }
    return std::unique_ptr<Grid>(new Grid(physics, settings));
}

std::uint64_t Grid::world_epoch() const { return state_->physics.world_epoch(); }

std::uint64_t Grid::search_count() const { return state_->searches; }

Result<PathResult> Grid::find_path(Vec3 start, Vec3 goal) const
{
    if (!finite(start) || !finite(goal)) return fail("E_NAVIGATION_POINT", "Path endpoints must be finite");
    auto& grid = *state_;
    if (auto ready = grid.refresh(); !ready) return std::unexpected(ready.error());
    const auto from = grid.index(start);
    const auto to = grid.index(goal);
    if (!from || !to) return grid.unreachable(Reason::outside_grid);
    for (const auto& [point, index, reason] : {std::tuple{start, *from, Reason::blocked_start},
                                               std::tuple{goal, *to, Reason::blocked_goal}}) {
        const auto open = grid.open(index);
        if (!open) return std::unexpected(open.error());
        const auto endpoint = grid.clear(point, point);
        if (!endpoint) return std::unexpected(endpoint.error());
        if (!*open || !*endpoint) return grid.unreachable(reason);
    }

    // A* depends on the cell pair, but exact endpoint clearance and steering change as actors move.
    for (auto& route : grid.routes) {
        if (route.from == *from && route.to == *to) return grid.assemble(start, goal, route);
    }

    ++grid.searches;
    std::vector<int> cost(grid.cells.size(), infinity);
    std::vector<int> parent(grid.cells.size(), unknown);
    std::vector<bool> closed(grid.cells.size(), false);
    std::priority_queue<Candidate, std::vector<Candidate>, WorseCandidate> frontier;
    cost[*from] = 0;
    frontier.push({grid.heuristic(*from, *to), *from, 0});
    int best = *from;
    std::size_t expanded = 0;
    const auto finish = [&](int end, Status status, Reason reason) {
        auto& route = grid.routes[grid.next_route++ % grid.routes.size()];
        route.from = *from;
        route.to = *to;
        route.status = status;
        route.reason = reason;
        route.expanded = expanded;
        route.steps.clear();
        for (int cell = end; cell != *from; cell = parent[cell]) route.steps.push_back({cell});
        std::ranges::reverse(route.steps);
        return grid.assemble(start, goal, route);
    };
    while (!frontier.empty()) {
        const auto current = frontier.top();
        frontier.pop();
        if (closed[current.index] || cost[current.index] != current.g) continue;
        if (expanded == max_expansions) {
            return finish(best, Status::partial, Reason::expansion_limit);
        }
        closed[current.index] = true;
        ++expanded;
        if (current.index == *to) {
            return finish(*to, Status::complete, Reason::none);
        }
        if (std::pair{grid.heuristic(current.index, *to), current.index}
            < std::pair{grid.heuristic(best, *to), best}) best = current.index;
        for (int direction = 0; direction < static_cast<int>(dx.size()); ++direction) {
            const auto x = current.index % grid.columns + dx[direction];
            const auto y = current.index / grid.columns + dy[direction];
            if (x < 0 || x >= grid.columns || y < 0 || y >= grid.rows) continue;
            const auto next = x + y * grid.columns;
            const auto candidate_cost = current.g + 1;
            if (closed[next] || candidate_cost >= cost[next]) continue;
            const auto open = grid.open(next);
            if (!open) return std::unexpected(open.error());
            if (!*open) continue;
            const auto edge = grid.edge(current.index, next, direction);
            if (!edge) return std::unexpected(edge.error());
            if (!*edge) continue;
            cost[next] = candidate_cost;
            parent[next] = current.index;
            frontier.push({candidate_cost + grid.heuristic(next, *to), next, candidate_cost});
        }
    }
    return finish(*from, Status::unreachable, Reason::no_path);
}

Result<Steering> Grid::steer(Vec3 start, Vec3 goal, double speed_mps) const
{
    if (!std::isfinite(speed_mps) || speed_mps < 0) return fail("E_NAVIGATION_SPEED", "Movement speed must be finite and nonnegative");
    auto path = find_path(start, goal);
    if (!path) return std::unexpected(path.error());
    Vec3 velocity{};
    const auto next = std::ranges::find_if(path->points, [start](Vec3 point) {
        return distance_xy(start, point) > waypoint_tolerance_m;
    });
    if (next != path->points.end()) {
        const auto distance = distance_xy(*next, start);
        const auto speed = std::min(speed_mps, distance * kernel::FixedClock::ticks_per_second);
        velocity = {speed * (next->x - start.x) / distance, speed * (next->y - start.y) / distance, 0};
    }
    return Steering{std::move(*path), velocity};
}

}
