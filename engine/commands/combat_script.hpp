#pragma once

#include "engine/modules/catalog.hpp"

namespace maha::commands {

modules::Json gameplay_script(const modules::Json& project);
modules::Json combat_script(const modules::Json& project, const modules::Catalog& catalog);
void edit_combat_script(modules::Json& project, const modules::Catalog& catalog, const modules::Json& command,
                        bool loadout_changed = false);
std::string read_combat_script(const std::filesystem::path& path);

}
