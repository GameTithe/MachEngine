#pragma once

#include "engine/contracts/render_snapshot.hpp"

#include <map>
#include <nlohmann/json_fwd.hpp>

namespace maha::modules { class ModuleHost; }
namespace maha::arena { struct SwitchCheckpoint; }
namespace maha::physics { class QueryWorld; }
namespace maha::world { class AuthoringWorld; class PlayWorld; }

namespace maha::interaction {

inline constexpr auto switch_module = "maha.interaction.switch";
inline constexpr auto switch_service = "interaction.switch";
inline constexpr double switch_range_m = 4.0;

class Switches {
public:
    kernel::Result<void> press(const modules::ModuleHost& host, const world::AuthoringWorld& authoring,
        const world::PlayWorld& play, const physics::QueryWorld& queries, kernel::Handle actor, double yaw_rad);
    void apply(contracts::RenderSnapshot& snapshot);
    nlohmann::json evidence() const;
    kernel::Result<void> checkpoint(arena::SwitchCheckpoint& state) const;
    kernel::Result<void> restore(const world::AuthoringWorld& authoring, const world::PlayWorld& play,
        const arena::SwitchCheckpoint& state);
    std::size_t active_count() const noexcept { return active_count_; }
    void reset() { *this = {}; }

private:
    struct Target {
        kernel::Handle handle;
        kernel::Uuid id;
        bool visible{};
        bool active{};
    };
    kernel::Result<void> bind(const world::AuthoringWorld& authoring, const world::PlayWorld& play);

    std::uint64_t epoch_{};
    std::vector<Target> targets_;
    std::map<decltype(kernel::Uuid::bytes), std::size_t> surfaces_;
    std::size_t active_count_{}, tinted_draws_{}, attempts_{};
    std::string_view status_{"idle"};
    std::optional<kernel::Uuid> last_;
    std::optional<double> distance_;
};

}
