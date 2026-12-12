
#include "engine/modules/module_host.hpp"
#include "engine/script/api_registry.hpp"

#include <array>
#include <stdexcept>

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dscript_dluau()
{
    return ModuleDefinition{
        .id = "maha.script.luau",
        .dependencies = {"maha.world"},
        .prepare = {},
        .register_services = [](ModuleContext& context) {
            context.service("script.runtime", [cancellation = context.cancellation()] {
                if (cancellation.stop_requested()) {
                    throw std::logic_error("Luau module has stopped");
                }
                const std::array<std::string, 2> providers{"maha.world", "maha.script.luau"};
                if (const auto surface = script::build_api_surface(providers); !surface) {
                    throw std::logic_error(surface.error().message);
                }
            });
        },
        .activate = {},
        .deactivate = {},
        .release = {},
    };
}

}
