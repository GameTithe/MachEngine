
#include "engine/modules/resolver.hpp"
#include "engine/script/api_registry.hpp"
#include "engine/script/runtime.hpp"
#include "engine/world/world.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {

using namespace maha;
const std::array<std::string, 2> selected{"maha.world", "maha.script.luau"};
const std::string object = "10000000-0000-4000-8000-000000000001";

void check(bool condition, std::string_view message)
{
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

template <class T>
T take(kernel::Result<T> result)
{
    if (!result) {
        throw std::runtime_error(result.error().code + " " + result.error().path + " " + result.error().message);
    }
    return std::move(*result);
}

void check_result(const kernel::Result<void>& result)
{
    if (!result) {
        throw std::runtime_error(result.error().code + " " + result.error().path + " " + result.error().message);
    }
}

script::ModuleSource module(std::string code, std::vector<std::string> imports = {})
{
    return {"test", "--!strict\n" + std::move(code), "tests/test.luau", std::move(imports)};
}

std::string bind_object()
{
    return "local entity = maha.entity(\"" + object + "\")\n";
}

kernel::Handle handle(const world::PlayWorld& world)
{
    return take(world.resolve(take(kernel::Uuid::parse(object))));
}

void verify_registry()
{
    const auto surface = take(script::build_api_surface(selected));
    check(surface.sha256.size() == 64 && surface.metadata["sha256"] == surface.sha256, "invalid API hash");
    auto metadata = surface.metadata;
    metadata.erase("sha256");
    check(modules::sha256(metadata.dump() + "\n" + surface.declarations) == surface.sha256,
        "API hash did not cover both generated outputs");
    const auto reverse = std::array{selected[1], selected[0]};
    check(take(script::build_api_surface(reverse)).sha256 == surface.sha256, "module order changed metadata hash");
    check(surface.metadata["functions"].size() == 5, "native registration surface is incomplete");
    const std::array<std::string, 1> no_world{"maha.script.luau"};
    const auto limited = take(script::build_api_surface(no_world));
    check(limited.metadata["functions"].size() == 1, "unselected world appeared in API metadata");
    check(limited.declarations.find("move:") == std::string::npos, "unselected world appeared in type declarations");
    const auto empty = take(script::build_api_surface({}));
    check(empty.metadata["functions"].empty() && empty.declarations.find("Entity") == std::string::npos,
        "empty selection exposed native bindings");
}

void verify_gameplay(const world::AuthoringWorld& authoring)
{
    auto play = authoring.create_play_world();
    auto defaults = take(script::Runtime::create_gameplay(*play, gameplay::default_source));
    const gameplay::Frame frame{5, 20, 0, 1, 0, true, true, false, false};
    const auto standard = take(defaults->gameplay_update(frame));
    check(standard.speed_scale == 1 && standard.attack && !standard.dash && !standard.slash,
        "default gameplay changed controls");
    auto logic = take(script::Runtime::create_gameplay(*play, R"(--!strict
return {gameplay_update = function(frame: GameplayFrame): GameplayDecision
    local ready = frame.attack_pressed and frame.cooldown_ticks == 0
    return {speed_scale = if frame.health < 30 then 1.5 else 1, attack = ready,
        dash = frame.move_x > 0 and frame.interact_pressed, slash = ready}
end})"));
    const auto swing = take(logic->gameplay_update(frame));
    check(swing.speed_scale == 1.5 && swing.attack && !swing.dash && swing.slash, "missing low-health attack effect");
    const auto wait = take(logic->gameplay_update({6, 80, 2, 1, 0, true, true, false, true}));
    check(wait.speed_scale == 1 && !wait.attack && wait.dash && !wait.slash, "gameplay cooldown or dash was ignored");
    for (const auto* body : {"return {}", "return {speed_scale=3, attack=true, dash=false, slash=true}",
            "return {speed_scale=0/0, attack=true, dash=false, slash=true}",
            "return {speed_scale=1, attack=true, dash=false, slash=1}",
            "frame.health = 1", "if frame.attack_pressed then error('rejected') end", "while true do end"}) {
        auto rejected = script::Runtime::create_gameplay(*play,
            std::string("--!strict\nreturn {gameplay_update = function(frame: GameplayFrame) ") + body + " end}");
        check(!rejected, "invalid gameplay candidate survived probes");
    }
    check(take(logic->gameplay_update(frame)).slash, "rejected candidate disturbed the previous gameplay VM");
}

void verify_analysis(const world::AuthoringWorld& authoring)
{
    auto play = authoring.create_play_world();
    const std::array bad_type{module(R"(return { fixed_update = function(dt: number) maha.move("wrong", dt, 0, 0) end })")};
    const auto type_error = script::Runtime::create(*play, bad_type, selected);
    check(!type_error && type_error.error().code == "E_SCRIPT_TYPE", "wrong entity type escaped the Luau analyzer");
    check(type_error.error().path.find("tests/test.luau:2:") == 0, "type diagnostic has no file and line");

    const std::array bad_import{module(R"(local bad = require("outside")
return { info = bad })")};
    const auto import_error = script::Runtime::create(*play, bad_import, selected);
    check(!import_error && import_error.error().code == "E_SCRIPT_IMPORT", "undeclared import escaped analysis");
    check(import_error.error().path.find("tests/test.luau:2:") == 0, "import error has no file and line");

    const std::array<std::string, 1> script_only{"maha.script.luau"};
    const std::array world_api{module(bind_object() + "return { entity = entity }")};
    const auto unavailable = script::Runtime::create(*play, world_api, script_only);
    check(!unavailable && unavailable.error().code == "E_SCRIPT_TYPE", "unselected API escaped analysis");

    const std::array<std::string, 2> combat_api{"maha.script.luau", "maha.combat.melee"};
    for (const auto* expression : {"io.open", "http.request", "os.execute", "loadstring", "getfenv", "maha.move"}) {
        const std::array denied{module(std::string("local value = ") + expression + "\nreturn { value = value }")};
        const auto result = script::Runtime::create(*play, denied, combat_api);
        check(!result && result.error().code == "E_SCRIPT_TYPE", "combat rule can access an undeclared host API");
    }
    // Check the actual VM globals too, even when a dynamic lookup bypasses static type information.
    const std::array restricted{module(R"(local globals: any = _G
assert(globals.io == nil and globals.http == nil and globals.package == nil)
assert(globals.os.execute == nil and globals.os.getenv == nil and globals.os.remove == nil)
assert(globals.loadstring == nil and globals.getfenv == nil and globals.setfenv == nil)
return {})")};
    take(script::Runtime::create(*play, restricted, combat_api));

    const std::array permitted{
        module(R"(local dep = require("dep")
local validated: number = dep.speed
local entity = maha.entity("10000000-0000-4000-8000-000000000001")
local x, y, z = maha.position(entity)
assert(x == 0 and y == -0.75 and z == 0)
assert(math.abs(-validated) == 6)
return { number = validated })", {"dep"}),
        script::ModuleSource{"dep", "--!strict\nmath = nil :: any\nreturn { speed = 6 }", "dep.luau", {}},
    };
    auto runtime = take(script::Runtime::create(*play, permitted, selected));
    check_result(runtime->start());
    check_result(runtime->stop());
}

#ifdef MAHA_HAS_INPUT_TYPES
void verify_selected_input_types(const world::AuthoringWorld& authoring)
{
    const std::array<std::string, 4> with_input{
        "maha.world", "maha.script.luau", "maha.input", "maha.control.top_down"};
    const std::array reversed{with_input[3], with_input[2], with_input[1], with_input[0]};
    const auto api = take(script::build_api_surface(with_input));
    const auto& metadata = api.metadata.at("types");
    check(metadata.size() == 2 && metadata[0].at("module") == "maha.input"
        && metadata[1].at("module") == "maha.control.top_down", "input types escaped the selected modules");
    check(api.sha256 == take(script::build_api_surface(reversed)).sha256, "input provider order changed API hash");
    const auto baseline = take(script::build_api_surface(selected));
    check(!baseline.metadata.contains("types") && baseline.declarations.find("ActionFrame") == std::string::npos,
        "input types changed the Foundation API");

    auto play = authoring.create_play_world();
    const std::array sources{module(R"(
local function sample(frame: ActionFrame, aim: AimIntent, move: MoveIntent, look: LookIntent): number
    return frame.tick + aim.viewSampleId + move.velocityMps.x + look.yawRad
end
return { sample = sample }
)")};
    take(script::Runtime::create(*play, sources, with_input));
    const auto missing = script::Runtime::create(*play, sources, selected);
    check(!missing && missing.error().code == "E_SCRIPT_TYPE", "unselected input types escaped analysis");
}
#endif

void verify_transaction(const world::AuthoringWorld& authoring)
{
    auto play = authoring.create_play_world();
    const auto id = handle(*play);
    const auto before = take(play->position(id));
    const auto initial_state = play->state(0, 0);
    const std::array sources{module(bind_object() + R"(
local ticks = 0
return {
    fixed_update = function(dt: number)
        ticks += 1
        if ticks == 1 then
            maha.move(entity, 500, 0, 0)
            maha.spawn(3, 4, 5)
            maha.after(1, "timer")
            error("rollback fixture")
        end
        maha.move(entity, 6 * dt, 0, 0)
    end,
    timer = function()
        maha.move(entity, 100, 0, 0)
    end,
}
)")};
    auto runtime = take(script::Runtime::create(*play, sources, selected));
    check_result(runtime->start());
    const auto failed = runtime->fixed_update();
    check(!failed && failed.error().code == "E_SCRIPT_RUNTIME"
        && failed.error().message.find("tests/test.luau:12: rollback fixture") != std::string::npos,
        "protected call failure did not retain its file and line");
    check(play->state(0, 0) == initial_state && runtime->pending_timers() == 0,
        "failed callback changed world or scheduled a timer");
    for (int tick = 0; tick < 60; ++tick) {
        check_result(runtime->fixed_update());
    }
    const auto after = take(play->position(id));
    check(std::abs(after.x - before.x - 6) < 1e-9, "60 ticks did not move six meters");
    check(runtime->tick() == 61, "failed callback changed fixed-step scheduling");
    check_result(runtime->stop());
}

void verify_native_failures(const world::AuthoringWorld& authoring)
{
    auto play = authoring.create_play_world();
    const std::array sources{module(bind_object() + R"(
return {
    fixed_update = function(dt: number)
        maha.move(entity, dt, 0, 0)
    end
}
)")};
    auto runtime = take(script::Runtime::create(*play, sources, selected));
    check_result(runtime->start());
    check_result(play->destroy(handle(*play)));
    const auto stale = runtime->fixed_update();
    check(!stale && stale.error().message.find("Stale entity handle") != std::string::npos,
        "native binding accepted stale userdata");
    check_result(runtime->stop());

    auto valid_world = authoring.create_play_world();
    const auto before = valid_world->state(0, 0);
    const std::array caught_sources{module(bind_object() + R"(
return {
    fixed_update = function(dt: number)
        maha.move(entity, 1, 0, 0)
        pcall(function()
            maha.move(("invalid" :: any), dt, 0, 0)
        end)
    end
}
)")};
    auto caught = take(script::Runtime::create(*valid_world, caught_sources, selected));
    check_result(caught->start());
    const auto rejected = caught->fixed_update();
    check(!rejected && rejected.error().message.find("tests/test.luau:8: Expected an entity handle") != std::string::npos
        && valid_world->state(0, 0) == before, "caught argument error lost its source or committed staged changes");
    check_result(caught->stop());

    const std::array wrong_arity{module(bind_object() + R"(
return {
    start = function()
        (maha.move :: any)(entity, 1, 0, 0, 7)
    end
}
)")};
    auto arity = take(script::Runtime::create(*valid_world, wrong_arity, selected));
    const auto start = arity->start();
    check(!start && start.error().message.find("Wrong number of native API arguments") != std::string::npos
        && valid_world->state(0, 0) == before, "native binding accepted an extra argument");
}

void verify_limits_and_timers(const world::AuthoringWorld& authoring)
{
    auto play = authoring.create_play_world();
    const auto id = handle(*play);
    const auto original = take(play->position(id)).x;
    const std::array loop_sources{module(bind_object() + R"(
return {
    fixed_update = function(dt: number)
        maha.move(entity, 20, 0, 0)
        while true do end
    end
}
)")};
    const script::Limits interrupt_limits{.interrupts_per_call = 100};
    auto interrupted = take(script::Runtime::create(*play, loop_sources, selected, interrupt_limits));
    check_result(interrupted->start());
    const auto loop_error = interrupted->fixed_update();
    check(!loop_error && loop_error.error().code == "E_SCRIPT_LIMIT" && take(play->position(id)).x == original,
        "infinite loop escaped budget or committed a move");
    check_result(interrupted->stop());

    const std::array memory_sources{module(R"(
return {
    fixed_update = function(dt: number)
        local large = string.rep("x", 8 * 1024 * 1024)
        if #large == 0 then error("expected content") end
    end
}
)")};
    const script::Limits memory_limits{.memory_bytes = 512 * 1024};
    auto limited = take(script::Runtime::create(*play, memory_sources, selected, memory_limits));
    check_result(limited->start());
    const auto allocation = limited->fixed_update();
    check(!allocation && allocation.error().code == "E_SCRIPT_LIMIT", "Luau allocation escaped budget");
    check_result(limited->stop());

    const std::array timers{module(bind_object() + R"(
return {
    start = function()
        maha.after(2, "timer")
        maha.after(300, "timer")
    end,
    timer = function()
        maha.move(entity, 3, 0, 0)
    end
}
)")};
    auto scheduled = take(script::Runtime::create(*play, timers, selected));
    check_result(scheduled->start());
    check(scheduled->pending_timers() == 2, "start did not schedule timers");
    check_result(scheduled->fixed_update());
    check(take(play->position(id)).x == original, "timer fired before its tick");
    check_result(scheduled->fixed_update());
    check(take(play->position(id)).x == original + 3, "timer did not fire on tick two");
    check_result(scheduled->stop());
    check(scheduled->pending_timers() == 0, "stop kept a module timer alive");
}

void verify_arena_checkpoint(const world::AuthoringWorld& authoring)
{
    const std::array<std::string, 4> providers{"maha.world", "maha.script.luau", "maha.ai.basic", "game.rules.arena"};
    const std::array scripts{
        script::ModuleSource{"arena_enemy", R"(--!strict
local deadline = 0
return {
    state_version = 1,
    export_state = function(): number return deadline end,
    restore_state = function(value: number) deadline = value end,
}
)", "enemy.luau", {}},
        script::ModuleSource{"arena_rules", R"(--!strict
local phase: RoundState = "Playing"
local function heartbeat() maha.after(3, "heartbeat") end
return {
    start = heartbeat, heartbeat = heartbeat, state_version = 1,
    round_update = function(frame: ArenaFrame): RoundState return phase end,
    export_state = function(): RoundState return phase end,
    restore_state = function(value: RoundState) phase = value end,
}
)", "round.luau", {}}
    };
    auto first = authoring.create_play_world(), second = authoring.create_play_world();
    auto old = take(script::Runtime::create(*first, scripts, providers));
    auto next = take(script::Runtime::create(*second, scripts, providers));
    check_result(old->start());
    check_result(next->start());
    const auto old_subscription = take(old->round_subscription());
    check_result(old->fixed_update());
    check(!old->arena_checkpoint(), "Accepted a mid-tick state export");
    check_result(old->post_physics());
    auto saved = take(old->arena_checkpoint());
    check(saved.tick == 1 && saved.heartbeat_remaining == 2, "Lost the heartbeat deadline");
    auto unsupported = saved;
    ++unsupported.version;
    check(!next->restore_arena(unsupported) && next->tick() == 0 && next->pending_timers() == 1,
        "Invalid state version mutated the candidate");
    saved.round = arena::RoundState::won;
    saved.active_until = 9;
    check_result(next->restore_arena(saved));
    check(take(next->arena_checkpoint()) == saved && !next->restore_arena(saved), "State import was not single-use");
    check(!next->round_update(old_subscription, {.tick = 1}) &&
        take(next->round_update(take(next->round_subscription()), {.tick = 1})) == arena::RoundState::won,
        "Accepted a callback from another World or lost the restored round");
    check_result(old->stop());
    check(!old->round_subscription() && !old->pending_timers(), "Retired arena kept a timer or subscription");
    for (int i = 0; i < 2; ++i) {
        check_result(next->fixed_update());
        check_result(next->post_physics());
    }
    check(take(next->arena_checkpoint()).heartbeat_remaining == 3 && next->pending_timers() == 1,
        "Heartbeat was duplicated or did not fire on the original tick");
    check_result(next->stop());
}

void verify_imported_timer_scope(const world::AuthoringWorld& authoring)
{
    auto play = authoring.create_play_world();
    const auto id = handle(*play);
    const auto before = play->state(0, 0);
    const auto original = take(play->position(id)).x;
    const std::array sources{
        module(bind_object() + R"(
local helper = require("helper")
local calls = 0
return {
    fixed_update = function(dt: number)
        calls += 1
        if calls <= 2 then
            helper.schedule()
        end
        if calls == 1 then
            maha.move(entity, 10, 0, 0)
            error("imported timer rollback")
        end
    end,
    timer = function()
        maha.move(entity, 100, 0, 0)
    end,
}
)", {"helper"}),
        script::ModuleSource{"helper", "--!strict\n" + bind_object() + R"(
return {
    schedule = function()
        maha.after(1, "timer")
    end,
    timer = function()
        maha.move(entity, 3, 0, 0)
    end,
}
)", "tests/helper.luau", {}},
    };
    auto runtime = take(script::Runtime::create(*play, sources, selected));
    check_result(runtime->start());
    const auto failed = runtime->fixed_update();
    check(!failed && failed.error().code == "E_SCRIPT_RUNTIME"
        && failed.error().message.find("imported timer rollback") != std::string::npos
        && play->state(0, 0) == before && runtime->pending_timers() == 0,
        "failed caller did not roll back its imported helper's timer and world mutation");
    check_result(runtime->fixed_update());
    check(take(play->position(id)).x == original && runtime->pending_timers() == 1,
        "imported helper did not stage one timer for its due tick");
    check_result(runtime->fixed_update());
    check(take(play->position(id)).x == original + 3 && runtime->pending_timers() == 0,
        "imported helper scheduled the caller's timer instead of its own");
    check_result(runtime->stop());
}

}

int main(int argc, char** argv)
{
    try {
        check(argc == 2, "pass the primitive scene fixture");
        const auto authoring = take(world::AuthoringWorld::load(argv[1]));
        verify_registry();
        verify_analysis(authoring);
        verify_gameplay(authoring);
#ifdef MAHA_HAS_INPUT_TYPES
        verify_selected_input_types(authoring);
#endif
        verify_transaction(authoring);
        verify_native_failures(authoring);
        verify_limits_and_timers(authoring);
        verify_arena_checkpoint(authoring);
        verify_imported_timer_scope(authoring);
        std::cout << "Luau strict analysis, VM bindings, 60 Hz lifecycle and transactional replay passed.\n";
        return 0;
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
