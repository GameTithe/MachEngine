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
    Fixture()
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        root = fs::temp_directory_path() / ("maha-journal-tests-" + std::to_string(nonce));
        check(fs::create_directory(root), "Cannot create journal test directory");
        const auto package = root / "modules" / "maha.fixture";
        fs::create_directories(package);
        const Json manifest{{"schema_version", 1}, {"id", "maha.fixture"}, {"version", "0.1.0"}, {"kind", "native"},
            {"scope", "runtime"}, {"engine_api", 1}, {"platforms", {"windows-x64"}},
            {"provides", Json::array()}, {"requires", Json::array()}, {"dependencies", Json::array()},
            {"conflicts", Json::array()}, {"schemas", Json::object()}, {"tests", Json::array()},
            {"implementation_status", "implemented"},
            {"reload", {{"configuration", "session"}, {"implementation", "rebuild"}, {"state", "session"}}}};
        maha::modules::replace_file_atomically(package / "module.json", manifest.dump());
        project = {{"schema_version", 1}, {"project_id", "journal-fixture"}, {"name", "Journal fixture"},
            {"target", "windows-x64"}, {"preset", {{"id", "foundation.fixture"}, {"version", "0.1.0"}}},
            {"modules", {{{"id", "maha.fixture"}, {"version", "0.1.0"}}}},
            {"bindings", Json::object()}, {"settings", {{"speed", 1}}}};
        project_path = root / "project.maha.json";
        lock_path = root / "modules.lock.json";
        pending_path = root / ".maha" / "pending.json";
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

void start_interruption_child(const Fixture& fixture, bool after_commit)
{
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    check(length > 0 && length < executable.size(), "Cannot locate journal test executable");
    executable.resize(length);
    std::wstring command = L"\"" + executable + L"\" " + (after_commit ? L"committed" : L"uncommitted")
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

void test_interruption(bool after_commit)
{
    Fixture fixture;
    const auto before = snapshot(fixture.project_path);
    const auto old_lock = snapshot(fixture.lock_path);
    const auto candidate = candidate_for(fixture.project, 9);
    const auto plan = plan_change(fixture.root, candidate, fixture.catalog);

    start_interruption_child(fixture, after_commit);
    check(fs::exists(fixture.pending_path), "Interrupted child did not leave a pending transaction");
    check(snapshot(fixture.project_path) != before, "Child never reached file replacement");
    const auto recovered = read_active_project(fixture.root);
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
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try {
        if (argc == 3) {
            const fs::path root(argv[2]);
            const auto catalog = maha::modules::load_catalog(root / "modules");
            const auto candidate = candidate_for(read_active_project(root), 9);
            const auto plan = plan_change(root, candidate, catalog);
            const auto checkpoint = std::wstring_view(argv[1]) == L"committed" ? stop_after_revision : stop_after_project;
            apply_change(root, plan, request_id, catalog, checkpoint);
            return 2;
        }
        test_apply_guards();
        test_interruption(false);
        test_interruption(true);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
