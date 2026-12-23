#include "apps/studio/play_session.hpp"
#include "engine/commands/authoring.hpp"
#include "engine/commands/launch.hpp"
#include "engine/commands/project.hpp"
#include "engine/commands/module_settings.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"
#include "tests/save_fixture.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using maha::modules::Json;
namespace fs = std::filesystem;

void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

struct Host {
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"Studio game test",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        0, 0, 1800, 1100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    int width{640}, height{360};
    maha::studio::PlaySession play;

    explicit Host(const maha::save::TestFolder& folder) : play(folder.slot())
    {
        check(window != nullptr, "Could not create Studio test window");
    }
    ~Host()
    {
        play.stop();
        if (window) DestroyWindow(window);
    }

    Json poll()
    {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        play.update(47, 67, width, height);
        const auto state = play.state();
        check(!IsWindowVisible(window) && GetForegroundWindow() != window && !state.at("focused").get<bool>(),
            "The test host must remain hidden and never take keyboard focus");
        for (auto child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            check(!IsWindowVisible(child) && GetForegroundWindow() != child, "Player must stay in the hidden test host");
        }
        return state;
    }

    template<class Check>
    Json wait(const char* operation, Check ready)
    {
        const auto deadline = Clock::now() + 25s;
        do {
            auto state = poll();
            if (ready(state)) return state;
            if (!play.active()) break;
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
        } while (Clock::now() < deadline);
        throw std::runtime_error(std::string(operation) + " failed: " + play.state().dump());
    }

    HWND child(const Json& state) const
    {
        const auto child = GetWindow(window, GW_CHILD);
        DWORD pid{};
        check(child && GetWindowThreadProcessId(child, &pid) && pid == state.at("pid") &&
            pid != GetCurrentProcessId() && (GetWindowLongPtrW(child, GWL_STYLE) & WS_CHILD),
            "Expected a child window from the real Player process");
        RECT rect{};
        check(GetWindowRect(child, &rect), "Unable to read Player window bounds");
        MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&rect), 2);
        check(rect.left == 47 && rect.top == 67 && rect.right - rect.left == width && rect.bottom - rect.top == height,
            "Player did not match the requested Game panel");
        return child;
    }

    Json save_result(const char* expected)
    {
        auto state = wait("save operation", [&](const Json&) { return !play.persisting(); });
        if (state.at("save").at("phase") != expected) throw std::runtime_error("Unexpected slot result: " + state.dump());
        return state;
    }

    void capture(std::uint64_t tick)
    {
        const auto id = play.request_capture();
        check(id && !play.request_capture(), "A pending capture was replaced");
        const auto state = wait("capture", [id](const Json& s) { return s["capture"]["id"] == id; });
        const auto bmp = play.capture_bmp(id);
        check(state["capture"]["tick"] == tick && state["capture"]["error"] == "" &&
            bmp.size() > sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER), "No matching capture from DX12");
        BITMAPFILEHEADER header{};
        BITMAPINFOHEADER info{};
        std::memcpy(&header, bmp.data(), sizeof(header));
        std::memcpy(&info, bmp.data() + sizeof(header), sizeof(info));
        check(header.bfType == 0x4D42 && header.bfSize == bmp.size() && info.biBitCount == 32 &&
            info.biWidth == state["capture"]["width"] && -info.biHeight == state["capture"]["height"] &&
            info.biWidth > 0 && info.biWidth <= 1280 && info.biHeight < 0 && -info.biHeight <= 720 &&
            header.bfOffBits + info.biSizeImage == bmp.size(), "Invalid or oversized BMP");
        std::size_t non_background{};
        for (std::size_t pixel = header.bfOffBits; pixel + 4 <= bmp.size(); pixel += 4) {
            if (std::memcmp(bmp.data() + pixel, bmp.data() + header.bfOffBits, 3)) ++non_background;
        }
        check(non_background > 500, "GPU preview only contained the clear color");
        std::cout << "GPU capture " << info.biWidth << "x" << -info.biHeight << " at tick " << tick << '\n';
    }
};

