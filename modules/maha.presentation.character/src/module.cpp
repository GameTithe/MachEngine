#include "modules/maha.presentation.character/presentation.hpp"

#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dpresentation_dcharacter()
{
    return ModuleDefinition{
        .id = presentation::module_id,
        .dependencies = {"maha.animation", "maha.render.core"},
        .register_services = [](ModuleContext& context) {
            context.service(presentation::service, [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Character presentation has stopped");
            });
        },
    };
}

}
