#pragma once

#include "engine/commands/journal.hpp"

namespace maha::commands {

std::filesystem::path action_scene(const std::filesystem::path& root, const Json& project);
Json inspect_project(const std::filesystem::path& root, const modules::Catalog& catalog);
Json select_preset(const Json& active, const Json& preset);
void check_entity_removal(const Json& entities, const Json& settings, const std::string& id);
Json edit_scene(const std::filesystem::path& root, Json document, const Json& settings,
                std::string_view entity, std::string_view field, const Json& value);
Json plan_draft(const std::filesystem::path& root, const modules::Catalog& catalog,
                const ProjectSnapshot& base, const Json& original_scene, const Json& edited_scene, Json candidate);
Json plan_scene(const std::filesystem::path& root, const modules::Catalog& catalog,
                std::string_view entity, std::string_view field, const Json& value);

}
