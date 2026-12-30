#pragma once

#include "engine/modules/catalog.hpp"

#include <filesystem>
#include <functional>
#include <string_view>

namespace maha::commands {

modules::Json preview_project(const std::filesystem::path& preset_file, const modules::Catalog& catalog,
                              const modules::Json& overrides);
modules::Json create_project(const std::filesystem::path& project_directory,
                             const std::filesystem::path& preset_file,
                             const modules::Catalog& catalog, const modules::Json& overrides = {},
                             const std::function<void()>& before_publish = {},
                             const std::function<void(const std::filesystem::path&)>& prepare_staging = {});
modules::Json list_modules(const modules::Catalog& catalog);
modules::Json inspect_module(const modules::Catalog& catalog, std::string_view id);
modules::Json validate_project(const std::filesystem::path& project_directory, const modules::Catalog& catalog,
                               std::uint64_t* revision = nullptr);
modules::Json resolve_project(const std::filesystem::path& project_directory, const modules::Catalog& catalog,
                              std::uint64_t* revision = nullptr);

}
