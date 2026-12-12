#include "engine/input/actions.hpp"
#include "engine/modules/module_host.hpp"

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dcontrol_dtop_udown()
{
    return ModuleDefinition{
        .id = "maha.control.top_down",
        .dependencies = {"maha.input"},
        .register_services = [](ModuleContext& context) {
            input::register_control_service(context, input::ControlMode::top_down);
        },
    };
}

}
