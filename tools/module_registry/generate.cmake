cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED LOCK_FILE OR NOT DEFINED OUTPUT_FILE)
    message(FATAL_ERROR "Provide LOCK_FILE and OUTPUT_FILE to the module registry generator")
endif()

file(READ "${LOCK_FILE}" lock)
string(JSON modules_type TYPE "${lock}" modules)
string(JSON activation_type TYPE "${lock}" activation_order)
if(NOT modules_type STREQUAL "ARRAY" OR NOT activation_type STREQUAL "ARRAY")
    message(FATAL_ERROR "Lock modules and activation_order must be arrays")
endif()
string(JSON module_count LENGTH "${lock}" modules)
string(JSON activation_count LENGTH "${lock}" activation_order)
if(NOT module_count EQUAL activation_count)
    message(FATAL_ERROR "Every selected module must appear exactly once in activation_order")
endif()

set(module_ids)
set(native_ids)
if(module_count GREATER 0)
    math(EXPR last_module "${module_count} - 1")
    foreach(index RANGE ${last_module})
        string(JSON id GET "${lock}" modules ${index} id)
        string(JSON kind GET "${lock}" modules ${index} kind)
        if(NOT id MATCHES "^[a-z][a-z0-9_]*(\\.[a-z][a-z0-9_]*)+$" OR id IN_LIST module_ids)
            message(FATAL_ERROR "Invalid or duplicate module ID in lock: ${id}")
        endif()
        if(NOT kind MATCHES "^(native|luau|content)$")
            message(FATAL_ERROR "Invalid package kind in lock: ${kind}")
        endif()
        list(APPEND module_ids "${id}")
        if(kind STREQUAL "native")
            list(APPEND native_ids "${id}")
        endif()
    endforeach()
endif()

set(visited)
set(declarations "")
set(registrations "")
if(activation_count GREATER 0)
    math(EXPR last_activation "${activation_count} - 1")
    foreach(index RANGE ${last_activation})
        string(JSON id GET "${lock}" activation_order ${index})
        if(NOT id IN_LIST module_ids OR id IN_LIST visited)
            message(FATAL_ERROR "Invalid activation_order entry: ${id}")
        endif()
        list(APPEND visited "${id}")
        if(id IN_LIST native_ids)
            string(REPLACE "_" "_u" encoded "${id}")
            string(REPLACE "." "_d" encoded "${encoded}")
            string(APPEND declarations "ModuleDefinition RegisterModule_${encoded}();\n")
            string(APPEND registrations "        RegisterModule_${encoded}(),\n")
        endif()
    endforeach()
endif()

list(LENGTH native_ids native_count)
file(CONFIGURE OUTPUT "${OUTPUT_FILE}" @ONLY CONTENT [=[
#include "engine/modules/module_host.hpp"

#include <array>

namespace maha::modules {

@declarations@
std::span<const ModuleDefinition> linked_modules()
{
    static const std::array<ModuleDefinition, @native_count@> definitions{
@registrations@    };
    return definitions;
}

}
]=])
