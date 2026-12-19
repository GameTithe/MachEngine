#pragma once

#include "engine/modules/catalog.hpp"
#include "engine/modules/module_host.hpp"

#include <chrono>
#include <span>

namespace maha::runtime {

modules::Json run_primitive(const modules::Json& request, const std::filesystem::path& request_directory,
                            std::span<const std::string> activated, const modules::Json& bindings,
                            const modules::ModuleHost& host, std::chrono::steady_clock::time_point startup,
                            void* studio_channel = nullptr);

}
