#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dcontrol_dtop_udown()
{
    return ModuleDefinition{
        .id = "maha.control.top_down",
        .dependencies = {"maha.input"},
        .register_services = [](ModuleContext& context) {
            context.service("control.intent.top_down", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Input session has stopped");
            });
        },
    };
}

}
