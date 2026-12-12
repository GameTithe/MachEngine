#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dnavigation_dgrid()
{
    return ModuleDefinition{
        .id = "maha.navigation.grid",
        .dependencies = {"maha.physics.jolt"},
        .register_services = [](ModuleContext& context) {
            context.service("navigation.path", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Navigation session has stopped");
            });
        },
    };
}

}
