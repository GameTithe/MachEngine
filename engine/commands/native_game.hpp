#pragma once

#include "engine/commands/launch.hpp"

namespace maha::commands {

// A project can describe controls and roles in data. Only the local Studio operator
// can authorize the CMake build and execution for the currently open project.
struct NativeAccess {
    bool trusted{};
    bool hidden{};
    bool software_dx12{};
    bool gpu_debug{};
};

const Json* native_game(const Json& project);
void validate_game_data(const Json& data);
void validate_game_roles(const Json& data, const Json& scene);
void edit_game_value(Json& project, const std::string& key, const Json& value);
PreparedChange prepare_game(const std::filesystem::path& root, const Json& candidate,
                            const Json& lock, std::uint64_t revision, NativeAccess access,
                            const BuildProgress& progress = {});
BuildInspection inspect_game(const std::filesystem::path& root, const ProjectSnapshot& active,
                             const Json& lock);
Json play_game(const std::filesystem::path& root, const ProjectSnapshot& active,
               const Json& lock, const Json& receipt, const StudioRun& studio, NativeAccess access);
Json export_game(const std::filesystem::path& root, const modules::Catalog& catalog,
                 const ProjectSnapshot& active, NativeAccess access, const BuildProgress& progress = {});

} // namespace maha::commands
