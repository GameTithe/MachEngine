cmake_minimum_required(VERSION 3.25)
option(MAHA_STATIC_PLAYER_RUNTIME "Link the Player build to the static MSVC runtime" OFF)
option(MAHA_WITH_AETHERFX "Enable the Windows x64 AetherFX runtime" OFF)
if(MAHA_STATIC_PLAYER_RUNTIME)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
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

function(maha_prepare_luau)
    if(TARGET Luau.Analysis)
        return()
    endif()
    string(JSON luau_url GET "${maha_toolchain}" luau source_url)
    string(JSON luau_hash GET "${maha_toolchain}" luau source_sha256)
    set(LUAU_BUILD_CLI OFF CACHE BOOL "" FORCE)
    set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(LUAU_BUILD_WEB OFF CACHE BOOL "" FORCE)
    set(LUAU_STATIC_CRT "${MAHA_STATIC_PLAYER_RUNTIME}" CACHE BOOL "" FORCE)
    FetchContent_Declare(luau URL "${luau_url}" URL_HASH "SHA256=${luau_hash}"
        DOWNLOAD_EXTRACT_TIMESTAMP OFF)
    FetchContent_MakeAvailable(luau)
endfunction()

add_subdirectory(schemas)
add_library(maha_catalog STATIC engine/modules/catalog.cpp engine/modules/parameters.cpp)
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

add_library(maha_render_graph STATIC engine/render/render_graph.cpp)
target_link_libraries(maha_render_graph PUBLIC maha_kernel)

add_library(maha_camera_view STATIC engine/camera/view.cpp)
target_link_libraries(maha_camera_view PUBLIC maha_kernel)

add_library(maha_module_host STATIC engine/modules/module_host.cpp)
target_link_libraries(maha_module_host PUBLIC maha_kernel)

add_subdirectory(modules/maha.assets)
if(WIN32 AND MAHA_WITH_AETHERFX)
    add_subdirectory(engine/vfx)
endif()
add_subdirectory(modules/maha.world)
add_subdirectory(modules/maha.animation)
if(WIN32 AND NOT MAHA_STATIC_PLAYER_RUNTIME)
    add_subdirectory(tools/assetcook)
endif()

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
if(WIN32 AND NOT MAHA_STATIC_PLAYER_RUNTIME)
    if(NOT TARGET MahaModule_maha_drender_dpbr)
        add_subdirectory(modules/maha.render.pbr)
    endif()
    if(NOT TARGET MahaModule_maha_drender_dtoon)
        add_subdirectory(modules/maha.render.toon)
    endif()
    add_subdirectory(tools/ibl_cook)
