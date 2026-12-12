#include "engine/camera/view.hpp"

#include <cmath>
#include <utility>

namespace maha::camera {
namespace {

std::unexpected<kernel::Diagnostic> invalid(std::string code, std::string message, std::string path)
{
    return std::unexpected(kernel::Diagnostic{std::move(code), std::move(message), std::move(path)});
}

bool finite(kernel::Vec3 value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

kernel::Quat orientation(double yaw, double pitch)
{
    const auto sy = std::sin(yaw / 2.0);
    const auto cy = std::cos(yaw / 2.0);
    const auto sp = std::sin(pitch / 2.0);
    const auto cp = std::cos(pitch / 2.0);
    return {-sy * sp, cy * sp, sy * cp, cy * cp};
}

}

kernel::Vec3 forward_from_angles(double yaw, double pitch)
{
    const auto horizontal = std::cos(pitch);
    return {horizontal * std::cos(yaw), horizontal * std::sin(yaw), -std::sin(pitch)};
}

kernel::Result<CameraView> make_perspective_view(kernel::Vec3 position, double yaw, double pitch,
    const PerspectiveLens& lens, std::optional<kernel::Handle> target, std::uint64_t id,
    std::uint32_t width, std::uint32_t height)
{
    if (id == 0 || width == 0 || height == 0) {
        return invalid("E_CAMERA_VIEW", "A view requires an ID and a nonempty viewport", "/view");
    }
    if (!std::isfinite(yaw) || !std::isfinite(pitch) || std::abs(pitch) > std::numbers::pi / 2) {
        return invalid("E_CAMERA_VIEW", "Expected finite yaw and pitch within a quarter turn", "/rotation");
    }
    const auto projection = kernel::perspective_lh(lens.vertical_fov_rad,
        static_cast<double>(width) / height, lens.near_m, lens.far_m);
    if (!projection) return invalid("E_CAMERA_VIEW", projection.error().message, "/lens");
    const kernel::Vec3 up{std::sin(pitch) * std::cos(yaw), std::sin(pitch) * std::sin(yaw), std::cos(pitch)};
    const auto view = kernel::look_to_lh(position, forward_from_angles(yaw, pitch), up);
    if (!view) return invalid("E_CAMERA_VIEW", view.error().message, "/position_m");
    return CameraView{
        {position, orientation(yaw, pitch), ProjectionKind::perspective,
            lens.vertical_fov_rad, lens.near_m, lens.far_m, target, id},
        {id, width, height, *view * *projection},
    };
}

kernel::Result<contracts::AimRay> view_ray(const contracts::ViewSample& view, contracts::AxisPair pixel)
{
    if (view.id == 0 || view.width == 0 || view.height == 0
        || !std::isfinite(pixel.x) || !std::isfinite(pixel.y)
        || pixel.x < 0 || pixel.y < 0 || pixel.x > view.width || pixel.y > view.height) {
        return invalid("E_CAMERA_RAY", "Pixel must be inside the recorded viewport", "/pixel");
    }
    const auto inverse = kernel::inverse(view.unjittered_view_projection);
    if (!inverse) return invalid("E_CAMERA_RAY", inverse.error().message, "/view");
    const double x = 2.0 * pixel.x / view.width - 1.0;
    const double y = 1.0 - 2.0 * pixel.y / view.height;
    const auto a = kernel::Vec4{x, y, 0, 1} * *inverse;
    const auto b = kernel::Vec4{x, y, 1, 1} * *inverse;
    if (!std::isfinite(a.w) || !std::isfinite(b.w) || a.w == 0 || b.w == 0) {
        return invalid("E_CAMERA_RAY", "View cannot unproject the requested pixel", "/view");
    }
    const kernel::Vec3 origin{a.x / a.w, a.y / a.w, a.z / a.w};
    const kernel::Vec3 delta{b.x / b.w - origin.x, b.y / b.w - origin.y, b.z / b.w - origin.z};
    const auto length = std::hypot(delta.x, delta.y, delta.z);
    if (!finite(origin) || length == 0 || !std::isfinite(length)) {
        return invalid("E_CAMERA_RAY", "Unprojected ray is not finite and nonzero", "/view");
    }
    return contracts::AimRay{origin, {delta.x / length, delta.y / length, delta.z / length}};
}

}
