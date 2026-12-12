#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dworld()
{
    return ModuleDefinition{
        .id = "maha.world",
        .dependencies = {"maha.assets"},
        .register_services = [](ModuleContext& context) {
            const auto verify_session = [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("World session has stopped");
            };
            context.service("world.read", verify_session);
            context.service("world.commands", verify_session);
        },
    };
}

}
