#pragma once

#include <lua.h>
#include <span>
#include <string>
#include <string_view>

namespace maha::script::detail {

int find_entity(lua_State* vm);
int entity_position(lua_State* vm);
int move_entity(lua_State* vm);
int spawn_entity(lua_State* vm);
int schedule_timer(lua_State* vm);
int find_path(lua_State* vm);
int move_toward(lua_State* vm);
int desired_velocity(lua_State* vm);

struct Binding {
    std::string_view owner;
    const char* name;
    std::string_view parameters;
    std::string_view returns;
    std::string_view lifetime;
    lua_CFunction invoke;
    std::string_view group{};
    bool requires_movement{};
};

std::span<const Binding> bindings();
bool selected(const Binding& binding, std::span<const std::string> modules);

}