void check_reload(Host& host, const fs::path& project, const Json& candidate, const Json& lock,
                  const Json& receipt, const fs::path& changed_scene)
{
    auto& play = host.play;
    if (!changed_scene.empty()) {
        const auto live = play.state();
        play.begin_reload(changed_scene, candidate, lock, receipt);
        const auto failed = host.wait("incompatible scene", [&](const Json&) { return !play.reloading(); });
        const auto message = failed["reload"]["error"].get<std::string>();
        if (failed["reload"]["phase"] != "error" || !message.contains("Scene or checkpoint changed")) {
            throw std::runtime_error("Expected a Player-side scene mismatch: " + failed.dump());
        }
        const auto resumed = host.wait("resumed source", [&](const Json& s) {
            return s["mode"] == "playing" && s["tick"] > failed["tick"];
        });
        check(live["pid"] == resumed["pid"], "Incompatible scene displaced the source Player");
        std::cout << "Rejected incompatible startup and resumed original process " << live["pid"] << '\n';
    }
    const auto hit = host.wait("enemy hit", [](const Json& s) { return s["player_hp"] < 100 && s["player_hp"] > 0; });
    play.pause(true);
    const auto before = host.wait("combat pause", [](const Json& s) { return s["paused"].get<bool>(); });
    const auto source = host.child(before);
    const auto expected = [&] {
        auto state = host.wait("stage", [&](const Json&) { return play.reload_ready() || !play.reloading(); });
        if (!play.reload_ready()) throw std::runtime_error("Reload rejected: " + state.dump());
        check(IsWindow(source) && (GetWindowLongPtrW(source, GWL_STYLE) & WS_VISIBLE) &&
            state["tick"] == before["tick"] && state["pid"] == before["pid"] &&
            state["reload"]["target_pid"] != state["pid"], "Verification displaced or advanced the source Player");
        return state;
    };
    auto bad = receipt;
    bad["artifact_sha256"] = std::string(64, '0');
    play.begin_reload(project, candidate, lock, bad);
    const auto rejected = host.wait("invalid artifact", [&](const Json&) { return !play.reloading(); });
    check(rejected["reload"]["phase"] == "error" && rejected["pid"] == before["pid"] &&
        rejected["tick"] == before["tick"] && IsWindow(source), "Failed candidate broke the paused Player");

    play.begin_reload(project, candidate, lock, receipt);
    expected();
    play.cancel_reload();
    const auto cancelled = host.wait("cancel", [](const Json& s) { return s["reload"]["retiring"] == 0; });
    check(cancelled["reload"]["phase"] == "cancelled" && host.child(cancelled) == source &&
        cancelled["tick"] == before["tick"], "Cancel failed to preserve old game");

    play.begin_reload(project, candidate, lock, receipt);
    const auto prepared = expected();
    play.commit_reload();
    const auto after = host.wait("commit", [](const Json& s) {
        return s["reload"]["retiring"] == 0 && s["visible"].get<bool>() && s["paused"].get<bool>();
    });
    check(!IsWindow(source) && host.child(after) != source && after["pid"] == prepared["reload"]["target_pid"] &&
        after["reload"]["phase"] == "applied" && after["camera"] == candidate["bindings"]["camera.primary"] &&
        after["revision"] == receipt["revision"], "New camera or verified process did not become active");
    for (const auto* key : {"tick", "round_tick", "phase", "player_id", "enemy_id", "player_hp", "enemy_hp",
                            "player_position", "enemy_position", "cooldown_ticks"}) {
        check(after[key] == before[key], "Declared gameplay state changed during activation");
    }
    const auto damage = candidate["settings"]["combat"].value("rules", Json::object()).value("damage", 10u);
    check(after["damage"] == damage, "New damage was not installed");
    std::cout << "Reload " << before["camera"] << " to " << after.dump() << '\n';
    host.capture(after["tick"].get<std::uint64_t>());
    play.step();
    const auto step = host.wait("restored step", [&](const Json& s) {
        return s["tick"] == before["tick"].get<std::uint64_t>() + 1;
    });
    check(step["player_hp"] == before["player_hp"], "Restored active attack hit twice");
    play.pause(false);
    const auto next = host.wait("restored enemy", [&](const Json& s) { return s["player_hp"] < before["player_hp"]; });
    check(next["player_hp"] == before["player_hp"].get<unsigned>() - damage &&
        next["tick"] >= hit["tick"].get<std::uint64_t>() + 15, "Restored attack timer or damage is wrong");
    std::cout << "Enemy HP event " << before["player_hp"] << " -> " << next["player_hp"]
              << " at tick " << next["tick"] << '\n';
}

