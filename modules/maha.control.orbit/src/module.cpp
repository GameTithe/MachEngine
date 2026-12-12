#include "engine/input/actions.hpp"
#include "engine/modules/module_host.hpp"

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dcontrol_dorbit()
{
    return ModuleDefinition{
        .id = "maha.control.orbit",
        .dependencies = {"maha.input"},
        .register_services = [](ModuleContext& context) {
            input::register_control_service(context, input::ControlMode::orbit);
        },
    };
}

}
