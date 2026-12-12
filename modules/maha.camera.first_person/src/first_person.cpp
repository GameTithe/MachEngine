#include "modules/maha.camera.first_person/first_person.hpp"

#include "engine/modules/module_host.hpp"
#include "modules/maha.move.character/motor.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace maha::camera {

kernel::Result<FirstPersonView> make_first_person_view(
    const modules::ModuleHost& host, const movement::CharacterMotor& motor, kernel::Handle target,
    const contracts::LookIntent& look, const FirstPersonSettings& settings, std::uint64_t view_id,
    std::uint32_t width, std::uint32_t height)
{
    using kernel::Diagnostic;
    if (!host.invoke(host.owner_of(first_person_module), first_person_service)) {
        return std::unexpected(Diagnostic{"E_CAMERA_PROVIDER", "First-person camera is not active", first_person_module});
    }
    const auto control_owner = host.owner_of("maha.control.look");
    if (look.owner.provider != control_owner || !host.invoke(control_owner, "control.intent.look")) {
        return std::unexpected(Diagnostic{"E_CAMERA_OWNER", "Look intent is not from the active look provider", look.owner.player.str()});
    }
    const auto character = motor.state(target);
    if (!character) return std::unexpected(character.error());
    const auto player = motor.world()->resolve(look.owner.player);
    if (!player || *player != target) {
        return std::unexpected(Diagnostic{"E_CAMERA_OWNER", "Look intent belongs to a different camera target", look.owner.player.str()});
    }
    if (look.owner.tick != character->tick) {
        return std::unexpected(Diagnostic{"E_CAMERA_TICK", "Look intent and completed character pose have different ticks", look.owner.player.str()});
    }
    if (!std::isfinite(look.yaw_rad) || !std::isfinite(look.pitch_rad)) {
        return std::unexpected(Diagnostic{"E_CAMERA_ANGLES", "Look angles must be finite", look.owner.player.str()});
    }
    const auto eye = motor.eye_position(target, settings.eye_height_m);
    if (!eye) return std::unexpected(eye.error());
    constexpr double pitch_limit = std::numbers::pi / 2.0 - 0.01;
    const auto yaw = std::remainder(look.yaw_rad, 2.0 * std::numbers::pi);
    const auto pitch = std::clamp(look.pitch_rad, -pitch_limit, pitch_limit);
    auto view = make_perspective_view(*eye, yaw, pitch, settings.lens, target, view_id, width, height);
    if (!view) return std::unexpected(view.error());
    return FirstPersonView{*view, {target, view_id, true, true, true}};
}

}
