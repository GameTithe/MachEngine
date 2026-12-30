#include "apps/player/primitive_session.hpp"
#include "apps/player/frame_timing.hpp"
#include "apps/player/asset_render_session.hpp"
#include "apps/player/scene_style.hpp"
#ifdef MAHA_DEVELOPMENT_OVERLAY
#include "apps/player/benchmark.hpp"
#endif
#ifdef MAHA_PLAYER_HAS_ARENA
#include "apps/player/arena_round.hpp"
#ifdef MAHA_PLAYER_HAS_SWITCH
#include "modules/maha.interaction.switch/switch.hpp"
#endif
#endif

#include "engine/kernel/fixed_clock.hpp"
#include "engine/platform/win32/window.hpp"
#include "engine/render/dx12_renderer.hpp"
#include "engine/script/runtime.hpp"
#include "engine/world/world.hpp"
#ifdef MAHA_PLAYER_HAS_VFX
#include "engine/vfx/session.hpp"
#endif

#ifdef MAHA_PLAYER_HAS_NAVIGATION
#include "modules/maha.navigation.grid/grid.hpp"
#endif

#ifdef MAHA_PLAYER_HAS_MELEE
#include "apps/player/combat_session.hpp"
#include "apps/player/gameplay_slash.hpp"
#endif

#ifdef MAHA_PLAYER_HAS_JOLT
#include "modules/maha.physics.jolt/adapter.hpp"
#endif

#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
#include "apps/player/render_motion.hpp"
#include "engine/camera/view.hpp"
#include "engine/input/actions.hpp"
#include "modules/maha.move.character/motor.hpp"
#endif

#ifdef MAHA_PLAYER_HAS_FIRST_PERSON
#include "modules/maha.camera.first_person/first_person.hpp"
#endif
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
#include "modules/maha.presentation.character/presentation.hpp"
#endif
#ifdef MAHA_PLAYER_HAS_THIRD_PERSON
#include "modules/maha.camera.third_person/third_person.hpp"
#endif
#ifdef MAHA_PLAYER_HAS_TOP_DOWN
#include "modules/maha.camera.top_down/top_down.hpp"
#endif
#ifdef MAHA_PLAYER_HAS_CAMERA_RAY
#include "modules/maha.aim.camera_ray/camera_ray.hpp"
#endif
#ifdef MAHA_PLAYER_HAS_CURSOR_GROUND
#include "modules/maha.aim.cursor_ground/cursor_ground.hpp"
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#if defined(MAHA_DEVELOPMENT_OVERLAY) && defined(MAHA_PLAYER_HAS_ARENA)
#define MAHA_STUDIO_PLAYER
#include "apps/player/studio_view.hpp"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace maha::runtime {
namespace {

namespace fs = std::filesystem;
using modules::Json;
using modules::ValidationError;

constexpr std::string_view movement_cube = "10000000-0000-4000-8000-000000000001";

FrameRate player_rate()
{
    wchar_t value[8]{};
    const auto length = GetEnvironmentVariableW(L"MAHA_PLAYER_FPS", value, 8);
    return length < 8 ? FrameRate::parse({value, length}) : FrameRate{};
}

// Wait before polling input. Carry short overshoots forward without replaying missed frames.
class FramePacer {
    using Clock = std::chrono::steady_clock;
    std::chrono::nanoseconds interval_;
    Clock::time_point deadline_;
    std::unique_ptr<void, decltype(&CloseHandle)> timer_{nullptr, CloseHandle};
public:
    explicit FramePacer(FrameRate rate) : interval_(rate.interval())
    {
        if (interval_.count()) timer_.reset(CreateWaitableTimerExW(nullptr, nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE));
        deadline_ = Clock::now();
    }

    void wait()
    {
        if (!interval_.count()) return;
        auto now = Clock::now();
        while (now < deadline_) {
            LARGE_INTEGER due{};
            due.QuadPart = -std::chrono::ceil<std::chrono::duration<long long, std::ratio<1, 10000000>>>(deadline_ - now).count();
            if (!timer_ || !SetWaitableTimer(timer_.get(), &due, 0, nullptr, nullptr, FALSE) ||
                WaitForSingleObject(timer_.get(), INFINITE) != WAIT_OBJECT_0) {
                std::this_thread::sleep_until(deadline_);
            }
            now = Clock::now();
        }
        if (now - deadline_ >= interval_) deadline_ = now;
        deadline_ += interval_;
    }
};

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
         << "local cube = maha.entity(\"" << movement_cube << "\")\n"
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
    PendingResize resize;
    bool presented{};
};

Display create_display(bool visible, bool debug, std::wstring_view title, [[maybe_unused]] bool benchmark, bool software_dx12,
                       [[maybe_unused]] void* parent = nullptr)
{
#ifdef MAHA_DEVELOPMENT_OVERLAY
    auto window = benchmark ? require(platform::Window::create_client(title, Benchmark::width, Benchmark::height))
                            : require(platform::Window::create(title, 960, 640, visible && !parent, parent));
#else
    auto window = require(platform::Window::create(title, 960, 640, visible));
#endif
    RECT bounds{};
    if (!GetClientRect(static_cast<HWND>(window.native_handle()), &bounds)) {
        throw ValidationError("E_WIN32", "", "Could not read the initial client rectangle");
    }
    const auto width = static_cast<unsigned>(bounds.right - bounds.left);
    const auto height = static_cast<unsigned>(bounds.bottom - bounds.top);
    auto renderer = require(render::Dx12Renderer::create(window.native_handle(), width, height, debug, {}, software_dx12));
    return {std::move(window), std::move(renderer), width, height, {}};
}

bool pump_display(Display& display, bool realtime)
{
    require(display.window.pump());
    if (!display.window.open()) return false;
    const auto now = platform::monotonic_now();
    const auto events = display.window.take_events();
    const auto latest = std::ranges::find(events.rbegin(), events.rend(), platform::EventKind::resized,
                                          &platform::WindowEvent::kind);
    if (latest != events.rend()) {
        const bool minimized = IsIconic(static_cast<HWND>(display.window.native_handle()));
        const bool defer = realtime && display.presented && display.width && display.height;
        display.resize.request(minimized ? 0 : latest->width, minimized ? 0 : latest->height, now, defer);
    }
    if (const auto target = display.resize.take(now)) {
        const auto [width, height] = *target;
        if (width != display.width || height != display.height) {
            require(display.renderer.resize(width, height));
            display.width = width;
            display.height = height;
        }
    }
    return true;
}

#if defined(MAHA_PLAYER_HAS_VFX) && defined(MAHA_PLAYER_HAS_MELEE)
void trigger_effects(vfx::Session& effects, const world::PlayWorld& world, std::span<const combat::Event> events,
                     const kernel::Uuid& player, const std::optional<contracts::AimIntent>& aim,
                     bool slash, double facing)
{
    const auto feet = [&](const kernel::Uuid& entity) {
        const auto transform = require(world.world_transform(require(world.resolve(entity))));
        const auto& origin = transform.rows[3];
        return kernel::Vec3{origin[0], origin[1], origin[2]};
    };
    if (slash) effects.trigger("player_slash", feet(player), facing);
    for (const auto& event : events) {
        const auto source = feet(event.source);
        const auto origin = event.target ? feet(*event.target) : source;
        const auto target = event.target ? origin : feet(player);
        kernel::Vec3 direction{target.x - source.x, target.y - source.y, 0};
        if (!event.target && event.source == player && aim && aim->ray)
            direction = aim->ray->unit_direction;
        const double yaw = std::hypot(direction.x, direction.y) > 1e-6 ? std::atan2(direction.y, direction.x) : 0.;
        effects.trigger(combat::event_name(event.kind), origin, yaw);
        if (event.source == player)
            effects.trigger("player_" + std::string(combat::event_name(event.kind)), origin, event.target ? yaw : facing);
    }
}
#endif

Json captured_render_snapshot(const contracts::RenderSnapshot& snapshot,
    const std::optional<contracts::ActorRenderPose>& active_pose)
{
    auto draws = Json::array();
    for (const auto& draw : snapshot.draws) {
        draws.push_back({{"mesh", draw.mesh}, {"world", draw.world.rows}, {"color", draw.color}});
    }
    auto result = Json{{"tick", snapshot.tick}, {"world_epoch", snapshot.world_epoch},
        {"project_revision", snapshot.project_revision}, {"view_projection", snapshot.view_projection.rows}, {"draws", std::move(draws)}};
    if (!snapshot.mesh_draws.empty()) {
        auto imported = Json::array();
        for (const auto& draw : snapshot.mesh_draws) {
            Json item{{"content_id", draw.asset->content_id}, {"primitive", draw.primitive},
                {"world", draw.world.rows}, {"palette_joints", draw.pose ? draw.pose->joint_palette.size() : 0}};
            if (draw.entity) item["entity"] = draw.entity->str();
            if (draw.cooked_node) item["cooked_node"] = *draw.cooked_node;
            item["visible"] = draw.visible;
            item["casts_shadow"] = draw.casts_shadow;
            item["world_outline"] = draw.world_outline;
            if (draw.pose) item["pose_source"] = active_pose && active_pose->pose == draw.pose ? "animation" : "bind";
            imported.push_back(std::move(item));
        }
        result["mesh_draws"] = std::move(imported);
    }
    return result;
}

