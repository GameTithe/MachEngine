#pragma once

#include "engine/contracts/navigation.hpp"

#include <memory>

namespace maha::physics { class QueryWorld; }

namespace maha::navigation {

struct GridSettings {
    kernel::Vec3 origin_m{-15, -15, 0};
    std::uint32_t columns{60};
    std::uint32_t rows{60};
    double cell_m{0.5};
    double capsule_radius_m{0.35};
    double capsule_height_m{1.8};
};

class Grid final : public contracts::navigation::Provider {
public:
    static kernel::Result<std::unique_ptr<Grid>> create(const physics::QueryWorld& physics, GridSettings settings = {});
    ~Grid() override;
    std::uint64_t world_epoch() const override;
    std::uint64_t search_count() const;
    kernel::Result<contracts::navigation::PathResult> find_path(kernel::Vec3 start, kernel::Vec3 goal) const override;
    kernel::Result<contracts::navigation::Steering> steer(kernel::Vec3 start, kernel::Vec3 goal, double speed_mps) const override;

private:
    struct State;
    Grid(const physics::QueryWorld& physics, GridSettings settings);
    std::unique_ptr<State> state_;
};

}
