#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string_view>

#include "engine/modules/catalog.hpp"

namespace maha::commands {

using modules::Json;

enum class ApplyCheckpoint { project_replaced, build_replaced, revision_committed };
using CheckpointHook = void (*)(ApplyCheckpoint);

struct ProjectSnapshot {
    Json document;
    std::uint64_t revision;
};

struct PreparedChange {
    Json build;
    Json player;
};

using PrepareChange = std::function<PreparedChange(const Json& candidate, const Json& lock, std::uint64_t revision)>;

ProjectSnapshot snapshot_project(const std::filesystem::path& project_dir);
// The callback runs under the project writer lease and must not enter another journal operation.
Json with_project_snapshot(const std::filesystem::path& project_dir, const std::function<Json(const ProjectSnapshot&)>& visit);
Json read_active_project(const std::filesystem::path& project_dir);
std::uint64_t project_revision(const std::filesystem::path& project_dir);
Json project_history(const std::filesystem::path& project_dir);
Json plan_history(const std::filesystem::path& project_dir, std::string_view action, const modules::Catalog& catalog);
Json resolve_active_project(const std::filesystem::path& project_dir, const modules::Catalog& catalog, bool publish_lock,
    std::uint64_t* revision = nullptr);
void publish_build_receipt(const std::filesystem::path& project_dir, const modules::Catalog& catalog,
    std::string_view expected_lock_sha256, const Json& receipt);
Json plan_change(const std::filesystem::path& project_dir, const Json& candidate, const modules::Catalog& catalog,
    const ProjectSnapshot* baseline = nullptr);
Json apply_change(const std::filesystem::path& project_dir, const Json& plan, std::string_view request_id,
    const modules::Catalog& catalog, CheckpointHook checkpoint = nullptr, const PrepareChange& prepare = {});

} // namespace maha::commands
