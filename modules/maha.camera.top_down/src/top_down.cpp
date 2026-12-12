#include "modules/maha.camera.top_down/top_down.hpp"
#include "engine/modules/module_host.hpp"
#include "modules/maha.move.character/motor.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace maha::camera {
namespace {

constexpr auto control_module = "maha.control.top_down";

std::unexpected<kernel::Diagnostic> invalid(std::string code, std::string message, std::string path)
{
    return std::unexpected(kernel::Diagnostic{std::move(code), std::move(message), std::move(path)});
}

}

kernel::Result<TopDownView> make_top_down_view(const modules::ModuleHost& host,
    const movement::CharacterMotor& motor, kernel::Handle target, const contracts::LookIntent& look,
    const TopDownSettings& settings, double requested_distance, std::uint64_t view_id,
    std::uint32_t width, std::uint32_t height)
{
    if (!host.invoke(host.owner_of(top_down_module), top_down_camera_service)) {
        return invalid("E_CAMERA_PROVIDER", "Top-down camera provider is not active", "/bindings/camera.primary");
    }
    const auto state = motor.state(target);
    if (!state) return std::unexpected(state.error());
    const auto& owner = look.owner;
    const auto controlled = motor.world()->resolve(owner.player);
    if (controlled != target || owner.provider != host.owner_of(control_module)
        || !host.invoke(owner.provider, "control.intent.top_down") || owner.tick != state->tick) {
        return invalid("E_CAMERA_OWNER", "Top-down view requires the current target's control intent", "/target");
    }
    if (!std::isfinite(settings.pitch_rad) || settings.pitch_rad <= 0 || settings.pitch_rad >= std::numbers::pi / 2
        || !std::isfinite(settings.pivot_height_m) || settings.pivot_height_m < 0
        || !std::isfinite(settings.minimum_distance_m) || !std::isfinite(settings.maximum_distance_m)
        || settings.minimum_distance_m <= 0 || settings.maximum_distance_m < settings.minimum_distance_m
        || !std::isfinite(requested_distance)) {
        return invalid("E_CAMERA_SETTINGS", "Invalid top-down pitch, zoom limits or target height", "/settings/camera");
    }
    const double distance = std::clamp(requested_distance, settings.minimum_distance_m, settings.maximum_distance_m);
    const auto forward = forward_from_angles(look.yaw_rad, settings.pitch_rad);
    const auto foot = state->foot_position;
    const kernel::Vec3 eye{foot.x - distance * forward.x, foot.y - distance * forward.y,
                          foot.z + settings.pivot_height_m - distance * forward.z};
    auto view = make_perspective_view(eye, look.yaw_rad, settings.pitch_rad,
        settings.lens, target, view_id, width, height);
    if (!view) return std::unexpected(view.error());
    return TopDownView{std::move(*view), distance};
}

}
