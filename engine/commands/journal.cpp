#include "engine/commands/journal.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include "engine/modules/resolver.hpp"
#include "engine/modules/player_profile.hpp"

namespace maha::commands {
namespace {

namespace fs = std::filesystem;
using modules::DocumentKind;
using modules::ValidationError;
using modules::sha256;

std::string path_text(const fs::path& path)
{
    const auto bytes = path.generic_u8string();
    return {bytes.begin(), bytes.end()};
}

struct Workspace {
    fs::path project;
    fs::path lock;
    fs::path state;
    fs::path pending;
    fs::path metadata;
    fs::path build;

    explicit Workspace(const fs::path& root)
        : project(root / "project.maha.json"), lock(root / "modules.lock.json"),
          state(root / ".maha" / "revision.json"), pending(root / ".maha" / "pending.json"), metadata(root / ".maha"),
          build(metadata / "build.json") {}
};

void check_file(const fs::path& path, bool required = false)
{
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (!required && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)) return;
        throw ValidationError("E_PROJECT", path_text(path), "Cannot access project file");
    }
    if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
        throw ValidationError("E_PROJECT", path_text(path), "Expected a regular file inside the project");
    }
}

class ProjectLease {
public:
    explicit ProjectLease(const Workspace& workspace)
    {
        if (!fs::is_directory(workspace.project.parent_path())) {
            throw ValidationError("E_PROJECT", path_text(workspace.project), "Project directory does not exist");
        }
        check_file(workspace.project, true);
        check_file(workspace.lock);
        check_file(workspace.project.parent_path() / "primitive.scene.json");
        fs::create_directory(workspace.metadata);
        const DWORD attributes = GetFileAttributesW(workspace.metadata.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            throw ValidationError("E_JOURNAL", path_text(workspace.metadata), "Transaction metadata is not a local directory");
        }
        const auto path = workspace.metadata / "lease";
        check_file(path);
        check_file(workspace.state);
        check_file(workspace.pending);
        check_file(workspace.build);
        handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            throw ValidationError(error == ERROR_SHARING_VIOLATION ? "E_BUSY" : "E_JOURNAL", path_text(path),
                "Cannot acquire the project transaction lease, Windows error " + std::to_string(error));
        }
    }

    ~ProjectLease() { CloseHandle(handle_); }
    ProjectLease(const ProjectLease&) = delete;
    ProjectLease& operator=(const ProjectLease&) = delete;

private:
    HANDLE handle_;
};

std::string serialized(const Json& value)
{
    return value.dump(2) + '\n';
}

std::string read_bytes(const fs::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        throw ValidationError("E_FILE_READ", path_text(path), "Cannot open file");
    }
    std::string contents{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    if (stream.bad()) {
        throw ValidationError("E_FILE_READ", path_text(path), "Cannot read file");
    }
    return contents;
}

Json parse_metadata(std::string_view contents, const fs::path& path)
{
    Json value = Json::parse(contents, nullptr, false);
    if (!value.is_object()) {
        throw ValidationError("E_JOURNAL", path_text(path), "Invalid transaction metadata");
    }
    return value;
}

std::uint64_t revision_of(const Json& state)
{
    return state.at("revision").get<std::uint64_t>();
}

Json read_state(const Workspace& workspace)
{
    if (!fs::exists(workspace.state)) {
        return {{"schema_version", 1}, {"revision", std::uint64_t{0}}, {"requests", Json::object()}};
    }
    const auto state = parse_metadata(read_bytes(workspace.state), workspace.state);
    if (!state.contains("schema_version") || !state["schema_version"].is_number_unsigned() || state["schema_version"] != 1 ||
        !state.contains("requests") || !state["requests"].is_object() ||
        !state.contains("revision") || !state["revision"].is_number_unsigned()) {
        throw ValidationError("E_JOURNAL", path_text(workspace.state), "Invalid revision state");
    }
    return state;
}

