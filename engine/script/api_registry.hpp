#pragma once

#include "engine/kernel/kernel.hpp"
#include <nlohmann/json.hpp>

namespace maha::script {

struct ApiSurface {
    nlohmann::json metadata;
    std::string declarations;
    std::string sha256;
};

kernel::Result<ApiSurface> build_api_surface(std::span<const std::string> selected_modules);

}