#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR

struct CharacterKey {
    std::string_view name;
    int virtual_key;
    std::string_view action;
    std::array<double, 2> weight;
    std::string_view arrow{};
    int arrow_key{};

    std::string_view control(bool arrows) const { return arrows && arrow_key ? arrow : name; }
    int code(bool arrows) const { return arrows && arrow_key ? arrow_key : virtual_key; }
};

constexpr std::array character_keys{
    CharacterKey{"W", 'W', "move", {1, 0}, "UP", VK_UP},
    CharacterKey{"A", 'A', "move", {0, -1}, "LEFT", VK_LEFT},
    CharacterKey{"S", 'S', "move", {-1, 0}, "DOWN", VK_DOWN},
    CharacterKey{"D", 'D', "move", {0, 1}, "RIGHT", VK_RIGHT},
    CharacterKey{"SPACE", VK_SPACE, "dodge", {1, 0}},
    CharacterKey{"E", 'E', "interact", {1, 0}},
};

struct ReplayKey {
    std::uint64_t tick;
    std::string_view key;
    bool down;
    std::optional<contracts::AxisPair> cursor_uv;
    double delta{};
};

std::vector<ReplayKey> read_character_replay(const Json& replay, bool arena)
{
    constexpr auto setting = "/settings/character_replay";
    if (!replay.is_array() || replay.size() > 36000) {
        throw ValidationError("E_INPUT_REPLAY", setting, "Expected at most 36000 character replay events");
    }
    std::vector<ReplayKey> events;
    events.reserve(replay.size());
    std::uint64_t previous_tick = 0;
    for (const auto& event : replay) {
        if (!event.is_object() || !event.contains("tick") || !event["tick"].is_number_unsigned()
            || !event.contains("key") || !event["key"].is_string()) {
            throw ValidationError("E_INPUT_REPLAY", setting, "Expected a tick and key for every replay event");
        }
        const auto tick = event["tick"].get<std::uint64_t>();
        if (tick == 0 || tick > 36000 || tick < previous_tick) {
            throw ValidationError("E_INPUT_REPLAY", setting, "Replay ticks must be valid and nondecreasing");
        }
        const auto& control = event["key"].get_ref<const std::string&>();
        previous_tick = tick;
        if (control == "DX" || control == "DY") {
            const auto delta = event.find("delta");
            if (event.size() != 3 || delta == event.end() || !delta->is_number() ||
                !std::isfinite(delta->get<double>()) || std::abs(delta->get<double>()) > 4096) {
                throw ValidationError("E_INPUT_REPLAY", setting, "Mouse replay requires a signed delta within 4096 pixels");
            }
            events.push_back({tick, control == "DX" ? "DX" : "DY", false, {}, delta->get<double>()});
            continue;
        }
        if (!event.contains("down") || !event["down"].is_boolean()) {
            throw ValidationError("E_INPUT_REPLAY", setting, "Keyboard and button replay require a down state");
        }
        const bool down = event["down"].get<bool>();
        if (control == "LEFT") {
            const auto uv = event.find("viewport_uv");
            if (event.size() != 4 || uv == event.end() || !uv->is_array() || uv->size() != 2 ||
                !(*uv)[0].is_number() || !(*uv)[1].is_number()) {
                throw ValidationError("E_INPUT_REPLAY", setting, "Mouse clicks require two viewport fractions");
            }
            const contracts::AxisPair point{(*uv)[0].get<double>(), (*uv)[1].get<double>()};
            if (!(point.x >= 0 && point.x < 1 && point.y >= 0 && point.y < 1)) {
                throw ValidationError("E_INPUT_REPLAY", setting, "Mouse click fractions must be within [0, 1)");
            }
            events.push_back({tick, "LEFT", down, point});
        } else if (arena && control == "R" && event.size() == 3) {
            events.push_back({tick, "R", down, {}});
        } else if ((control == "ZOOM_IN" || control == "ZOOM_OUT") && event.size() == 3) {
            events.push_back({tick, control == "ZOOM_IN" ? "ZOOM_IN" : "ZOOM_OUT", down, {}});
        } else if (control == "UI_CAPTURE" || control == "FOCUS") {
            if (event.size() != 3) throw ValidationError("E_INPUT_REPLAY", setting, "Invalid input context replay event");
            events.push_back({tick, control == "FOCUS" ? "FOCUS" : "UI_CAPTURE", down, {}});
        } else {
            // LEFT already names a mouse click on existing replay tapes.
            std::string_view physical = control;
            constexpr std::string_view prefix = "ARROW_";
            const bool arrow = physical.starts_with(prefix);
            if (arrow) physical.remove_prefix(prefix.size());
            const auto key = std::ranges::find(character_keys, physical, arrow ? &CharacterKey::arrow : &CharacterKey::name);
            if (event.size() != 3 || physical.empty() || key == character_keys.end()) {
                throw ValidationError("E_INPUT_REPLAY", setting, "Invalid keyboard replay event");
            }
            events.push_back({tick, key->control(arrow), down, {}});
        }
    }
    return events;
}

std::string_view ground_state_name(contracts::movement::GroundState state)
{
    using enum contracts::movement::GroundState;
    switch (state) {
    case on_ground: return "on_ground";
    case on_steep_ground: return "on_steep_ground";
    case not_supported: return "not_supported";
    case in_air: return "in_air";
    }
    throw ValidationError("E_PHYSICS_STATE", "ground_state", "Unknown character ground state");
}

Json vector_json(kernel::Vec3 value)
{
    return Json::array({value.x, value.y, value.z});
}

struct CharacterOptions {
    double camera_distance{4};
    double rotation_speed{1};
    bool arrows{};
    bool movement_aim{};

    static CharacterOptions read(const Json& request)
    {
        const auto options = request.find("module_settings");
        if (options == request.end()) return {};
        if (!options->is_object())
            throw ValidationError("E_SETTINGS", "/module_settings", "Expected an object");
        const auto number = [&](const char* key, double minimum, double maximum, double& target) {
            const auto value = options->find(key);
            if (value == options->end()) return;
            if (!value->is_number() || !std::isfinite(value->get<double>()) ||
                value->get<double>() < minimum || value->get<double>() > maximum)
                throw ValidationError("E_SETTINGS", std::string("/module_settings/") + key, "Camera setting out of range");
            target = value->get<double>();
        };
        const auto alternate = [&](const char* key, const char* standard, const char* other) {
            const auto value = options->find(key);
            if (value == options->end() || *value == standard) return false;
            if (*value == other) return true;
            throw ValidationError("E_SETTINGS", std::string("/module_settings/") + key, "Unknown input option");
        };
        CharacterOptions result;
        number("camera_distance", 1, 12, result.camera_distance);
        number("rotation_speed", 0.1, 5, result.rotation_speed);
        result.arrows = alternate("movement_mode", "wasd", "arrows");
        result.movement_aim = alternate("aim_mode", "auto", "movement");
        return result;
    }
};

