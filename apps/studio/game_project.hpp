#pragma once

#include "engine/modules/catalog.hpp"

namespace maha::studio {
modules::Json engine_version();
modules::Json game_project_info(const std::filesystem::path& root);
void prepare_game_project(const std::filesystem::path& staging, bool initialize_git);
void update_engine_pin(const std::filesystem::path& root, const std::string& expected_hash,
                       const std::string& expected_project_id = {});
}