endif()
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

    add_library(maha_commands STATIC engine/commands/project.cpp engine/commands/launch.cpp engine/commands/authoring.cpp
        engine/commands/prefab.cpp engine/commands/assetdb.cpp engine/commands/combat_script.cpp
        engine/commands/module_settings.cpp engine/commands/native_game.cpp)
    target_link_libraries(maha_commands PUBLIC maha_journal maha_kernel PRIVATE maha_world_core maha_asset_ready)
    target_compile_options(maha_commands PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
    if(TARGET maha_asset_cook_core)
        target_compile_definitions(maha_commands PRIVATE MAHA_PROJECT_SEED_COOKER)
        target_link_libraries(maha_commands PRIVATE maha_asset_cook_core maha_animation_core)
    endif()
    if(TARGET MahaModule_maha_drender_dpbr AND TARGET MahaModule_maha_drender_dtoon)
        target_compile_definitions(maha_commands PRIVATE MAHA_STYLE_BUILD_PREFLIGHT)
        target_link_libraries(maha_commands PRIVATE MahaModule_maha_drender_dpbr MahaModule_maha_drender_dtoon)
    endif()
    find_program(MAHA_NODE_COMMAND NAMES node.exe node)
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
    # The CLI reads the compiled-in catalog path as UTF-8, just like Studio.
    target_compile_options(maha PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
    target_compile_definitions(maha PRIVATE "MAHA_SOURCE_ROOT=\"${CMAKE_CURRENT_SOURCE_DIR}\"")

    add_executable(maha_foundation_player apps/player/foundation_main.cpp)
    target_link_libraries(maha_foundation_player PRIVATE maha_registry maha_catalog)
    if(MahaModule_maha_dinteraction_dswitch IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_SWITCH)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_dinteraction_dswitch)
    endif()
    if(MahaModule_maha_dcombat_dmelee IN_LIST maha_selected_native_targets)
        target_sources(maha_foundation_player PRIVATE apps/player/combat_session.cpp)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_MELEE)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_dcombat_dmelee)
    endif()
    if(MahaModule_game_drules_darena IN_LIST maha_selected_native_targets)
        target_sources(maha_foundation_player PRIVATE apps/player/arena_round.cpp)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_ARENA)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_game_drules_darena MahaModule_maha_dai_dbasic)
    endif()
    if(MahaModule_maha_dphysics_djolt IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_JOLT)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_dphysics_djolt)
    endif()
    if(MahaModule_maha_dmove_dcharacter IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_CHARACTER_MOTOR)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_dmove_dcharacter)
    endif()
    if(MahaModule_maha_dcamera_dfirst_uperson IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_FIRST_PERSON)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_dcamera_dfirst_uperson)
    endif()
    if(MahaModule_maha_dcamera_dthird_uperson IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_THIRD_PERSON)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_dcamera_dthird_uperson)
    endif()
    if(MahaModule_maha_dcamera_dtop_udown IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_TOP_DOWN)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_dcamera_dtop_udown)
    endif()
    if(MahaModule_maha_daim_dcamera_uray IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_CAMERA_RAY)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_daim_dcamera_uray)
    endif()
    if(MahaModule_maha_daim_dcursor_uground IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_CURSOR_GROUND)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_daim_dcursor_uground)
    endif()
    if(MahaModule_maha_danimation IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_ANIMATION)
        target_link_libraries(maha_foundation_player PRIVATE maha_animation_core)
    endif()
    if(MahaModule_maha_dpresentation_dcharacter IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_CHARACTER_PRESENTATION)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_dpresentation_dcharacter)
    endif()
    if(MahaModule_maha_drender_dpbr IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_PBR)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_drender_dpbr)
    endif()
    if(MahaModule_maha_drender_dtoon IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_TOON)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_drender_dtoon)
    endif()
    if(MahaModule_maha_dnavigation_dgrid IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_NAVIGATION)
        target_link_libraries(maha_foundation_player PRIVATE MahaModule_maha_dnavigation_dgrid)
    endif()
    if(MahaModule_maha_dscript_dluau IN_LIST maha_selected_native_targets)
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PLAYER_HAS_LUAU)
        target_link_libraries(maha_foundation_player PRIVATE maha_script)
    endif()
    if(MahaModule_maha_dscript_dluau IN_LIST maha_selected_native_targets AND
       MahaModule_maha_drender_dcore IN_LIST maha_selected_native_targets AND
       MahaModule_maha_drender_ddx12 IN_LIST maha_selected_native_targets)
        find_package(Git QUIET)
        set(source_revision null)
        set(source_dirty null)
        if(Git_FOUND)
            execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                RESULT_VARIABLE revision_result OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            execute_process(COMMAND "${GIT_EXECUTABLE}" --no-optional-locks status --porcelain
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                RESULT_VARIABLE status_result OUTPUT_VARIABLE status OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(revision_result STREQUAL "0" AND revision MATCHES "^[0-9a-f]+$")
                set(source_revision "\"${revision}\"")
            endif()
            if(status_result STREQUAL "0")
                if(status STREQUAL "")
                    set(source_dirty false)
                else()
                    set(source_dirty true)
                endif()
            endif()
        endif()
        set(static_crt false)
        if(MSVC AND MAHA_STATIC_PLAYER_RUNTIME)
            set(static_crt true)
        endif()
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/player-source.json"
            "{\"source_revision\":${source_revision},\"source_dirty\":${source_dirty},\"static_crt\":${static_crt}}\n")
        target_sources(maha_foundation_player PRIVATE apps/player/primitive_session.cpp apps/player/asset_render_session.cpp
            apps/player/scene_style.cpp)
        if(NOT MAHA_STATIC_PLAYER_RUNTIME)
            target_sources(maha_foundation_player PRIVATE apps/player/benchmark.cpp)
            target_compile_definitions(maha_foundation_player PRIVATE MAHA_DEVELOPMENT_OVERLAY)
        endif()
        target_compile_definitions(maha_foundation_player PRIVATE MAHA_PRIMITIVE_PLAYER)
        if(TARGET maha_vfx)
            maha_link_vfx(maha_foundation_player)
        endif()
        target_link_libraries(maha_foundation_player PRIVATE maha_platform_win32 MahaModule_maha_drender_ddx12 maha_asset_ready)
    endif()
    set_target_properties(maha_foundation_player PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/artifacts/$<CONFIG>"
    )
