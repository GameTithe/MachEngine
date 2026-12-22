#include "engine/modules/resolver.hpp"
#include "tests/save_fixture.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {

using namespace maha;
using modules::Json;
namespace fs = std::filesystem;

void check(bool valid, const char* message)
{
    if (!valid) throw std::runtime_error(message);
}

template<class Work>
void reject(std::string_view expected, Work work)
{
    try {
        work();
    } catch (const modules::ValidationError& error) {
        if (error.code == expected) return;
        throw std::runtime_error("Expected " + std::string(expected) + ", got " + error.code);
    }
    throw std::runtime_error("Accepted invalid save, expected " + std::string(expected));
}

std::string read(const fs::path& file)
{
    std::ifstream input(file, std::ios::binary);
    check(static_cast<bool>(input), "Cannot read save fixture");
    return {std::istreambuf_iterator<char>(input), {}};
}

std::string signed_fixture(Json data)
{
    data.erase("sha256");
    data["sha256"] = modules::sha256(data.dump());
    return data.dump();
}

arena::Checkpoint example()
{
    arena::Checkpoint state;
    state.version = arena::Checkpoint::schema;
    state.tick = 113;
    std::fill_n(state.scene_hash.begin(), 64, '1');
    state.player = kernel::Uuid::parse("73000000-0000-4000-8000-000000000001").value();
    state.enemy = kernel::Uuid::parse("73000000-0000-4000-8000-000000000010").value();
    state.player_position = {-3.25, 0, 0};
    state.enemy_position = {-1.7, 0.2, 0};
    state.yaw = 0.3;
    state.pitch = 0.22;
    state.zoom = 12;
    state.script.tick = state.tick;
    state.script.heartbeat_remaining = 7;
    state.script.active_until = 111;
    state.enemy_state = arena::EnemyState::recover;
    state.combat.tick = state.tick;
    state.combat.last_attack = 1;
    state.fighters[0] = {state.player, 90, 0, 107};
    state.fighters[1] = {state.enemy, 30, 123, 0, 1, 101, {-1, 0, 0}, {1}};
    return state;
}

