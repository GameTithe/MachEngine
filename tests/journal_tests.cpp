#include "engine/commands/journal.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include "engine/modules/resolver.hpp"

namespace {

using namespace maha::commands;
using maha::modules::Catalog;
using maha::modules::ValidationError;
namespace fs = std::filesystem;

constexpr DWORD interrupted_exit_code = 67;
constexpr std::string_view request_id = "apply-base-fixture";

void check(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::string snapshot(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    check(static_cast<bool>(input), "Cannot read test snapshot");
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

Json candidate_for(Json project, int speed)
{
    project["settings"]["speed"] = speed;
    return project;
}

class Fixture {
public:
    explicit Fixture(bool prepared = false)
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        root = fs::temp_directory_path() / ("maha-journal-tests-" + std::to_string(nonce));
        check(fs::create_directory(root), "Cannot create journal test directory");
        const auto package = root / "modules" / "maha.fixture";
        fs::create_directories(package);
        Json manifest{{"schema_version", 1}, {"id", "maha.fixture"}, {"version", "0.1.0"}, {"kind", "native"},
            {"scope", "runtime"}, {"engine_api", 1}, {"platforms", {"windows-x64"}},
            {"provides", Json::array()}, {"requires", Json::array()}, {"dependencies", Json::array()},
            {"conflicts", Json::array()}, {"schemas", Json::object()}, {"tests", Json::array()},
            {"implementation_status", "implemented"},
            {"reload", {{"configuration", "session"}, {"implementation", "rebuild"}, {"state", "session"}}}};
        project = {{"schema_version", 1}, {"project_id", "journal-fixture"}, {"name", "Journal fixture"},
            {"target", "windows-x64"}, {"preset", {{"id", "foundation.fixture"}, {"version", "0.1.0"}}},
            {"modules", {{{"id", "maha.fixture"}, {"version", "0.1.0"}}}},
            {"bindings", Json::object()}, {"settings", {{"speed", 1}}}};
        if (prepared) {
            project["preset"]["id"] = "action.first_person.pbr";
            const std::pair<const char*, const char*> contracts[]{{"camera.primary", "camera.strategy"},
                {"control.player", "control.intent"}, {"aim.player", "aim.query"}, {"movement.player", "movement.intent"},
                {"render.style", "render.style"}, {"rules.main", "rules.main"}};
            for (const auto& [slot, contract] : contracts) {
                project["bindings"][slot] = "maha.fixture";
                manifest["provides"].push_back({{"contract", contract}, {"version", 1}});
            }
        }
        maha::modules::replace_file_atomically(package / "module.json", manifest.dump());
        project_path = root / "project.maha.json";
        lock_path = root / "modules.lock.json";
        pending_path = root / ".maha" / "pending.json";
        build_path = root / ".maha" / "build.json";
        maha::modules::replace_file_atomically(project_path, project.dump());
        catalog = maha::modules::load_catalog(root / "modules");
        check(catalog.packages.size() == 1, "Fixture module did not load");
        resolve_active_project(root, catalog, true);
    }

    ~Fixture()
    {
        std::error_code error;
        fs::remove_all(root, error);
    }

    fs::path root;
    fs::path project_path;
    fs::path lock_path;
    fs::path pending_path;
    fs::path build_path;
    Json project;
    Catalog catalog;
};

template <class Run>
void expect_error(Run run, std::string_view code)
{
    try {
        run();
    } catch (const ValidationError& error) {
        if (error.code != code) {
            throw std::runtime_error("Expected " + std::string(code) + ", received " + error.code + ": " + error.what());
        }
        return;
    }
    throw std::runtime_error("Expected failure " + std::string(code));
}

void test_apply_guards()
{
    Fixture fixture;
    const auto slower = plan_change(fixture.root, candidate_for(fixture.project, 2), fixture.catalog);
    const auto faster = plan_change(fixture.root, candidate_for(fixture.project, 3), fixture.catalog);
    const auto initial_project = snapshot(fixture.project_path);
    const auto initial_lock = snapshot(fixture.lock_path);
    auto tampered = slower;
    tampered["candidate"]["settings"]["speed"] = 99;
    expect_error([&] { apply_change(fixture.root, tampered, "tampered", fixture.catalog); }, "E_PLAN_HASH");
    auto invalid = candidate_for(fixture.project, 4);
    invalid["modules"][0]["id"] = "maha.nonexistent";
    expect_error([&] { plan_change(fixture.root, invalid, fixture.catalog); }, "E_MISSING_MODULE");
    check(snapshot(fixture.project_path) == initial_project && snapshot(fixture.lock_path) == initial_lock,
        "Invalid candidate changed active files");
    check(!fs::exists(fixture.pending_path), "Invalid candidate wrote a journal marker");

    const auto receipt = apply_change(fixture.root, slower, request_id, fixture.catalog);
    check(receipt.at("revision") == 1 && receipt.at("status") == "committed", "Unexpected first transaction receipt");
    check(receipt.at("project_sha256") == maha::modules::sha256(snapshot(fixture.project_path)), "Project was not recorded accurately");
    check(receipt.at("lock_sha256") == maha::modules::sha256(snapshot(fixture.lock_path)), "Lock was not recorded accurately");
    check(apply_change(fixture.root, slower, request_id, fixture.catalog) == receipt, "Same request did not replay exactly");
    check(project_revision(fixture.root) == 1, "Retry incremented revision");
    expect_error([&] { apply_change(fixture.root, faster, request_id, fixture.catalog); }, "E_REQUEST_REUSED");
    expect_error([&] { apply_change(fixture.root, faster, "stale", fixture.catalog); }, "E_STALE_REVISION");
    check(read_active_project(fixture.root).at("settings").at("speed") == 2, "Stale plan changed active project");

    const auto against_current = plan_change(fixture.root, candidate_for(fixture.project, 6), fixture.catalog);
    const auto active_bytes = snapshot(fixture.project_path) + '\n';
    maha::modules::replace_file_atomically(fixture.project_path, active_bytes);
    expect_error([&] { apply_change(fixture.root, against_current, "external-edit", fixture.catalog); }, "E_STALE_REVISION");
    check(snapshot(fixture.project_path) == active_bytes, "Out-of-band change was overwritten");
}

void test_native_content_change()
{
    Fixture fixture;
    const auto candidate = candidate_for(fixture.project, 2);
    const auto original = plan_change(fixture.root, candidate, fixture.catalog);
    check(original.at("minimum_reload_class_at_phase2") == "session", "A settings-only change did not allow a session restart");
    maha::modules::replace_file_atomically(fixture.root / "modules" / "maha.fixture" / "native.txt", "changed package bytes");
    expect_error([&] { apply_change(fixture.root, original, "new-package", fixture.catalog); }, "E_PLAN_CHANGED");
    const auto revised = plan_change(fixture.root, candidate, fixture.catalog);
    check(revised.at("minimum_reload_class_at_phase2") == "rebuild", "A native package change did not request a rebuild");
    check(revised.at("added_modules").empty() && revised.at("removed_modules").empty(), "A content change was reported as a module swap");
}

void test_history()
{
    Fixture fixture;
    const auto history = [&] { return project_history(fixture.root); };
    const auto plan = [&](std::string_view action) { return plan_history(fixture.root, action, fixture.catalog); };
    const auto apply = [&](const Json& change, std::string_view id) {
        return apply_change(fixture.root, change, id, fixture.catalog);
    };
    const auto edit = [&](int speed, std::string_view id) {
        return apply(plan_change(fixture.root, candidate_for(fixture.project, speed), fixture.catalog), id);
    };
    const auto initial = history();
    check(initial.at("revision") == 0 && initial.at("entries").size() == 1 &&
        !initial.at("can_undo") && !initial.at("can_redo"), "Fresh project has phantom edits");
    expect_error([&] { plan("undo"); }, "E_HISTORY_EMPTY");
    expect_error([&] { plan("redo"); }, "E_HISTORY_EMPTY");
    expect_error([&] { plan("delete"); }, "E_ARGUMENT");

    edit(2, "history-first");
    edit(3, "history-second");
    const auto before = history();
    const auto undo = plan("undo");
    check(undo.at("history_revision") == 1 && undo.at("history_action") == "undo" &&
        undo.at("candidate") == candidate_for(fixture.project, 2), "Undo selected the wrong revision");
    check(plan("undo") == undo && history() == before, "Preview consumed history");
    const auto ordinary = plan_change(fixture.root, undo.at("candidate"), fixture.catalog);
    check(ordinary.at("plan_id") != undo.at("plan_id"), "An ordinary edit aliases undo");
    auto forged = undo;
    forged["candidate"]["settings"]["speed"] = 91;
    forged.erase("plan_sha256");
    forged["plan_sha256"] = maha::modules::sha256(forged.dump());
    expect_error([&] { apply(forged, "history-forged"); }, "E_PLAN_CHANGED");
    check(history() == before, "Rejected history request changed the undo path");
    const auto receipt = apply(undo, "history-undo");
    check(receipt.at("revision") == 3 && receipt.at("history_action") == "undo" &&
        read_active_project(fixture.root) == candidate_for(fixture.project, 2), "Undo did not commit a new revision");
    expect_error([&] { apply(ordinary, "history-undo"); }, "E_REQUEST_REUSED");
    expect_error([&] { apply(ordinary, "history-stale"); }, "E_STALE_REVISION");

    apply(plan("undo"), "history-undo-again");
    check(!history().at("can_undo") && history().at("can_redo") && read_active_project(fixture.root) == fixture.project,
        "Two undos did not return to the initial project");
    expect_error([&] { plan("undo"); }, "E_HISTORY_EMPTY");
    apply(plan("redo"), "history-redo");
    check(history().at("can_undo") && history().at("can_redo"), "Redo dropped the next edit");
    apply(plan("redo"), "history-redo-again");
    check(read_active_project(fixture.root) == candidate_for(fixture.project, 3), "Redo did not replay both edits");
    const auto replayed = history();
    check(replayed.at("revision") == 6 && replayed.at("entries").size() == 7 &&
        replayed.at("entries").back().at("request_id") == "history-redo-again", "History lost committed events");
    check(apply(undo, "history-undo") == receipt && history() == replayed, "Retry consumed another undo");
    expect_error([&] { plan("redo"); }, "E_HISTORY_EMPTY");

    apply(plan("undo"), "history-undo-branch");
    const auto discarded = plan("redo");
    edit(8, "history-branch");
    expect_error([&] { apply(discarded, "history-discarded"); }, "E_STALE_REVISION");
    expect_error([&] { plan("redo"); }, "E_HISTORY_EMPTY");
    apply(plan("undo"), "history-unbranch");
    check(plan("redo").at("candidate") == candidate_for(fixture.project, 8), "Redo followed a discarded branch");
    check(plan("undo").at("candidate") == fixture.project, "Undo traversed a discarded branch");
}

void test_history_integrity()
{
    Fixture fixture;
    const auto state_path = fixture.root / ".maha" / "revision.json";
    const auto edit = plan_change(fixture.root, candidate_for(fixture.project, 2), fixture.catalog);
    const auto first = apply_change(fixture.root, edit, "historical", fixture.catalog);
    const auto undo = plan_history(fixture.root, "undo", fixture.catalog);
    auto state = Json::parse(snapshot(state_path));
    const auto original_hash = state.at("history").front().at("project_sha256").get<std::string>();
    state["profiles"][original_hash]["settings"]["speed"] = 17;
    maha::modules::replace_file_atomically(state_path, state.dump());
    expect_error([&] { plan_history(fixture.root, "undo", fixture.catalog); }, "E_JOURNAL");
    expect_error([&] { apply_change(fixture.root, undo, "bad-history", fixture.catalog); }, "E_JOURNAL");
    check(project_revision(fixture.root) == 1 && read_active_project(fixture.root) == edit.at("candidate"),
        "Corrupt snapshot changed the active revision");

    state.erase("history");
    state.erase("profiles");
    maha::modules::replace_file_atomically(state_path, state.dump());
    const auto legacy = project_history(fixture.root);
    check(legacy.at("revision") == 1 && !legacy.at("can_undo"), "Legacy journal fabricated a previous snapshot");
    check(apply_change(fixture.root, edit, "historical", fixture.catalog) == first, "Legacy request was not replayable");
    const auto next = plan_change(fixture.root, candidate_for(fixture.project, 4), fixture.catalog);
    apply_change(fixture.root, next, "first-after-upgrade", fixture.catalog);
    check(plan_history(fixture.root, "undo", fixture.catalog).at("candidate") == edit.at("candidate"),
        "First post-upgrade edit did not preserve the active project");
    maha::modules::replace_file_atomically(fixture.project_path, candidate_for(fixture.project, 13).dump());
    expect_error([&] { plan_history(fixture.root, "undo", fixture.catalog); }, "E_HISTORY_EMPTY");
    check(!project_history(fixture.root).at("can_undo"), "History would overwrite an external edit");
    const auto after_external = plan_change(fixture.root, candidate_for(fixture.project, 15), fixture.catalog);
    apply_change(fixture.root, after_external, "after-external", fixture.catalog);
    const auto restore = plan_history(fixture.root, "undo", fixture.catalog);
    apply_change(fixture.root, restore, "restore-external", fixture.catalog);
    check(!project_history(fixture.root).at("can_undo") &&
        read_active_project(fixture.root) == candidate_for(fixture.project, 13), "Undo crossed the manual edit boundary");
}

void test_snapshot_and_build_publication()
{
    Fixture fixture;
    const auto initial = snapshot_project(fixture.root);
    check(initial.document == fixture.project && initial.revision == 0, "Unexpected initial snapshot");
    std::uint64_t revision = 99;
    const auto lock = resolve_active_project(fixture.root, fixture.catalog, false, &revision);
    check(revision == initial.revision, "Resolver did not report its project revision");
    const auto digest = maha::modules::sha256(lock.dump());
    const Json earlier{{"revision", revision}, {"lock_sha256", digest}, {"build_id", "earlier"}};
    publish_build_receipt(fixture.root, fixture.catalog, digest, earlier);

    const auto plan = plan_change(fixture.root, fixture.project, fixture.catalog);
    apply_change(fixture.root, plan, "no-op-revision", fixture.catalog);
    check(!project_history(fixture.root).at("can_undo"), "No-op edit consumed an undo step");
    const auto current_lock = resolve_active_project(fixture.root, fixture.catalog, false, &revision);
    check(revision == 1 && current_lock == lock, "No-op fixture did not advance revision with unchanged graph");
    const auto updated = snapshot_project(fixture.root);
    check(updated.revision == revision && updated.document == initial.document, "Updated snapshot lost its revision or document");

    const Json latest{{"revision", revision}, {"lock_sha256", digest}, {"build_id", "latest"}};
    publish_build_receipt(fixture.root, fixture.catalog, digest, latest);
    const auto receipt_path = fixture.root / ".maha" / "build.json";
    const auto published_bytes = snapshot(receipt_path);
    check(Json::parse(published_bytes) == latest, "Expected receipt was not published");
    expect_error([&] { publish_build_receipt(fixture.root, fixture.catalog, digest, earlier); }, "E_BUILD_STALE");
    check(snapshot(receipt_path) == published_bytes, "Earlier revision overwrote the active receipt");

    maha::modules::replace_file_atomically(fixture.root / "modules" / "maha.fixture" / "native.txt", "changed during build");
    expect_error([&] { publish_build_receipt(fixture.root, fixture.catalog, digest, latest); }, "E_BUILD_STALE");
    check(snapshot(receipt_path) == published_bytes, "Stale package graph overwrote the active receipt");
}

void stop_after_project(ApplyCheckpoint checkpoint)
{
    if (checkpoint == ApplyCheckpoint::project_replaced) {
        TerminateProcess(GetCurrentProcess(), interrupted_exit_code);
    }
}

void stop_after_revision(ApplyCheckpoint checkpoint)
{
    if (checkpoint == ApplyCheckpoint::revision_committed) {
        TerminateProcess(GetCurrentProcess(), interrupted_exit_code);
    }
}

void stop_after_build(ApplyCheckpoint checkpoint)
{
    if (checkpoint == ApplyCheckpoint::build_replaced) {
        TerminateProcess(GetCurrentProcess(), interrupted_exit_code);
    }
}

PreparedChange prepare_fixture_player(const Json&, const Json& lock, std::uint64_t revision)
{
    return {{{"revision", revision}, {"lock_sha256", maha::modules::sha256(lock.dump())}, {"build_id", "candidate"}},
        {{"test", "prepared"}}};
}

void test_verified_history()
{
    Fixture fixture(true);
    const auto scene = fixture.root / "primitive.scene.json";
    maha::modules::replace_file_atomically(scene, "{}");
    const auto candidate = candidate_for(fixture.project, 5);
    const auto plan = plan_change(fixture.root, candidate, fixture.catalog);
    const auto old_lock = snapshot(fixture.lock_path);
    check(plan.at("base_scene_sha256") == maha::modules::sha256("{}") &&
        plan.at("base_lock_sha256") == maha::modules::sha256(old_lock), "Plan omitted the authored inputs");
    const auto apply = [&](const Json& change) {
        return apply_change(fixture.root, change, "verified-history", fixture.catalog, nullptr, prepare_fixture_player);
    };
    maha::modules::replace_file_atomically(fixture.lock_path, old_lock + "\n");
    expect_error([&] { apply(plan); }, "E_PLAN_CHANGED");
    maha::modules::replace_file_atomically(fixture.lock_path, old_lock);
    maha::modules::replace_file_atomically(scene, "{ }");
    expect_error([&] { apply(plan); }, "E_PLAN_CHANGED");
    maha::modules::replace_file_atomically(scene, "{}");
    expect_error([&] {
        apply_change(fixture.root, plan, "concurrent-scene", fixture.catalog, nullptr,
            [&](const Json& project, const Json& lock, std::uint64_t revision) {
                maha::modules::replace_file_atomically(scene, "{ }");
                return prepare_fixture_player(project, lock, revision);
            });
    }, "E_PLAN_CHANGED");
    check(snapshot(scene) == "{ }" && !fs::exists(fixture.build_path) && project_revision(fixture.root) == 0,
        "A stale candidate was published over an external scene edit");
    maha::modules::replace_file_atomically(scene, "{}");
    expect_error([&] {
        apply_change(fixture.root, plan, "concurrent-build", fixture.catalog, nullptr,
            [&](const Json& project, const Json& lock, std::uint64_t revision) {
                maha::modules::replace_file_atomically(fixture.build_path, "external");
                return prepare_fixture_player(project, lock, revision);
            });
    }, "E_PLAN_CHANGED");
    check(snapshot(fixture.build_path) == "external" && project_revision(fixture.root) == 0,
        "Verification overwrote an external build receipt");
    apply(plan);
    const auto undo = plan_history(fixture.root, "undo", fixture.catalog);
    expect_error([&] { apply_change(fixture.root, undo, "unchecked", fixture.catalog); }, "E_PROFILE_BUILD");
    maha::modules::replace_file_atomically(scene, "{ }");
    expect_error([&] { plan_history(fixture.root, "undo", fixture.catalog); }, "E_HISTORY_EMPTY");
    check(!project_history(fixture.root).at("can_undo"), "Scene change did not break the undo path");
    maha::modules::replace_file_atomically(scene, "{}");
    const auto receipt = apply_change(fixture.root, undo, "verified-undo", fixture.catalog, nullptr, prepare_fixture_player);
    check(receipt.at("build").at("revision") == 2 && receipt.at("history_revision") == 0 &&
        read_active_project(fixture.root) == fixture.project, "Restore skipped candidate verification or lost initial values");
}

void start_interruption_child(const Fixture& fixture, std::wstring_view phase)
{
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    check(length > 0 && length < executable.size(), "Cannot locate journal test executable");
    executable.resize(length);
    std::wstring command = L"\"" + executable + L"\" " + std::wstring(phase)
        + L" \"" + fixture.root.wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    check(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, nullptr, &startup, &child), "Cannot run interruption fixture");
    const DWORD result = WaitForSingleObject(child.hProcess, 10000);
    DWORD exit_code = 0;
    GetExitCodeProcess(child.hProcess, &exit_code);
    if (result != WAIT_OBJECT_0) {
        TerminateProcess(child.hProcess, 1);
    }
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    check(result == WAIT_OBJECT_0 && exit_code == interrupted_exit_code, "Child did not stop at the requested journal checkpoint");
}

void test_failed_save()
{
    Fixture fixture;
    const auto unrelated = fixture.root / "unrelated";
    fs::create_directory(unrelated);
    expect_error([&] { snapshot_project(unrelated); }, "E_PROJECT");
    check(!fs::exists(unrelated / ".maha"), "Opening an unrelated folder created transaction metadata");

    const auto original = snapshot(fixture.project_path);
    const auto lock = snapshot(fixture.lock_path);
    const auto plan = plan_change(fixture.root, candidate_for(fixture.project, 7), fixture.catalog);
    const auto blocker = CreateFileW(fixture.lock_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    check(blocker != INVALID_HANDLE_VALUE, "Cannot hold open the lock file");
    expect_error([&] { apply_change(fixture.root, plan, request_id, fixture.catalog); }, "E_FILE_WRITE");
    CloseHandle(blocker);
    check(snapshot(fixture.project_path) == original && snapshot(fixture.lock_path) == lock &&
        !fs::exists(fixture.pending_path) && project_revision(fixture.root) == 0, "Write failure left partial changes");
    check(apply_change(fixture.root, plan, request_id, fixture.catalog).at("revision") == 1, "Failed save was not retryable");
}

void test_recovery_conflicts()
{
    Fixture fixture;
    const auto original = snapshot(fixture.project_path);
    const auto lock = snapshot(fixture.lock_path);
    start_interruption_child(fixture, L"uncommitted");
    const auto staged = snapshot(fixture.project_path);
    const auto pending = snapshot(fixture.pending_path);
    maha::modules::replace_file_atomically(fixture.lock_path, lock + "\n");
    expect_error([&] { snapshot_project(fixture.root); }, "E_JOURNAL");
    check(snapshot(fixture.project_path) == staged && snapshot(fixture.lock_path) == lock + "\n" &&
        snapshot(fixture.pending_path) == pending, "Recovery overwrote an external edit or partially rolled back");
    maha::modules::replace_file_atomically(fixture.lock_path, lock);

    auto damaged = Json::parse(pending);
    damaged["before"]["project"] = candidate_for(fixture.project, 99).dump();
    maha::modules::replace_file_atomically(fixture.pending_path, damaged.dump());
    expect_error([&] { snapshot_project(fixture.root); }, "E_JOURNAL");
    check(snapshot(fixture.project_path) == staged && snapshot(fixture.pending_path) == damaged.dump(),
        "Damaged recovery image was applied or discarded");

    auto legacy = Json::parse(pending);
    legacy.erase("sha256");
    legacy["schema_version"] = 1;
    maha::modules::replace_file_atomically(fixture.pending_path, legacy.dump());
    check(read_active_project(fixture.root) == fixture.project && snapshot(fixture.project_path) == original &&
        !fs::exists(fixture.pending_path), "Version 1 recovery did not restore original bytes");
}

void test_interruption(bool after_commit)
{
    Fixture fixture;
    const auto before = snapshot(fixture.project_path);
    const auto old_lock = snapshot(fixture.lock_path);
    const auto candidate = candidate_for(fixture.project, 9);
    const auto plan = plan_change(fixture.root, candidate, fixture.catalog);

    start_interruption_child(fixture, after_commit ? L"committed" : L"uncommitted");
    check(fs::exists(fixture.pending_path), "Interrupted child did not leave a pending transaction");
    check(snapshot(fixture.project_path) != before, "Child never reached file replacement");
    const auto recovered = read_active_project(fixture.root);
    check(project_history(fixture.root).at("can_undo") == after_commit,
        "Interrupted transaction exposed the wrong undo path");
    check(!fs::exists(fixture.pending_path), "Recovery did not remove pending marker");
    if (after_commit) {
        check(recovered == candidate && project_revision(fixture.root) == 1, "Committed change was not recovered");
        check(snapshot(fixture.lock_path) != old_lock, "Committed lock was not recovered");
    } else {
        check(recovered == fixture.project && project_revision(fixture.root) == 0, "Uncommitted change was not rolled back");
        check(snapshot(fixture.project_path) == before && snapshot(fixture.lock_path) == old_lock, "Rollback did not restore original bytes");
    }
    const auto replay = apply_change(fixture.root, plan, request_id, fixture.catalog);
    check(replay.at("revision") == 1 && project_revision(fixture.root) == 1, "Retry after recovery applied twice");
    check(read_active_project(fixture.root) == candidate, "Retry after interruption did not activate candidate");
    check(plan_history(fixture.root, "undo", fixture.catalog).at("candidate") == fixture.project,
        "Retry after interruption lost the baseline");
}

void test_undo_interruption(bool after_commit)
{
    Fixture fixture;
    const auto candidate = candidate_for(fixture.project, 5);
    const auto edit = plan_change(fixture.root, candidate, fixture.catalog);
    apply_change(fixture.root, edit, "before-interruption", fixture.catalog);
    const auto undo = plan_history(fixture.root, "undo", fixture.catalog);
    start_interruption_child(fixture, after_commit ? L"undo-committed" : L"undo-uncommitted");
    check(fs::exists(fixture.pending_path), "Interrupted undo did not leave a recovery marker");
    const auto history = project_history(fixture.root);
    check(history.at("revision") == (after_commit ? 2 : 1) && history.at("can_redo") == after_commit &&
        history.at("can_undo") != after_commit && !fs::exists(fixture.pending_path),
        "Undo recovery exposed a partial history transition");
    check(read_active_project(fixture.root) == (after_commit ? fixture.project : candidate),
        "Undo recovered a different project from its history");
    const auto replay = apply_change(fixture.root, undo, request_id, fixture.catalog);
    check(replay.at("revision") == 2 && project_revision(fixture.root) == 2 &&
        plan_history(fixture.root, "redo", fixture.catalog).at("candidate") == candidate,
        "Interrupted undo replay corrupted the redo path");
}

void test_prepared_interruption(bool after_commit)
{
    Fixture fixture(true);
    const auto original_project = snapshot(fixture.project_path);
    const auto original_lock = snapshot(fixture.lock_path);
    const auto digest = maha::modules::sha256(Json::parse(original_lock).dump());
    publish_build_receipt(fixture.root, fixture.catalog, digest, {{"revision", 0}, {"lock_sha256", digest}, {"build_id", "original"}});
    const auto original_build = snapshot(fixture.build_path);
    const auto candidate = candidate_for(fixture.project, 9);
    const auto plan = plan_change(fixture.root, candidate, fixture.catalog);
    expect_error([&] { apply_change(fixture.root, plan, request_id, fixture.catalog); }, "E_PROFILE_BUILD");
    check(snapshot(fixture.build_path) == original_build, "Missing verification changed the build receipt");

    start_interruption_child(fixture, after_commit ? L"prepared-committed" : L"prepared-uncommitted");
    check(fs::exists(fixture.pending_path) && snapshot(fixture.build_path) != original_build,
        "Interrupted child never reached build receipt replacement");
    const auto recovered = snapshot_project(fixture.root);
    check(!fs::exists(fixture.pending_path), "Prepared recovery did not remove the pending marker");
    if (after_commit) {
        check(recovered.document == candidate && recovered.revision == 1, "Prepared commit did not recover the new manifest");
        check(Json::parse(snapshot(fixture.build_path)).at("build_id") == "candidate", "Prepared commit lost the candidate build");
    } else {
        check(recovered.revision == 0 && snapshot(fixture.project_path) == original_project &&
            snapshot(fixture.lock_path) == original_lock && snapshot(fixture.build_path) == original_build,
            "Prepared rollback did not restore the original checkpoint");
    }
    const auto reply = apply_change(fixture.root, plan, request_id, fixture.catalog, nullptr, prepare_fixture_player);
    check(reply.at("build") == Json::parse(snapshot(fixture.build_path)) && project_revision(fixture.root) == 1,
        "Prepared retry did not keep the verified build receipt");
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try {
        if (argc == 3) {
            const fs::path root(argv[2]);
            const auto catalog = maha::modules::load_catalog(root / "modules");
            const std::wstring_view phase(argv[1]);
            const auto plan = phase.starts_with(L"undo-") ? plan_history(root, "undo", catalog)
                : plan_change(root, candidate_for(read_active_project(root), 9), catalog);
            const bool prepared = phase.starts_with(L"prepared-");
            CheckpointHook checkpoint = stop_after_project;
            if (phase == L"committed" || phase == L"prepared-committed" || phase == L"undo-committed") {
                checkpoint = stop_after_revision;
            }
            if (phase == L"prepared-uncommitted") checkpoint = stop_after_build;
            apply_change(root, plan, request_id, catalog, checkpoint,
                prepared ? PrepareChange(prepare_fixture_player) : PrepareChange{});
            return 2;
        }
        test_apply_guards();
        test_native_content_change();
        test_history();
        test_history_integrity();
        test_verified_history();
        test_snapshot_and_build_publication();
        test_failed_save();
        test_recovery_conflicts();
        test_interruption(false);
        test_interruption(true);
        test_undo_interruption(false);
        test_undo_interruption(true);
        test_prepared_interruption(false);
        test_prepared_interruption(true);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
