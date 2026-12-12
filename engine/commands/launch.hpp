#pragma once

#include "engine/modules/catalog.hpp"

#include <cstdint>

namespace maha::commands {

struct RunOptions {
    bool headless{};
    bool gpu_debug{};
    std::uint64_t ticks{};
    std::filesystem::path capture;
};

modules::Json build_player(const std::filesystem::path& project, const modules::Catalog& catalog,
                           std::string_view configuration);
modules::Json run_player(const std::filesystem::path& project, const modules::Catalog& catalog,
                         const RunOptions& options = {});

}