void switch_saves(save::Build build, const save::TestFolder& fixture)
{
    constexpr auto key = "maha.interaction.switch";
    build.project = kernel::Uuid::generate();
    const auto without = build;
    build.versions[key] = "0.1.0";
    const auto slot = fixture.slot();
    const auto file = fixture.game(build.project) / "save.json";
    auto state = example();
    slot.write(build, state);
    check(!slot.read(without).state.switches.count, "Removing unused interaction required a migration");

    auto& switches = state.switches;
    switches.count = 2;
    switches.entities[0] = kernel::Uuid::parse("73000000-0000-4000-8000-000000000102").value();
    switches.entities[1] = kernel::Uuid::parse("73000000-0000-4000-8000-000000000110").value();
    reject("E_SAVE_MODULE", [&] { slot.write(without, state); });
    slot.write(build, state);
    const auto bytes = read(file);
    const auto document = Json::parse(bytes);
    const auto restored = slot.read(build);
    check(!restored.migrated && restored.state.switches == switches &&
        document.at("modules").at(key).at("state_schema") == 1 &&
        document.at("payload").at("active_switches") == Json::array({switches.entities[0].str(), switches.entities[1].str()}),
        "Switch UUIDs or ownership lost on save");
    auto changed = build;
    changed.versions[key] = "0.2.0";
    reject("E_SAVE_MODULE", [&] { slot.read(changed); });
    reject("E_SAVE_MODULE", [&] { slot.read(without); });
    reject("E_SAVE_MODULE", [&] { slot.write(without, example()); });

    auto bad = state;
    bad.switches.count = arena::SwitchCheckpoint::capacity + 1;
    reject("E_SAVE_SCHEMA", [&] { slot.write(build, bad); });
    bad.switches.count = 1;
    reject("E_SAVE_SCHEMA", [&] { slot.write(build, bad); });
    check(read(file) == bytes, "Incompatible switch save was overwritten");
    const auto corrupt = [&](std::string_view code, auto change) {
        auto altered = document;
        change(altered["payload"]["active_switches"], altered["modules"]);
        modules::replace_file_atomically(file, signed_fixture(altered));
        reject(code, [&] { slot.read(build); });
    };
    corrupt("E_SAVE_MODULE", [&](Json&, Json& modules) { modules.erase(key); });
    corrupt("E_SAVE_MODULE", [&](Json&, Json& modules) { modules[key]["state_schema"] = 0; });
    corrupt("E_SAVE_SCHEMA", [](Json& ids, Json&) { ids[0] = ids[1]; });
    corrupt("E_SAVE_SCHEMA", [](Json& ids, Json&) { std::swap(ids[0], ids[1]); });
    corrupt("E_SAVE_SCHEMA", [](Json& ids, Json&) { ids[0] = kernel::Uuid{}.str(); });
    corrupt("E_SAVE_SCHEMA", [&](Json& ids, Json&) { ids[0] = state.player.str(); });
    const auto barrier = [id = switches.entities[0]](std::uint32_t index) {
        auto next = id;
        next.bytes.back() = static_cast<std::uint8_t>(index);
        return next;
    };
    corrupt("E_SAVE_SCHEMA", [&](Json& ids, Json&) {
        ids.clear();
        for (std::uint32_t i = 0; i <= arena::SwitchCheckpoint::capacity; ++i) ids.push_back(barrier(i).str());
    });
    modules::replace_file_atomically(file, bytes);

    switches.count = arena::SwitchCheckpoint::capacity;
    for (std::uint32_t i = 0; i < switches.count; ++i) switches.entities[i] = barrier(i);
    slot.write(build, state);
    check(slot.read(build).state.switches == switches && read(file).size() <= save::Slot::max_bytes,
        "Largest valid switch set failed to round-trip");
    slot.write(build, example());
    check(!slot.read(without).state.switches.count, "Cleared switches still required the interaction module");
}

}

