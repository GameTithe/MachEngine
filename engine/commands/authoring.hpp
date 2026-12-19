#pragma once

#include "engine/commands/journal.hpp"

namespace maha::commands {

std::filesystem::path action_scene(const std::filesystem::path& root, const Json& project);
Json inspect_project(const std::filesystem::path& root, const modules::Catalog& catalog);
Json plan_scene(const std::filesystem::path& root, const modules::Catalog& catalog,
                std::string_view entity, std::string_view field, const Json& value);

}
