
#include "engine/script/runtime.hpp"
#include "engine/script/detail/analysis.hpp"
#include "engine/script/detail/arena_luau.hpp"
#include "engine/script/detail/bindings.hpp"
#include "engine/script/detail/combat_luau.hpp"
#include "engine/world/world.hpp"

#include <Luau/Compiler.h>
#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string_view>

namespace maha::script {
namespace {

constexpr int entity_tag = 1;
constexpr double tick_seconds = 1.0 / 60.0;
constexpr std::size_t navigation_trace_capacity = 256;
enum class Phase { other, pre_physics, post_physics };

struct LoadedModule {
    ModuleSource source;
    lua_State* thread{};
    int exports{LUA_NOREF};
    std::uint64_t generation{1};
    bool active{};

    [[nodiscard]] const std::string& file() const {
        return source.path.empty() ? source.name : source.path;
    }
};

struct Timer {
    LoadedModule* owner;
    std::uint64_t generation;
    std::uint64_t due;
    std::string callback;
};

struct VmState {
    VmState(world::PlayWorld& world, Limits limits, NavigationContext navigation)
        : world(world), limits(limits), navigation(navigation.provider),
          motor_grants(navigation.motor_grants.begin(), navigation.motor_grants.end()) {}
    ~VmState() {
        if (vm) {
            lua_close(vm);
        }
    }

