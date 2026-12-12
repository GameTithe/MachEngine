#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>

#include "engine/modules/catalog.hpp"

namespace maha::commands {

using modules::Json;

enum class ApplyCheckpoint { project_replaced, revision_committed };
using CheckpointHook = void (*)(ApplyCheckpoint);

struct ProjectSnapshot {
    Json document;
    std::uint64_t revision;
};

ProjectSnapshot snapshot_project(const std::filesystem::path& project_dir);
Json read_active_project(const std::filesystem::path& project_dir);
std::uint64_t project_revision(const std::filesystem::path& project_dir);
Json resolve_active_project(const std::filesystem::path& project_dir, const modules::Catalog& catalog, bool publish_lock,
    std::uint64_t* revision = nullptr);
void publish_build_receipt(const std::filesystem::path& project_dir, const modules::Catalog& catalog,
    std::string_view expected_lock_sha256, const Json& receipt);
Json plan_change(const std::filesystem::path& project_dir, const Json& candidate, const modules::Catalog& catalog);
Json apply_change(const std::filesystem::path& project_dir, const Json& plan, std::string_view request_id,
    const modules::Catalog& catalog, CheckpointHook checkpoint = nullptr);

} // namespace maha::commands