void check_module_state(const fs::path& project, const maha::modules::Catalog& catalog,
                        const maha::commands::ProjectSnapshot& initial, const Json& without_switch,
                        const Json& without_lock, const Json& without_receipt)
{
    const auto base = maha::modules::resolve(catalog, initial.document);
    const auto receipt = Json::parse(std::ifstream(project / ".maha/build.json"));
    maha::save::Build build{maha::kernel::Uuid::parse(initial.document.at("project_id").get<std::string>()).value(),
                            receipt.at("artifact_sha256").get<std::string>()};
    for (const auto& module : base.at("modules"))
        build.versions.emplace(module.at("id").get<std::string>(), module.at("version").get<std::string>());
    auto peaceful = initial.document;
    maha::commands::set_module_settings(catalog, peaceful, {{"combat_enabled", false}, {"navigation_enabled", false}});
    const auto lock = maha::modules::resolve(catalog, peaceful);
    const auto changed = maha::commands::prepare_action_change(project, catalog, peaceful, lock, initial.revision + 1).build;

    const maha::save::TestFolder folder;
    Host host(folder);
    auto& play = host.play;
    play.start(host.window, project, catalog, initial.revision);
    host.wait("module session", [](const Json& s) { return s["tick"] > 0; });
    play.pause(true);
    host.wait("switch pause", [](const Json& s) { return s["paused"].get<bool>(); });
    play.quick_save();
    host.save_result("saved");

    // Seed the isolated slot instead of stealing keyboard focus from the desktop.
    auto saved = folder.slot().read(build).state;
    saved.switches.count = 1;
    saved.switches.entities[0] = maha::kernel::Uuid::parse("73000000-0000-4000-8000-000000000110").value();
    folder.slot().write(build, saved);
    play.quick_load();
    host.save_result("loaded");
    const auto loaded = host.wait("restored switch frame", [](const Json& s) {
        return s["visible"].get<bool>() && s["paused"].get<bool>() && s["reload"]["retiring"] == 0;
    });
    check(loaded["active_switches"] == 1 && loaded["tick"] == saved.tick, "Switch not rebound to the new world");
    host.capture(saved.tick);
    play.pause(false);
    host.wait("real enemy attack", [](const Json& s) { return s["player_hp"] < 100; });
    play.pause(true);
    const auto before = host.wait("pause active attack", [](const Json& s) { return s["paused"].get<bool>(); });
    play.quick_save();
    host.save_result("saved");
    const auto attack = folder.slot().read(build).state;
    check(attack.switches == saved.switches && std::ranges::any_of(attack.fighters,
        [](const auto& actor) { return actor.attack_id != 0; }), "Expected active attack and switch in checkpoint");

    play.begin_reload(project, without_switch, without_lock, without_receipt);
    const auto blocked = host.wait("reject active switch removal", [&](const Json&) { return !play.reloading(); });
    check(blocked["reload"]["phase"] == "error" && blocked["pid"] == before["pid"] &&
          blocked["tick"] == before["tick"] && blocked["active_switches"] == 1 &&
          blocked["reload"]["error"].get<std::string>().contains("active switches"),
          "An incompatible swap displaced the paused Player");
    const auto swap = [&](const Json& document, const Json& selection, const Json& artifact) {
        play.begin_reload(project, document, selection, artifact);
        const auto stage = host.wait("module staging", [&](const Json&) { return play.reload_ready() || !play.reloading(); });
        if (!play.reload_ready()) throw std::runtime_error("Module reload failed: " + stage.dump());
        play.commit_reload();
        const auto live = host.wait("module activation", [](const Json& s) {
            return s["visible"].get<bool>() && s["paused"].get<bool>() && s["reload"]["retiring"] == 0;
        });
        check(live["tick"] == before["tick"] && live["player_hp"] == before["player_hp"] &&
              live["player_position"] == before["player_position"] && live["active_switches"] == 1 &&
              live["gpu"]["errors"] == 0, "Unexpected state loss at module activation");
        return live;
    };
    const auto off = swap(peaceful, lock, changed);
    check(off["combat_enabled"] == false && off["navigation_enabled"] == false, "Gameplay switches not applied");
    play.quick_save();
    host.save_result("saved");
    const auto cancelled = folder.slot().read(build).state;
    check(cancelled.switches == saved.switches && !cancelled.script.active_until &&
          std::ranges::all_of(cancelled.fighters, [&](const auto& fighter) {
              return !fighter.attack_id && fighter.cooldown_until <= cancelled.combat.tick;
          }), "Disabling combat left a pending attack in the paused save");
    const auto on = swap(initial.document, base, receipt);
    check(on["combat_enabled"] == true && on["navigation_enabled"] == true, "Gameplay switches not restored");
    play.quick_save();
    host.save_result("saved");
    const auto restored = folder.slot().read(build).state;
    check(restored.switches == saved.switches && std::ranges::none_of(restored.fighters,
        [](const auto& fighter) { return fighter.attack_id; }), "An old attack revived before the next tick");
    play.stop();
    host.wait("module stop", [](const Json& s) { return !s["active"].get<bool>(); });
    std::cout << "Switch restore, removal rejection, paused combat off/on and quick saves at tick "
              << on["tick"] << " HP " << on["player_hp"] << '\n';
}