    world::PlayWorld& world;
    Limits limits;
    const contracts::navigation::Provider* navigation;
    std::vector<MotorGrant> motor_grants;
    lua_State* vm{};
    std::size_t memory{};
    std::uint32_t interrupts_left{};
    bool interrupted{};
    bool allocation_failed{};
    std::string binding_error;
    bool in_callback{};
    Phase phase{Phase::other};
    std::map<std::string, LoadedModule*, std::less<>> modules;
    std::vector<std::unique_ptr<LoadedModule>> load_order;
    std::vector<world::Mutation> staged_mutations;
    std::vector<Timer> staged_timers;
    std::vector<Timer> timers;
    std::vector<contracts::MoveIntent> staged_movement;
    std::vector<contracts::MoveIntent> movement;
    std::vector<NavigationTrace> navigation_trace;
    std::uint64_t tick{};
    std::uint64_t last_post_tick{};
    bool started{};
    bool stopped{};
    bool stopping{};
    bool combat_enabled{};
    bool enemy_enabled{};
    bool arena_enabled{};
};

VmState& state(lua_State* vm)
{
    return *static_cast<VmState*>(lua_callbacks(vm)->userdata);
}

void* allocate(void* context, void* old, std::size_t old_size, std::size_t new_size)
{
    auto& session = *static_cast<VmState*>(context);
    const auto previous = old ? old_size : 0;
    if (new_size == 0) {
        std::free(old);
        session.memory -= previous;
        return nullptr;
    }
    if (new_size > session.limits.memory_bytes - (session.memory - previous)) {
        session.allocation_failed = true;
        return nullptr;
    }
    auto* updated = std::realloc(old, new_size);
    if (!updated) {
        session.allocation_failed = true;
        return nullptr;
    }
    session.memory = session.memory - previous + new_size;
    return updated;
}

void interrupt(lua_State* vm, int gc)
{
    auto& session = state(vm);
    if (gc != -1) {
        return;
    }
    if (session.interrupts_left == 0) {
        session.interrupted = true;
        luaL_error(vm, "Luau interrupt budget exceeded");
    }
    --session.interrupts_left;
}

[[noreturn]] void reject(lua_State* vm, const char* message)
{
    auto& binding_error = state(vm).binding_error;
    if (binding_error.empty()) {
        luaL_where(vm, 1);
        binding_error = lua_tostring(vm, -1);
        lua_pop(vm, 1);
        binding_error += message;
    }
    luaL_error(vm, "%s", message);
}

void expect_arguments(lua_State* vm, int count)
{
    if (lua_gettop(vm) != count) {
        reject(vm, "Wrong number of native API arguments");
    }
}

std::string_view string_argument(lua_State* vm, int index)
{
    if (lua_type(vm, index) != LUA_TSTRING) {
        reject(vm, "Expected a string");
    }
    std::size_t size{};
    const auto* bytes = lua_tolstring(vm, index, &size);
    return {bytes, size};
}

double number_argument(lua_State* vm, int index)
{
    const double value = lua_tonumber(vm, index);
    if (lua_type(vm, index) != LUA_TNUMBER || !std::isfinite(value)) {
        reject(vm, "Expected a finite number");
    }
    return value;
}

kernel::Vec3 vector_argument(lua_State* vm, int index)
{
    if (!lua_istable(vm, index)) reject(vm, "Expected a Vec3 table");
    std::array<double, 3> coordinates{};
    constexpr std::array names{"x", "y", "z"};
    for (std::size_t i = 0; i < names.size(); ++i) {
        lua_rawgetfield(vm, index, names[i]);
        coordinates[i] = number_argument(vm, -1);
        lua_pop(vm, 1);
    }
    return {coordinates[0], coordinates[1], coordinates[2]};
}

void push_vector(lua_State* vm, kernel::Vec3 point)
{
    lua_createtable(vm, 0, 3);
    lua_pushnumber(vm, point.x);
    lua_rawsetfield(vm, -2, "x");
    lua_pushnumber(vm, point.y);
    lua_rawsetfield(vm, -2, "y");
    lua_pushnumber(vm, point.z);
    lua_rawsetfield(vm, -2, "z");
    lua_setreadonly(vm, -1, true);
}

kernel::Handle entity_argument(lua_State* vm, int index)
{
    if (!lua_isuserdata(vm, index) || lua_userdatatag(vm, index) != entity_tag) {
        reject(vm, "Expected an entity handle");
    }
    const auto handle = *static_cast<const kernel::Handle*>(lua_touserdata(vm, index));
    if (!state(vm).world.position(handle)) {
        reject(vm, "Stale entity handle");
    }
    return handle;
}

VmState& mutation_session(lua_State* vm)
{
    auto& session = state(vm);
    if (!session.in_callback) {
        reject(vm, "World mutations must be inside a lifecycle or timer callback");
    }
    if (session.staged_mutations.size() + session.staged_timers.size()
        + session.staged_movement.size() >= session.limits.commands_per_call) {
        reject(vm, "Callback command budget exceeded");
    }
    return session;
}

const LoadedModule& binding_owner(lua_State* vm)
{
    return *static_cast<const LoadedModule*>(lua_touserdata(vm, lua_upvalueindex(1)));
}

VmState& navigation_session(lua_State* vm)
{
    auto& session = state(vm);
    if (!session.navigation || !session.in_callback || session.phase == Phase::other) {
        reject(vm, "Navigation requires the fixed-update or post-physics phase");
    }
    return session;
}

const MotorGrant& movement_grant(lua_State* vm, kernel::Handle entity)
{
    const auto& session = state(vm);
    const auto& source = binding_owner(vm).source.name;
    const auto owner = std::ranges::find_if(session.motor_grants, [&](const MotorGrant& grant) {
        return grant.module == source && session.world.resolve(grant.entity) == entity;
    });
    if (owner == session.motor_grants.end()) reject(vm, "The Luau module does not own this character movement intent");
    return *owner;
}

void write_intent(std::vector<contracts::MoveIntent>& buffer, const contracts::MoveIntent& intent)
{
    const auto previous = std::ranges::find_if(buffer, [&](const auto& prior) {
        return prior.owner.player == intent.owner.player && prior.owner.tick == intent.owner.tick;
    });
    if (previous == buffer.end()) buffer.push_back(intent);
    else *previous = intent;
}

void stage_movement(lua_State* vm, const MotorGrant& grant, kernel::Vec3 velocity)
{
    auto& session = navigation_session(vm);
    if (velocity.z != 0) reject(vm, "Character movement intent must be horizontal");
    const auto post = session.phase == Phase::post_physics;
    if (post && session.tick == std::numeric_limits<std::uint64_t>::max()) {
        reject(vm, "Movement intent tick overflow");
    }
    write_intent(mutation_session(vm).staged_movement, {{grant.entity, grant.owner, session.tick + post}, velocity});
}

void publish_path(lua_State* vm, kernel::Vec3 start, kernel::Vec3 goal, const contracts::navigation::PathResult& result)
{
    auto& session = state(vm);
    if (session.navigation_trace.size() == navigation_trace_capacity) {
        session.navigation_trace.erase(session.navigation_trace.begin());
    }
    session.navigation_trace.push_back({session.tick, binding_owner(vm).source.name, start, goal,
        result.status, result.reason, result.grid_revision, result.expanded_nodes, result.points.size(), result.truncated});

    lua_createtable(vm, 0, 6);
    const auto status = contracts::navigation::name(result.status);
    lua_pushlstring(vm, status.data(), status.size());
    lua_rawsetfield(vm, -2, "status");
    const auto reason = contracts::navigation::name(result.reason);
    if (!reason.empty()) {
        lua_pushlstring(vm, reason.data(), reason.size());
        lua_rawsetfield(vm, -2, "reason");
    }
    lua_pushnumber(vm, static_cast<double>(result.grid_revision));
    lua_rawsetfield(vm, -2, "grid_revision");
    lua_pushnumber(vm, static_cast<double>(result.expanded_nodes));
    lua_rawsetfield(vm, -2, "expanded_nodes");
    lua_pushboolean(vm, result.truncated);
    lua_rawsetfield(vm, -2, "truncated");
    lua_createtable(vm, static_cast<int>(result.points.size()), 0);
    for (std::size_t i = 0; i < result.points.size(); ++i) {
        push_vector(vm, result.points[i]);
        lua_rawseti(vm, -2, static_cast<int>(i + 1));
    }
    lua_setreadonly(vm, -1, true);
    lua_rawsetfield(vm, -2, "points");
    lua_setreadonly(vm, -1, true);
}

void push_export_field(lua_State* vm, const LoadedModule& module, const char* field)
{
    lua_getref(vm, module.exports);
    lua_rawgetfield(vm, -1, field);
    lua_remove(vm, -2);
}

int import_module(lua_State* vm)
{
    if (lua_gettop(vm) != 1) {
        reject(vm, "require expects one declared module name");
    }
    const auto* owner = static_cast<const LoadedModule*>(lua_touserdata(vm, lua_upvalueindex(1)));
    const auto name = string_argument(vm, 1);
    if (std::ranges::find(owner->source.imports, name) == owner->source.imports.end()) {
        reject(vm, "Undeclared module import");
    }
    const auto& modules = state(vm).modules;
    const auto found = modules.find(name);
    if (found == modules.end() || found->second->exports == LUA_NOREF) {
        reject(vm, "Module export is unavailable");
    }
    lua_getref(vm, found->second->exports);
    return 1;
}

int open_libraries(lua_State* vm)
{
    luaL_openlibs(vm);
    for (const auto* name : {"getfenv", "setfenv", "loadstring", "print", "warn"}) {
        lua_pushnil(vm);
        lua_setglobal(vm, name);
    }
    luaL_sandbox(vm);
    return 0;
}

int create_thread(lua_State* vm)
{
    auto& module = *static_cast<LoadedModule*>(lua_touserdata(vm, 1));
    module.thread = lua_newthread(vm);
    lua_ref(vm, -1);
    return 0;
}

struct LoadCall {
    LoadedModule& module;
    std::span<const std::string> selected;
    const std::string& bytecode;
    const std::string& chunk_name;
};

int load_module(lua_State* vm)
{
    auto& call = *static_cast<LoadCall*>(lua_touserdata(vm, 1));
    luaL_sandboxthread(vm);
    lua_newtable(vm);
    const auto install = [&](std::string_view group) {
        bool installed = false;
        for (const auto& binding : detail::bindings()) {
            if (binding.group != group || !detail::selected(binding, call.selected)) continue;
            lua_pushlightuserdata(vm, &call.module);
            lua_pushcclosure(vm, binding.invoke, binding.name, 1);
            lua_setfield(vm, -2, binding.name);
            installed = true;
        }
        return installed;
    };
    install({});
    lua_setreadonly(vm, -1, true);
    lua_setglobal(vm, "maha");
    if (state(vm).navigation) {
        lua_newtable(vm);
        for (const auto* group : {"navigation", "character"}) {
            lua_newtable(vm);
            if (install(group)) {
                lua_setreadonly(vm, -1, true);
                lua_setfield(vm, -2, group);
            } else {
                lua_pop(vm, 1);
            }
        }
        lua_setreadonly(vm, -1, true);
        lua_setglobal(vm, "ctx");
    }
    lua_pushlightuserdata(vm, &call.module);
    lua_pushcclosure(vm, import_module, "require", 1);
    lua_setglobal(vm, "require");

    if (luau_load(vm, call.chunk_name.c_str(), call.bytecode.data(), call.bytecode.size(), 0) != LUA_OK) {
        lua_error(vm);
    }
    lua_call(vm, 0, 1);
    if (!lua_istable(vm, -1)) {
        luaL_error(vm, "Script module must return a table");
    }
    for (const auto* name : {"start", "fixed_update", "post_physics", "stop"}) {
        lua_rawgetfield(vm, -1, name);
        if (!lua_isnil(vm, -1) && !lua_isfunction(vm, -1)) {
            luaL_error(vm, "Lifecycle export %s must be a function", name);
        }
        lua_pop(vm, 1);
    }
    lua_setreadonly(vm, -1, true);
    call.module.exports = lua_ref(vm, -1);
    return 0;
}

struct CallbackCall {
    LoadedModule& module;
    const char* name;
    bool fixed_update;
};

int invoke_callback(lua_State* vm)
{
    const auto& call = *static_cast<const CallbackCall*>(lua_touserdata(vm, 1));
    push_export_field(vm, call.module, call.name);
    if (lua_isnil(vm, -1)) {
        return 0;
    }
    if (call.fixed_update) {
        lua_pushnumber(vm, tick_seconds);
    }
    lua_call(vm, call.fixed_update ? 1 : 0, 0);
    return 0;
}

struct CombatCall {
    const LoadedModule& module;
    const combat::CombatFrame& frame;
    combat::CombatDecision decision;
};

int invoke_combat(lua_State* vm)
{
    auto& call = *static_cast<CombatCall*>(lua_touserdata(vm, 1));
    push_export_field(vm, call.module, "combat_update");
    if (!lua_isfunction(vm, -1)) luaL_error(vm, "Script must export combat_update");
    detail::push_combat_frame(vm, call.frame);
    lua_call(vm, 1, 1);
    call.decision = detail::read_combat_decision(vm);
    return 0;
}

struct GameplayCall {
    const LoadedModule& module;
    const gameplay::Frame& frame;
    gameplay::Decision decision;
};

int invoke_gameplay(lua_State* vm)
{
    auto& call = *static_cast<GameplayCall*>(lua_touserdata(vm, 1));
    push_export_field(vm, call.module, "gameplay_update");
    if (!lua_isfunction(vm, -1)) luaL_error(vm, "Script must export gameplay_update");
    const auto& frame = call.frame;
    lua_createtable(vm, 0, 9);
    const auto number = [&](const char* key, double value) {
        lua_pushnumber(vm, value);
        lua_rawsetfield(vm, -2, key);
    };
    const auto flag = [&](const char* key, bool value) {
        lua_pushboolean(vm, value);
        lua_rawsetfield(vm, -2, key);
    };
    number("tick", static_cast<double>(frame.tick));
    number("health", frame.health);
    number("cooldown_ticks", static_cast<double>(frame.cooldown_ticks));
    number("move_x", frame.move_x);
    number("move_y", frame.move_y);
    flag("attack_pressed", frame.attack_pressed);
    flag("attack_held", frame.attack_held);
    flag("dash_pressed", frame.dash_pressed);
    flag("interact_pressed", frame.interact_pressed);
    lua_setreadonly(vm, -1, true);
    lua_call(vm, 1, 1);
    if (!lua_istable(vm, -1)) luaL_error(vm, "gameplay_update must return a GameplayDecision table");
    const auto decision = [&](const char* key) {
        lua_rawgetfield(vm, -1, key);
        if (!lua_isboolean(vm, -1)) luaL_error(vm, "gameplay_update requires a boolean %s", key);
        const bool value = lua_toboolean(vm, -1);
        lua_pop(vm, 1);
        return value;
    };
    lua_rawgetfield(vm, -1, "speed_scale");
    if (lua_type(vm, -1) != LUA_TNUMBER) luaL_error(vm, "gameplay_update requires a numeric speed_scale");
    const double speed = lua_tonumber(vm, -1);
    lua_pop(vm, 1);
    if (!std::isfinite(speed) || speed < 0 || speed > 2) luaL_error(vm, "speed_scale must be in [0, 2]");
    call.decision = {speed, decision("attack"), decision("dash"), decision("slash")};
    return 0;
}

struct ArenaCall {
    const LoadedModule& module;
    const arena::Frame& frame;
    arena::EnemyDecision enemy;
    arena::RoundState round;
    bool pre_physics;
};

int invoke_arena(lua_State* vm)
{
    auto& call = *static_cast<ArenaCall*>(lua_touserdata(vm, 1));
    push_export_field(vm, call.module, call.pre_physics ? "enemy_update" : "round_update");
    if (!lua_isfunction(vm, -1)) luaL_error(vm, "Missing selected arena callback");
    detail::push_arena_frame(vm, call.frame);
    lua_call(vm, 1, 1);
    if (call.pre_physics) call.enemy = detail::read_enemy_decision(vm);
    else call.round = detail::read_round_state(vm);
    return 0;
}

struct StateCall {
    const LoadedModule& module;
    arena::ScriptCheckpoint& value;
    bool enemy;
    bool restore;
};

int invoke_state(lua_State* vm)
{
    auto& call = *static_cast<StateCall*>(lua_touserdata(vm, 1));
    push_export_field(vm, call.module, "state_version");
    luaL_checktype(vm, -1, LUA_TNUMBER);
    if (lua_tonumber(vm, -1) != call.value.version) luaL_error(vm, "Unsupported arena state version");
    lua_pop(vm, 1);
    push_export_field(vm, call.module, call.restore ? "restore_state" : "export_state");
    luaL_checktype(vm, -1, LUA_TFUNCTION);
    if (call.restore) {
        if (call.enemy) lua_pushnumber(vm, static_cast<double>(call.value.active_until));
        else {
            const auto state = arena::name(call.value.round);
            lua_pushlstring(vm, state.data(), state.size());
        }
        lua_call(vm, 1, 0);
    } else {
        lua_call(vm, 0, 1);
        if (call.enemy) {
            luaL_checktype(vm, -1, LUA_TNUMBER);
            const auto tick = lua_tonumber(vm, -1);
            if (!std::isfinite(tick) || std::floor(tick) != tick || tick < 0 ||
                tick > static_cast<double>(call.value.tick + 36'000)) luaL_error(vm, "Invalid enemy timer");
            call.value.active_until = static_cast<std::uint64_t>(tick);
        } else {
            call.value.round = detail::read_round_state(vm);
        }
    }
    return 0;
}

kernel::Result<void> protected_call(VmState& session, lua_State* vm, lua_CFunction function,
    void* payload, const std::string& file, std::string_view default_code)
{
    session.interrupts_left = session.limits.interrupts_per_call;
    session.interrupted = false;
    session.allocation_failed = false;
    session.binding_error.clear();
    const auto top = lua_gettop(vm);
    const int status = lua_cpcall(vm, function, payload);
    const char* error = status == LUA_OK || lua_type(vm, -1) != LUA_TSTRING ? nullptr : lua_tostring(vm, -1);
    std::string message = error ? error : "Protected Luau call failed";
    lua_settop(vm, top);

    if (session.interrupted || session.allocation_failed || status == LUA_ERRMEM) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_LIMIT",
            session.interrupted ? "Luau interrupt budget exceeded" : "Luau memory budget exceeded", file});
    }
    if (!session.binding_error.empty()) {
        return std::unexpected(kernel::Diagnostic{std::string(default_code),
            std::move(session.binding_error), file});
    }
    if (status != LUA_OK) {
        return std::unexpected(kernel::Diagnostic{std::string(default_code), std::move(message), file});
    }
    return {};
}

kernel::Result<void> transfer_arena(VmState& session, arena::ScriptCheckpoint& value, bool restore)
{
    const auto invalid = [] {
        return std::unexpected(kernel::Diagnostic{"E_ARENA_STATE", "Arena state or heartbeat is incompatible", ""});
    };
    if (!session.started || session.stopped || session.in_callback || session.last_post_tick != session.tick ||
        !session.arena_enabled || !session.enemy_enabled || session.timers.size() != 1 ||
        value.version != 1 || !value.tick || value.tick > (std::uint64_t{1} << 53) - 36'001 ||
        !value.heartbeat_remaining || value.heartbeat_remaining > 60 || value.active_until > value.tick + 36'000 ||
        arena::name(value.round).empty()) return invalid();
    const auto& timer = session.timers.front();
    if (timer.callback != "heartbeat" || timer.owner->source.name != arena::rules_script ||
        timer.owner->generation != timer.generation) return invalid();
    for (auto id : {arena::enemy_script, arena::rules_script}) {
        const auto module = session.modules.find(id);
        if (module == session.modules.end() || !module->second->active) return invalid();
        StateCall call{*module->second, value, id == arena::enemy_script, restore};
        if (auto result = protected_call(session, call.module.thread, invoke_state, &call, call.module.file(),
                                         "E_ARENA_STATE"); !result) return result;
    }
    return {};
}

kernel::Result<void> commit_callback(VmState& session, kernel::Result<void> result)
{
    session.in_callback = false;
    session.phase = Phase::other;
    if (result && !session.staged_mutations.empty()) {
        result = session.world.apply(session.staged_mutations);
    }
    if (result) {
        for (auto& timer : session.staged_timers) {
            session.timers.push_back(std::move(timer));
        }
        for (const auto& intent : session.staged_movement) write_intent(session.movement, intent);
    }
    session.staged_mutations.clear();
    session.staged_timers.clear();
    session.staged_movement.clear();
    return result;
}

kernel::Result<void> run_callback(VmState& session, LoadedModule& module, const char* name, Phase phase = Phase::other)
{
    session.in_callback = true;
    session.phase = phase;
    CallbackCall call{module, name, phase != Phase::other};
    return commit_callback(session, protected_call(session, module.thread, invoke_callback, &call, module.file(), "E_SCRIPT_RUNTIME"));
}

void keep_first(std::optional<kernel::Diagnostic>& error, kernel::Result<void> result)
{
    if (!result && !error) {
        error = std::move(result.error());
    }
}

}

