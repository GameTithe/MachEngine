#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dmove_dcharacter()
{
    return ModuleDefinition{
        .id = "maha.move.character",
        .dependencies = {"maha.world", "maha.physics.jolt"},
        .register_services = [](ModuleContext& context) {
            context.service("movement.intent", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("CharacterMotor session has stopped");
            });
        },
    };
}

}
