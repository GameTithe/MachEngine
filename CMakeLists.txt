cmake_minimum_required(VERSION 3.25)
project(MachEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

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
    target_link_libraries(maha_commands PUBLIC maha_journal maha_kernel)
    target_compile_definitions(maha_commands PRIVATE
        "MAHA_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\""
        "MAHA_CMAKE_COMMAND=\"${CMAKE_COMMAND}\""
    )

    add_executable(maha apps/cli/main.cpp)
    target_link_libraries(maha PRIVATE maha_commands)
    target_compile_definitions(maha PRIVATE "MAHA_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")

    add_executable(maha_foundation_player apps/player/foundation_main.cpp)
    target_link_libraries(maha_foundation_player PRIVATE maha_registry maha_catalog)
    set_target_properties(maha_foundation_player PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/artifacts/$<CONFIG>"
    )
endif()

include(CTest)
if(BUILD_TESTING)
    if(WIN32)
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