namespace detail {

int find_entity(lua_State* vm)
{
    expect_arguments(vm, 1);
    const auto parsed = kernel::Uuid::parse(string_argument(vm, 1));
    if (!parsed) {
        reject(vm, "Invalid entity UUID");
    }
    const auto found = state(vm).world.resolve(*parsed);
    if (!found) {
        reject(vm, "Entity UUID is not present in this world");
    }
    auto* userdata = static_cast<kernel::Handle*>(lua_newuserdatatagged(vm, sizeof(kernel::Handle), entity_tag));
    std::construct_at(userdata, *found);
    return 1;
}

int entity_position(lua_State* vm)
{
    expect_arguments(vm, 1);
    const auto handle = entity_argument(vm, 1);
    const auto position = state(vm).world.position(handle);
    if (!position) {
        reject(vm, "Stale entity handle");
    }
    lua_pushnumber(vm, position->x);
    lua_pushnumber(vm, position->y);
    lua_pushnumber(vm, position->z);
    return 3;
}

int move_entity(lua_State* vm)
{
    expect_arguments(vm, 4);
    auto& session = mutation_session(vm);
    const auto handle = entity_argument(vm, 1);
    const kernel::Vec3 delta{number_argument(vm, 2), number_argument(vm, 3), number_argument(vm, 4)};
    session.staged_mutations.emplace_back(world::Move{handle, delta});
    return 0;
}

int spawn_entity(lua_State* vm)
{
    expect_arguments(vm, 3);
    auto& session = mutation_session(vm);
    const kernel::Vec3 position{number_argument(vm, 1), number_argument(vm, 2), number_argument(vm, 3)};
    session.staged_mutations.emplace_back(world::Spawn{kernel::Uuid::generate(), position});
    return 0;
}

int schedule_timer(lua_State* vm)
{
    expect_arguments(vm, 2);
    auto& session = mutation_session(vm);
    auto* owner = static_cast<LoadedModule*>(lua_touserdata(vm, lua_upvalueindex(1)));
    const auto ticks = number_argument(vm, 1);
    const auto callback = string_argument(vm, 2);
    if (ticks <= 0 || ticks != std::floor(ticks) || ticks > 4294967295.0
        || session.stopping || callback.empty() || callback.size() > 64
        || callback.find('\0') != std::string_view::npos) {
        reject(vm, "Invalid timer delay or callback");
    }
    if (session.timers.size() + session.staged_timers.size() >= session.limits.timers) {
        reject(vm, "Timer budget exceeded");
    }
    const auto delay = static_cast<std::uint64_t>(ticks);
    if (delay > std::numeric_limits<std::uint64_t>::max() - session.tick) {
        reject(vm, "Timer tick overflow");
    }
    const std::string name(callback);
    push_export_field(vm, *owner, name.c_str());
    if (!lua_isfunction(vm, -1)) {
        reject(vm, "Timer callback is not exported by its owner");
    }
    lua_pop(vm, 1);
    session.staged_timers.push_back({owner, owner->generation, session.tick + delay, name});
    return 0;
}

int find_path(lua_State* vm)
{
    expect_arguments(vm, 2);
    const auto& session = navigation_session(vm);
    const auto start = vector_argument(vm, 1);
    const auto goal = vector_argument(vm, 2);
    const auto result = session.navigation->find_path(start, goal);
    if (!result) reject(vm, result.error().message.c_str());
    publish_path(vm, start, goal, *result);
    return 1;
}

int move_toward(lua_State* vm)
{
    expect_arguments(vm, 3);
    const auto& session = navigation_session(vm);
    const auto entity = entity_argument(vm, 1);
    const auto& grant = movement_grant(vm, entity);
    const auto goal = vector_argument(vm, 2);
    const auto speed = number_argument(vm, 3);
    const auto matrix = session.world.world_transform(entity);
    if (!matrix) reject(vm, "Stale navigation actor");
    const auto& translation = matrix->rows[3];
    const kernel::Vec3 start{translation[0], translation[1], translation[2]};
    const auto result = session.navigation->steer(start, goal, speed);
    if (!result) reject(vm, result.error().message.c_str());
    stage_movement(vm, grant, result->velocity_mps);
    publish_path(vm, start, goal, result->path);
    return 1;
}

int desired_velocity(lua_State* vm)
{
    expect_arguments(vm, 2);
    navigation_session(vm);
    const auto& grant = movement_grant(vm, entity_argument(vm, 1));
    stage_movement(vm, grant, vector_argument(vm, 2));
    return 0;
}

}

