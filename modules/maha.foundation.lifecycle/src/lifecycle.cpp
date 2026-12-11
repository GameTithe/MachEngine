#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dfoundation_dlifecycle()
{
    return ModuleDefinition{
        .id = "maha.foundation.lifecycle",
        .dependencies = {},
        .prepare = {},
        .register_services = [](ModuleContext& context) {
            context.service("foundation.lifecycle", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) {
                    throw std::logic_error("foundation lifecycle service has stopped");
                }
            });
        },
        .activate = {},
        .deactivate = {},
        .release = {},
    };
}

}
