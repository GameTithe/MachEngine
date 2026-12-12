#pragma once

#include "engine/kernel/kernel.hpp"

namespace maha::contracts::navigation {

inline constexpr std::size_t max_expansions = 4096;
inline constexpr std::size_t max_points = 256;

enum class Status { complete, partial, unreachable };
enum class Reason { none, outside_grid, blocked_start, blocked_goal, no_path, expansion_limit, point_limit };

struct PathResult {
    Status status{Status::unreachable};
    std::vector<kernel::Vec3> points;
    std::uint64_t grid_revision{};
    Reason reason{Reason::none};
    std::size_t expanded_nodes{};
    bool truncated{};
};

struct Steering {
    PathResult path;
    kernel::Vec3 velocity_mps;
};

constexpr std::string_view name(Status status)
{
    switch (status) {
    case Status::complete: return "complete";
    case Status::partial: return "partial";
    case Status::unreachable: return "unreachable";
    }
    return {};
}

constexpr std::string_view name(Reason reason)
{
    switch (reason) {
    case Reason::none: return {};
    case Reason::outside_grid: return "outside_grid";
    case Reason::blocked_start: return "blocked_start";
    case Reason::blocked_goal: return "blocked_goal";
    case Reason::no_path: return "no_path";
    case Reason::expansion_limit: return "expansion_limit";
    case Reason::point_limit: return "point_limit";
    }
    return {};
}

class Provider {
public:
    virtual ~Provider() = default;
    virtual std::uint64_t world_epoch() const = 0;
    virtual kernel::Result<PathResult> find_path(kernel::Vec3 start, kernel::Vec3 goal) const = 0;
    virtual kernel::Result<Steering> steer(kernel::Vec3 start, kernel::Vec3 goal, double speed_mps) const = 0;
};

}