struct Runtime::Impl : VmState {
    using VmState::VmState;
};

Runtime::Runtime(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Runtime::~Runtime() = default;

kernel::Result<std::unique_ptr<Runtime>> Runtime::create(
    world::PlayWorld& world, std::span<const ModuleSource> modules,
    std::span<const std::string> selected_modules, Limits limits, NavigationContext navigation)
{
    if (std::ranges::find(selected_modules, "maha.script.luau") == selected_modules.end()) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_API", "Luau is not selected", "maha.script.luau"});
    }
    if (limits.memory_bytes == 0 || limits.interrupts_per_call == 0
        || limits.commands_per_call > 65536 || limits.timers > 65536) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_LIMIT", "Invalid session limits", ""});
    }
    const auto selected = [&](std::string_view id) {
        return std::ranges::find(selected_modules, id) != selected_modules.end();
    };
    if (selected("maha.navigation.grid") != (navigation.provider != nullptr)
        || (navigation.provider && navigation.provider->world_epoch() != world.epoch())) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_API",
            "Selected navigation requires a provider for this play world", "maha.navigation.grid"});
    }
    std::set<std::array<std::uint8_t, 16>> controlled;
    for (const auto& grant : navigation.motor_grants) {
        if (!navigation.provider || !selected("maha.move.character") || !grant.owner
            || std::ranges::find(modules, grant.module, &ModuleSource::name) == modules.end()
            || !world.resolve(grant.entity) || !controlled.insert(grant.entity.bytes).second) {
            return std::unexpected(kernel::Diagnostic{"E_SCRIPT_API", "Invalid or duplicate Luau motor grant", grant.module});
        }
    }
    const auto surface = build_api_surface(selected_modules);
    if (!surface) {
        return std::unexpected(surface.error());
    }
    const auto checked = detail::check_sources(modules, *surface);
    if (!checked) {
        return std::unexpected(checked.error());
    }

    auto session = std::make_unique<Impl>(world, limits, navigation);
    session->combat_enabled = std::ranges::find(selected_modules, combat::module_id) != selected_modules.end();
    session->enemy_enabled = selected(arena::enemy_module);
    session->arena_enabled = selected(arena::rules_module);
    session->staged_mutations.reserve(limits.commands_per_call);
    session->staged_timers.reserve(limits.commands_per_call);
    session->timers.reserve(limits.timers);
    session->staged_movement.reserve(navigation.motor_grants.size());
    session->movement.reserve(navigation.motor_grants.size() * 2);
    if (navigation.provider) session->navigation_trace.reserve(navigation_trace_capacity);
    session->vm = lua_newstate(allocate, session.get());
    if (!session->vm) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_LIMIT", "Cannot allocate a Luau state", ""});
    }
    lua_callbacks(session->vm)->userdata = session.get();
    lua_callbacks(session->vm)->interrupt = interrupt;
    if (auto opened = protected_call(*session, session->vm, open_libraries, nullptr, "@maha", "E_SCRIPT_VM"); !opened) {
        return std::unexpected(std::move(opened.error()));
    }
    for (const auto* source : *checked) {
        auto module = std::make_unique<LoadedModule>(LoadedModule{*source});
        const auto bytecode = Luau::compile(source->source);
        if (auto created = protected_call(*session, session->vm, create_thread, module.get(), module->file(), "E_SCRIPT_VM"); !created) {
            return std::unexpected(std::move(created.error()));
        }
        const auto chunk_name = "@" + module->file();
        LoadCall load{*module, selected_modules, bytecode, chunk_name};
        if (auto loaded = protected_call(*session, module->thread, load_module, &load, module->file(), "E_SCRIPT_LOAD"); !loaded) {
            return std::unexpected(std::move(loaded.error()));
        }
        session->modules.emplace(module->source.name, module.get());
        session->load_order.push_back(std::move(module));
    }
    return std::unique_ptr<Runtime>(new Runtime(std::move(session)));
}