struct CharacterSession {
    CharacterSession(const world::AuthoringWorld& authored, const modules::ModuleHost& host,
                     const Json& bindings, const Json& request, double speed, std::optional<kernel::Uuid> opponent = {},
                     std::uint64_t completed_tick = 0)
        : options(CharacterOptions::read(request)), arena(opponent.has_value())
    {
        const auto actors = require(authored.character_motors());
        const auto binding = bindings.find("control.player");
        if (binding == bindings.end()) {
            throw ValidationError("E_CONTROL_PROVIDER", "/bindings/control.player", "A character session requires a control binding");
        }
        provider = binding->at("provider").get<std::string>();
        if (const auto selected = bindings.find("camera.primary"); selected != bindings.end()) {
            camera_provider = selected->at("provider").get<std::string>();
        }
        if (const auto selected = bindings.find("aim.player"); selected != bindings.end()) {
            aim_provider = selected->at("provider").get<std::string>();
        }
#ifdef MAHA_PLAYER_HAS_THIRD_PERSON
        if (camera_provider == "maha.camera.third_person") {
            camera::ThirdPersonSettings settings;
            settings.arm_length_m = options.camera_distance;
            if (arena) {
                settings.pivot_offset_m = {0, 0.75, 1.4};
                orientation.pitch_rad = 0.22;
            }
            orbit = camera::ThirdPersonCamera(settings);
        }
#endif
        const auto playable = std::ranges::find_if(actors, [&](const auto& entry) { return entry.entity != opponent; });
        if (playable == actors.end()) {
            throw ValidationError("E_ARENA_CONFIG", "/settings/arena", "A player character is required");
        }
        player = playable->entity;
        const std::array scopes{input::ControlScope{player, provider, speed, true}};
        require(controls.replace(host, scopes));
        auto bindings_json = Json::array();
        for (const auto& key : character_keys) {
            bindings_json.push_back({{"device", "keyboard"}, {"control", key.control(options.arrows)},
                                     {"action", key.action}, {"weight", key.weight}});
        }
        bindings_json.push_back({{"device", "mouse"}, {"control", "DX"}, {"action", "look"}, {"weight", {1, 0}}});
        bindings_json.push_back({{"device", "mouse"}, {"control", "DY"}, {"action", "look"}, {"weight", {0, 1}}});
        bindings_json.push_back({{"device", "mouse"}, {"control", "LEFT"}, {"action", "attack"}, {"weight", {1, 0}}});
        require(actions.configure(host, {{"schema_version", 1}, {"move_dead_zone", 0}, {"look_dead_zone", 0},
            {"mouse_rad_per_pixel", 0.005 * options.rotation_speed}, {"pad_rad_per_second", 0}, {"bindings", std::move(bindings_json)}}));
        if (request.contains("character_replay")) {
            if (!request.value("headless", false)) {
                throw ValidationError("E_INPUT_REPLAY", "/settings/character_replay", "Character replay requires a headless session");
            }
            replay = read_character_replay(request.at("character_replay"), arena);
        }
        require(motor.open_candidate(authored, completed_tick));
        actor = require(motor.world()->resolve(player));
        require(motor.set_control_owner(actor, host.owner_of(provider)));
#ifdef MAHA_PLAYER_HAS_MELEE
        if (request.contains("combat") && request.at("combat").contains("gameplay")) {
            const auto& source = request.at("combat").at("gameplay");
            if (!source.is_string()) throw ValidationError("E_SCRIPT_TYPE", "gameplay.luau", "Expected gameplay source");
            logic = require(script::Runtime::create_gameplay(*motor.world(), source.get_ref<const std::string&>()));
        }
#endif
    }

    bool record_pointer(contracts::AxisPair pixel, std::uint32_t width, std::uint32_t height)
    {
        if (!displayed_view || displayed_view->width != width || displayed_view->height != height
            || !(pixel.x >= 0 && pixel.y >= 0 && pixel.x < width && pixel.y < height)) return false;
        require(actions.record_cursor({displayed_view->id, pixel}));
        return true;
    }

    bool poll_pointer(HWND window, std::uint32_t width, std::uint32_t height)
    {
        bool pressed = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
#ifdef MAHA_STUDIO_PLAYER
        if (pressed && (GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD)) {
            POINT cursor{};
            pressed = GetCursorPos(&cursor) && WindowFromPoint(cursor) == window;
        }
#endif
        require(actions.push(input::Device::mouse, "LEFT", pressed ? 1.0 : 0.0));
#ifdef MAHA_PLAYER_HAS_TOP_DOWN
        if (camera_provider == camera::top_down_module) {
            if ((GetAsyncKeyState(VK_ADD) & 0x8000) != 0) zoom_m -= 0.1;
            if ((GetAsyncKeyState(VK_SUBTRACT) & 0x8000) != 0) zoom_m += 0.1;
            POINT pixel{};
            RECT client{};
            if (GetCursorPos(&pixel) && ScreenToClient(window, &pixel) && GetClientRect(window, &client)
                && client.right > 0 && client.bottom > 0) {
                // During a live resize the displayed view still uses the previous buffer dimensions.
                return record_pointer({double(pixel.x) * width / client.right, double(pixel.y) * height / client.bottom},
                                      width, height);
            }
        }
#endif
        return false;
    }

    bool uses_relative_mouse() const
    {
        return camera_provider == "maha.camera.first_person" || camera_provider == "maha.camera.third_person";
    }

    void update_camera(const modules::ModuleHost& host, const input::ActionFrame& frame,
                       const contracts::LookIntent& look, std::uint32_t width, std::uint32_t height,
                       kernel::Vec3 movement = {})
    {
#ifdef MAHA_PLAYER_HAS_MELEE
        combat_aim.reset();
#endif
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
        owner_head_view.reset();
#endif
        if (camera_provider.empty()) return;
        Json details = Json::object();
        std::optional<contracts::AimRay> aim_ray;
#ifdef MAHA_PLAYER_HAS_FIRST_PERSON
        if (camera_provider == camera::first_person_module) {
            auto first = require(camera::make_first_person_view(host, motor, actor, look, {}, frame.tick, width, height));
            details["owner_head_visibility"] = {{"hide_head_for_owner", first.visibility.hide_head_for_owner},
                {"show_head_in_world", first.visibility.show_head_in_world},
                {"cast_head_shadow", first.visibility.cast_head_shadow}};
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
            owner_head_view = presentation::OwnerHeadView{player, first.visibility.target, first.visibility.view_id,
                first.visibility.hide_head_for_owner, first.visibility.show_head_in_world, first.visibility.cast_head_shadow};
#endif
            camera_view = std::move(first.view);
        } else
#endif
#ifdef MAHA_PLAYER_HAS_THIRD_PERSON
        if (camera_provider == "maha.camera.third_person") {
            auto third = require(orbit.update(host, motor, actor, look, frame.tick, width, height));
            details["arm_length_m"] = third.arm_length_m;
            camera_obstructed = third.obstruction.has_value();
            if (third.obstruction) {
                details["obstruction"] = {{"distance_m", third.obstruction->distance},
                    {"point_m", vector_json(third.obstruction->position)}, {"normal", vector_json(third.obstruction->normal)}};
            }
            camera_view = std::move(third.view);
        } else
#endif
#ifdef MAHA_PLAYER_HAS_TOP_DOWN
        if (camera_provider == camera::top_down_module) {
            auto top = require(camera::make_top_down_view(host, motor, actor, look, {}, zoom_m, frame.tick, width, height));
            zoom_m = top.distance_m;
            details["zoom_distance_m"] = zoom_m;
            camera_view = std::move(top.view);
        } else
#endif
        {
            throw ValidationError("E_CAMERA_PROVIDER", "/bindings/camera.primary", "Unsupported selected camera provider");
        }
        // Use the control's world-space intent so a collision cannot reverse the requested heading.
        loadout_yaw = look.yaw_rad;
        const auto speed = options.movement_aim ? std::hypot(movement.x, movement.y) : 0.0;
        aiming_along_move = frame.focused && !frame.ui_capture && !aim_provider.empty() && speed > 1e-6;
        interaction_yaw.reset();
        if (interact_pressed && uses_relative_mouse()) interaction_yaw = look.yaw_rad;
        if (aiming_along_move) {
            loadout_yaw = std::atan2(movement.y, movement.x);
            if (interact_pressed) interaction_yaw = std::atan2(movement.y, movement.x);
            aim_ray = contracts::AimRay{require(motor.state(actor)).foot_position,
                                       {movement.x / speed, movement.y / speed, 0}};
            const auto view_id = camera_view->sample.id;
            details["aim_view_id"] = view_id;
            details["attack_requested"] = frame.attack.pressed;
#ifdef MAHA_PLAYER_HAS_MELEE
            combat_aim = contracts::AimIntent{look.owner, view_id, aim_ray, frame.attack.pressed};
#endif
        }
#ifdef MAHA_PLAYER_HAS_CURSOR_GROUND
        if (!aiming_along_move && aim_provider == "maha.aim.cursor_ground") {
            const auto aim = require(aim::cursor_ground_aim(host, motor, actor, look.owner, frame,
                displayed_view ? &*displayed_view : nullptr, {}, previous_ground_point));
            if (aim.point_m) {
                previous_ground_point = aim.point_m;
                const auto feet = require(motor.state(actor)).foot_position;
                loadout_yaw = std::atan2(aim.point_m->y - feet.y, aim.point_m->x - feet.x);
            }
            aim_ray = aim.intent.ray;
            if (interact_pressed && aim_ray) {
                // A vertical switch face is a valid pointer target even when ground aiming rejects it.
                auto point = aim.point_m;
                if (!point || aim.using_previous) {
                    const auto hit = require(motor.queries()->raycast(aim_ray->origin_m, aim_ray->unit_direction,
                        maha::aim::CursorGroundSettings{}.max_distance_m, {contracts::physics::camera_layers, actor}));
                    point.reset();
                    if (hit) point = hit->position;
                }
                if (point) {
                    const auto feet = require(motor.state(actor)).foot_position;
                    const auto dx = point->x - feet.x;
                    const auto dy = point->y - feet.y;
                    if (std::hypot(dx, dy) > 1e-6) interaction_yaw = std::atan2(dy, dx);
                }
            }
#ifdef MAHA_PLAYER_HAS_MELEE
            if (aim.intent.attack_requested && aim.point_m) {
                combat_aim = combat::aim_at_ground(aim.intent, require(motor.state(actor)).foot_position, *aim.point_m);
            }
#endif
            details["aim_view_id"] = aim.intent.view_sample_id;
            details["aim_point_m"] = aim.point_m ? vector_json(*aim.point_m) : Json(nullptr);
            details["attack_requested"] = aim.intent.attack_requested;
            details["ground_query"] = frame.ui_capture ? "ui_capture" : !aim.intent.ray ? "not_sampled"
                : aim.point_m && !aim.using_previous ? "hit" : "miss";
            details["using_previous"] = aim.using_previous;
            if (frame.cursor) {
                details["cursor_px"] = Json::array({frame.cursor->pixel.x, frame.cursor->pixel.y});
            }
        }
#endif
#ifdef MAHA_PLAYER_HAS_CAMERA_RAY
        if (!aiming_along_move && aim_provider == "maha.aim.camera_ray") {
            aim_ray = require(aim::center_view_ray(host, camera_view->sample));
            details["aim_view_id"] = camera_view->sample.id;
            details["attack_requested"] = frame.focused && !frame.ui_capture && frame.attack.pressed;
#ifdef MAHA_PLAYER_HAS_MELEE
            combat_aim = contracts::AimIntent{look.owner, camera_view->sample.id, aim_ray,
                frame.focused && !frame.ui_capture && frame.attack.pressed};
#endif
        }
#endif
        const auto& view = camera_view->description;
        details["provider"] = camera_provider;
        details["view_id"] = view.view_id;
        details["position_m"] = vector_json(view.position_m);
        if (aim_ray) {
            details["aim_ray"] = {{"origin_m", vector_json(aim_ray->origin_m)},
                                  {"unit_direction", vector_json(aim_ray->unit_direction)}};
        }
        camera_output = std::move(details);
    }

#ifdef MAHA_PLAYER_HAS_MELEE
    gameplay::Decision evaluate_input(const CombatSession& session, const input::ActionFrame& input)
    {
        const auto roster = session.fighters();
        const auto self = std::ranges::find(roster, player, &combat::Status::entity);
        if (self == roster.end() || !self->health || !input.focused || input.ui_capture) return {};
        const auto remaining = self->cooldown_until > input.tick ? self->cooldown_until - input.tick : 0;
        ++decisions;
        return require(logic->gameplay_update({input.tick, self->health, remaining, input.move.x, input.move.y,
            input.attack.pressed, input.attack.held, input.dodge.pressed, input.interact.pressed}));
    }
#endif

