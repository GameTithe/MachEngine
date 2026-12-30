#pragma once

#include "engine/contracts/render_snapshot.hpp"

#include <algorithm>
#include <cmath>

namespace maha::runtime {

// One fixed-tick trail per player. An additional trigger restarts the sweep.
class GameplaySlash {
public:
    void advance(bool trigger, double yaw)
    {
        rising_ = trigger && !held_;
        held_ = trigger;
        if (remaining_) --remaining_;
        if (trigger) {
            ++triggers_;
            yaw_ = yaw;
            remaining_ = duration;
        }
    }

    std::uint64_t triggers() const { return triggers_; }
    bool triggered() const { return rising_; }
    bool visible() const { return remaining_ != 0; }

    void append(contracts::RenderSnapshot& snapshot, kernel::Vec3 feet) const
    {
        if (!visible()) return;
        auto& batch = snapshot.vfx.emplace_back();
        constexpr int segments = 32;
        batch.vertices.reserve(segments * 6);
        const double t = (duration - remaining_ + 1.0) / duration;
        const double head = -1.3 + 2.6 * std::min(1.0, t * 1.5);
        const double tail = std::max(-1.3, -2.75 + 3.7 * t);
        const auto point = [&](int index, bool edge) {
            const double u = double(index) / segments;
            const double angle = tail + (head - tail) * u;
            const double width = std::sin(u * 3.141592653589793);
            const double radius = 1.35 + (edge ? 0.04 : -0.25) * width;
            contracts::RenderVfxVertex v;
            v.position = {float(feet.x + radius * std::cos(yaw_ + angle)),
                          float(feet.y + radius * std::sin(yaw_ + angle)),
                          float(feet.z + 1.04 + 0.35 * std::sin(angle) - (edge ? 0.0 : 0.06 * width))};
            const float opacity = float(width * std::min(1.0, remaining_ / 5.0));
            v.color = edge ? std::array{1.6F, 2.6F, 3.0F, opacity}
                           : std::array{0.05F, 0.4F, 2.0F, 0.0F};
            return v;
        };
        for (int i = 0; i < segments; ++i) {
            const auto a = point(i, false), b = point(i, true);
            const auto c = point(i+1, true), d = point(i+1, false);
            batch.vertices.insert(batch.vertices.end(), {a,b,c,a,c,d});
        }
    }

private:
    static constexpr unsigned duration = 12;
    unsigned remaining_{};
    bool held_{}, rising_{};
    std::uint64_t triggers_{};
    double yaw_{};
};

}
