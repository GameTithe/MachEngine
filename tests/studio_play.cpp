#include "apps/studio/play_session.hpp"
#include "engine/commands/launch.hpp"
#include "engine/commands/project.hpp"
#include "engine/kernel/kernel.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <chrono>
#include <cstring>
#include <filesystem>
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
    HWND window = CreateWindowExW(0, L"STATIC", L"Studio game test", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        0, 0, 1800, 1100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    int width{640}, height{360};
    maha::studio::PlaySession play;

    Host() { check(window != nullptr, "Could not create Studio test window"); }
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
        return play.state();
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

}

int wmain(int argc, wchar_t** argv)
try {
    check(argc == 2 || argc == 3, "Expected engine root and optionally a prebuilt action project");
    const auto root = fs::absolute(argv[1]);
    const auto catalog = maha::modules::load_catalog(root / "modules");
    const auto project = argc == 3 ? fs::absolute(argv[2]) : root / "out" / ("play-" + maha::kernel::Uuid::generate().str());
    if (argc == 2) {
        maha::commands::create_project(project, root / "presets/action.third_person.toon.preset.json", catalog);
        maha::commands::build_player(project, catalog, "development");
    }
    const auto initial = maha::commands::snapshot_project(project);
    Host host;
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
        check(current["tick"] == paused_tick && current["player_position"] == state["player_position"] &&
            current["enemy_position"] == state["enemy_position"], "Paused world advanced");
        return Clock::now() >= deadline;
    });
    host.capture(paused_tick);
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
    play.focus();
    host.wait("show", [](const Json& s) { return s["visible"].get<bool>() && s["width"] == 640; });
    play.pause(false);
    host.wait("resume", [&](const Json& s) { return s["mode"] == "playing" && s["tick"] >= paused_tick + 6; });
    play.stop();
    state = host.wait("stop", [](const Json& s) { return !s["active"].get<bool>(); });
    check(state["mode"] == "stopped" && !IsWindow(child) && state["gpu"]["errors"] == 0 &&
        fs::is_regular_file(fs::u8path(state.at("run_log").get<std::string>())), "Unclean Player exit");
    std::cout << "Stopped " << state.dump() << '\n';

    play.start(host.window, project, catalog, initial.revision);
    state = host.wait("new Play", [](const Json& s) { return s["tick"] >= 1; });
    check(PostMessageW(host.child(state), WM_KEYDOWN, VK_ESCAPE, 0), "Could not deliver Escape");
    state = host.wait("escape", [](const Json& s) { return !s["active"].get<bool>(); });
    check(state["mode"] == "stopped" && !GetWindow(host.window, GW_CHILD), "Escape failed to release the child window");
    const auto final = maha::commands::snapshot_project(project);
    check(initial.revision == final.revision && initial.document == final.document, "Playing mutated the edit world");
    std::cout << "Pass: stale rejection, embedded DX12, pause, step, resize, capture, hide/show, resume, stop, replay, Escape\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
