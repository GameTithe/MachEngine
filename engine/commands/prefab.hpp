#pragma once

#include "engine/commands/journal.hpp"

namespace maha::commands {

// Scene and settings change together, after all source, instance and reference checks have passed.
std::string edit_prefab(const std::filesystem::path& root, Json& scene, Json& settings,
                        std::string_view entity, std::string_view action, const Json& value = nullptr);
Json prefab_info(const Json& settings, std::string_view entity);
void validate_prefabs(const Json& scene, const Json& settings);
Json plan_prefab(const std::filesystem::path& root, const modules::Catalog& catalog,
                 std::string_view entity, std::string_view action, const Json& value = nullptr);

}