endif()

include(CTest)
if(BUILD_TESTING)
    if(NOT TARGET MahaModule_maha_dinput)
        add_subdirectory(modules/maha.input)
    endif()
    if(NOT TARGET MahaModule_maha_dcontrol_dlook)
        add_subdirectory(modules/maha.control.look)
    endif()
    if(NOT TARGET MahaModule_maha_dcontrol_dorbit)
        add_subdirectory(modules/maha.control.orbit)
    endif()
    if(NOT TARGET MahaModule_maha_dcontrol_dtop_udown)
        add_subdirectory(modules/maha.control.top_down)
    endif()
    add_executable(input_tests tests/input_tests.cpp)
    target_link_libraries(input_tests PRIVATE maha_input_core maha_module_host MahaModule_maha_dinput
        MahaModule_maha_dcontrol_dlook MahaModule_maha_dcontrol_dorbit MahaModule_maha_dcontrol_dtop_udown)
    add_test(NAME action_control_replay COMMAND input_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/modules/maha.input/examples/default.action.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/input_replay/actions.json")
    if(WIN32)
        if(NOT TARGET MahaModule_maha_dphysics_djolt)
            add_subdirectory(modules/maha.physics.jolt)
        endif()
        add_executable(physics_query_tests tests/physics_query_tests.cpp)
        target_link_libraries(physics_query_tests PRIVATE MahaModule_maha_dphysics_djolt)
        add_test(NAME jolt_physics_queries COMMAND physics_query_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/physics_arena/query.scene.json")
        if(NOT TARGET MahaModule_maha_dnavigation_dgrid)
            add_subdirectory(modules/maha.navigation.grid)
        endif()
        if(NOT TARGET MahaModule_maha_dmove_dcharacter)
            add_subdirectory(modules/maha.move.character)
        endif()
        add_executable(character_motor_tests tests/character_motor_tests.cpp)
        target_link_libraries(character_motor_tests PRIVATE MahaModule_maha_dmove_dcharacter
            MahaModule_maha_dinput MahaModule_maha_dcontrol_dlook)
        add_test(NAME jolt_character_motor COMMAND character_motor_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/physics_arena/character.scene.json"
            "${CMAKE_CURRENT_BINARY_DIR}/character-motor.evidence.json")
        add_test(NAME character_player_cli COMMAND "${CMAKE_COMMAND}"
            "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/character_player_cli.cmake")
        set_tests_properties(character_player_cli PROPERTIES TIMEOUT 360)

        foreach(module IN ITEMS maha.camera.first_person maha.camera.third_person maha.camera.top_down
            maha.aim.camera_ray maha.aim.cursor_ground)
            string(REPLACE "_" "_u" module_target "${module}")
            string(REPLACE "." "_d" module_target "${module_target}")
            if(NOT TARGET MahaModule_${module_target})
                add_subdirectory("modules/${module}")
            endif()
        endforeach()
        set(camera_fixture_modules MahaModule_maha_dassets MahaModule_maha_dworld MahaModule_maha_dinput
            MahaModule_maha_dphysics_djolt MahaModule_maha_dmove_dcharacter)
        add_executable(first_person_tests tests/first_person_tests.cpp)
        target_link_libraries(first_person_tests PRIVATE ${camera_fixture_modules}
            MahaModule_maha_dcontrol_dlook MahaModule_maha_dcamera_dfirst_uperson MahaModule_maha_daim_dcamera_uray)
        add_test(NAME first_person_camera COMMAND first_person_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/physics_arena/character.scene.json"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/camera_views/first_person.json"
            "${CMAKE_CURRENT_BINARY_DIR}/first-person.evidence.json")
        add_executable(third_person_camera_tests tests/third_person_camera_tests.cpp)
        target_link_libraries(third_person_camera_tests PRIVATE ${camera_fixture_modules}
            MahaModule_maha_dcontrol_dorbit MahaModule_maha_dcamera_dthird_uperson)
        add_test(NAME third_person_camera COMMAND third_person_camera_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/physics_arena/third_person_corridor.scene.json"
            "${CMAKE_CURRENT_BINARY_DIR}/third-person.evidence.json")
        add_executable(top_down_camera_tests tests/top_down_camera_tests.cpp)
        target_link_libraries(top_down_camera_tests PRIVATE ${camera_fixture_modules}
            MahaModule_maha_dcontrol_dtop_udown MahaModule_maha_dcamera_dtop_udown MahaModule_maha_daim_dcursor_uground)
        add_test(NAME top_down_camera COMMAND top_down_camera_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/physics_arena/character.scene.json"
            "${CMAKE_CURRENT_BINARY_DIR}/top-down.evidence.json")
        add_test(NAME camera_player_cli COMMAND "${CMAKE_COMMAND}"
            "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}" "-DMAHA_TEST_CAMERA=ON"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/character_player_cli.cmake")
        set_tests_properties(camera_player_cli PROPERTIES TIMEOUT 360)
    endif()
    if(TARGET assetcook)
        if(NOT TARGET MahaModule_maha_dpresentation_dcharacter)
            add_subdirectory(modules/maha.presentation.character)
        endif()
        add_executable(character_presentation_tests tests/character_presentation_tests.cpp)
        target_link_libraries(character_presentation_tests PRIVATE MahaModule_maha_dpresentation_dcharacter maha_module_host)
        add_test(NAME character_presentation_contracts COMMAND character_presentation_tests)
        add_test(NAME character_presentation_player COMMAND "${CMAKE_COMMAND}"
            "-DMAHA=$<TARGET_FILE:maha>" "-DASSETCOOK=$<TARGET_FILE:assetcook>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/character_presentation_player.cmake")
        set_tests_properties(character_presentation_player PROPERTIES TIMEOUT 420)
        add_test(NAME render_asset_player COMMAND "${CMAKE_COMMAND}"
            "-DASSETCOOK=$<TARGET_FILE:assetcook>" "-DMAHA=$<TARGET_FILE:maha>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/render_asset_player.cmake")
        set_tests_properties(render_asset_player PROPERTIES TIMEOUT 400)
        add_executable(animation_pose_tests tests/animation_pose_tests.cpp)
        target_link_libraries(animation_pose_tests PRIVATE MahaModule_maha_danimation MahaModule_maha_dassets maha_module_host)
        add_test(NAME animation_pose_palette COMMAND "${CMAKE_COMMAND}"
            "-DASSETCOOK=$<TARGET_FILE:assetcook>" "-DMAHA=$<TARGET_FILE:maha>" "-DPLAYER=$<TARGET_FILE:maha_foundation_player>"
            "-DPOSE_TEST=$<TARGET_FILE:animation_pose_tests>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/animation_pose.cmake")
        add_test(NAME asset_cook COMMAND "${CMAKE_COMMAND}"
            "-DASSETCOOK=$<TARGET_FILE:assetcook>" "-DMAHA=$<TARGET_FILE:maha>"
            "-DPLAYER=$<TARGET_FILE:maha_foundation_player>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
             -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/assetcook.cmake")
    endif()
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
        if(NOT TARGET MahaModule_maha_drender_dcore)
            add_subdirectory(modules/maha.render.core)
        endif()
        if(NOT TARGET MahaModule_maha_dcombat_dmelee)
            add_subdirectory(modules/maha.combat.melee)
        endif()
        if(TARGET assetcook)
            add_test(NAME script_editor COMMAND "${CMAKE_COMMAND}"
                "-DMAHA=$<TARGET_FILE:maha>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/script_editor.cmake")
            set_tests_properties(script_editor PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
            add_test(NAME asset_db COMMAND "${CMAKE_COMMAND}"
                "-DMAHA=$<TARGET_FILE:maha>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/assetdb.cmake")
            add_executable(combat_melee_tests tests/combat_melee_tests.cpp)
            target_link_libraries(combat_melee_tests PRIVATE MahaModule_maha_dcombat_dmelee
                MahaModule_maha_dmove_dcharacter maha_script maha_input_core)
            add_test(NAME luau_melee_combat COMMAND "${CMAKE_COMMAND}"
                "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DASSETCOOK=$<TARGET_FILE:assetcook>"
                "-DCOMBAT_TEST=$<TARGET_FILE:combat_melee_tests>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/combat_melee.cmake")
            set_tests_properties(luau_melee_combat PROPERTIES TIMEOUT 360)
            add_test(NAME luau_arena_rounds COMMAND "${CMAKE_COMMAND}"
                "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DASSETCOOK=$<TARGET_FILE:assetcook>"
                "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/arena_rounds.cmake")
            set_tests_properties(luau_arena_rounds PROPERTIES TIMEOUT 540)
            add_test(NAME profile_transitions COMMAND "${CMAKE_COMMAND}"
                "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DASSETCOOK=$<TARGET_FILE:assetcook>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/profile_transitions.cmake")
            set_tests_properties(profile_transitions PROPERTIES TIMEOUT 1740 RUN_SERIAL TRUE
                ENVIRONMENT "CMAKE_BUILD_PARALLEL_LEVEL=3")
            if(MAHA_NODE_COMMAND)
                add_test(NAME editor_authoring COMMAND "${MAHA_NODE_COMMAND}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/authoring.mjs" "$<TARGET_FILE:maha>")
                set_tests_properties(editor_authoring PROPERTIES TIMEOUT 120)
            endif()
        endif()
        add_executable(luau_tests tests/luau_tests.cpp)
        add_executable(number_rule_tests tests/number_rule_tests.cpp)
        add_executable(native_game_tests tests/native_game_tests.cpp)
        target_compile_options(native_game_tests PRIVATE /utf-8)
        target_link_libraries(native_game_tests PRIVATE maha_commands)
        add_test(NAME native_game_commands COMMAND native_game_tests)
        target_link_libraries(number_rule_tests PRIVATE maha_number_rule)
        add_test(NAME luau_number_rule COMMAND number_rule_tests)
        target_link_libraries(luau_tests PRIVATE maha_script)
        target_compile_definitions(luau_tests PRIVATE MAHA_HAS_INPUT_TYPES)
        add_test(NAME luau_lifecycle COMMAND luau_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/foundation/primitive.scene.json")
        add_executable(navigation_grid_tests tests/navigation_grid_tests.cpp)
        target_link_libraries(navigation_grid_tests PRIVATE MahaModule_maha_dnavigation_dgrid
            MahaModule_maha_dmove_dcharacter maha_script)
        add_test(NAME navigation_grid_luau COMMAND navigation_grid_tests
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/navigation/grid.scene.json"
            "${CMAKE_CURRENT_BINARY_DIR}/navigation-grid.evidence.json")
        add_executable(dx12_renderer_tests tests/dx12_renderer_tests.cpp)
        add_executable(vfx_catalog_tests tests/vfx_catalog_tests.cpp)
        target_link_libraries(vfx_catalog_tests PRIVATE maha_asset_ready)
        add_test(NAME vfx_catalog COMMAND vfx_catalog_tests)
        if(TARGET maha_vfx)
            add_executable(vfx_session_tests tests/vfx_session_tests.cpp)
            maha_link_vfx(vfx_session_tests)
            get_target_property(vfx_bin maha_vfx MAHA_AETHERFX_BIN)
            add_test(NAME vfx_session COMMAND vfx_session_tests "${vfx_bin}/../../../examples/effects")
        endif()
        add_executable(dx12_vfx_tests tests/dx12_vfx_tests.cpp)
        target_link_libraries(dx12_vfx_tests PRIVATE MahaModule_maha_drender_ddx12 maha_platform_win32)
        add_test(NAME dx12_vfx_hardware COMMAND dx12_vfx_tests)
        set_tests_properties(dx12_vfx_hardware PROPERTIES TIMEOUT 180)
        if(NOT TARGET MahaModule_maha_drender_dtoon)
            add_subdirectory(modules/maha.render.toon)
        endif()
        target_link_libraries(dx12_renderer_tests PRIVATE MahaModule_maha_drender_ddx12 maha_platform_win32 MahaModule_maha_drender_dtoon)
        add_test(NAME dx12_renderer_hardware COMMAND dx12_renderer_tests)
        set_tests_properties(dx12_renderer_hardware PROPERTIES TIMEOUT 180)
        add_test(NAME dx12_scene_graph_hardware COMMAND dx12_renderer_tests --scene-graph)
        set_tests_properties(dx12_scene_graph_hardware PROPERTIES TIMEOUT 180)
        if(TARGET assetcook)
            add_test(NAME toon_reference COMMAND "${CMAKE_COMMAND}"
                "-DGPU_TEST=$<TARGET_FILE:dx12_renderer_tests>" "-DASSETCOOK=$<TARGET_FILE:assetcook>"
                "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/toon_reference.cmake")
            set_tests_properties(toon_reference PROPERTIES TIMEOUT 420)
        endif()
        add_executable(gpu_skin_parity_tests tests/gpu_skin_parity_tests.cpp)
        target_link_libraries(gpu_skin_parity_tests PRIVATE maha_asset_ready maha_module_host maha_platform_win32
            MahaModule_maha_dassets MahaModule_maha_danimation MahaModule_maha_dworld
            MahaModule_maha_drender_ddx12 MahaModule_maha_drender_dcore)
        add_test(NAME dx12_gpu_skin_parity COMMAND "${CMAKE_COMMAND}"
            "-DASSETCOOK=$<TARGET_FILE:assetcook>" "-DMAHA=$<TARGET_FILE:maha>"
            "-DGPU_TEST=$<TARGET_FILE:gpu_skin_parity_tests>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DBUILD_CONFIGURATION=$<CONFIG>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/gpu_skin_parity.cmake")
        set_tests_properties(dx12_gpu_skin_parity PROPERTIES TIMEOUT 360)
        if(TARGET ibl_cook)
            add_executable(pbr_reference_tests tests/pbr_reference_tests.cpp)
            target_link_libraries(pbr_reference_tests PRIVATE MahaModule_maha_drender_dpbr maha_ibl_cooker
                MahaModule_maha_drender_ddx12 maha_resolver maha_platform_win32)
            add_test(NAME pbr_reference COMMAND "${CMAKE_COMMAND}"
                "-DPBR_TEST=$<TARGET_FILE:pbr_reference_tests>" "-DIBL_COOK=$<TARGET_FILE:ibl_cook>"
                "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}"
                "-DBUILD_CONFIGURATION=$<CONFIG>" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/pbr_reference.cmake")
            set_tests_properties(pbr_reference PROPERTIES TIMEOUT 420)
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
        set_tests_properties(commands_cli PROPERTIES TIMEOUT 420)
        if(TARGET navigation_grid_tests AND TARGET third_person_camera_tests AND TARGET dx12_renderer_tests
           AND TARGET animation_pose_tests AND TARGET combat_melee_tests AND TARGET assetcook)
            add_test(NAME arena_compatibility COMMAND "${CMAKE_COMMAND}"
                "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DASSETCOOK=$<TARGET_FILE:assetcook>"
                "-DMAHA_SOURCE=${CMAKE_CURRENT_SOURCE_DIR}" "-DNAV_TEST=$<TARGET_FILE:navigation_grid_tests>"
                "-DTHIRD_PERSON_TEST=$<TARGET_FILE:third_person_camera_tests>" "-DDX12_TEST=$<TARGET_FILE:dx12_renderer_tests>"
                "-DPOSE_TEST=$<TARGET_FILE:animation_pose_tests>" "-DCOMBAT_TEST=$<TARGET_FILE:combat_melee_tests>"
                "-DN12_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/compatibility/profile_restarts.cmake"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/compatibility/run.cmake")
            set_tests_properties(arena_compatibility PROPERTIES RUN_SERIAL TRUE TIMEOUT 2100
                ENVIRONMENT "CMAKE_BUILD_PARALLEL_LEVEL=3")
        endif()
    endif()
    add_executable(render_graph_tests tests/render_graph_tests.cpp)
    target_link_libraries(render_graph_tests PRIVATE maha_render_graph)
    add_test(NAME render_graph_contracts COMMAND render_graph_tests)
    add_executable(catalog_tests tests/catalog_tests.cpp)
    target_link_libraries(catalog_tests PRIVATE maha_catalog)
    if(TARGET maha_resolver)
        target_link_libraries(catalog_tests PRIVATE maha_resolver)
        target_compile_definitions(catalog_tests PRIVATE MAHA_TEST_MODULE_RESOLVER)
    endif()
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
        add_executable(player_timing_tests tests/player_timing.cpp)
        target_link_libraries(player_timing_tests PRIVATE maha_camera_view)
        add_test(NAME player_timing COMMAND player_timing_tests)
        add_executable(platform_tests tests/platform_tests.cpp)
        target_link_libraries(platform_tests PRIVATE maha_platform_win32)
        add_test(NAME win32_platform_contracts COMMAND platform_tests)
    endif()
endif()

if(TARGET maha_script AND TARGET maha_input_core)
    target_link_libraries(maha_script PRIVATE maha_input_core)
    target_compile_definitions(maha_script PRIVATE MAHA_HAS_INPUT_TYPES)
endif()

# The editor dependencies must not enter a selected Player's configure or link graph.
if(WIN32 AND NOT MAHA_STATIC_PLAYER_RUNTIME AND
   MAHA_PLAYER_LOCK STREQUAL "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/module_host/lifecycle.lock.json")
    option(MAHA_BUILD_STUDIO "Build MachStudio with the native editor front end" ON)
    if(MAHA_BUILD_STUDIO)
        if(NOT TARGET MahaModule_maha_drender_ddx12)
            add_subdirectory(modules/maha.render.dx12)
        endif()
        add_subdirectory(apps/studio)
    endif()
endif()
