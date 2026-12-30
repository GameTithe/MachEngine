#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "apps/studio/document.hpp"
#include "apps/studio/game_project.hpp"
#include "engine/commands/project.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"

#include <fstream>
#include <iostream>

namespace {
using namespace maha;
using namespace maha::studio;

void check(bool ok, std::string_view message)
{
    if (!ok) throw std::runtime_error(std::string(message));
}

template<class Command>
void rejected(Command command, std::string_view code)
{
    try {
        command();
    } catch (const modules::ValidationError& error) {
        if (error.code == code) return;
        throw;
    }
    throw std::runtime_error("Expected rejection " + std::string(code));
}

std::string read(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    check(file.good(), "Expected a published file");
    return {std::istreambuf_iterator<char>(file), {}};
}

void test(const fs::path& workspace, bool git)
{
    const fs::path source(u8"" MAHA_SOURCE_ROOT);
    const auto catalog = modules::load_catalog(source / "modules");
    const auto preset = preset_file("action.third_person.toon");
    const auto project = workspace / L"새 게임";
    const auto version = engine_version();
    auto lock = Json::parse(read(source / "toolchain.lock.json"));
    check(version.at("toolchain_lock_hash") == modules::sha256(read(source / "toolchain.lock.json")) &&
          version.at("luau_revision") == lock.at("luau").at("revision"), "Inconsistent engine metadata");

    const auto legacy = workspace / "old";
    const auto previous = commands::create_project(legacy, preset, catalog);
    const auto bytes = read(legacy / "project.maha.json");
    check(game_project_info(legacy).at("status") == "unversioned" && !fs::exists(legacy / "engine.maha.json"),
          "Inspecting an older game must not pin a version");
    rejected([&] { update_engine_pin(legacy, "", kernel::Uuid::generate().str()); }, "E_STALE_REVISION");
    check(!fs::exists(legacy / "engine.maha.json"), "Other project was modified");
    update_engine_pin(legacy, "", previous.at("project_id").get<std::string>());
    const auto valid = game_project_info(legacy);
    check(valid.at("status") == "current" && valid.at("pinned") == version, "Explicit pin failed");
    check(!fs::exists(legacy / ".gitignore"), "Version upgrade replaced game configuration");
    const auto pin = legacy / "engine.maha.json";
    auto before = version;
    before["version"] = "0.0.1";
    modules::replace_file_atomically(pin, before.dump());
    const auto old = game_project_info(legacy);
    check(old.at("status") == "mismatch" && old.at("pinned") == before, "Version drift not detected");
    rejected([&] { update_engine_pin(legacy, valid.at("pin_hash").get<std::string>()); }, "E_STALE_REVISION");
    check(read(pin) == before.dump(), "Stale update changed a pin");
    update_engine_pin(legacy, old.at("pin_hash").get<std::string>());
    check(game_project_info(legacy) == valid && read(legacy / "project.maha.json") == bytes &&
          commands::project_revision(legacy) == 0, "Version update changed the project");

    const auto neighbor = workspace / "other.json";
    fs::create_hard_link(pin, neighbor);
    rejected([&] { update_engine_pin(legacy, ""); }, "E_ENGINE_PIN");
    check(read(neighbor) == read(pin), "Another file was affected by the pin update");
    fs::remove(neighbor);
    for (const auto& invalid : {std::string("{broken"), std::string(4097, 'x'), std::string(R"({"schema_version":2})")}) {
        modules::replace_file_atomically(pin, invalid);
        check(game_project_info(legacy).at("status") == "invalid", "Malformed pin not detected");
        rejected([&] { update_engine_pin(legacy, ""); }, "E_ENGINE_PIN");
        check(read(pin) == invalid, "Invalid pin was replaced");
    }

    const auto guard = workspace / "blocked";
    fs::create_directory(guard);
    std::ofstream(guard / ".git") << "linked worktree";
    rejected([&] {
        commands::create_project(guard / "nested", preset, catalog, {}, {},
            [](const auto& stage) { prepare_game_project(stage, true); });
    }, "E_GAME_GIT");
    check(read(guard / ".git") == "linked worktree" && !fs::exists(guard / "nested"),
          "Parent repository or destination changed on a failed init");

    const auto trap = workspace / "unrelated";
    fs::create_directory(trap);
    SetEnvironmentVariableW(L"GIT_DIR", trap.c_str());
    SetEnvironmentVariableW(L"GIT_TEMPLATE_DIR", trap.c_str());
    const auto setup = [git](const auto& stage) { prepare_game_project(stage, git); };
    struct Cancelled {};
    try {
        commands::create_project(project, preset, catalog, {}, [&] {
            check(!fs::exists(project), "Project appeared before publication");
            throw Cancelled{};
        }, setup);
        throw std::runtime_error("Creation was not cancelled");
    } catch (const Cancelled&) {}
    check(!fs::exists(project), "Cancelled project was published");
    for (const auto& entry : fs::recursive_directory_iterator(workspace))
        check(!entry.path().filename().native().starts_with(L".maha-create-"), "Abandoned project staging folder");

    fs::create_directory(project);
    const auto manifest = commands::create_project(project, preset, catalog, {}, {}, setup);
    const auto info = game_project_info(project);
    check(info.at("status") == "current" && info.at("git") == git &&
          info.at("pinned").at("engine_api") == modules::resolve(catalog, manifest).at("engine_api"),
          "Project version did not match the module resolver");
    check(Document::load(project, catalog).base.document == manifest, "New game cannot open in Studio");
    check(fs::is_empty(trap), "Inherited Git environment escaped the project");
    if (git) {
        check(read(project / ".git/HEAD") == "ref: refs/heads/main\n" && !fs::exists(project / ".git/hooks") &&
              !fs::exists(project / ".git/index"), "Unexpected repository state");
    } else {
        check(!fs::exists(project / ".git"), "Unexpected Git repository");
    }
    check(read(project / ".gitignore").contains("!/.maha/assets/records/") &&
          read(project / ".gitattributes").contains("/assets/** -text"), "Missing asset tracking rules");
    std::cout << "Studio project " << version.dump() << " Git " << git << '\n';
}
}

int wmain(int argc, wchar_t** argv)
{
    try {
        const auto temp = fs::canonical(fs::temp_directory_path());
        const auto workspace = temp / ("maha-game-" + kernel::Uuid::generate().str().substr(0, 8));
        check(fs::create_directory(workspace), "Could not create a test workspace");
        test(workspace, argc == 2 && fs::is_regular_file(argv[1]));
        check(fs::canonical(workspace).parent_path() == temp, "Unexpected test directory");
        fs::remove_all(workspace);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