kernel::Result<void> Runtime::start()
{
    if (impl_->started || impl_->stopped) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_SESSION", "Script session cannot start twice", ""});
    }
    impl_->started = true;
    for (auto& module : impl_->load_order) {
        module->active = true;
        if (auto result = run_callback(*impl_, *module, "start"); !result) {
            stop();
            return result;
        }
    }
    return {};
}

kernel::Result<void> Runtime::fixed_update()
{
    if (!impl_->started || impl_->stopped || impl_->tick == std::numeric_limits<std::uint64_t>::max()) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_SESSION", "Script session cannot advance", ""});
    }
    ++impl_->tick;
    std::erase_if(impl_->movement, [&](const auto& intent) { return intent.owner.tick < impl_->tick; });
    std::optional<kernel::Diagnostic> error;
    std::vector<Timer> due;
    std::erase_if(impl_->timers, [&](Timer& timer) {
        if (timer.due > impl_->tick) {
            return false;
        }
        due.push_back(std::move(timer));
        return true;
    });
    for (auto& timer : due) {
        if (timer.owner->active && timer.owner->generation == timer.generation) {
            keep_first(error, run_callback(*impl_, *timer.owner, timer.callback.c_str()));
        }
    }
    for (auto& module : impl_->load_order) {
        keep_first(error, run_callback(*impl_, *module, "fixed_update", Phase::pre_physics));
    }
    if (error) {
        return std::unexpected(std::move(*error));
    }
    return {};
}

