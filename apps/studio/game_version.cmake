# Stamp the editor at build time. A new commit does not always cause CMake to reconfigure.
if(CMAKE_SCRIPT_MODE_FILE)
    cmake_minimum_required(VERSION 3.25)
    set(revision "")
    if(GIT_EXE AND EXISTS "${ROOT}/.git")
        execute_process(COMMAND "${GIT_EXE}" "--git-dir=${ROOT}/.git" rev-parse --verify HEAD
            WORKING_DIRECTORY "${ROOT}" OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET RESULT_VARIABLE result TIMEOUT 8)
        if(NOT result STREQUAL "0" OR NOT revision MATCHES "^[0-9a-f]+$")
            set(revision "")
        endif()
    endif()

    # Distinguish source archives and uncommitted edits even when the Git ID is missing or unchanged.
    file(GLOB_RECURSE inputs RELATIVE "${ROOT}" "${ROOT}/apps/*" "${ROOT}/engine/*"
        "${ROOT}/modules/*" "${ROOT}/presets/*" "${ROOT}/schemas/*" "${ROOT}/shaders/*"
        "${ROOT}/tools/assetcook/*" "${ROOT}/tools/module_registry/*" "${ROOT}/tools/creative/*.py"
        "${ROOT}/tools/character/*.py" "${ROOT}/tools/studio-agent/*.ts")
    file(GLOB agent RELATIVE "${ROOT}" "${ROOT}/tools/agent/*.ts")
    list(APPEND inputs ${agent})
    list(FILTER inputs EXCLUDE REGEX "/node_modules/|\\.test\\.ts$|/test_[^/]+\\.py$|\\.md$|/\\.")
    list(APPEND inputs CMakeLists.txt toolchain.lock.json)
    set(fingerprints "")
    foreach(input IN LISTS inputs)
        file(SHA256 "${ROOT}/${input}" digest)
        string(APPEND fingerprints "${input}:${digest}\n")
    endforeach()
    string(SHA256 source_hash "${fingerprints}")
    file(SHA256 "${ROOT}/toolchain.lock.json" lock_hash)
    file(READ "${ROOT}/toolchain.lock.json" lock)
    string(JSON luau GET "${lock}" luau revision)
    if(NOT luau MATCHES "^[0-9a-f]+$")
        message(FATAL_ERROR "Invalid Luau revision in toolchain.lock.json")
    endif()
    file(WRITE "${HEADER}.tmp"
        "#define MAHA_GAME_REVISION \"${revision}\"\n#define MAHA_GAME_SOURCE_HASH \"${source_hash}\"\n"
        "#define MAHA_GAME_TOOLCHAIN \"${lock_hash}\"\n#define MAHA_GAME_LUAU \"${luau}\"\n")
    file(COPY_FILE "${HEADER}.tmp" "${HEADER}" ONLY_IF_DIFFERENT)
    return()
endif()

find_package(Git QUIET)
set(game_header "${CMAKE_CURRENT_BINARY_DIR}/game_version.generated.hpp")
add_custom_target(studio_game_version
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}" "-DGIT_EXE=${GIT_EXECUTABLE}"
        "-DHEADER=${game_header}" -P "${CMAKE_CURRENT_LIST_FILE}"
    BYPRODUCTS "${game_header}" VERBATIM)
add_dependencies(studio_editor studio_game_version)
add_dependencies(maha_commands studio_game_version)
target_include_directories(maha_commands PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_sources(studio_editor PRIVATE game_project.cpp)
target_include_directories(studio_editor PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
if(Git_FOUND)
    set_property(SOURCE game_project.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        "MAHA_STUDIO_GIT=\"${GIT_EXECUTABLE}\"")
endif()

if(BUILD_TESTING)
    add_executable(studio_game_project_tests "${PROJECT_SOURCE_DIR}/tests/studio_game_project.cpp")
    target_compile_options(studio_game_project_tests PRIVATE /utf-8)
    target_link_libraries(studio_game_project_tests PRIVATE studio_editor shell32 dwmapi)
    add_test(NAME studio_game_project COMMAND studio_game_project_tests "${GIT_EXECUTABLE}")
endif()
