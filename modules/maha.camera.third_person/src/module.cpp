#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dcamera_dthird_uperson()
{
    return ModuleDefinition{
        .id = "maha.camera.third_person",
        .dependencies = {"maha.control.orbit", "maha.move.character", "maha.physics.jolt"},
        .register_services = [](ModuleContext& context) {
            context.service("camera.strategy", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Third-person camera session has stopped");
            });
        },
    };
}

}