void restore(const fs::path& path, const Json& image)
{
    if (image.is_null()) {
        if (!DeleteFileW(path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
            throw ValidationError("E_JOURNAL", path_text(path), "Cannot remove file left by interrupted transaction");
        }
        return;
    }
    const auto& expected = image.get_ref<const std::string&>();
    if (!fs::exists(path) || read_bytes(path) != expected) {
        modules::replace_file_atomically(path, expected);
    }
}

void remove_pending(const Workspace& workspace)
{
    if (!DeleteFileW(workspace.pending.c_str())) {
        throw ValidationError("E_JOURNAL", path_text(workspace.pending), "Cannot remove recovered transaction marker");
    }
}

void verify_recovery_file(const fs::path& path, const Json& before, const Json& after)
{
    const Json current = fs::exists(path) ? Json(read_bytes(path)) : Json(nullptr);
    if ((!before.is_null() && !before.is_string()) || !after.is_string() || (current != before && current != after)) {
        throw ValidationError("E_JOURNAL", path_text(path), "File conflicts with pending transaction. Preserve both copies for manual recovery");
    }
}

Json recover(const Workspace& workspace)
{
    const auto state = read_state(workspace);
    if (!fs::exists(workspace.pending)) {
        return state;
    }

    try {
        auto pending = parse_metadata(read_bytes(workspace.pending), workspace.pending);
        const auto& version = pending.at("schema_version");
        if (!version.is_number_unsigned() || (version != 1 && version != 2) || (version == 1 && pending.contains("sha256")) ||
            !pending.at("base_revision").is_number_unsigned()) {
            throw ValidationError("E_JOURNAL", path_text(workspace.pending), "Invalid transaction version or revision");
        }
        if (version == 2) {
            const auto digest = pending.at("sha256");
            pending.erase("sha256");
            if (digest != sha256(pending.dump())) {
                throw ValidationError("E_JOURNAL", path_text(workspace.pending), "Damaged pending transaction");
            }
        }
        const auto request_id = pending.at("request_id").get<std::string>();
        const auto& requests = state.at("requests");
        const auto& receipt = pending.at("receipt");
        const auto base = pending.at("base_revision").get<std::uint64_t>();
        const auto revision = revision_of(state);
        // The atomic revision write decides which image to restore after a crash.
        const bool committed = revision == base + 1 && requests.contains(request_id) && requests.at(request_id) == receipt;
        const bool incomplete = revision == base && !requests.contains(request_id);
        if (base == std::numeric_limits<std::uint64_t>::max() || (!committed && !incomplete)) {
            throw ValidationError("E_JOURNAL", path_text(workspace.pending), "Pending transaction disagrees with the recorded revision");
        }

        // Check every destination before changing the first file. A user may have edited files after the crash.
        const auto& before = pending.at("before");
        const auto& after = pending.at("after");
        const auto& reply = receipt.at("reply");
        verify_recovery_file(workspace.project, before.at("project"), after.at("project"));
        verify_recovery_file(workspace.lock, before.at("lock"), after.at("lock"));
        if (reply.at("request_id") != request_id || reply.at("revision") != base + 1 ||
            reply.at("project_sha256") != sha256(after.at("project").get_ref<const std::string&>()) ||
            reply.at("lock_sha256") != sha256(after.at("lock").get_ref<const std::string&>()) ||
            before.contains("build") != after.contains("build") || after.contains("build") != reply.contains("build")) {
            throw ValidationError("E_JOURNAL", path_text(workspace.pending), "Recovery images disagree with the transaction receipt");
        }
        if (after.contains("build")) {
            verify_recovery_file(workspace.build, before.at("build"), after.at("build"));
            if (after.at("build") != serialized(reply.at("build"))) {
                throw ValidationError("E_JOURNAL", path_text(workspace.pending), "Invalid pending build receipt");
            }
        }
        const auto& image = committed ? after : before;
        const auto& project_image = image.at("project");
        const auto& lock_image = image.at("lock");
        const auto project_id = [&](const Json& snapshot) {
            return modules::parse_document(snapshot.at("project").get_ref<const std::string&>(),
                DocumentKind::project, path_text(workspace.pending)).at("project_id").get<std::string>();
        };
        if (project_id(before) != project_id(after)) {
            throw ValidationError("E_JOURNAL", path_text(workspace.pending), "Pending transaction changes project identity");
        }
        if (!lock_image.is_null()) {
            modules::parse_document(lock_image.get_ref<const std::string&>(), DocumentKind::lock, path_text(workspace.pending));
        }
        restore(workspace.project, project_image);
        restore(workspace.lock, lock_image);
        if (image.contains("build")) {
            restore(workspace.build, image.at("build"));
        }
        remove_pending(workspace);
    } catch (const Json::exception& error) {
        throw ValidationError("E_JOURNAL", path_text(workspace.pending), error.what());
    }
    return state;
}

struct ActiveProject {
    Json value;
    std::string bytes;
};

ActiveProject read_project(const Workspace& workspace)
{
    auto bytes = read_bytes(workspace.project);
    auto value = modules::parse_document(bytes, DocumentKind::project, path_text(workspace.project));
    return {std::move(value), std::move(bytes)};
}

std::optional<std::string> read_existing_lock(const Workspace& workspace)
{
    if (!fs::exists(workspace.lock)) {
        return std::nullopt;
    }
    auto bytes = read_bytes(workspace.lock);
    modules::parse_document(bytes, DocumentKind::lock, path_text(workspace.lock));
    return bytes;
}

Json scene_digest(const Workspace& workspace)
{
    const auto scene = workspace.project.parent_path() / "primitive.scene.json";
    return fs::exists(scene) ? Json(sha256(read_bytes(scene))) : Json(nullptr);
}

Json history_entry(const Json& project, const Json& scene, std::uint64_t revision,
    std::string_view action, const Json& request_id)
{
    return {{"revision", revision}, {"action", action}, {"request_id", request_id},
        {"profile", project.at("preset").at("id")}, {"project_sha256", sha256(serialized(project))},
        {"scene_sha256", scene}};
}

struct History {
    Json entries;
    std::vector<std::size_t> path;
    std::size_t cursor = 0;

    bool can_undo() const { return cursor > 0; }
    bool can_redo() const { return cursor + 1 < path.size(); }

    const Json& target(std::string_view action) const
    {
        if (action == "undo" && can_undo()) return entries.at(path[cursor - 1]);
        if (action == "redo" && can_redo()) return entries.at(path[cursor + 1]);
        if (action != "undo" && action != "redo") {
            throw ValidationError("E_ARGUMENT", "/history_action", "Expected undo or redo");
        }
        throw ValidationError("E_HISTORY_EMPTY", "/history_action", "No matching project revision to restore");
    }
};

[[noreturn]] void invalid_history()
{
    throw ValidationError("E_JOURNAL", "/history", "Revision history or its project snapshot does not match the journal");
}

// Rebuild the edit path from committed events. A preview never consumes an undo or redo.
History history_for(const Json& state, const ActiveProject& active, const Json& scene)
{
    History history;
    auto& entries = history.entries;
    entries = state.value("history", Json::array());
    if (!entries.is_array() || (state.contains("profiles") && !state.at("profiles").is_object())) invalid_history();
    const auto revision = revision_of(state);
    const auto initial = history_entry(active.value, scene, revision, "initial", nullptr);
    if (!entries.empty() && (!entries.back().is_object() || entries.back().value("revision", Json(nullptr)) != revision)) {
        invalid_history();
    }
    // An old journal or a manual edit is a new baseline. Never overwrite work outside the recorded path.
    if (entries.empty() || entries.back().value("project_sha256", Json(nullptr)) != initial.at("project_sha256") ||
        entries.back().value("scene_sha256", Json(nullptr)) != scene) {
        entries.push_back(initial);
    }
    auto& path = history.path;
    auto& cursor = history.cursor;
    try {
        for (std::size_t index = 0; index < entries.size(); ++index) {
            const auto& entry = entries.at(index);
            const auto& action = entry.at("action");
            if (!entry.at("revision").is_number_unsigned() || !entry.at("project_sha256").is_string() ||
                !entry.at("profile").is_string()) invalid_history();
            if (action == "initial") {
                if (!entry.at("request_id").is_null() ||
                    (index != 0 && revision_of(entry) != revision_of(entries.at(index - 1)))) invalid_history();
                path.assign(1, index);
                cursor = 0;
                continue;
            }
            if (path.empty() || revision_of(entry) != revision_of(entries.at(index - 1)) + 1 ||
                entry.at("scene_sha256") != entries.at(index - 1).at("scene_sha256")) invalid_history();
            const auto& request = entry.at("request_id").get_ref<const std::string&>();
            const auto& reply = state.at("requests").at(request).at("reply");
            if (reply.at("revision") != entry.at("revision") || reply.at("project_sha256") != entry.at("project_sha256") ||
                reply.value("history_action", Json("edit")) != action) invalid_history();
            if (action == "edit") {
                if (entry.at("project_sha256") != entries.at(path[cursor]).at("project_sha256")) {
                    path.resize(cursor + 1);
                    path.push_back(index);
                    ++cursor;
                }
            } else if (action == "undo" && history.can_undo()) {
                --cursor;
            } else if (action == "redo" && history.can_redo()) {
                ++cursor;
            } else {
                invalid_history();
            }
            const auto& reached = entries.at(path[cursor]);
            if (reached.at("project_sha256") != entry.at("project_sha256") ||
                (action != "edit" && reply.at("history_revision") != reached.at("revision"))) invalid_history();
        }
    } catch (const Json::exception&) {
        invalid_history();
    }
    return history;
}

const Json& history_snapshot(const Json& state, const Json& target)
{
    const auto& digest = target.at("project_sha256").get_ref<const std::string&>();
    if (!state.contains("profiles") || !state.at("profiles").contains(digest)) invalid_history();
    const auto& snapshot = state.at("profiles").at(digest);
    if (sha256(serialized(snapshot)) != digest) invalid_history();
    modules::validate_document(snapshot, DocumentKind::project);
    if (snapshot.at("preset").at("id") != target.at("profile")) invalid_history();
    return snapshot;
}

Json binding_changes(const Json& before, const Json& after)
{
    std::set<std::string> slots;
    for (const auto& [slot, provider] : before.items()) {
        slots.insert(slot);
    }
    for (const auto& [slot, provider] : after.items()) {
        slots.insert(slot);
    }
    Json changes = Json::array();
    for (const auto& slot : slots) {
        const auto from = before.contains(slot) ? before.at(slot) : Json(nullptr);
        const auto to = after.contains(slot) ? after.at(slot) : Json(nullptr);
        if (from != to) {
            changes.push_back({{"slot", slot}, {"from", from}, {"to", to}});
        }
    }
    return changes;
}

std::set<std::string> module_ids(const Json& lock)
{
    return lock.at("activation_order").get<std::set<std::string>>();
}

std::map<std::string, std::pair<std::string, std::string>> native_packages(const Json& lock)
{
    std::map<std::string, std::pair<std::string, std::string>> packages;
    for (const auto& module : lock.at("modules")) {
        if (module.at("kind") == "native") {
            packages.emplace(module.at("id").get<std::string>(),
                std::pair{module.at("version").get<std::string>(), module.at("content_sha256").get<std::string>()});
        }
    }
    return packages;
}

std::set<std::string> difference(const std::set<std::string>& lhs, const std::set<std::string>& rhs)
{
    std::set<std::string> values;
    std::ranges::set_difference(lhs, rhs, std::inserter(values, values.end()));
    return values;
}

void check_authored_settings(const Json& value, const std::set<std::string>& removed, const std::string& location)
{
    if (value.is_string() && removed.contains(value.get_ref<const std::string&>())) {
        throw ValidationError("E_MODULE_REFERENCED", location, "Project settings still reference a removed module");
    }
    if (value.is_structured()) {
        for (const auto& [key, child] : value.items()) {
            const auto child_location = location + '/' + key;
            if (value.is_object() && removed.contains(key)) {
                throw ValidationError("E_MODULE_REFERENCED", child_location, "Project settings still reference a removed module");
            }
            check_authored_settings(child, removed, child_location);
        }
    }
}

std::string plan_hash(Json plan)
{
    plan.erase("plan_sha256");
    return sha256(plan.dump());
}

Json make_plan(const ActiveProject& active, const Json& candidate, std::uint64_t revision,
    const Json& old_lock, const Json& new_lock, const std::optional<std::string>& lock_bytes,
    const Json& scene, std::string_view history_action = {}, std::uint64_t history_revision = 0)
{
    const auto& current = active.value;
    if (current.at("project_id") != candidate.at("project_id")) {
        throw ValidationError("E_PLAN_PROJECT", "/project_id", "Change cannot alter the project identity");
    }
    const auto old_ids = module_ids(old_lock);
    const auto new_ids = module_ids(new_lock);
    const auto added = difference(new_ids, old_ids);
    const auto removed = difference(old_ids, new_ids);
    if (!removed.empty()) {
        check_authored_settings(current.at("settings"), removed, "/settings");
        check_authored_settings(candidate.at("settings"), removed, "/candidate/settings");
    }

    const auto old_project = sha256(active.bytes);
    const auto new_project = sha256(serialized(candidate));
    const auto candidate_lock = sha256(serialized(new_lock));
    const bool rebuild = native_packages(old_lock) != native_packages(new_lock);
    Json required_actions = {"resolve exact module graph", "validate project references"};
    if (rebuild) {
        required_actions.push_back("build the selected native closure");
    }
    if (modules::is_action_profile(candidate.at("preset").at("id").get_ref<const std::string&>())) {
        required_actions.push_back("validate the arena assets and required material variants");
        required_actions.push_back("verify a fresh Win32 Player before publication");
    }
    required_actions.push_back("apply and restart session");
    Json plan{{"schema_version", 1}, {"status", "ready"}, {"base_revision", revision},
        {"base_lock_sha256", lock_bytes ? Json(sha256(*lock_bytes)) : Json(nullptr)}, {"base_scene_sha256", scene},
        {"base_profile", current.at("preset").at("id")}, {"target_profile", candidate.at("preset").at("id")},
        {"base_profile_sha256", old_project}, {"candidate_profile_sha256", new_project}, {"candidate_lock_sha256", candidate_lock},
        {"candidate", candidate}, {"binding_changes", binding_changes(current.at("bindings"), candidate.at("bindings"))},
        {"added_modules", added}, {"removed_modules", removed}, {"minimum_reload_class_at_phase2", rebuild ? "rebuild" : "session"},
        {"required_actions", required_actions}};
    if (!history_action.empty()) {
        plan["history_action"] = history_action;
        plan["history_revision"] = history_revision;
    }
    plan["plan_id"] = sha256(plan.dump());
    plan["plan_sha256"] = plan_hash(plan);
    return plan;
}

Json base_lock(const std::optional<std::string>& old_lock, const ActiveProject& active,
    const modules::Catalog& catalog, const Workspace& workspace)
{
    return old_lock ? parse_metadata(*old_lock, workspace.lock) : modules::resolve(catalog, active.value);
}

bool matches_build_input(const Json& receipt, std::string_view digest, std::uint64_t revision)
{
    const auto receipt_revision = receipt.find("revision");
    const auto receipt_digest = receipt.find("lock_sha256");
    return receipt_revision != receipt.end() && receipt_revision->is_number_integer() &&
        (receipt_revision->is_number_unsigned() || receipt_revision->get<std::int64_t>() >= 0) &&
        receipt_revision->get<std::uint64_t>() == revision &&
        receipt_digest != receipt.end() && receipt_digest->is_string() &&
        receipt_digest->get_ref<const std::string&>() == digest;
}

ProjectSnapshot read_snapshot(const Workspace& workspace)
{
    const auto revision = revision_of(recover(workspace));
    return {modules::read_document(workspace.project, DocumentKind::project), revision};
}

} // namespace