kernel::Result<void> Runtime::post_physics()
{
    if (!impl_->started || impl_->stopped || impl_->tick == 0 || impl_->last_post_tick == impl_->tick) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_SESSION", "Post-physics requires a new completed tick", ""});
    }
    impl_->last_post_tick = impl_->tick;
    std::optional<kernel::Diagnostic> error;
    for (auto& module : impl_->load_order) {
        keep_first(error, run_callback(*impl_, *module, "post_physics", Phase::post_physics));
    }
    if (error) return std::unexpected(std::move(*error));
    return {};
}

kernel::Result<void> Runtime::stop()
{
    if (impl_->stopped) {
        return {};
    }
    impl_->stopping = true;
    impl_->timers.clear();
    std::optional<kernel::Diagnostic> error;
    for (auto it = impl_->load_order.rbegin(); it != impl_->load_order.rend(); ++it) {
        auto& module = **it;
        if (module.active) {
            keep_first(error, run_callback(*impl_, module, "stop"));
            module.active = false;
            ++module.generation;
        }
    }
    impl_->stopped = true;
    impl_->movement.clear();
    if (error) {
        return std::unexpected(std::move(*error));
    }
    return {};
}

std::uint64_t Runtime::tick() const { return impl_->tick; }
std::size_t Runtime::pending_timers() const { return impl_->timers.size(); }

