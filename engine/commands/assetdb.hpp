#pragma once

#include "engine/modules/catalog.hpp"

#include <filesystem>

namespace maha::commands {

modules::Json list_assets(const std::filesystem::path& project);
modules::Json reimport_asset(const std::filesystem::path& project, const modules::Json& request);

}
