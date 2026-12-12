#include "modules/maha.aim.cursor_ground/cursor_ground.hpp"

#include "engine/camera/view.hpp"
#include "engine/input/actions.hpp"
#include "engine/modules/module_host.hpp"
#include "modules/maha.camera.top_down/top_down.hpp"
#include "modules/maha.move.character/motor.hpp"

#include <cmath>

namespace maha::aim {
namespace {

bool finite(kernel::Vec3 value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

}

kernel::Result<GroundAim> cursor_ground_aim(const modules::ModuleHost& host,
    const movement::CharacterMotor& motor, kernel::Handle target, const contracts::IntentOwner& owner,
    const input::ActionFrame& frame, const contracts::ViewSample* recorded, const CursorGroundSettings& settings,
    std::optional<kernel::Vec3> previous_point)
{
    using kernel::Diagnostic;
    if (!host.invoke(host.owner_of(cursor_ground_module), cursor_ground_service)) {
        return std::unexpected(Diagnostic{"E_AIM_PROVIDER", "Cursor ground aim is not active", "/bindings/aim.player"});
    }
    if (!host.invoke(host.owner_of(camera::top_down_module), camera::top_down_camera_service)
        || !host.invoke(host.owner_of("maha.physics.jolt"), "physics.query")) {
        return std::unexpected(Diagnostic{"E_AIM_PROVIDER", "Cursor ground aim requires active top-down view and physics providers", "/bindings/aim.player"});
    }
    const auto state = motor.state(target);
    if (!state) return std::unexpected(state.error());
    const auto controlled = motor.world()->resolve(owner.player);
    if (controlled != target || owner.provider != host.owner_of("maha.control.top_down")
        || !host.invoke(owner.provider, "control.intent.top_down")) {
        return std::unexpected(Diagnostic{"E_AIM_OWNER", "Cursor ground aim requires the current target's control intent", "/target"});
    }
    if (owner.tick != state->tick || frame.tick != owner.tick) {
        return std::unexpected(Diagnostic{"E_AIM_TICK", "Cursor and target pose must use the same action tick", "/input/tick"});
    }
    if (!std::isfinite(settings.max_distance_m) || settings.max_distance_m <= 0) {
        return std::unexpected(Diagnostic{"E_AIM_SETTINGS", "Cursor ground aim requires a positive finite distance", "/settings/aim"});
    }
    GroundAim result{{owner, 0, {}, false}, {}, false};
    if (!frame.focused || frame.ui_capture || !frame.cursor || !recorded
        || recorded->id != frame.cursor->view_sample_id) return result;
    result.intent.view_sample_id = recorded->id;
    const auto ray = camera::view_ray(*recorded, frame.cursor->pixel);
    if (!ray) return result;
    result.intent.ray = *ray;
    const auto hit = motor.queries()->raycast(ray->origin_m, ray->unit_direction, settings.max_distance_m,
        {contracts::physics::camera_layers, target});
    if (!hit) return std::unexpected(hit.error());
    constexpr double min_ground_normal = std::numbers::sqrt2 / 2.0;
    if (*hit && (*hit)->normal.z >= min_ground_normal) {
        result.point_m = (*hit)->position;
        result.intent.attack_requested = frame.attack.pressed;
    } else if (settings.keep_last_valid && previous_point && finite(*previous_point)) {
        result.point_m = previous_point;
        result.using_previous = true;
    }
    return result;
}

}
