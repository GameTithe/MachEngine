#include "modules/maha.ai.basic/program.hpp"
#include "engine/modules/module_host.hpp"
#include "enemy_source.hpp"

namespace maha::arena {
std::string_view enemy_program() { return enemy_source; }
}

namespace maha::modules {

ModuleDefinition RegisterModule_maha_dai_dbasic()
{
    return {
        .id = "maha.ai.basic",
        .dependencies = {"maha.navigation.grid", "maha.combat.melee"},
        .register_services = [](ModuleContext& context) {
            context.service("ai.behavior", [] {});
        },
    };
}

}
