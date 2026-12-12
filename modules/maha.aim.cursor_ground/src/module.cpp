#include "modules/maha.aim.cursor_ground/cursor_ground.hpp"

#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_daim_dcursor_uground()
{
    return ModuleDefinition{
        .id = aim::cursor_ground_module,
        .dependencies = {"maha.camera.top_down", "maha.control.top_down", "maha.move.character", "maha.physics.jolt"},
        .register_services = [](ModuleContext& context) {
            context.service(aim::cursor_ground_service, [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Cursor ground aim has stopped");
            });
        },
    };
}

}
