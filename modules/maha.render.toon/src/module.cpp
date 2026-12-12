#include "engine/modules/module_host.hpp"
#include "modules/maha.render.toon/toon.hpp"

#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_drender_dtoon()
{
    return ModuleDefinition{
        .id = std::string(toon::module_id),
        .dependencies = {"maha.render.core"},
        .register_services = [](ModuleContext& context) {
            context.service(std::string(toon::service), [token = context.cancellation()] {
                if (token.stop_requested()) throw std::logic_error("Toon style has stopped");
            });
        },
    };
}

}