ProjectSnapshot snapshot_project(const fs::path& project_dir)
{
    const Workspace workspace(project_dir);
    const ProjectLease lease(workspace);
    return read_snapshot(workspace);
}

Json with_project_snapshot(const fs::path& project_dir, const std::function<Json(const ProjectSnapshot&)>& visit)
{
    const Workspace workspace(project_dir);
    const ProjectLease lease(workspace);
    return visit(read_snapshot(workspace));
}

Json read_active_project(const fs::path& project_dir)
{
    return snapshot_project(project_dir).document;
}

std::uint64_t project_revision(const fs::path& project_dir)
{
    const Workspace workspace(project_dir);
    const ProjectLease lease(workspace);
    return revision_of(recover(workspace));
}

Json project_history(const fs::path& project_dir)
{
    const Workspace workspace(project_dir);
    const ProjectLease lease(workspace);
    const auto state = recover(workspace);
    auto history = history_for(state, read_project(workspace), scene_digest(workspace));
    return {{"revision", revision_of(state)}, {"can_undo", history.can_undo()}, {"can_redo", history.can_redo()},
        {"entries", std::move(history.entries)}};
}

Json plan_history(const fs::path& project_dir, std::string_view action, const modules::Catalog& catalog)
{
    const Workspace workspace(project_dir);
    const ProjectLease lease(workspace);
    const auto state = recover(workspace);
    const auto active = read_project(workspace);
    const auto scene = scene_digest(workspace);
    const auto history = history_for(state, active, scene);
    const auto& target = history.target(action);
    const auto& candidate = history_snapshot(state, target);
    const auto old_lock = read_existing_lock(workspace);
    return make_plan(active, candidate, revision_of(state), base_lock(old_lock, active, catalog, workspace),
        modules::resolve(catalog, candidate), old_lock, scene, action, revision_of(target));
}

