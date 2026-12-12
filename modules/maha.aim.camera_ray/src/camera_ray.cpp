#include "modules/maha.aim.camera_ray/camera_ray.hpp"

#include "engine/camera/view.hpp"
#include "engine/modules/module_host.hpp"

namespace maha::aim {

kernel::Result<contracts::AimRay> center_view_ray(const modules::ModuleHost& host, const contracts::ViewSample& view)
{
    if (!host.invoke(host.owner_of(camera_ray_module), camera_ray_service)) {
        return std::unexpected(kernel::Diagnostic{"E_AIM_PROVIDER", "Camera ray provider is not active", camera_ray_module});
    }
    return camera::view_ray(view, {view.width / 2.0, view.height / 2.0});
}

}
