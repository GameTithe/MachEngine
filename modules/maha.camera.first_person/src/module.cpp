#include "modules/maha.camera.first_person/first_person.hpp"

#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dcamera_dfirst_uperson()
{
    return ModuleDefinition{
        .id = camera::first_person_module,
        .dependencies = {"maha.control.look", "maha.move.character"},
        .register_services = [](ModuleContext& context) {
            context.service(camera::first_person_service, [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("First-person camera has stopped");
            });
        },
    };
}

}