Json resolve_active_project(const fs::path& project_dir, const modules::Catalog& catalog, bool publish_lock,
    std::uint64_t* revision)
{
    const Workspace workspace(project_dir);
    const ProjectLease lease(workspace);
    const auto active_revision = revision_of(recover(workspace));
    const auto active = modules::read_document(workspace.project, DocumentKind::project);
    const auto lock = modules::resolve(catalog, active);
    if (publish_lock) {
        modules::write_lock(workspace.lock, lock);
    }
    if (revision) {
        *revision = active_revision;
    }
    return lock;
}

void publish_build_receipt(const fs::path& project_dir, const modules::Catalog& catalog,
    std::string_view expected_lock_sha256, const Json& receipt)
{
    const Workspace workspace(project_dir);
    const ProjectLease lease(workspace);
    const auto active_revision = revision_of(recover(workspace));
    if (!matches_build_input(receipt, expected_lock_sha256, active_revision)) {
        throw ValidationError("E_BUILD_STALE", path_text(workspace.build), "Build receipt does not match the current project revision and build input");
    }

    Json current_lock;
    try {
        const auto active = modules::read_document(workspace.project, DocumentKind::project);
        current_lock = modules::resolve(catalog, active);
    } catch (const ValidationError& error) {
        throw ValidationError("E_BUILD_STALE", path_text(workspace.build), "Current project no longer resolves: " + std::string(error.what()));
    }
    if (sha256(current_lock.dump()) != expected_lock_sha256) {
        throw ValidationError("E_BUILD_STALE", path_text(workspace.build), "Project or selected package content changed while building");
    }
    modules::replace_file_atomically(workspace.build, serialized(receipt));
}