    void step(const modules::ModuleHost& host, std::uint64_t tick, platform::Window* display_window,
              std::uint32_t width, std::uint32_t height, std::span<const contracts::MoveIntent> scripted,
#ifdef MAHA_PLAYER_HAS_MELEE
              CombatSession* session,
#endif
              bool movement_enabled = true, std::string_view automated_move = {})
    {
        restart_pressed = false;
        const auto restart_key = [&](bool down) {
            if (down && !restart_held) restart_pressed = true;
            restart_held = down;
        };
        const auto keyboard = [&](std::string_view key, bool down) {
            // Context loss clears the mapper's buttons, but holding E must not create another press.
            if (key == "E") {
                if (interact_held == down) return;
                interact_held = down;
            }
            require(actions.push(input::Device::keyboard, key, down ? 1.0 : 0.0));
        };
        bool cursor_in_view = false;
        if (!automated_move.empty()) {
            actions.set_context(true, false);
            for (const auto& key : character_keys) {
                keyboard(key.control(options.arrows), key.name == automated_move);
            }
        } else if (replay) {
            while (next_event < replay->size() && (*replay)[next_event].tick == tick) {
                const auto& event = (*replay)[next_event++];
                if (event.cursor_uv) {
                    require(actions.push(input::Device::mouse, event.key, event.down ? 1.0 : 0.0));
                    cursor_in_view = record_pointer({event.cursor_uv->x * width, event.cursor_uv->y * height}, width, height);
                } else if (event.key == "R") {
                    restart_key(event.down);
                } else if (event.key == "UI_CAPTURE" || event.key == "FOCUS") {
                    if (event.key == "FOCUS") replay_focused = event.down;
                    else replay_capture = event.down;
                    actions.set_context(replay_focused, replay_capture);
                } else if (event.key == "ZOOM_IN") {
                    zoom_in_held = event.down;
                } else if (event.key == "ZOOM_OUT") {
                    zoom_out_held = event.down;
                } else if (event.key == "DX" || event.key == "DY") {
                    require(actions.push(input::Device::mouse, event.key, event.delta));
                } else {
                    keyboard(event.key, event.down);
                }
            }
            if (camera_provider == "maha.camera.top_down") {
                zoom_m += (static_cast<int>(zoom_out_held) - static_cast<int>(zoom_in_held)) * 0.1;
            }
#ifdef MAHA_PLAYER_HAS_MELEE
        } else if (logic && !display_window) {
            // Headless candidate validation must exercise the callback even without a replay.
            actions.set_context(true, false);
#endif
        } else {
            const auto window = display_window ? static_cast<HWND>(display_window->native_handle()) : nullptr;
            const bool focused = window && GetForegroundWindow() == GetAncestor(window, GA_ROOT)
                && GetFocus() == window && IsWindowVisible(window);
            actions.set_context(focused, false);
            if (!focused) interact_held = true;
            if (arena) restart_key(focused && (GetAsyncKeyState('R') & 0x8000) != 0);
            if (focused) {
                for (const auto& key : character_keys) {
                    const bool down = (GetAsyncKeyState(key.code(options.arrows)) & 0x8000) != 0;
                    keyboard(key.control(options.arrows), down);
                }
                if (uses_relative_mouse()) {
                    const auto mouse = display_window->take_relative_mouse();
                    require(actions.push(input::Device::mouse, "DX", mouse.x));
                    require(actions.push(input::Device::mouse, "DY", mouse.y));
                }
                if (!camera_provider.empty()) cursor_in_view = poll_pointer(window, width, height);
            }
        }

        auto frame = require(actions.next_tick(tick));
        interact_pressed = movement_enabled && frame.focused && !frame.ui_capture && frame.interact.pressed;
        if (!cursor_in_view) frame.cursor.reset();
#ifdef MAHA_PLAYER_HAS_MELEE
        bool trigger_slash = false;
        if (logic && session && movement_enabled) {
            const auto decision = evaluate_input(*session, frame);
            frame.attack.pressed = decision.attack;
            frame.dodge.pressed = decision.dash;
            speed_scale = decision.speed_scale;
            trigger_slash = decision.slash;
        }
#endif
        const auto intents = require(controls.evaluate(host, player, frame, orientation));
        orientation = {intents.look.yaw_rad, intents.look.pitch_rad};
        auto intent = intents.move;
#ifdef MAHA_PLAYER_HAS_MELEE
        intent.velocity_mps.x *= speed_scale;
        intent.velocity_mps.y *= speed_scale;
#endif
        if (movement_enabled && frame.dodge.pressed && dash_remaining == 0) {
            constexpr double dash_speed = 20.0;
            const auto& current = intent.velocity_mps;
            const auto length = std::hypot(current.x, current.y);
            dash_velocity = length > 0 ? kernel::Vec3{dash_speed * current.x / length, dash_speed * current.y / length, 0}
                                       : kernel::Vec3{dash_speed, 0, 0};
            dash_remaining = 12;
        }
        if (dash_remaining > 0) {
            intent.velocity_mps = dash_velocity;
            --dash_remaining;
            ++dash_ticks;
        }
        if (!movement_enabled) {
            require(motor.step(tick, {}));
        } else if (scripted.empty()) {
            require(motor.step(tick, std::array{intent}));
        } else {
            std::vector<contracts::MoveIntent> requests(scripted.begin(), scripted.end());
            requests.push_back(intent);
            require(motor.step(tick, requests));
        }
        update_camera(host, frame, intents.look, width, height, movement_enabled ? intent.velocity_mps : kernel::Vec3{});
#ifdef MAHA_PLAYER_HAS_MELEE
        slash.advance(trigger_slash, loadout_yaw);
        if (session && session->has_motion_set()) session->locomotion(require(motor.state(actor)));
#endif
    }

