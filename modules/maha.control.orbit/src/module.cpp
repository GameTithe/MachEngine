#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dcontrol_dorbit()
{
    return ModuleDefinition{
        .id = "maha.control.orbit",
        .dependencies = {"maha.input"},
        .register_services = [](ModuleContext& context) {
            context.service("control.intent.orbit", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Input session has stopped");
            });
        },
    };
}

}
