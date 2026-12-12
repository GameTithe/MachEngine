
#pragma once

#include "engine/script/api_registry.hpp"
#include "engine/script/runtime.hpp"

namespace maha::script::detail {

kernel::Result<std::vector<const ModuleSource*>> check_sources(
    std::span<const ModuleSource> modules, const ApiSurface& surface);

}