int main()
try {
    save::TestFolder fixture;
    const auto slot = fixture.slot();
    save::Build build{kernel::Uuid::generate(), std::string(64, 'a')};
    for (auto id : {"maha.world", "maha.move.character", "maha.combat.melee", "maha.ai.basic",
                    "game.rules.arena", "maha.script.luau", "maha.physics.jolt",
                    "maha.camera.third_person", "maha.render.toon"}) build.versions[id] = "0.1.0";
    switch_saves(build, fixture);
    const auto folder = fixture.game(build.project);
    const auto current = folder / "save.json";
    const auto previous = folder / "save.previous.json";
    reject("E_SAVE_MISSING", [&] { slot.read(build); });
    auto state = example();
    check(!slot.write(build, state).backup, "First save reported a backup");
    const auto first = read(current);
    const auto loaded = slot.read(build);
    check(loaded.state.tick == 113 && !loaded.migrated && loaded.state.fighters[1].hit[0] == 1 &&
        loaded.state.script == state.script && loaded.state.yaw == state.yaw, "Declared state did not round-trip");
    state.tick = 114;
    state.script.tick = state.combat.tick = state.tick;
    --state.script.heartbeat_remaining;
    check(slot.write(build, state).backup && read(previous) == first, "Previous known-good bytes were not preserved");
    const auto second = read(current);
    const auto document = Json::parse(second);
    check(document.at("format") == 2 && document.at("game_id") == build.project.str(), "Missing save provenance");

    auto invalid = [&](std::string_view code, const std::string& bytes) {
        modules::replace_file_atomically(current, bytes);
        reject(code, [&] { slot.read(build); });
        reject(code, [&] { slot.write(build, state); });
        check(read(current) == bytes && read(previous) == first, "Rejected file or previous save changed");
    };
    auto wrong = document;
    wrong["payload"]["tick"] = 400;
    invalid("E_SAVE_HASH", wrong.dump());
    wrong = document;
    wrong["game_id"] = kernel::Uuid::generate().str();
    invalid("E_SAVE_GAME", signed_fixture(wrong));
    wrong = document;
    wrong["format"] = 9;
    invalid("E_SAVE_VERSION", signed_fixture(wrong));
    wrong = document;
    wrong["payload"]["arena"]["schema"] = 9;
    invalid("E_SAVE_VERSION", signed_fixture(wrong));
    wrong = document;
    wrong["payload"]["actors"][1]["hit_ids"][0] = kernel::Uuid::generate().str();
    invalid("E_SAVE_SCHEMA", signed_fixture(wrong));
    wrong = document;
    wrong["payload"]["actors"][1]["health"] = 0.75;
    invalid("E_SAVE_SCHEMA", signed_fixture(wrong));
    wrong = document;
    wrong["payload"]["actors"][0]["cooldown_until"] = 115;
    invalid("E_SAVE_SCHEMA", signed_fixture(wrong));
    wrong = document;
    wrong["payload"]["schema"] = 1;
    invalid("E_SAVE_SCHEMA", signed_fixture(wrong));
    invalid("E_SAVE_SCHEMA", R"({"format":2,"format":2})");
    invalid("E_SAVE_SIZE", std::string(save::Slot::max_bytes + 1, 'x'));
    modules::replace_file_atomically(current, second);

    auto removed = build;
    removed.versions.erase("maha.ai.basic");
    reject("E_SAVE_MODULE", [&] { slot.read(removed); });
    reject("E_SAVE_MODULE", [&] { slot.write(removed, state); });
    check(read(current) == second && slot.read(build).state.fighters[0].health == 90, "Removing and restoring a module lost state");
    auto camera = build;
    camera.artifact_sha256.assign(64, 'b');
    camera.versions.erase("maha.camera.third_person");
    camera.versions.erase("maha.render.toon");
    camera.versions["maha.camera.top_down"] = "0.1.0";
    camera.versions["maha.render.pbr"] = "0.1.0";
    check(slot.read(camera).state.tick == 114, "A camera change lost progress");

    auto legacy = document;
    legacy["payload"]["schema"] = 1;
    legacy["payload"].erase("active_switches");
    const auto old_v2 = signed_fixture(legacy);
    modules::replace_file_atomically(current, old_v2);
    const auto upgraded = slot.read(build);
    check(upgraded.migrated && upgraded.state.version == arena::Checkpoint::schema &&
        !upgraded.state.switches.count && read(current) == old_v2,
        "Upgrading a pre-interaction save changed its input or invented switch state");
    legacy["format"] = 1;
    auto& round = legacy["payload"]["arena"];
    round.erase("heartbeat_remaining");
    round["heartbeat_due"] = 120;
    const auto v1 = signed_fixture(legacy);
    modules::replace_file_atomically(current, v1);
    const auto migrated = slot.read(build);
    check(migrated.migrated && migrated.state.script.heartbeat_remaining == 6 && read(current) == v1,
        "Migration rewrote its input or changed the timer");
    slot.write(build, migrated.state);
    check(read(previous) == v1 && read(current) == second, "Explicit save did not preserve the original v1 envelope");

    modules::replace_file_atomically(folder / "save.interrupted.pending", first);
    check(slot.read(build).state.tick == 114, "Adopted an interrupted write");
    const auto held = CreateFileW(current.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    check(held != INVALID_HANDLE_VALUE, "Cannot create publication failure fixture");
    reject("E_SAVE_IO", [&] { slot.write(build, example()); });
    CloseHandle(held);
    check(read(current) == second && slot.read(build).state.tick == 114, "Publication failure lost the current save");
    const auto lease = CreateFileW((folder / "save.lock").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    check(lease != INVALID_HANDLE_VALUE, "Missing save slot lock");
    reject("E_SAVE_BUSY", [&] { slot.write(build, state); });
    CloseHandle(lease);
    std::cout << "Verified save v2, migration, actor references, switch UUIDs, module removal/restore, corrupt/future rejection, "
                 "backup, interrupted write and lock at " << folder << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
