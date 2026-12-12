#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_drender_ddx12()
{
    return ModuleDefinition{
        .id = "maha.render.dx12",
        .dependencies = {},
        .prepare = {},
        .register_services = [](ModuleContext& context) {
            const auto ensure_active = [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("DX12 backend has stopped");
            };
            context.service("gpu.device", ensure_active);
            context.service("gpu.commands", ensure_active);
        },
        .activate = {},
        .deactivate = {},
        .release = {},
    };
}

}
