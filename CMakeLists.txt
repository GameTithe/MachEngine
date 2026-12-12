cmake_minimum_required(VERSION 3.25)
project(MachEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
include(CTest)

include(FetchContent)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/toolchain.lock.json" maha_toolchain)
string(JSON maha_json_url GET "${maha_toolchain}" nlohmann_json url)
string(JSON maha_json_sha256 GET "${maha_toolchain}" nlohmann_json sha256)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
FetchContent_Declare(nlohmann_json
    URL "${maha_json_url}"
    URL_HASH "SHA256=${maha_json_sha256}"
    DOWNLOAD_EXTRACT_TIMESTAMP OFF
)
FetchContent_MakeAvailable(nlohmann_json)

function(maha_prepare_luau)
    if(TARGET Luau.Analysis)
        return()
    endif()
    string(JSON luau_url GET "${maha_toolchain}" luau source_url)
    string(JSON luau_hash GET "${maha_toolchain}" luau source_sha256)
    set(LUAU_BUILD_CLI OFF CACHE BOOL "" FORCE)
    set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(LUAU_BUILD_WEB OFF CACHE BOOL "" FORCE)
    set(LUAU_STATIC_CRT ON CACHE BOOL "" FORCE)
    FetchContent_Declare(luau URL "${luau_url}" URL_HASH "SHA256=${luau_hash}"
        DOWNLOAD_EXTRACT_TIMESTAMP OFF)
    FetchContent_MakeAvailable(luau)
endfunction()

add_subdirectory(schemas)
add_library(maha_catalog STATIC engine/modules/catalog.cpp)
target_include_directories(maha_catalog PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(maha_catalog PUBLIC nlohmann_json::nlohmann_json PRIVATE maha_schema_resources)

if(WIN32)
    add_library(maha_resolver STATIC engine/modules/resolver.cpp)
    target_link_libraries(maha_resolver PUBLIC maha_catalog PRIVATE bcrypt)
    add_library(maha_journal STATIC engine/commands/journal.cpp)
    target_link_libraries(maha_journal PUBLIC maha_resolver)
endif()

add_library(maha_kernel STATIC engine/kernel/kernel.cpp)
target_include_directories(maha_kernel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(maha_module_host STATIC engine/modules/module_host.cpp)
target_link_libraries(maha_module_host PUBLIC maha_kernel)

add_subdirectory(modules/maha.assets)
add_subdirectory(modules/maha.world)

set(MAHA_PLAYER_LOCK "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/module_host/lifecycle.lock.json"
    CACHE FILEPATH "Resolved module lock for the native registration table")
file(READ "${MAHA_PLAYER_LOCK}" maha_selected_lock)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MAHA_PLAYER_LOCK}")
string(JSON maha_module_count LENGTH "${maha_selected_lock}" modules)
set(maha_selected_native_targets "")
if(maha_module_count GREATER 0)
    math(EXPR maha_last_module "${maha_module_count} - 1")
    foreach(index RANGE ${maha_last_module})
        string(JSON kind GET "${maha_selected_lock}" modules ${index} kind)
        string(JSON id GET "${maha_selected_lock}" modules ${index} id)
        if(kind STREQUAL "native")
            if(NOT id MATCHES "^[a-z][a-z0-9_]*(\\.[a-z][a-z0-9_]*)+$")
                message(FATAL_ERROR "Invalid native module ID: ${id}")
            endif()
            string(REPLACE "_" "_u" encoded "${id}")
            string(REPLACE "." "_d" encoded "${encoded}")
            set(native_target "MahaModule_${encoded}")
            set(native_directory "${CMAKE_CURRENT_SOURCE_DIR}/modules/${id}")
            if(NOT EXISTS "${native_directory}/CMakeLists.txt")
                message(FATAL_ERROR "Native module implementation is unavailable: ${id}")
            endif()
            if(id STREQUAL "maha.script.luau" AND NOT TARGET maha_script)
                maha_prepare_luau()
                add_subdirectory(engine/script)
            endif()
            if(NOT TARGET "${native_target}")
                add_subdirectory("${native_directory}")
            endif()
            if(NOT TARGET "${native_target}")
                message(FATAL_ERROR "Native package does not define ${native_target}")
            endif()
            list(APPEND maha_selected_native_targets "${native_target}")
        endif()
    endforeach()
endif()
set(maha_registry_source "${CMAKE_CURRENT_BINARY_DIR}/generated/module_registry.cpp")
set(maha_registry_script "${CMAKE_CURRENT_SOURCE_DIR}/tools/module_registry/generate.cmake")
add_custom_command(OUTPUT "${maha_registry_source}"
    COMMAND "${CMAKE_COMMAND}" "-DLOCK_FILE=${MAHA_PLAYER_LOCK}"
        "-DOUTPUT_FILE=${maha_registry_source}" -P "${maha_registry_script}"
    DEPENDS "${MAHA_PLAYER_LOCK}" "${maha_registry_script}"
    VERBATIM
)
add_library(maha_registry STATIC "${maha_registry_source}")
target_link_libraries(maha_registry PUBLIC maha_module_host PRIVATE ${maha_selected_native_targets})

if(WIN32)
    add_library(maha_platform_win32 STATIC engine/platform/win32/window.cpp)
    target_link_libraries(maha_platform_win32 PUBLIC maha_kernel PRIVATE user32)

    add_library(maha_commands STATIC engine/commands/project.cpp engine/commands/launch.cpp)
    target_link_libraries(maha_commands PUBLIC maha_journal maha_kernel PRIVATE maha_world_core)
    find_program(MAHA_NODE_COMMAND NAMES node node.exe)
    if(NOT MAHA_NODE_COMMAND)
        set(MAHA_NODE_COMMAND "")
    endif()
    target_compile_definitions(maha_commands PRIVATE
        "MAHA_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\""
        "MAHA_CMAKE_COMMAND=\"${CMAKE_COMMAND}\""
        "MAHA_NODE_COMMAND=\"${MAHA_NODE_COMMAND}\""
    )

    add_executable(maha apps/cli/main.cpp)
    target_link_libraries(maha PRIVATE maha_commands)
    target_compile_definitions(maha PRIVATE "MAHA_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")

    add_executable(maha_foundation_player apps/player/foundation_main.cpp)
    target_link_libraries(maha_foundation_player PRIVATE maha_registry maha_catalog)
    if(MahaModule_maha_drender_dcore IN_LIST maha_selected_native_targets AND
       MahaModule_maha_drender_ddx12 IN_LIST maha_selected_native_targets AND
       MahaModule_maha_dscript_dluau IN_LIST maha_selected_native_targets)
        find_package(Git QUIET)
        set(source_revision null)
        set(source_dirty null)
        if(Git_FOUND)
            execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                RESULT_VARIABLE revision_result OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            execute_process(COMMAND "${GIT_EXECUTABLE}" status --porcelain
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                RESULT_VARIABLE status_result OUTPUT_VARIABLE status OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(revision_result EQUAL 0 AND revision MATCHES "^[0-9a-f]+$")
                set(source_revision "\"${revision}\"")
            endif()
            if(status_result EQUAL 0)
                if(status STREQUAL "")
                    set(source_dirty false)
                else()
                    set(source_dirty true)
                endif()
            endif()
        endif()
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/player-source.json"
            "{\"source_revision\":${source_revision},\"source_dirty\":${source_dirty}}\n")
        target_sources(maha_foundation_player PRIVATE apps/player/primitive_session.cpp)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PRIMITIVE_PLAYER)
        target_link_libraries(maha_foundation_player PRIVATE maha_platform_win32 maha_script MahaModule_maha_drender_ddx12)
    endif()
    set_target_properties(maha_foundation_player PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/artifacts/$<CONFIG>"
    )
endif()

if(BUILD_TESTING)
    if(NOT TARGET MahaModule_maha_dinput)
        add_subdirectory(modules/maha.input)
    endif()
    add_executable(input_tests tests/input_tests.cpp)
    target_link_libraries(input_tests PRIVATE maha_input_core)
    add_test(NAME action_control_replay COMMAND input_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/maha.input/examples/default.action.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/input_replay/actions.json")
    add_executable(world_tests tests/world_tests.cpp)
    target_link_libraries(world_tests PRIVATE maha_world_core)
    add_test(NAME world_assets COMMAND world_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/foundation/primitive.scene.json")
    if(WIN32)
        if(NOT TARGET maha_script)
            maha_prepare_luau()
            add_subdirectory(engine/script)
        endif()
        if(NOT TARGET MahaModule_maha_drender_ddx12)
            add_subdirectory(modules/maha.render.dx12)
        endif()
        add_executable(luau_tests tests/luau_tests.cpp)
        target_link_libraries(luau_tests PRIVATE maha_script)
        target_compile_definitions(luau_tests PRIVATE MAHA_HAS_INPUT_TYPES)
        add_test(NAME luau_lifecycle COMMAND luau_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/foundation/primitive.scene.json")
        add_executable(dx12_renderer_tests tests/dx12_renderer_tests.cpp)
        target_link_libraries(dx12_renderer_tests PRIVATE MahaModule_maha_drender_ddx12 maha_platform_win32)
        add_test(NAME dx12_renderer_hardware COMMAND dx12_renderer_tests)
        set_tests_properties(dx12_renderer_hardware PROPERTIES TIMEOUT 180)
        if(MAHA_NODE_COMMAND)
            add_test(NAME agent_provider COMMAND "${MAHA_NODE_COMMAND}" --test
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/agent/provider.test.ts"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/agent/workflow.test.ts")
        endif()
        add_executable(resolver_tests tests/resolver_tests.cpp)
        target_link_libraries(resolver_tests PRIVATE maha_resolver)
        add_test(NAME module_resolver COMMAND resolver_tests)
        add_executable(journal_tests tests/journal_tests.cpp)
        target_link_libraries(journal_tests PRIVATE maha_journal)
        add_test(NAME change_journal COMMAND journal_tests)
        add_test(NAME commands_cli COMMAND "${CMAKE_COMMAND}"
            "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/commands_cli.cmake")
        set_tests_properties(commands_cli PROPERTIES TIMEOUT 300)
    endif()
    add_executable(catalog_tests tests/catalog_tests.cpp)
    target_link_libraries(catalog_tests PRIVATE maha_catalog)
    add_test(NAME module_catalog COMMAND catalog_tests)
    add_executable(module_host_tests tests/module_host_tests.cpp)
    target_link_libraries(module_host_tests PRIVATE maha_registry)
    add_test(NAME module_host_lifecycle COMMAND module_host_tests)
    add_test(NAME module_registry_generator COMMAND "${CMAKE_COMMAND}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/module_registry_generator.cmake")
    add_executable(maha_build_smoke tests/build_smoke.cpp)
    add_test(NAME build_smoke COMMAND maha_build_smoke)
    add_executable(kernel_tests tests/kernel_tests.cpp)
    target_link_libraries(kernel_tests PRIVATE maha_kernel)
    add_test(NAME kernel_contracts COMMAND kernel_tests)
    if(WIN32)
        add_executable(platform_tests tests/platform_tests.cpp)
        target_link_libraries(platform_tests PRIVATE maha_platform_win32)
        add_test(NAME win32_platform_contracts COMMAND platform_tests)
    endif()
endif()

if(TARGET maha_script AND TARGET maha_input_core)
    target_link_libraries(maha_script PRIVATE maha_input_core)
    target_compile_definitions(maha_script PRIVATE MAHA_HAS_INPUT_TYPES)
endif()
