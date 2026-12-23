#include "modules/maha.camera.third_person/third_person.hpp"

#include "engine/contracts/game_intent.hpp"
#include "engine/kernel/fixed_clock.hpp"
#include "engine/modules/module_host.hpp"
#include "modules/maha.move.character/motor.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace maha::camera {
namespace {

using kernel::Vec3;
using kernel::Result;
using contracts::physics::QueryFilter;
using contracts::physics::QueryHit;

std::unexpected<kernel::Diagnostic> fail(std::string code, std::string message)
{
    return std::unexpected(kernel::Diagnostic{std::move(code), std::move(message), {}});
}

bool valid_settings(const ThirdPersonSettings& settings)
{
    const auto& offset = settings.pivot_offset_m;
    return std::isfinite(offset.x) && std::isfinite(offset.y) && std::isfinite(offset.z)
        && std::isfinite(settings.arm_length_m) && settings.arm_length_m > 0
        && std::isfinite(settings.minimum_arm_m) && settings.minimum_arm_m >= 0
        && settings.minimum_arm_m <= settings.arm_length_m
        && std::isfinite(settings.collision_radius_m) && settings.collision_radius_m > 0
        && std::isfinite(settings.skin_m) && settings.skin_m >= 0
        && std::isfinite(settings.recovery_seconds) && settings.recovery_seconds > 0;
}

Vec3 arm_vector(Vec3 forward, double length)
{
    return {-forward.x * length, -forward.y * length, -forward.z * length};
}

double safe_length(const std::optional<QueryHit>& hit, double requested, double skin)
{
    return hit ? std::clamp(hit->distance - skin, 0.0, requested) : requested;
}

}

ThirdPersonCamera::ThirdPersonCamera(ThirdPersonSettings settings) : settings_(settings) {}

Result<ThirdPersonFrame> ThirdPersonCamera::update(const modules::ModuleHost& host, const movement::CharacterMotor& motor,
    kernel::Handle target, const contracts::LookIntent& look, std::uint64_t view_id,
    std::uint32_t width, std::uint32_t height)
{
    if (!valid_settings(settings_)) return fail("E_CAMERA_SETTINGS", "Invalid third-person arm settings");
    const auto state = motor.state(target);
    if (!state) return std::unexpected(state.error());
    constexpr auto orbit = "maha.control.orbit";
    const auto orbit_owner = host.owner_of(orbit);
    if (!orbit_owner || orbit_owner != look.owner.provider || !host.invoke(orbit_owner, "control.intent.orbit")
        || motor.world()->resolve(look.owner.player) != target) {
        return fail("E_CAMERA_CONTROL", "The orbit input does not own this camera target");
    }
    if (look.owner.tick != state->tick || (arm_ && arm_->target == target && state->tick < arm_->tick)) {
        return fail("E_CAMERA_TICK", "Orbit input must match the completed CharacterMotor tick");
    }
    if (!std::isfinite(look.yaw_rad) || !std::isfinite(look.pitch_rad) || std::abs(look.pitch_rad) >= std::numbers::pi / 2) {
        return fail("E_CAMERA_ORIENTATION", "Orbit yaw and pitch must define a finite perspective direction");
    }
    const auto physics_owner = host.owner_of("maha.physics.jolt");
    const auto* queries = motor.queries();
    if (!queries || !physics_owner || !host.invoke(physics_owner, "physics.query")) {
        return fail("E_CAMERA_QUERY", "Third-person camera requires an active physics.query provider");
    }
    if (!host.invoke(host.owner_of("maha.camera.third_person"), "camera.strategy")) {
        return fail("E_CAMERA_PROVIDER", "Third-person camera provider is not active");
    }

    const auto& offset = settings_.pivot_offset_m;
    const auto& foot = state->foot_position;
    Vec3 pivot{foot.x, foot.y, foot.z + offset.z};
    const QueryFilter filter{contracts::physics::camera_layers, target};
    const auto occupied = queries->overlap_sphere(pivot, settings_.collision_radius_m, filter, 1);
    if (!occupied) return std::unexpected(occupied.error());
    if (!occupied->entities.empty() || occupied->truncated) {
        return fail("E_CAMERA_OBSTRUCTED", "The orbit pivot is inside an obstacle");
    }

    const auto* previous = arm_ && arm_->target == target ? &*arm_ : nullptr;
    const auto recover = [&](double permitted, double last) {
        if (!previous || last >= permitted) return permitted;
        const auto elapsed = static_cast<double>(state->tick - previous->tick) / kernel::FixedClock::ticks_per_second;
        return std::lerp(last, permitted, -std::expm1(-elapsed / settings_.recovery_seconds));
    };

    // Sweep from the character center even when the shoulder ends beyond a thin wall.
    std::optional<QueryHit> shoulder_hit;
    const auto requested = std::hypot(offset.x, offset.y);
    auto shoulder = requested;
    if (requested > 0) {
        const auto planar = forward_from_angles(look.yaw_rad, 0);
        const Vec3 lateral{offset.x * planar.x - offset.y * planar.y, offset.x * planar.y + offset.y * planar.x, 0};
        const auto hit = queries->sweep_sphere(pivot, settings_.collision_radius_m, lateral, filter);
        if (!hit) return std::unexpected(hit.error());
        shoulder_hit = *hit;
        shoulder = recover(safe_length(shoulder_hit, requested, settings_.skin_m), previous ? previous->shoulder_m : requested);
        pivot.x += lateral.x * (shoulder / requested);
        pivot.y += lateral.y * (shoulder / requested);
    }
    const auto forward = forward_from_angles(look.yaw_rad, look.pitch_rad);
    const auto ideal_hit = queries->sweep_sphere(pivot, settings_.collision_radius_m,
        arm_vector(forward, settings_.arm_length_m), filter);
    if (!ideal_hit) return std::unexpected(ideal_hit.error());
    const auto permitted = safe_length(*ideal_hit, settings_.arm_length_m, settings_.skin_m);
    auto arm_length = recover(permitted, previous ? previous->length_m : permitted);
    const auto final_hit = queries->sweep_sphere(pivot, settings_.collision_radius_m, arm_vector(forward, arm_length), filter);
    if (!final_hit) return std::unexpected(final_hit.error());
    arm_length = safe_length(*final_hit, arm_length, settings_.skin_m);
    const auto displacement = arm_vector(forward, arm_length);
    const Vec3 eye{pivot.x + displacement.x, pivot.y + displacement.y, pivot.z + displacement.z};
    auto view = make_perspective_view(eye, look.yaw_rad, look.pitch_rad, settings_.lens, target, view_id, width, height);
    if (!view) return std::unexpected(view.error());

    arm_ = ArmState{target, state->tick, arm_length, shoulder};
    const auto& arm_hit = *final_hit ? *final_hit : *ideal_hit;
    return ThirdPersonFrame{std::move(*view), arm_length, arm_hit ? arm_hit : shoulder_hit,
        arm_length < settings_.minimum_arm_m};
}

}
