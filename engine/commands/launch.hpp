#pragma once

#include "engine/commands/journal.hpp"

#include <cstdint>

namespace maha::commands {

struct RunOptions {
    bool headless{};
    bool gpu_debug{};
    bool reuse_native{};
    std::uint64_t ticks{};
    std::filesystem::path capture;
    std::filesystem::path candidate;
};

modules::Json build_player(const std::filesystem::path& project, const modules::Catalog& catalog,
                           std::string_view configuration);
modules::Json run_player(const std::filesystem::path& project, const modules::Catalog& catalog,
                         const RunOptions& options = {});
void validate_action_candidate(const std::filesystem::path& project, const modules::Json& candidate);
PreparedChange prepare_action_change(const std::filesystem::path& project, const modules::Catalog& catalog,
    const modules::Json& candidate, const modules::Json& lock, std::uint64_t next_revision);
modules::Json package_player(const std::filesystem::path& project, const modules::Catalog& catalog,
                             const std::filesystem::path& output);
modules::Json ask_player(const std::filesystem::path& project, std::wstring_view prompt,
                         std::string_view request_id);

}
