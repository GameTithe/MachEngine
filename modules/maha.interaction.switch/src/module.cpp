#include "modules/maha.interaction.switch/switch.hpp"

#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dinteraction_dswitch()
{
    return ModuleDefinition{
        .id = interaction::switch_module,
        .dependencies = {"maha.input", "maha.physics.jolt"},
        .register_services = [](ModuleContext& context) {
            context.service(interaction::switch_service, [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Interaction switch has stopped");
            });
        },
    };
}

}