void check_cold_load(const maha::save::TestFolder& folder, const fs::path& project,
                     const maha::modules::Catalog& catalog, std::uint64_t revision,
                     const fs::path& path, const Json& saved)
{
    Host host(folder);
    auto& play = host.play;
    play.start(host.window, project, catalog, revision);
    host.wait("fresh process", [](const Json& s) { return s["tick"] > 0; });
    play.pause(true);
    const auto fresh = host.wait("fresh pause", [](const Json& s) { return s["paused"].get<bool>(); });
    const auto fresh_window = host.child(fresh);
    const auto valid = Json::parse(std::ifstream(path));
    auto reject = [&](const Json& invalid, const char* code) {
        maha::modules::replace_file_atomically(path, invalid.dump());
        play.quick_load();
        const auto result = host.save_result("error");
        check(result["save"]["error"].get<std::string>().contains(code) && result["pid"] == fresh["pid"] &&
            result["tick"] == fresh["tick"] && IsWindow(fresh_window) && Json::parse(std::ifstream(path)) == invalid,
            "Invalid quick load changed the current process, game or source bytes");
    };
    auto damaged = valid;
    damaged["payload"]["tick"] = 0;
    reject(damaged, "E_SAVE_HASH");
    auto different = valid;
    different["payload"]["scene_sha256"] = std::string(64, 'f');
    different.erase("sha256");
    different["sha256"] = maha::modules::sha256(different.dump());
    reject(different, "E_SAVE_SCENE");
    maha::modules::replace_file_atomically(path, valid.dump());
    play.quick_load();
    host.save_result("loaded");
    const auto loaded = host.wait("loaded frame", [](const Json& s) {
        return s["reload"]["retiring"] == 0 && s["visible"].get<bool>() && s["paused"].get<bool>();
    });
    check(!IsWindow(fresh_window) && loaded["pid"] != fresh["pid"] && loaded["revision"] == revision,
        "Load did not activate the verified Player for the published revision");
    for (const auto* key : {"tick", "round_tick", "player_id", "enemy_id", "player_position", "enemy_position",
                            "player_hp", "enemy_hp", "cooldown_ticks", "phase"}) {
        check(loaded[key] == saved[key], "Cold load lost a declared game value");
    }
    std::cout << "Cold load " << saved["pid"] << " -> " << loaded["pid"] << " tick " << loaded["tick"]
              << " HP " << loaded["player_hp"] << " checkpoint " << loaded["reload"]["checkpoint"] << '\n';
    host.capture(loaded["tick"].get<std::uint64_t>());
    play.step();
    host.wait("step after cold load", [&](const Json& s) { return s["tick"] == loaded["tick"].get<std::uint64_t>() + 1; });
    play.stop();
    host.wait("stop loaded Player", [](const Json& s) { return !s["active"].get<bool>(); });
}

}

