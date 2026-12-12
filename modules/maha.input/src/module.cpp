#include "engine/input/actions.hpp"
#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dinput()
{
    return ModuleDefinition{
        .id = "maha.input",
        .register_services = [](ModuleContext& context) {
            context.service(input::action_service, [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Input session has stopped");
            });
        },
    };
}

}
