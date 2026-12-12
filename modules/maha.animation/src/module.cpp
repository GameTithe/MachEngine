#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_danimation()
{
    return ModuleDefinition{
        .id = "maha.animation",
        .dependencies = {"maha.assets"},
        .register_services = [](ModuleContext& context) {
            context.service("animation.pose", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("Animation session has stopped");
            });
        },
    };
}

}