    Json snapshot() const
    {
        using namespace contracts::physics;
        constexpr double eye_height_m = 1.62;
        const auto state = require(motor.state(actor));
        const auto eye = require(motor.eye_position(actor, eye_height_m));
        const auto ground = require(motor.queries()->raycast(eye, {0, 0, -1}, 10.0, {camera_layers, {}}));
        const auto overlaps = require(motor.queries()->overlap_sphere(
            state.foot_position, eye_height_m, {layer_bit(Layer::hurtbox), {}}, 16));
        const bool owns_hurtbox = std::ranges::find(overlaps.entities, actor) != overlaps.entities.end();
        return {{"entity", player.str()}, {"tick", state.tick}, {"foot_position", vector_json(state.foot_position)},
                {"eye_position", vector_json(eye)}, {"velocity_mps", vector_json(state.velocity_mps)},
                {"ground_state", ground_state_name(state.ground_state)}, {"control_provider", provider},
                {"movement_mode", options.arrows ? "arrows" : "wasd"}, {"interact_pressed", interact_pressed},
                {"ground_hit_m", ground ? Json(ground->distance) : Json(nullptr)},
                {"hurtbox_owner_visible", owns_hurtbox}, {"dash_ticks", dash_ticks}};
    }

    CharacterOptions options;
    bool replay_focused{true};
    bool replay_capture{};
    bool interact_held{};
    bool interact_pressed{};
    std::optional<double> interaction_yaw;
#if defined(MAHA_PLAYER_HAS_SWITCH) && defined(MAHA_PLAYER_HAS_ARENA)
    interaction::Switches switches;
#endif
    bool aiming_along_move{};
    movement::CharacterMotor motor;
    input::ActionMapper actions;
    input::ControlRoster controls;
#ifdef MAHA_PLAYER_HAS_MELEE
    std::optional<contracts::AimIntent> combat_aim;
    std::unique_ptr<script::Runtime> logic;
    GameplaySlash slash;
    std::uint64_t decisions{};
    double speed_scale{1};
#endif
    kernel::Uuid player;
    kernel::Handle actor;
    std::string provider;
    std::string camera_provider;
    std::string aim_provider;
    input::Orientation orientation;
    double loadout_yaw{};
    std::optional<camera::CameraView> camera_view;
    RenderMotion motion;
    bool camera_obstructed{};
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
    std::optional<presentation::OwnerHeadView> owner_head_view;
#endif
    std::optional<contracts::ViewSample> displayed_view;
    std::optional<kernel::Vec3> previous_ground_point;
    Json camera_output;
    double zoom_m{12.0};
    bool zoom_in_held{};
    bool zoom_out_held{};
#ifdef MAHA_PLAYER_HAS_THIRD_PERSON
    camera::ThirdPersonCamera orbit;
#endif
    std::optional<std::vector<ReplayKey>> replay;
    std::size_t next_event{};
    kernel::Vec3 dash_velocity;
    unsigned dash_remaining{};
    std::uint64_t dash_ticks{};
    bool arena{};
    bool restart_held{};
    bool restart_pressed{};
};

#endif

#ifdef MAHA_PLAYER_HAS_NAVIGATION
Json navigation_trace(const script::Runtime& runtime)
{
    auto evidence = Json::array();
    for (const auto& event : runtime.navigation_trace()) {
        evidence.push_back({{"tick", event.tick}, {"module", event.module},
            {"start_m", {event.start.x, event.start.y, event.start.z}},
            {"goal_m", {event.goal.x, event.goal.y, event.goal.z}},
            {"status", contracts::navigation::name(event.status)}, {"reason", contracts::navigation::name(event.reason)},
            {"grid_revision", event.grid_revision}, {"expanded_nodes", event.expanded_nodes},
            {"points", event.points}, {"truncated", event.truncated}});
    }
    return evidence;
}
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
struct NavigationGoal {
    kernel::Uuid entity;
    kernel::Vec3 position;
    double speed;
};

NavigationGoal load_navigation_goal(const Json& raw)
{
    constexpr auto path = "/settings/navigation_goal";
    if (!raw.is_object() || !raw.contains("entity") || !raw["entity"].is_string() || !raw.contains("goal_m")
        || !raw["goal_m"].is_array() || raw["goal_m"].size() != 3) {
        throw ValidationError("E_NAVIGATION_GOAL", path, "Expected an actor UUID and a three-component goal in metres");
    }
    for (const auto& [key, value] : raw.items()) {
        if (key != "entity" && key != "goal_m" && key != "speed_mps") {
            throw ValidationError("E_NAVIGATION_GOAL", path, "Unknown navigation goal field");
        }
    }
    const auto actor = require(kernel::Uuid::parse(raw["entity"].get_ref<const std::string&>()));
    std::array<double, 3> position{};
    for (std::size_t coordinate = 0; coordinate < position.size(); ++coordinate) {
        const auto& value = raw["goal_m"][coordinate];
        if (!value.is_number() || !std::isfinite(value.get<double>())) {
            throw ValidationError("E_NAVIGATION_GOAL", path, "Navigation goal must contain finite numbers");
        }
        position[coordinate] = value.get<double>();
    }
    const auto speed = raw.value("speed_mps", Json(2.5));
    if (!speed.is_number() || !std::isfinite(speed.get<double>()) || speed.get<double>() < 0 || speed.get<double>() > 32) {
        throw ValidationError("E_NAVIGATION_GOAL", path, "Navigation speed must be between 0 and 32 m/s");
    }
    return {actor, {position[0], position[1], position[2]}, speed.get<double>()};
}

script::ModuleSource navigation_source(const NavigationGoal& plan)
{
    std::ostringstream code;
    code.imbue(std::locale::classic());
    code.precision(17);
    code << "--!strict\n"
         << "local actor = maha.entity(\"" << plan.entity.str() << "\")\n"
         << "local goal: Vec3 = { x = " << plan.position.x << ", y = " << plan.position.y
         << ", z = " << plan.position.z << " }\n"
         << "return { fixed_update = function() ctx.navigation.moveToward(actor, goal, " << plan.speed << ") end }\n";
    return {"navigation_waypoint", code.str(), "navigation_waypoint.luau", {}};
}
#endif
#endif

}

