#pragma once

#include "engine/commands/launch.hpp"
#include <set>
#include <vector>

namespace maha::commands::game_tools {
void invoke(const std::filesystem::path& executable, const std::vector<std::wstring>& arguments,
            const std::filesystem::path& directory, const std::filesystem::path& log,
            std::uint32_t timeout_ms, const StudioRun* studio = nullptr);
void stage_assets(const std::filesystem::path& root, const std::filesystem::path& package,
                  const std::set<std::string>& ids);
}
