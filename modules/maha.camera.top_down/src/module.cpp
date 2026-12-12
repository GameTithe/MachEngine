#include "engine/modules/module_host.hpp"
#include "modules/maha.camera.top_down/top_down.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dcamera_dtop_udown()
{
    return ModuleDefinition{
        .id = std::string(camera::top_down_module),
        .dependencies = {"maha.move.character", "maha.control.top_down"},
        .register_services = [](ModuleContext& context) {
            context.service(std::string(camera::top_down_camera_service), [token = context.cancellation()] {
                if (token.stop_requested()) throw std::logic_error("Top-down view provider has stopped");
            });
        },
    };
}

}