int wmain(int argc, wchar_t** argv)
try {
    check(argc >= 2 && argc <= 4, "Expected engine root, optionally a prebuilt project and target preset path");
    const auto root = fs::absolute(argv[1]);
    const auto catalog = maha::modules::load_catalog(root / "modules");
    const auto project = argc >= 3 ? fs::absolute(argv[2]) : root / "out" / ("play-" + maha::kernel::Uuid::generate().str());
    if (argc == 2) {
        maha::commands::create_project(project, root / "presets/action.third_person.toon.preset.json", catalog,
                                       {{"interaction_enabled", true}});
        maha::commands::build_player(project, catalog, "development");
    }
    const auto initial = maha::commands::snapshot_project(project);
    auto candidate = initial.document;
    if (argc != 3) {
        const auto preset = argc == 4 ? fs::absolute(argv[3]) : root / "presets/action.top_down.pbr.preset.json";
        candidate = maha::commands::select_preset(initial.document,
            maha::modules::read_document(preset, maha::modules::DocumentKind::preset));
        candidate["settings"]["combat"]["rules"]["damage"] = 17;
        if (argc == 2) maha::commands::set_module_setting(catalog, candidate, "interaction_enabled", false);
    }
    const auto lock = maha::modules::resolve(catalog, candidate);
    const auto receipt = argc == 3 ? Json::parse(std::ifstream(project / ".maha/build.json")) :
        maha::commands::prepare_action_change(project, catalog, candidate, lock, initial.revision + 1).build;
    fs::path changed_scene;
    if (argc == 2) {
        changed_scene = root / "out" / ("incompatible-" + maha::kernel::Uuid::generate().str());
        maha::commands::create_project(changed_scene, root / "presets/action.third_person.toon.preset.json", catalog);
        const auto path = changed_scene / "primitive.scene.json";
        auto scene = Json::parse(std::ifstream(path));
        scene["entities"].at(0)["components"]["transform"]["translation"][0] = -3.0;
        maha::modules::replace_file_atomically(path, scene.dump());
    }
    if (argc == 2) check_module_state(project, catalog, initial, candidate, lock, receipt);
    const maha::save::TestFolder folder;
    Host host(folder);
    auto& play = host.play;
    check(!play.active() && !play.request_capture(), "Unexpected initial Play state");
    play.start(host.window, project, catalog, initial.revision + 1);
    const auto rejected = host.wait("stale revision", [](const Json& s) { return !s["active"].get<bool>(); });
    check(rejected["mode"] == "error" && rejected["error"].get<std::string>().contains("E_STALE_REVISION"),
        "A stale revision entered Play mode");

    play.start(host.window, project, catalog, initial.revision);
    auto state = host.wait("play", [](const Json& s) { return s["mode"] == "playing" && s["tick"] >= 3; });
    const auto child = host.child(state);
    check(state["player_hp"] > 0 && state["enemy_hp"] > 0 && state["world_epoch"] > 0 &&
        state["player_position"].size() == 3 && state["enemy_position"].size() == 3 &&
        state["player_id"] != state["enemy_id"] && state["gpu"]["submitted_frames"] > 0 &&
        !state["gpu"]["software_adapter"].get<bool>(), "Missing live game or hardware state");
    std::cout << "Playing " << state.dump() << '\n';

    play.pause(true);
    state = host.wait("pause", [](const Json& s) { return s["mode"] == "paused"; });
    const auto paused_tick = state["tick"].get<std::uint64_t>();
    const auto deadline = Clock::now() + 250ms;
    host.wait("stable pause", [&](const Json& current) {
        check(current["gpu"]["submitted_frames"] == state["gpu"]["submitted_frames"], "Paused game redrew an unchanged scene");
        check(current["tick"] == paused_tick && current["player_position"] == state["player_position"] &&
            current["enemy_position"] == state["enemy_position"], "Paused world advanced");
        return Clock::now() >= deadline;
    });
    host.capture(paused_tick);
    host.capture(paused_tick);
    check(host.poll()["gpu"]["submitted_frames"] == state["gpu"]["submitted_frames"], "Paused captures forced new submissions");
    play.step();
    host.wait("one tick", [&](const Json& s) { return s["mode"] == "paused" && s["tick"] == paused_tick + 1; });
    play.step();
    play.step();
    host.wait("two queued steps", [&](const Json& s) { return s["tick"] == paused_tick + 3; });
    host.width = 1500;
    host.height = 900;
    state = host.wait("paused resize", [](const Json& s) { return s["width"] == 1500 && s["height"] == 900; });
    check(host.child(state) == child && state["tick"] == paused_tick + 3, "Resize changed process or tick");
    host.capture(paused_tick + 3);

    host.width = host.height = 0;
    host.wait("hide", [](const Json& s) { return !s["visible"].get<bool>(); });
    check(!(GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE) && !play.request_capture(),
        "Hidden Game panel retained a visible child or accepted capture");
    host.width = 640;
    host.height = 360;
    host.wait("show", [](const Json& s) { return s["visible"].get<bool>() && s["width"] == 640; });
    play.pause(false);
    host.wait("resume", [&](const Json& s) { return s["mode"] == "playing" && s["tick"] >= paused_tick + 6; });
    check_reload(host, project, candidate, lock, receipt, changed_scene);
    play.quick_save();
    host.save_result("saved");
    host.wait("automatic resume after save", [](const Json& s) { return s["mode"] == "playing"; });
    play.pause(true);
    host.wait("save paused", [](const Json& s) { return s["paused"].get<bool>(); });
    play.quick_save();
    const auto saved = host.save_result("saved");
    check(saved["save"]["backup"] == true && saved["save"]["tick"] == saved["tick"] && play.paused(),
        "Second save lost the previous slot or changed pause state");
    const auto game = maha::kernel::Uuid::parse(initial.document.at("project_id").get<std::string>()).value();
    const auto path = folder.game(game) / "save.json";
    const auto envelope = Json::parse(std::ifstream(path));
    check(envelope["game_build"] == receipt["artifact_sha256"] && envelope["game_id"] == game.str() &&
        envelope["modules"].contains(candidate["bindings"]["camera.primary"].get<std::string>()),
        "Save used another project's or pre-reload build identity");
    std::cout << "Isolated slot " << path << '\n';
    const auto replacement = host.child(saved);
    play.stop();
    state = host.wait("stop", [](const Json& s) { return !s["active"].get<bool>(); });
    if (state["mode"] != "stopped" || state["gpu"]["errors"] != 0 || !state.contains("run_log"))
        throw std::runtime_error("Unclean Player exit: " + state.dump());
    check(!IsWindow(child), "Original Player child window survived the switch");
    check(!IsWindow(replacement) && !GetWindow(host.window, GW_CHILD), "Replacement window survived Stop");
    check(fs::is_regular_file(fs::u8path(state.at("run_log").get<std::string>())), "Player run log missing");
    if (argc == 2) {
        check(state.at("render_style").at("provider") == "maha.render.pbr", "Wrong post-activation style");
        const auto& verification = state.at("verification");
        check(verification.at("verified") == true && verification.at("build_id") == receipt.at("build_id")
            && verification.at("revision") == initial.revision + 1, "Stopped Game did not verify the replacement build");
    }
    std::cout << "Stopped " << state.dump() << '\n';
    check_cold_load(folder, project, catalog, initial.revision, path, saved);

    play.start(host.window, project, catalog, initial.revision);
    state = host.wait("new Play", [](const Json& s) { return s["tick"] >= 1; });
    host.width = host.height = 0;
    state = host.wait("hide before second switch", [](const Json& s) { return !s["visible"].get<bool>(); });
    const auto hidden_tick = state.at("tick");
    const auto hidden_swap = [&](const Json& document, const Json& selection, const Json& build) {
        const auto old_pid = state.at("pid");
        play.begin_reload(project, document, selection, build);
        host.wait("hidden preparation", [&](const Json&) { return play.reload_ready() || !play.reloading(); });
        if (!play.reload_ready()) throw std::runtime_error("Hidden reload rejected: " + play.state().dump());
        play.commit_reload();
        state = host.wait("hidden activation", [](const Json& s) {
            return s["mode"] == "playing" && s["reload"]["retiring"] == 0;
        });
        check(!state["visible"].get<bool>() && state["tick"] == hidden_tick && state["pid"] != old_pid &&
            state["camera"] == document["bindings"]["camera.primary"] &&
            !(GetWindowLongPtrW(GetWindow(host.window, GW_CHILD), GWL_STYLE) & WS_VISIBLE),
            "Game advanced, appeared or selected the wrong provider while its tab was hidden");
        std::cout << "Hidden switch to " << state["camera"] << " PID " << state["pid"] << " tick " << hidden_tick << '\n';
    };
    hidden_swap(candidate, lock, receipt);
    hidden_swap(initial.document, maha::modules::resolve(catalog, initial.document),
        Json::parse(std::ifstream(project / ".maha/build.json")));
    host.width = 640;
    host.height = 360;
    state = host.wait("after hidden reload", [&](const Json& s) {
        return s["visible"].get<bool>() && s["tick"] > hidden_tick;
    });
    check(PostMessageW(host.child(state), WM_KEYDOWN, VK_ESCAPE, 0), "Could not deliver Escape");
    state = host.wait("escape", [](const Json& s) { return !s["active"].get<bool>(); });
    check(state["mode"] == "stopped" && !GetWindow(host.window, GW_CHILD), "Escape failed to release the child window");
    const auto final = maha::commands::snapshot_project(project);
    check(initial.revision == final.revision && initial.document == final.document, "Playing mutated the edit world");
    std::cout << "Pass: embedded DX12, stale rejection, pause/step, resize, capture, hide/show, rejected/cancelled reload, "
                 "state transfer, damage, isolated saves, cold load, stop, replay, Escape, nonactivating host\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
