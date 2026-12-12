#include "modules/maha.aim.camera_ray/camera_ray.hpp"

#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_daim_dcamera_uray()
{
    return ModuleDefinition{
        .id = aim::camera_ray_module,
        .register_services = [](ModuleContext& context) {
            context.service(aim::camera_ray_service, [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Camera ray provider has stopped");
            });
        },
    };
}

}