kernel::Result<arena::ScriptCheckpoint> Runtime::arena_checkpoint()
{
    arena::ScriptCheckpoint state;
    state.tick = impl_->tick;
    if (!impl_->timers.empty()) state.heartbeat_remaining = impl_->timers.front().due - state.tick;
    if (auto result = transfer_arena(*impl_, state, false); !result) return std::unexpected(result.error());
    return state;
}

kernel::Result<void> Runtime::restore_arena(const arena::ScriptCheckpoint& checkpoint)
{
    // Only a new candidate can receive state. Its own timer and subscription keep their new owners.
    if (impl_->tick) return std::unexpected(kernel::Diagnostic{"E_ARENA_STATE", "Arena already advanced", ""});
    auto state = checkpoint;
    if (auto result = transfer_arena(*impl_, state, true); !result) return result;
    impl_->tick = impl_->last_post_tick = state.tick;
    impl_->timers.front().due = state.tick + state.heartbeat_remaining;
    return {};
}

std::vector<contracts::MoveIntent> Runtime::movement_intents() const
{
    std::vector<contracts::MoveIntent> current;
    for (const auto& intent : impl_->movement) {
        if (intent.owner.tick == impl_->tick) current.push_back(intent);
    }
    return current;
}

std::span<const NavigationTrace> Runtime::navigation_trace() const { return impl_->navigation_trace; }

