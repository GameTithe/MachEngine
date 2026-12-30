#pragma once

#include "engine/commands/journal.hpp"

#include <cstdint>
#include <functional>
#include <stop_token>

namespace maha::commands {

struct StudioRun {
    void* channel;
    std::uint64_t revision;
    std::stop_token stop;
};

struct RunOptions {
    bool headless{};
    bool gpu_debug{};
    bool reuse_native{};
    bool debug_overlay{};
    bool software_dx12{};
    std::uint64_t ticks{};
    std::uint64_t benchmark_seconds{};
    std::uint64_t warmup_seconds{};
    std::filesystem::path capture;
    std::filesystem::path candidate;
    const StudioRun* studio{};
};

enum class PlayerTarget { standard, studio };
enum class BuildStep { configure, compile, verify, publish };
using BuildProgress = std::function<void(BuildStep)>;

struct BuildInspection {
    Json build = nullptr;
    Json verification = {{"verified", false}};
};

modules::Json build_player(const std::filesystem::path& project, const modules::Catalog& catalog,
                           std::string_view configuration, PlayerTarget target = PlayerTarget::standard,
                           const BuildProgress& progress = {});
BuildInspection inspect_build(const std::filesystem::path& project, const ProjectSnapshot& active,
                              const Json& lock, std::string_view verification_inputs);
modules::Json run_player(const std::filesystem::path& project, const modules::Catalog& catalog,
                         const RunOptions& options = {});
Json run_prepared(const std::filesystem::path& root, const modules::Catalog& catalog, const Json& candidate, const Json& lock,
                  const Json& receipt, const StudioRun& studio);
void validate_action_candidate(const std::filesystem::path& project, const modules::Json& candidate,
                               std::string* verification_inputs = nullptr);
PreparedChange prepare_action_change(const std::filesystem::path& project, const modules::Catalog& catalog,
    const modules::Json& candidate, const modules::Json& lock, std::uint64_t next_revision,
    bool software_dx12 = false, PlayerTarget target = PlayerTarget::standard, const BuildProgress& progress = {});
modules::Json package_player(const std::filesystem::path& project, const modules::Catalog& catalog,
                             const std::filesystem::path& output, bool software_dx12 = false);
Json ask_studio(std::string_view pipe, std::string_view prompt, std::uint64_t revision,
                std::string_view context, std::stop_token stop, std::string_view model, std::string_view effort,
                const std::filesystem::path& image);
Json studio_wiki(Json request);
Json wiki_request(const std::filesystem::path& project, const Json& saved, Json action, std::string_view event);
Json project_wiki(const std::filesystem::path& project, const modules::Catalog& catalog, Json action,
                  std::string_view event, std::uint64_t& revision);
void record_game_change(const std::filesystem::path& project, const modules::Catalog& catalog, Json& committed,
                        std::string_view event = "cli");
Json produce_assets(const std::filesystem::path& python, const std::filesystem::path& cook, const Json& gameplay,
                   const std::filesystem::path& project, const std::filesystem::path& job, const Json& request,
                   std::stop_token stop, const std::function<void(std::string)>& status);
modules::Json ask_player(const std::filesystem::path& project, std::wstring_view prompt,
                         std::string_view request_id, bool software_dx12 = false,
                         std::wstring_view expected_revision = {});

}
