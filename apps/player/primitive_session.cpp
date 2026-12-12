#include "apps/player/primitive_session.hpp"

#include "engine/kernel/fixed_clock.hpp"
#include "engine/platform/win32/window.hpp"
#include "engine/render/dx12_renderer.hpp"
#include "engine/script/runtime.hpp"
#include "engine/world/world.hpp"

#ifdef MAHA_PLAYER_HAS_JOLT
#include "modules/maha.physics.jolt/adapter.hpp"
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <locale>
#include <optional>
#include <sstream>
#include <thread>
#include <type_traits>
#include <utility>

namespace maha::runtime {
namespace {

namespace fs = std::filesystem;
using modules::Json;
using modules::ValidationError;

template<class T>
T require(kernel::Result<T> result)
{
    if (!result) throw ValidationError(result.error().code, result.error().path, result.error().message);
    if constexpr (!std::is_void_v<T>) return std::move(*result);
}

fs::path path_from(const Json& request, std::string_view key, const fs::path& base)
{
    return base / fs::u8path(request.at(key).get<std::string>());
}

std::string string_path(const fs::path& path)
{
    const auto utf8 = path.generic_u8string();
    return {utf8.begin(), utf8.end()};
}

script::ModuleSource movement_source(double speed)
{
    std::ostringstream code;
    code.imbue(std::locale::classic());
    code.precision(17);
    code << "--!strict\n"
         << "local cube = maha.entity(\"10000000-0000-4000-8000-000000000001\")\n"
         << "local movement_speed = " << speed << "\n"
         << "return {\n"
         << "  fixed_update = function(dt: number)\n"
         << "    maha.move(cube, 0, movement_speed * dt, 0)\n"
         << "  end,\n"
         << "}\n";
    return {"primitive_motion", code.str(), "primitive_motion.luau", {}};
}

struct Display {
    platform::Window window;
    render::Dx12Renderer renderer;
    unsigned width;
    unsigned height;
};

Display create_display(bool visible, bool debug)
{
    auto window = require(platform::Window::create(L"MachEngine - Foundation", 960, 640, visible));
    RECT bounds{};
    if (!GetClientRect(static_cast<HWND>(window.native_handle()), &bounds)) {
        throw ValidationError("E_WIN32", "", "Could not read the initial client rectangle");
    }
    const auto width = static_cast<unsigned>(bounds.right - bounds.left);
    const auto height = static_cast<unsigned>(bounds.bottom - bounds.top);
    auto renderer = require(render::Dx12Renderer::create(window.native_handle(), width, height, debug));
    return {std::move(window), std::move(renderer), width, height};
}

bool pump_display(Display& display)
{
    require(display.window.pump());
    if (!display.window.open()) return false;
    for (const auto& event : display.window.take_events()) {
        if (event.kind == platform::EventKind::resized) {
            const bool minimized = IsIconic(static_cast<HWND>(display.window.native_handle()));
            display.width = minimized ? 0 : static_cast<unsigned>(event.width);
            display.height = minimized ? 0 : static_cast<unsigned>(event.height);
            require(display.renderer.resize(display.width, display.height));
        }
    }
    return true;
}

}

Json run_primitive(const Json& request, const fs::path& request_directory, std::span<const std::string> activated)
{
    const auto scene = path_from(request, "scene", request_directory);
    const auto speed = request.value("movement_speed", 1.0);
    const auto revision = request.value("revision", std::uint64_t{});
    const auto tick_limit = request.value("ticks", std::uint64_t{});
    const bool headless = request.value("headless", false);
    const bool debug = request.value("gpu_debug", false);
    const bool capture = request.contains("capture");
    const auto stop_at = (headless || capture) && tick_limit == 0 ? 60 : tick_limit;
    if (!std::isfinite(speed) || speed < 0.01 || speed > 32 || tick_limit > 36000) {
        throw ValidationError("E_SETTINGS", "movement_speed/ticks", "Invalid primitive test settings");
    }
    const auto authoring = require(world::AuthoringWorld::load(scene));
    std::unique_ptr<world::PlayWorld> render_world;
    world::PlayWorld* play = nullptr;
#ifdef MAHA_PLAYER_HAS_JOLT
    physics::Scene physics_scene;
    if (std::ranges::find(activated, "maha.physics.jolt") != activated.end()) {
        require(physics_scene.open_candidate(authoring));
        play = physics_scene.world();
    }
#endif
    if (!play) {
        if (authoring.has_colliders()) {
            throw ValidationError("E_PHYSICS_MODULE", string_path(scene), "Collider scene requires the physics module");
        }
        render_world = authoring.create_play_world();
        play = render_world.get();
    }
    const auto sources = std::array{movement_source(speed)};
    auto script = require(script::Runtime::create(*play, sources, activated));
    require(script->start());

    std::optional<Display> display;
    if (!headless || capture || debug) display.emplace(create_display(!headless, debug));
    kernel::FixedClock clock;
    auto now = platform::monotonic_now();
    Json captured_snapshot;
    while (stop_at == 0 || clock.ticks() < stop_at) {
        if (display && !pump_display(*display)) break;
        std::uint64_t steps = 1;
        if (headless) {
            require(clock.step(1));
        } else {
            const auto current = platform::monotonic_now();
            auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(current - now);
            now = current;
            if (stop_at != 0) {
                const auto remaining = stop_at - clock.ticks();
                const auto budget = std::chrono::nanoseconds(
                    remaining * 1'000'000'000 / kernel::FixedClock::ticks_per_second);
                elapsed = std::min(elapsed, budget);
            }
            steps = require(clock.advance(elapsed));
        }

        for (std::uint64_t index = 0; index < steps; ++index) require(script->fixed_update());
        if (display && display->height && display->width) {
            auto snapshot = require(play->capture(clock.ticks(), revision,
                static_cast<double>(display->width) / display->height));
            require(display->renderer.draw(snapshot, !headless));
            if (capture && captured_snapshot.is_null() && snapshot.tick == stop_at) {
                require(display->renderer.capture_bmp(path_from(request, "capture", request_directory)));
                auto draws = Json::array();
                for (const auto& draw : snapshot.draws) {
                    draws.push_back({{"mesh", draw.mesh}, {"world", draw.world.rows}, {"color", draw.color}});
                }
                captured_snapshot = {{"tick", snapshot.tick}, {"world_epoch", snapshot.world_epoch},
                    {"project_revision", snapshot.project_revision}, {"view_projection", snapshot.view_projection.rows},
                    {"draws", std::move(draws)}};
            }
        } else if (!headless) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
    }

    if (capture && captured_snapshot.is_null()) throw ValidationError("E_CAPTURE", "", "No matching frame could be captured");
    const auto state = play->state(clock.ticks(), revision);
    require(script->stop());
    Json result = {{"ticks", clock.ticks()}, {"movement_speed", speed}, {"state", state},
                   {"scene", string_path(scene)}};
    if (display) {
        require(display->renderer.wait_idle());
        const auto errors = display->renderer.validation_errors();
        const auto stats = display->renderer.stats();
        result["gpu"] = {{"adapter", stats.adapter}, {"submitted_frames", stats.submitted_frames},
                         {"debug_layer", stats.debug_layer}, {"errors", errors.size()}};
        if (!errors.empty()) throw ValidationError(errors.front().code, errors.front().path, errors.front().message);
    }
    if (capture) {
        result["capture"] = string_path(path_from(request, "capture", request_directory));
        result["capture_tick"] = captured_snapshot.at("tick");
        result["render_snapshot"] = std::move(captured_snapshot);
    }
    return result;
}

}