Json run_primitive(const Json& request, const fs::path& request_directory, std::span<const std::string> activated,
                   [[maybe_unused]] const Json& bindings, [[maybe_unused]] const modules::ModuleHost& host,
                   [[maybe_unused]] std::chrono::steady_clock::time_point startup, [[maybe_unused]] void* studio_channel)
{
    const auto scene = path_from(request, "scene", request_directory);
    const auto configured_speed = request.value("movement_speed", 1.0);
    const auto revision = request.value("revision", std::uint64_t{});
    const auto tick_limit = request.value("ticks", std::uint64_t{});
    const bool headless = request.value("headless", false);
    const bool debug = request.value("gpu_debug", false);
    const bool capture = request.contains("capture");
    if (request.contains("software_dx12") && !request.at("software_dx12").is_boolean()) {
        throw ValidationError("E_SOFTWARE_DX12", "software_dx12", "Expected a boolean software DX12 switch");
    }
    const bool software_dx12 = request.value("software_dx12", false);
    if (software_dx12 && (!headless || request.contains("benchmark_seconds") || request.contains("warmup_seconds"))) {
        throw ValidationError("E_SOFTWARE_DX12", "software_dx12", "Software DX12 is available only for headless playback tests");
    }
    if (request.contains("debug_overlay") && !request.at("debug_overlay").is_boolean()) {
        throw ValidationError("E_DEBUG_OVERLAY", "debug_overlay", "Expected a boolean overlay switch");
    }
    const bool debug_overlay = request.value("debug_overlay", false);
#ifdef MAHA_DEVELOPMENT_OVERLAY
    auto benchmark = Benchmark::from_request(request, startup);
    const bool measured = benchmark.has_value();
#else
    constexpr bool measured = false;
    if (debug_overlay || request.contains("benchmark_seconds") || request.contains("warmup_seconds")) {
        throw ValidationError("E_DEBUG_OVERLAY", "", "This Player does not contain development diagnostics");
    }
#endif
    const auto speed = measured ? 5.0 : configured_speed;
    const auto stop_at = !measured && (headless || capture) && tick_limit == 0 ? 60 : tick_limit;
    if (!std::isfinite(configured_speed) || configured_speed < 0.01 || configured_speed > 32 || tick_limit > 36000) {
        throw ValidationError("E_SETTINGS", "movement_speed/ticks", "Invalid primitive test settings");
    }
    const auto project_root = request.contains("asset_project") ? path_from(request, "asset_project", request_directory) : request_directory;
    const auto scene_style = select_scene_style(request, project_root, bindings, host);
    AssetRenderSession assets(project_root, host);
#ifdef MAHA_PLAYER_HAS_VFX
    vfx::Session effects(assets::read_vfx_catalog(project_root, request));
    const bool custom_slash = effects.handles("player_slash");
#elif defined(MAHA_PLAYER_HAS_MELEE)
    constexpr bool custom_slash = false;
    if (request.contains("combat") && request.at("combat").contains("effects"))
        throw ValidationError("E_BUILD_STALE", "combat.effects", "Player needs AetherFX support");
#endif
    const auto authoring = require(world::AuthoringWorld::load(scene, [&](const kernel::Uuid& id) { return assets.ensure_loaded(id); }));
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
    std::optional<presentation::CharacterPresentation> presentation_state;
    if (request.contains("character_presentation")) {
        presentation_state = require(presentation::CharacterPresentation::create(host, request.at("character_presentation")));
        assets.validate_head_sections(*presentation_state, authoring);
    }
#else
    if (request.contains("character_presentation")) {
        throw ValidationError("E_CHARACTER_PRESENTATION", "/settings/character_presentation",
            "Character presentation requires a selected provider");
    }
#endif
    std::unique_ptr<world::PlayWorld> render_world;
    world::PlayWorld* play = nullptr;
    const bool has_character = authoring.has_character_motors();
    const bool arena_requested = request.contains("arena");
#ifdef MAHA_STUDIO_PLAYER
    std::optional<StudioView> studio;
    if (studio_channel) {
        if (headless || capture || measured || stop_at || !arena_requested) {
            throw ValidationError("E_PLAY_MODE", "", "Studio requires an interactive arena");
        }
        studio.emplace(studio_channel, revision, authoring);
    }
    const auto* saved = studio ? studio->saved() : nullptr;
#endif
    if (debug_overlay && !arena_requested) {
        throw ValidationError("E_DEBUG_OVERLAY", "debug_overlay", "Arena diagnostics require a selected arena");
    }
    if (request.contains("character_replay") && !has_character) {
        throw ValidationError("E_INPUT_REPLAY", string_path(scene), "Character replay requires a scene with a character motor");
    }
#ifdef MAHA_PLAYER_HAS_ARENA
    std::optional<ArenaSettings> arena_settings;
    if (arena_requested) {
        if (!request.contains("combat") || request.contains("navigation_goal") || !has_character
            || !bindings.contains("rules.main")
            || bindings.at("rules.main").at("provider").get_ref<const std::string&>() != arena::rules_module) {
            throw ValidationError("E_ARENA_CONFIG", "/settings/arena", "Arena requires its rules binding, character scene and combat roster");
        }
        arena_settings = ArenaSettings::read(request, !measured);
    }
#else
    if (arena_requested) throw ValidationError("E_ARENA_PROVIDER", "/settings/arena", "Arena rules must be selected");
#endif
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
    const auto new_character = [&](std::size_t round) {
#ifdef MAHA_PLAYER_HAS_ARENA
        if (arena_settings) {
            auto round_request = request;
            if (measured) {
                round_request.erase("character_replay");
            } else if (arena_settings->replays.is_array()) {
                round_request["character_replay"] = round < arena_settings->replays.size()
                    ? arena_settings->replays.at(round) : Json::array();
            }
#ifdef MAHA_STUDIO_PLAYER
            if (saved && round == 0) {
                const auto restored = studio->resume_scene(authoring,
                    [&](const kernel::Uuid& id) { return assets.ensure_loaded(id); });
                return std::make_unique<CharacterSession>(restored, host, bindings, round_request, speed, arena_settings->enemy,
                                                           saved->script.tick);
            }
#endif
            return std::make_unique<CharacterSession>(authoring, host, bindings, round_request, speed, arena_settings->enemy);
        }
#endif
        return std::make_unique<CharacterSession>(authoring, host, bindings, request, speed);
    };
    std::unique_ptr<CharacterSession> character;
    if (has_character && std::ranges::find(activated, "maha.move.character") != activated.end()) {
        character = new_character(0);
        play = character->motor.world();
    }
#endif
    if (has_character && !play) {
        throw ValidationError("E_CHARACTER_MODULE", string_path(scene), "Character scene requires the movement module");
    }
#ifdef MAHA_PLAYER_HAS_JOLT
    physics::Scene physics_scene;
    if (!play && std::ranges::find(activated, "maha.physics.jolt") != activated.end()) {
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
    std::vector<script::ModuleSource> sources;
    if (!has_character && play->resolve(require(kernel::Uuid::parse(movement_cube)))) sources.push_back(movement_source(speed));
    script::NavigationContext navigation_context;
    const bool nav_selected = std::ranges::find(activated, "maha.navigation.grid") != activated.end();
    if (request.contains("navigation_goal") && !nav_selected) {
        throw ValidationError("E_NAVIGATION_PROVIDER", "/settings/navigation_goal", "Navigation goal requires navigation.path");
    }
#ifdef MAHA_PLAYER_HAS_NAVIGATION
    std::unique_ptr<navigation::Grid> navigation;
    std::vector<script::MotorGrant> navigation_grants;
    if (nav_selected && !arena_requested) {
        const auto provider = host.owner_of("maha.navigation.grid");
        if (!host.invoke(provider, "navigation.path")) {
            throw ValidationError("E_NAVIGATION_PROVIDER", "", "Navigation service is inactive");
        }
        const auto* queries = physics_scene.queries();
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
        if (character) queries = character->motor.queries();
#endif
        if (!queries) throw ValidationError("E_NAVIGATION_PROVIDER", "", "Navigation requires a live physics scene");
        if (request.contains("navigation_goal")) {
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
            if (!character) {
                throw ValidationError("E_NAVIGATION_GOAL", "/settings/navigation_goal", "Navigation goal requires a character scene");
            }
            const auto plan = load_navigation_goal(request.at("navigation_goal"));
            if (plan.entity == character->player) {
                throw ValidationError("E_NAVIGATION_GOAL", "/settings/navigation_goal/entity",
                    "Navigation goal actor already belongs to the player control provider");
            }
            const auto actors = require(authoring.character_motors());
            const auto authored_actor = std::ranges::find(actors, plan.entity, &contracts::movement::AuthoredMotor::entity);
            if (authored_actor == actors.end()) {
                throw ValidationError("E_NAVIGATION_GOAL", "/settings/navigation_goal/entity",
                    "Navigation goal requires an authored CharacterMotor actor");
            }
            navigation = require(navigation::Grid::create(*queries,
                {.capsule_radius_m = authored_actor->radius_m, .capsule_height_m = authored_actor->height_m}));
            const auto actor = require(play->resolve(plan.entity));
            require(character->motor.set_control_owner(actor, provider));
            sources.push_back(navigation_source(plan));
            navigation_grants.push_back({sources.back().name, plan.entity, provider});
            navigation_context.motor_grants = navigation_grants;
#else
            throw ValidationError("E_NAVIGATION_GOAL", "/settings/navigation_goal", "Navigation goal requires the CharacterMotor module");
#endif
        } else {
            navigation = require(navigation::Grid::create(*queries));
        }
        navigation_context.provider = navigation.get();
    }
#endif
    std::unique_ptr<script::Runtime> script;
    if (!arena_requested) {
        script = require(script::Runtime::create(*play, sources, activated, {}, navigation_context));
        require(script->start());
    }

#ifdef MAHA_PLAYER_HAS_MELEE
    std::optional<CombatSession> melee_session;
    if (request.contains("combat") && !arena_requested) {
        if (!character || character->camera_provider.empty() || character->aim_provider.empty()
            || !host.invoke(host.owner_of(combat::module_id), "combat.melee")) {
            throw ValidationError("E_COMBAT_MODULE", "/settings/combat", "Melee requires an active provider, character, camera and aim");
        }
        melee_session.emplace(*play, *character->motor.queries(), character->player,
            host.owner_of(character->provider), activated, request.at("combat"), project_root);
    }
#else
    if (request.contains("combat")) {
        throw ValidationError("E_COMBAT_MODULE", "/settings/combat", "Melee requires the selected combat module");
    }
#endif

#ifdef MAHA_PLAYER_HAS_ARENA
    const auto new_arena = [&](CharacterSession& owner) {
        if (owner.camera_provider.empty() || owner.aim_provider.empty()) {
            throw ValidationError("E_ARENA_CONFIG", "/settings/arena", "Arena requires an active camera and aim provider");
        }
        return std::make_unique<ArenaRound>(*arena_settings, authoring, owner.motor, owner.player,
            host.owner_of(owner.provider), host, activated, request.at("combat"), project_root);
    };
    std::unique_ptr<ArenaRound> arena_round;
    auto arena_starts = Json::array();
    auto arena_history = Json::array();
    auto arena_restarts = Json::array();
    if (arena_settings) {
        arena_round = new_arena(*character);
#ifdef MAHA_STUDIO_PLAYER
        if (saved) {
            arena_round->restore(*saved);
#ifdef MAHA_PLAYER_HAS_SWITCH
            require(character->switches.restore(authoring, *character->motor.world(), saved->switches));
#else
            if (saved->switches.count) {
                throw ValidationError("E_INTERACTION_STATE", "/settings",
                    "Turn off active switches or stop play before removing the interaction module");
            }
#endif
        }
#endif
        arena_starts.push_back(arena_round->baseline());
    }
#endif

    HWND parent{};
#ifdef MAHA_STUDIO_PLAYER
    if (studio) {
        studio->bind(character->player, arena_settings->enemy, character->camera_provider);
        parent = studio->parent();
    }
#endif
    std::optional<Display> display;
    if (!headless || capture || debug || debug_overlay || software_dx12) {
        const auto* title = has_character ? L"MachEngine - Character Motor" : L"MachEngine - Foundation";
        display.emplace(create_display(!headless, debug, title, measured, software_dx12, parent));
        if (scene_style) {
            require(display->renderer.install_style_pipeline(render::scene_render_graph(), scene_style->shaders));
        }
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
        if (!headless && !measured && character && character->uses_relative_mouse()) {
            require(display->window.enable_relative_mouse());
        }
#endif
    }
    kernel::FixedClock clock;
#ifdef MAHA_STUDIO_PLAYER
    if (saved) {
        require(clock.step(saved->tick));
        character->orientation = {saved->yaw, saved->pitch};
        character->zoom_m = saved->zoom;
        character->dash_ticks = saved->dash_ticks;
        character->dash_remaining = saved->dash_remaining;
        character->dash_velocity = saved->dash_velocity;
        // Rebind camera, aim and presentation to fresh owners without submitting another movement tick.
        const contracts::LookIntent look{{character->player, host.owner_of(character->provider), saved->script.tick},
                                         saved->yaw, saved->pitch};
        character->update_camera(host, input::ActionFrame{.tick = saved->script.tick, .focused = false},
                                 look, display->width, display->height);
        character->loadout_yaw = arena_round->combat().facing(character->loadout_yaw);
    }
#endif
    const bool realtime = !headless && !measured;
    const auto rate = realtime ? player_rate() : FrameRate{0};
    auto now = platform::monotonic_now();
    FramePacer pacer(rate);
    Json captured_snapshot;
#ifdef MAHA_DEVELOPMENT_OVERLAY
    Json benchmark_result;
    std::optional<contracts::RenderSnapshot> benchmark_capture;
    std::optional<contracts::ActorRenderPose> benchmark_last_pose;
    std::optional<contracts::RenderDebugOverlay> displayed_overlay;
#endif
    while (stop_at == 0 || clock.ticks() < stop_at) {
        pacer.wait();
#ifdef MAHA_DEVELOPMENT_OVERLAY
        auto frame_started = measured ? platform::monotonic_now() : Benchmark::Clock::time_point{};
        if (benchmark && benchmark->complete(frame_started)) {
            benchmark_result = benchmark->finish(display->renderer, frame_started);
            if (capture && benchmark_capture) {
                require(display->renderer.capture_bmp(path_from(request, "capture", request_directory)));
                captured_snapshot = captured_render_snapshot(*benchmark_capture, benchmark_last_pose);
            }
            break;
        }
#endif
#ifdef MAHA_STUDIO_PLAYER
        if (studio && !studio->update(static_cast<HWND>(display->window.native_handle()))) break;
#endif
        if (display && !pump_display(*display, realtime)) {
            if (measured) throw ValidationError("E_BENCHMARK_INTERRUPTED", "benchmark_seconds", "Benchmark window was closed early");
            break;
        }
#ifdef MAHA_DEVELOPMENT_OVERLAY
        if (benchmark) {
            if (display->width != Benchmark::width || display->height != Benchmark::height) {
                throw ValidationError("E_BENCHMARK_EXTENT", "benchmark_seconds", "Benchmark window was resized or minimized");
            }
            frame_started = benchmark->prepare_frame(display->renderer, frame_started);
        }
#endif
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
        if (display && character && character->displayed_view &&
            (character->displayed_view->width != display->width || character->displayed_view->height != display->height)) {
            character->displayed_view.reset();
        }
#endif
        std::uint64_t steps = 1;
#ifdef MAHA_STUDIO_PLAYER
        if (studio && studio->resumed()) now = platform::monotonic_now();
        if (studio && (studio->paused() || !studio->rendering() || !display->width || !display->height))
            character->motion.reset();
        if (studio && (!studio->rendering() || !display->width || !display->height)) {
            display->window.take_relative_mouse();
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            now = platform::monotonic_now();
            continue;
        }
        if (studio && studio->paused()) {
            now = platform::monotonic_now();
            display->window.take_relative_mouse();
            if (character->camera_view) {
                StudioView::resize_paused_camera(*character->camera_view, display->width, display->height);
            }
            steps = studio->take_step() || !character->camera_view ? 1 : 0;
            if (!steps && studio->reuse_paused_image(display->renderer, display->width, display->height)) {
                if (!rate.fps) MsgWaitForMultipleObjectsEx(0, nullptr, 8, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                continue;
            }
            require(clock.step(steps));
        } else
#endif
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

        for (std::uint64_t index = 0; index < steps; ++index) {
#ifdef MAHA_PLAYER_HAS_ARENA
            if (arena_round) {
                std::optional<RetiredArena> retired;
                if (arena_round->state() == arena::RoundState::restarting) {
                    auto next_character = new_character(arena_starts.size());
                    auto next_round = new_arena(*next_character);
                    arena_history.push_back(arena_round->evidence());
                    arena_starts.push_back(next_round->baseline());
                    retired = arena_round->retire();
                    arena_round = std::move(next_round);
                    character = std::move(next_character);
                    play = character->motor.world();
#ifdef MAHA_PLAYER_HAS_VFX
                    effects.reset();
#endif
                }
                const auto intents = arena_round->before_motor();
                auto* window = !headless && display ? &display->window : nullptr;
                std::string_view automated_move;
#ifdef MAHA_DEVELOPMENT_OVERLAY
                if (benchmark) automated_move = Benchmark::movement(arena_round->tick());
#endif
                character->step(host, arena_round->tick(), window, display && display->width ? display->width : 960,
                    display && display->height ? display->height : 640, intents, &arena_round->combat(), arena_round->state() == arena::RoundState::playing,
                    automated_move);
#ifdef MAHA_PLAYER_HAS_SWITCH
                if (character->interact_pressed && character->interaction_yaw) {
                    require(character->switches.press(host, authoring, *character->motor.world(),
                        *character->motor.queries(), character->actor, *character->interaction_yaw));
                }
#endif
                const auto events = arena_round->after_motor(character->combat_aim, character->restart_pressed);
                character->loadout_yaw = arena_round->combat().facing(character->loadout_yaw);
#ifdef MAHA_PLAYER_HAS_VFX
                trigger_effects(effects, *play, events, character->player, character->combat_aim,
                                character->slash.triggered(), character->loadout_yaw);
                effects.advance();
#endif
#ifdef MAHA_DEVELOPMENT_OVERLAY
                if (benchmark) {
                    if (arena_round->state() != arena::RoundState::playing || !character->camera_view) {
                        throw ValidationError("E_BENCHMARK_PATH", "benchmark_seconds", "Arena left the benchmark camera path");
                    }
                    const auto& view = *character->camera_view;
                    benchmark->observe_camera(arena_round->tick(), view.description.position_m, view.sample.unjittered_view_projection);
                }
#endif
                if (retired) arena_restarts.push_back(arena_round->reject_retired(*retired));
                continue;
            }
#endif
            require(script->fixed_update());
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
            if (character) {
                auto* window = !headless && display ? &display->window : nullptr;
                character->step(host, clock.ticks() - steps + index + 1, window,
                    display && display->width ? display->width : 960,
                    display && display->height ? display->height : 640, script->movement_intents(),
#ifdef MAHA_PLAYER_HAS_MELEE
                    melee_session ? &*melee_session : nullptr,
#endif
                    true);
#ifdef MAHA_PLAYER_HAS_MELEE
                if (melee_session) {
                    const auto events = melee_session->step(clock.ticks() - steps + index + 1, character->actor, character->combat_aim);
                    character->loadout_yaw = melee_session->facing(character->loadout_yaw);
#ifdef MAHA_PLAYER_HAS_VFX
                    trigger_effects(effects, *play, events, character->player, character->combat_aim,
                                    character->slash.triggered(), character->loadout_yaw);
#endif
                }
#endif
            }
#endif
            if (nav_selected) require(script->post_physics());
#ifdef MAHA_PLAYER_HAS_VFX
            effects.advance();
#endif
        }
        if (display && display->height && display->width) {
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
            if (character && !character->camera_provider.empty()
                && (!character->camera_view || character->camera_view->sample.width != display->width
                    || character->camera_view->sample.height != display->height)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
#endif
            auto snapshot = require(play->capture(clock.ticks(), revision,
                static_cast<double>(display->width) / display->height));
            if (scene_style) {
                const auto eye = snapshot.lighting.eye_m;
                snapshot.lighting = scene_style->lighting;
                snapshot.lighting.eye_m = eye;
            }
            std::optional<contracts::ActorRenderPose> active_pose;
#ifdef MAHA_PLAYER_HAS_MELEE
            if (melee_session) active_pose = melee_session->render_pose(snapshot.tick);
#endif
#ifdef MAHA_PLAYER_HAS_ARENA
            if (arena_round) active_pose = arena_round->combat().render_pose(snapshot.tick);
#endif
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
            std::optional<camera::CameraView> render_view;
            if (character && character->camera_view) {
                render_view = *character->camera_view;
                bool smooth = realtime && !capture && rate.interpolate() && !character->camera_obstructed;
#ifdef MAHA_STUDIO_PLAYER
                if (studio && studio->paused()) smooth = false;
#endif
                if (smooth) {
                    const auto feet = require(character->motor.state(character->actor)).foot_position;
                    character->motion.apply(snapshot, *render_view, feet, clock.fraction());
                } else {
                    character->motion.reset();
                }
            }
#endif
            std::optional<CharacterPresentationFrame> presentation_frame;
#ifdef MAHA_PLAYER_HAS_CHARACTER_PRESENTATION
            if (presentation_state) {
                const camera::ViewDescription* view = nullptr;
                const presentation::OwnerHeadView* owner = nullptr;
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
                if (render_view) {
                    view = &render_view->description;
                    if (character->owner_head_view) owner = &*character->owner_head_view;
                }
#endif
                presentation_frame.emplace(CharacterPresentationFrame{*presentation_state, view, owner});
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
                if (character) presentation_frame->yaw = character->loadout_yaw;
#endif
            }
#endif
#if defined(MAHA_PLAYER_HAS_SWITCH) && defined(MAHA_PLAYER_HAS_ARENA)
            if (character) character->switches.apply(snapshot);
#endif
            assets.append_mesh_draws(snapshot, active_pose ? &*active_pose : nullptr,
                presentation_frame ? &*presentation_frame : nullptr);
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
            if (render_view) {
                snapshot.view_projection = render_view->sample.unjittered_view_projection;
                snapshot.lighting.eye_m = render_view->description.position_m;
            }
#endif
#if defined(MAHA_DEVELOPMENT_OVERLAY) && defined(MAHA_PLAYER_HAS_ARENA)
            if (debug_overlay && arena_round) snapshot.overlay = arena_round->debug_overlay();
#endif
#ifdef MAHA_PLAYER_HAS_VFX
            effects.append(snapshot);
#endif
#ifdef MAHA_PLAYER_HAS_MELEE
            if (character && character->slash.visible() && !custom_slash) {
                character->slash.append(snapshot, require(character->motor.state(character->actor)).foot_position);
            }
#endif
            // The pacer owns the deadline independently of the desktop refresh rate.
            require(display->renderer.draw(snapshot, false));
            display->presented = true;
#ifdef MAHA_STUDIO_PLAYER
            if (studio) studio->publish(display->renderer, snapshot, *arena_round, display->width, display->height,
#ifdef MAHA_PLAYER_HAS_SWITCH
                static_cast<unsigned>(character->switches.active_count()),
#else
                0,
#endif
                [&](auto& state) {
#ifdef MAHA_PLAYER_HAS_SWITCH
                    require(character->switches.checkpoint(state.switches));
#endif
                    state.yaw = character->orientation.yaw_rad;
                    state.pitch = character->orientation.pitch_rad;
                    state.zoom = character->zoom_m;
                    state.dash_ticks = character->dash_ticks;
                    state.dash_remaining = character->dash_remaining;
                    state.dash_velocity = character->dash_velocity;
                });
#endif
#ifdef MAHA_DEVELOPMENT_OVERLAY
            if (benchmark) benchmark->submitted(frame_started);
            if (snapshot.overlay) displayed_overlay = snapshot.overlay;
#endif
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
            if (render_view) character->displayed_view = render_view->sample;
#endif
#ifdef MAHA_DEVELOPMENT_OVERLAY
            if (benchmark && capture) {
                benchmark_capture = std::move(snapshot);
                benchmark_last_pose = std::move(active_pose);
            }
#endif
            if (!measured && capture && captured_snapshot.is_null() && snapshot.tick == stop_at) {
                require(display->renderer.capture_bmp(path_from(request, "capture", request_directory)));
                captured_snapshot = captured_render_snapshot(snapshot, active_pose);
            }
        } else if (!headless) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
    }

    if (capture && captured_snapshot.is_null()) throw ValidationError("E_CAPTURE", "", "No matching frame could be captured");
    const auto state = play->state(clock.ticks(), revision);
    if (script) require(script->stop());
    Json result = {{"ticks", clock.ticks()}, {"movement_speed", speed}, {"state", state},
                   {"scene", string_path(scene)}};
#ifdef MAHA_PLAYER_HAS_VFX
    result["vfx"] = effects.evidence();
#endif
#ifdef MAHA_DEVELOPMENT_OVERLAY
    if (benchmark) result["benchmark"] = std::move(benchmark_result);
    if (displayed_overlay) {
        const auto& overlay = *displayed_overlay;
        result["debug_overlay"] = {{"tick", overlay.tick}, {"player_hp", overlay.player_hp}, {"enemy_hp", overlay.enemy_hp},
            {"phase", overlay.phase}, {"cooldown_ticks", overlay.cooldown_ticks}};
    }
#endif
    if (scene_style) {
        result["render_style"] = {{"provider", scene_style->provider}, {"ibl_key", scene_style->ibl_key}};
    }
#ifdef MAHA_PLAYER_HAS_NAVIGATION
    if (nav_selected && script) result["navigation_trace"] = navigation_trace(*script);
#endif
#ifdef MAHA_PLAYER_HAS_ARENA
    if (arena_round) {
        result["arena"] = {{"process_id", GetCurrentProcessId()}, {"current", arena_round->evidence()},
            {"starts", std::move(arena_starts)}, {"completed", std::move(arena_history)}, {"restarts", std::move(arena_restarts)}};
        arena_round->retire();
    }
#endif
#ifdef MAHA_PLAYER_HAS_MELEE
    if (melee_session) result["combat"] = melee_session->snapshot();
    if (character && character->logic) {
        result["gameplay"] = {{"decisions", character->decisions}, {"speed_scale", character->speed_scale},
            {"slashes", character->slash.triggers()}, {"visible", character->slash.visible()}};
    }
#endif
#ifdef MAHA_PLAYER_HAS_CHARACTER_MOTOR
    if (character) {
        result["character_motor"] = character->snapshot();
#if defined(MAHA_PLAYER_HAS_SWITCH) && defined(MAHA_PLAYER_HAS_ARENA)
        result["interaction"] = character->switches.evidence();
#endif
        if (character->camera_view) {
            auto& camera = character->camera_output;
            camera["aim_mode"] = character->options.movement_aim ? "movement" : "auto";
            camera["aim_source"] = character->aiming_along_move ? "movement" : character->aim_provider;
            if (character->uses_relative_mouse()) {
                camera["rotation_speed"] = character->options.rotation_speed;
                camera["yaw_rad"] = character->orientation.yaw_rad;
                camera["pitch_rad"] = character->orientation.pitch_rad;
            }
            if (character->camera_provider == "maha.camera.third_person")
                camera["requested_distance_m"] = character->options.camera_distance;
            result["camera"] = std::move(camera);
        }
    }
#endif
    if (display) {
        require(display->renderer.wait_idle());
        const auto errors = display->renderer.validation_errors();
        const auto stats = display->renderer.stats();
        result["gpu"] = {{"adapter", stats.adapter}, {"submitted_frames", stats.submitted_frames},
                         {"debug_layer", stats.debug_layer}, {"errors", errors.size()},
                         {"software_adapter", stats.software_adapter}};
        if (stats.scene_frames != 0) {
            result["gpu"]["shared_scene"] = {{"frames", stats.scene_frames}, {"skinned_draws", stats.skinned_draws},
                {"pipeline_generation", stats.pipeline_generation},
                {"visible_mesh_draws", stats.visible_mesh_draws}, {"shadow_mesh_draws", stats.shadow_mesh_draws}};
        }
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
