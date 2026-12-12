#include "engine/modules/module_host.hpp"
#include "engine/contracts/render_snapshot.hpp"

namespace maha::modules {

ModuleDefinition RegisterModule_maha_drender_dcore()
{
    ModuleDefinition result;
    result.id = "maha.render.core";
    result.dependencies = {"maha.world", "maha.render.dx12"};
    result.register_services = [](ModuleContext& context) {
        context.service("render.submission", [] {});
    };
    return result;
}

}
