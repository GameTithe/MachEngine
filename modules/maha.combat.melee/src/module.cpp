#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dcombat_dmelee()
{
    return ModuleDefinition{
        .id = "maha.combat.melee",
        .dependencies = {"maha.animation", "maha.move.character", "maha.script.luau"},
        .register_services = [](ModuleContext& context) {
            context.service("combat.melee", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Combat session has stopped");
            });
        },
    };
}

}