Json plan_change(const fs::path& project_dir, const Json& candidate, const modules::Catalog& catalog,
    const ProjectSnapshot* baseline)
{
    const Workspace workspace(project_dir);
    const ProjectLease lease(workspace);
    const auto revision = revision_of(recover(workspace));
    const auto active = read_project(workspace);
    if (baseline && (baseline->revision != revision || baseline->document != active.value)) {
        throw ValidationError("E_STALE_REVISION", "/base_revision", "Project changed while preparing the profile selection");
    }
    const auto old_lock = read_existing_lock(workspace);
    return make_plan(active, candidate, revision, base_lock(old_lock, active, catalog, workspace),
        modules::resolve(catalog, candidate), old_lock, scene_digest(workspace));
}

Json apply_change(const fs::path& project_dir, const Json& plan, std::string_view request_id,
    const modules::Catalog& catalog, CheckpointHook checkpoint, const PrepareChange& prepare)
{
    if (request_id.empty()) {
        throw ValidationError("E_REQUEST_ID", "/request_id", "Request ID is required");
    }
    modules::validate_document(plan, DocumentKind::plan, "change.plan.json");
    const auto payload_hash = plan_hash(plan);
    if (plan.at("plan_sha256") != payload_hash) {
        throw ValidationError("E_PLAN_HASH", "/plan_sha256", "Plan hash does not match its payload");
    }

    const Workspace workspace(project_dir);
    const ProjectLease lease(workspace);
    auto state = recover(workspace);
    auto& requests = state.at("requests");
    const std::string id(request_id);
    if (const auto previous = requests.find(id); previous != requests.end()) {
        if (previous->value("payload_sha256", "") != payload_hash) {
            throw ValidationError("E_REQUEST_REUSED", "/request_id", "Request ID already recorded for a different plan");
        }
        return previous->at("reply");
    }

    const auto base_revision = revision_of(state);
    const auto active = read_project(workspace);
    if (plan.at("base_revision") != base_revision || plan.at("base_profile_sha256") != sha256(active.bytes)) {
        throw ValidationError("E_STALE_REVISION", "/base_revision", "Project revision or original content changed after planning");
    }
    if (base_revision == std::numeric_limits<std::uint64_t>::max()) {
        throw ValidationError("E_JOURNAL", path_text(workspace.state), "Project revision limit reached");
    }
    const auto& candidate = plan.at("candidate");
    const auto new_lock = modules::resolve(catalog, candidate);
    modules::validate_document(new_lock, DocumentKind::lock);
    const auto old_lock = read_existing_lock(workspace);
    const auto scene = scene_digest(workspace);
    if (plan.value("base_scene_sha256", Json(nullptr)) != scene) {
        throw ValidationError("E_PLAN_CHANGED", "/base_scene_sha256", "Scene changed after planning");
    }
    auto history = history_for(state, active, scene);
    const auto action = plan.value("history_action", "");
    std::uint64_t target_revision = 0;
    if (!action.empty()) {
        const auto& target = history.target(action);
        target_revision = revision_of(target);
        if (history_snapshot(state, target).dump() != candidate.dump()) {
            throw ValidationError("E_PLAN_CHANGED", "/candidate", "Candidate does not match the selected history entry");
        }
    }
    if (plan != make_plan(active, candidate, base_revision, base_lock(old_lock, active, catalog, workspace),
        new_lock, old_lock, scene, action, target_revision)) {
        throw ValidationError("E_PLAN_CHANGED", "/plan_sha256", "Candidate validation or the selected package graph changed");
    }

    const auto project_bytes = serialized(candidate);
    const auto lock_bytes = serialized(new_lock);
    const auto committed_revision = base_revision + 1;
    Json reply{{"request_id", id}, {"status", "committed"}, {"revision", committed_revision}, {"plan_sha256", payload_hash},
        {"project_sha256", sha256(project_bytes)}, {"lock_sha256", sha256(lock_bytes)}};
    if (!action.empty()) {
        reply["history_action"] = action;
        reply["history_revision"] = target_revision;
    }
    Json before{{"project", active.bytes}, {"lock", old_lock ? Json(*old_lock) : Json(nullptr)}};
    Json after{{"project", project_bytes}, {"lock", lock_bytes}};
    if (modules::is_action_profile(candidate.at("preset").at("id").get_ref<const std::string&>())) {
        if (!prepare) {
            throw ValidationError("E_PROFILE_BUILD", "/candidate/preset", "Action changes require a verified candidate Player");
        }
        const auto build_image = [&] { return fs::exists(workspace.build) ? Json(read_bytes(workspace.build)) : Json(nullptr); };
        before["build"] = build_image();
        const auto prepared = prepare(candidate, new_lock, committed_revision);
        if (!matches_build_input(prepared.build, sha256(new_lock.dump()), committed_revision) ||
            !prepared.player.is_object()) {
            throw ValidationError("E_BUILD_STALE", path_text(workspace.build), "Prepared Player does not match the candidate");
        }
        if (read_state(workspace) != state || fs::exists(workspace.pending) || before.at("build") != build_image() ||
            read_bytes(workspace.project) != active.bytes || read_existing_lock(workspace) != old_lock ||
            scene_digest(workspace) != scene ||
            modules::resolve(catalog, candidate) != new_lock) {
            throw ValidationError("E_PLAN_CHANGED", "/plan_sha256", "Project files or selected modules changed during candidate verification");
        }
        after["build"] = serialized(prepared.build);
        reply["build"] = prepared.build;
        reply["player"] = prepared.player;
    }
    // The same atomic revision write commits the receipts, snapshot table and edit path.
    auto& profiles = state["profiles"];
    profiles[history.entries.back().at("project_sha256").get<std::string>()] = active.value;
    profiles[reply.at("project_sha256").get<std::string>()] = candidate;
    history.entries.push_back(history_entry(candidate, scene, committed_revision, action.empty() ? "edit" : action, id));
    state["history"] = std::move(history.entries);
    const Json receipt{{"payload_sha256", payload_hash}, {"reply", reply}};
    Json pending{{"schema_version", 2}, {"request_id", id}, {"base_revision", base_revision}, {"receipt", receipt},
        {"before", std::move(before)}, {"after", std::move(after)}};
    pending["sha256"] = sha256(pending.dump());

    modules::replace_file_atomically(workspace.pending, serialized(pending));
    try {
        modules::replace_file_atomically(workspace.project, project_bytes);
        if (checkpoint) {
            checkpoint(ApplyCheckpoint::project_replaced);
        }
        modules::replace_file_atomically(workspace.lock, lock_bytes);
        if (const auto build = pending.at("after").find("build"); build != pending.at("after").end()) {
            restore(workspace.build, *build);
            if (checkpoint) {
                checkpoint(ApplyCheckpoint::build_replaced);
            }
        }
        state["revision"] = committed_revision;
        requests[id] = receipt;
        modules::replace_file_atomically(workspace.state, serialized(state));
        if (checkpoint) {
            checkpoint(ApplyCheckpoint::revision_committed);
        }
        remove_pending(workspace);
    } catch (...) {
        recover(workspace);
        throw;
    }
    return reply;
}

} // namespace maha::commands
