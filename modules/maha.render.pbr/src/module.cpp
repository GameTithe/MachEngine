#include "modules/maha.render.pbr/pbr.hpp"

#include "engine/modules/module_host.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_drender_dpbr()
{
    return ModuleDefinition{
        .id = std::string(pbr::pbr_module),
        .dependencies = {"maha.render.core"},
        .register_services = [](ModuleContext& context) {
            context.service(std::string(pbr::pbr_service), [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) throw std::logic_error("PBR provider has stopped");
            });
        },
    };
}

}
