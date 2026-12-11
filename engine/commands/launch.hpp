#pragma once

#include "engine/modules/catalog.hpp"

namespace maha::commands {

modules::Json build_player(const std::filesystem::path& project, const modules::Catalog& catalog,
                           std::string_view configuration);
modules::Json run_player(const std::filesystem::path& project, const modules::Catalog& catalog);

}
