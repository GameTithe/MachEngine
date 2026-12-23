#pragma once

#include "engine/camera/view.hpp"
#include "engine/contracts/render_snapshot.hpp"

#include <cmath>
#include <utility>

namespace maha::runtime {

// Keep unmodified tick samples separate from the snapshot consumed by the renderer.
class RenderMotion {
    struct Sample {
        std::uint64_t tick{}, epoch{}, revision{};
        unsigned width{}, height{};
        std::optional<kernel::Handle> target;
        kernel::Vec3 feet;
        std::vector<contracts::DrawInstance> draws;
    };
    std::optional<Sample> previous_, current_;

public:
    void reset()
    {
        previous_.reset();
        current_.reset();
    }

    void apply(contracts::RenderSnapshot& frame, camera::CameraView& view, kernel::Vec3 feet, double alpha)
    {
        const auto& lens = view.description;
        if (current_ && (frame.world_epoch != current_->epoch || frame.project_revision != current_->revision ||
            lens.target != current_->target || view.sample.width != current_->width || view.sample.height != current_->height ||
            frame.tick < current_->tick || frame.tick - current_->tick > 1 ||
            std::hypot(feet.x - current_->feet.x, feet.y - current_->feet.y, feet.z - current_->feet.z) > 1.0)) {
            reset();
        }
        if (!current_ || current_->tick != frame.tick) {
            previous_ = std::move(current_);
            current_ = Sample{frame.tick, frame.world_epoch, frame.project_revision, view.sample.width, view.sample.height,
                              lens.target, feet, frame.draws};
        }
        if (!previous_) return;
        const auto& old = *previous_;
        for (std::size_t i = 0; i < frame.draws.size() && i < old.draws.size(); ++i) {
            auto& draw = frame.draws[i];
            const auto& from = old.draws[i];
            if (!draw.entity || draw.entity != from.entity || draw.mesh != from.mesh) continue;
            auto& to = draw.world.rows[3];
            const auto& start = from.world.rows[3];
            if (std::hypot(to[0] - start[0], to[1] - start[1], to[2] - start[2]) > 1.0) continue;
            for (unsigned axis = 0; axis < 3; ++axis) to[axis] = std::lerp(start[axis], to[axis], alpha);
        }
        // Move the eye by the same follow offset. Preserve current mouse look, lens and camera arm.
        const kernel::Vec3 offset{(old.feet.x - feet.x) * (1 - alpha), (old.feet.y - feet.y) * (1 - alpha),
                                  (old.feet.z - feet.z) * (1 - alpha)};
        auto& eye = view.description.position_m;
        eye = {eye.x + offset.x, eye.y + offset.y, eye.z + offset.z};
        auto shift = kernel::Mat4::identity();
        shift.rows[3] = {-offset.x, -offset.y, -offset.z, 1};
        view.sample.unjittered_view_projection = shift * view.sample.unjittered_view_projection;
    }
};

}
