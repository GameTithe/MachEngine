#include "modules/game.rules.arena/program.hpp"
#include "engine/modules/module_host.hpp"
#include "round_source.hpp"

namespace maha::arena {
std::string_view round_program() { return round_source; }
}

namespace maha::modules {

ModuleDefinition RegisterModule_game_drules_darena()
{
    return {
        .id = "game.rules.arena",
        .dependencies = {"maha.ai.basic", "maha.script.luau"},
        .register_services = [](ModuleContext& context) {
            context.service("rules.main", [] {});
        },
    };
}

}