kernel::Result<std::unique_ptr<Runtime>> Runtime::create_gameplay(world::PlayWorld& world, std::string_view source)
{
    if (source.size() > 8192 || !(source.starts_with("--!strict\n") || source.starts_with("--!strict\r\n")) ||
        source.contains("--!nocheck") || source.contains("--!nonstrict") || source.contains('\0')) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_TYPE", "Expected strict gameplay Luau up to 8192 bytes", "gameplay.luau"});
    }
    const std::array<std::string, 2> selected{"maha.script.luau", std::string(combat::module_id)};
    const std::array modules{ModuleSource{"gameplay", std::string(source), "gameplay.luau", {}}};
    auto probe = create(world, modules, selected);
    if (!probe) return std::unexpected(std::move(probe.error()));
    constexpr std::array<gameplay::Frame, 4> frames{{
        {1, 100, 0}, {2, 100, 0, 1, 0, true, true}, {3, 20, 4, 0, -1, false, true, true, true}, {4, 0, 0}
    }};
    for (const auto& frame : frames) {
        auto result = (*probe)->gameplay_update(frame);
        if (!result) return std::unexpected(std::move(result.error()));
    }
    // Probe state must never leak into a play session.
    return create(world, modules, selected);
}

kernel::Result<gameplay::Decision> Runtime::gameplay_update(const gameplay::Frame& frame)
{
    const auto found = impl_->modules.find("gameplay");
    if (!impl_->combat_enabled || impl_->started || impl_->stopped || found == impl_->modules.end()) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_API", "Invalid gameplay session", "gameplay.luau"});
    }
    GameplayCall call{*found->second, frame, {}};
    if (auto result = protected_call(*impl_, call.module.thread, invoke_gameplay, &call,
            call.module.file(), "E_SCRIPT_RUNTIME"); !result) {
        return std::unexpected(std::move(result.error()));
    }
    return call.decision;
}

kernel::Result<combat::CombatDecision> Runtime::combat_update(std::string_view module, const combat::CombatFrame& frame)
{
    const auto found = impl_->modules.find(module);
    constexpr std::uint64_t exact_limit = (std::uint64_t{1} << 53) - 1;
    if (!impl_->combat_enabled || impl_->started || impl_->stopped || found == impl_->modules.end()
        || frame.tick > exact_limit || frame.cooldown_until > exact_limit
        || (frame.attack_tick && *frame.attack_tick > frame.tick)) {
        return std::unexpected(kernel::Diagnostic{"E_COMBAT_SCRIPT", "Invalid combat rule session or tick", std::string(module)});
    }
    CombatCall call{*found->second, frame, {}};
    if (auto result = protected_call(*impl_, call.module.thread, invoke_combat, &call,
            call.module.file(), "E_COMBAT_SCRIPT"); !result) {
        return std::unexpected(std::move(result.error()));
    }
    return call.decision;
}

kernel::Result<arena::EnemyDecision> Runtime::enemy_update(const arena::Frame& frame)
{
    const auto found = impl_->modules.find(arena::enemy_script);
    if (!impl_->enemy_enabled || !impl_->started || impl_->stopped || found == impl_->modules.end()
        || frame.tick == 0 || frame.tick != impl_->tick || impl_->last_post_tick == impl_->tick) {
        return std::unexpected(kernel::Diagnostic{"E_ARENA_CALLBACK", "Enemy update requires an active pre-physics arena tick", ""});
    }
    const auto& module = *found->second;
    ArenaCall call{module, frame, {}, {}, true};
    impl_->in_callback = true;
    impl_->phase = Phase::pre_physics;
    const auto result = commit_callback(*impl_, protected_call(*impl_, module.thread, invoke_arena, &call,
        module.file(), "E_ARENA_SCRIPT"));
    if (!result) return std::unexpected(result.error());
    return call.enemy;
}

kernel::Result<arena::Subscription> Runtime::round_subscription() const
{
    const auto found = impl_->modules.find(arena::rules_script);
    if (!impl_->arena_enabled || !impl_->started || impl_->stopped || found == impl_->modules.end()) {
        return std::unexpected(kernel::Diagnostic{"E_ARENA_CALLBACK", "No round rules subscription is active", ""});
    }
    const auto& module = *found->second;
    push_export_field(module.thread, module, "round_update");
    const bool callback = lua_isfunction(module.thread, -1);
    lua_pop(module.thread, 1);
    if (!module.active || !callback) {
        return std::unexpected(kernel::Diagnostic{"E_ARENA_CALLBACK", "No round update callback is registered", module.file()});
    }
    return arena::Subscription{impl_->world.epoch()};
}

kernel::Result<arena::RoundState> Runtime::round_update(arena::Subscription subscription, const arena::Frame& frame)
{
    const auto active = round_subscription();
    if (!active || subscription.world_epoch != active->world_epoch || frame.tick != impl_->last_post_tick || frame.tick == 0) {
        return std::unexpected(kernel::Diagnostic{"E_ARENA_CALLBACK", "Round callback does not belong to the current world and completed tick", ""});
    }
    const auto& module = *impl_->modules.at(std::string(arena::rules_script));
    ArenaCall call{module, frame, {}, {}, false};
    const auto result = protected_call(*impl_, module.thread, invoke_arena, &call, module.file(), "E_ARENA_SCRIPT");
    if (!result) return std::unexpected(result.error());
    return call.round;
}

}
