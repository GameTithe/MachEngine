string(JSON imgui_url GET "${maha_toolchain}" imgui source_url)
string(JSON imgui_hash GET "${maha_toolchain}" imgui source_sha256)
FetchContent_Declare(maha_imgui URL "${imgui_url}" URL_HASH "SHA256=${imgui_hash}" DOWNLOAD_EXTRACT_TIMESTAMP OFF)
FetchContent_MakeAvailable(maha_imgui)
set(imgui "${maha_imgui_SOURCE_DIR}")

add_library(studio_imgui STATIC
    "${imgui}/imgui.cpp" "${imgui}/imgui_draw.cpp" "${imgui}/imgui_widgets.cpp" "${imgui}/imgui_tables.cpp"
    "${imgui}/misc/cpp/imgui_stdlib.cpp" "${imgui}/backends/imgui_impl_win32.cpp" "${imgui}/backends/imgui_impl_dx12.cpp")
target_include_directories(studio_imgui PUBLIC "${imgui}" "${imgui}/backends" "${imgui}/misc/cpp")
target_compile_definitions(studio_imgui PUBLIC IMGUI_DEFINE_MATH_OPERATORS)
target_link_libraries(studio_imgui PRIVATE d3d12 dxgi d3dcompiler dwmapi)

add_library(maha_game_content STATIC ../player/asset_render_session.cpp ../player/game_content.cpp)
target_compile_definitions(maha_game_content PRIVATE MAHA_PLAYER_HAS_ANIMATION)
target_link_libraries(maha_game_content PUBLIC maha_asset_ready maha_world_core
    maha_module_host maha_resolver MahaModule_maha_dassets MahaModule_maha_danimation maha_animation_core
    MahaModule_maha_drender_dtoon)
add_library(studio_viewport STATIC viewport.cpp)
target_compile_definitions(studio_viewport PRIVATE MAHA_PLAYER_HAS_ANIMATION)
target_link_libraries(studio_viewport PUBLIC studio_imgui maha_game_content maha_camera_view MahaModule_maha_drender_dpbr)

add_subdirectory("${PROJECT_SOURCE_DIR}/engine/save" "${CMAKE_CURRENT_BINARY_DIR}/save")
add_library(studio_play STATIC play_session.cpp)
target_link_libraries(studio_play PUBLIC maha_commands maha_save_slot user32)

add_library(studio_compositor STATIC compositor.cpp model_preview.cpp preview_assets.cpp preview_dx12.cpp)
FetchContent_GetProperties(maha_cgltf SOURCE_DIR preview_cgltf)
target_include_directories(studio_compositor SYSTEM PRIVATE "${preview_cgltf}")
target_compile_options(studio_compositor PRIVATE /utf-8)
target_compile_definitions(studio_compositor PRIVATE MAHA_DEVELOPMENT_OVERLAY)
target_link_libraries(studio_compositor PUBLIC studio_imgui MahaModule_maha_drender_ddx12
    PRIVATE windowscodecs ole32 crypt32 d3dcompiler nlohmann_json::nlohmann_json maha_asset_import)

add_library(studio_editor STATIC document.cpp creation.cpp project_sections.cpp bridge.cpp editor.cpp clipboard_image.cpp ui.cpp panels.cpp setup.cpp
    wiki.cpp wiki_panel.cpp native_settings.cpp
    asset_ui.cpp asset_library_ui.cpp asset_generation_ui.cpp asset_client.cpp)
target_compile_options(studio_editor PRIVATE /utf-8)
target_compile_definitions(studio_editor PUBLIC "MAHA_SOURCE_ROOT=\"${PROJECT_SOURCE_DIR}\"")
target_link_libraries(studio_editor PUBLIC studio_viewport studio_play studio_compositor advapi32 comdlg32)

if(NOT TARGET maha_script)
    maha_prepare_luau()
    add_subdirectory("${PROJECT_SOURCE_DIR}/engine/script" "${PROJECT_BINARY_DIR}/engine/script")
endif()
add_executable(MachGameplayCheck gameplay_check.cpp)
target_compile_options(MachGameplayCheck PRIVATE /utf-8)
target_link_libraries(MachGameplayCheck PRIVATE maha_script nlohmann_json::nlohmann_json)
set_target_properties(MachGameplayCheck PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/$<CONFIG>")

add_executable(MachStudio WIN32 main.cpp)
add_dependencies(MachStudio MachGameplayCheck)
target_compile_options(MachStudio PRIVATE /utf-8)
target_compile_definitions(MachStudio PRIVATE UNICODE _UNICODE)
target_link_libraries(MachStudio PRIVATE studio_editor shell32 dwmapi)
set_target_properties(MachStudio PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/$<CONFIG>")
include("${CMAKE_CURRENT_SOURCE_DIR}/game_version.cmake")
if(TARGET assetcook)
    add_custom_command(TARGET MachStudio POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:assetcook>"
            "$<TARGET_FILE_DIR:MachStudio>/assetcook.exe"
        VERBATIM)
endif()

if(BUILD_TESTING)
    target_compile_definitions(MachStudio PRIVATE MAHA_STUDIO_TEST_BUILD)
    add_executable(asset_studio_ui_tests "${PROJECT_SOURCE_DIR}/tests/asset_studio_ui.cpp")
    target_compile_options(asset_studio_ui_tests PRIVATE /utf-8)
    target_link_libraries(asset_studio_ui_tests PRIVATE studio_editor shell32 dwmapi)
    add_test(NAME studio_asset_studio_ui COMMAND asset_studio_ui_tests)
    add_executable(model_preview_tests "${PROJECT_SOURCE_DIR}/tests/model_preview.cpp")
    target_link_libraries(model_preview_tests PRIVATE studio_compositor nlohmann_json::nlohmann_json)
    target_compile_definitions(model_preview_tests PRIVATE MAHA_DEVELOPMENT_OVERLAY)
    add_test(NAME studio_model_preview_dx12 COMMAND model_preview_tests "${PROJECT_SOURCE_DIR}")
    set_tests_properties(studio_model_preview_dx12 PROPERTIES RUN_SERIAL TRUE TIMEOUT 180)
    add_executable(studio_save_tests "${PROJECT_SOURCE_DIR}/tests/studio_save.cpp")
    target_link_libraries(studio_save_tests PRIVATE maha_save_slot)
    add_test(NAME studio_save COMMAND studio_save_tests)
    add_executable(studio_setup_tests "${PROJECT_SOURCE_DIR}/tests/studio_setup.cpp")
    target_compile_options(studio_setup_tests PRIVATE /utf-8)
    target_link_libraries(studio_setup_tests PRIVATE studio_editor shell32 dwmapi)
    add_test(NAME studio_setup COMMAND studio_setup_tests)
    add_test(NAME studio_contributed_settings COMMAND studio_setup_tests --extension)
    # Nested project and asset staging paths need headroom below Win32 MAX_PATH.
    set_tests_properties(studio_setup studio_contributed_settings PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/out")
    # Software rasterization on the hosted VM can exceed two minutes for the full setup flow.
    if("$ENV{MAHA_TEST_WARP}" STREQUAL "1")
        set_tests_properties(studio_setup PROPERTIES TIMEOUT 420)
    endif()
    if(MAHA_NODE_COMMAND)
        target_compile_definitions(studio_setup_tests PRIVATE MAHA_STUDIO_WIKI_AVAILABLE)
        # The development-only worker uses the user's MachAI virtual environment.
        set(asset_python "$ENV{MAHA_CHARACTER_PYTHON}")
        if(NOT asset_python)
            set(asset_python "$ENV{USERPROFILE}/MachAI/.venv/Scripts/python.exe")
        endif()
        if(EXISTS "${asset_python}")
            add_test(NAME studio_asset_studio COMMAND "${MAHA_NODE_COMMAND}" "${PROJECT_SOURCE_DIR}/tests/studio_asset_studio.mjs"
                "$<TARGET_FILE:MachStudio>" "$<TARGET_FILE:maha>" "${asset_python}")
            add_test(NAME studio_asset_worker COMMAND "${asset_python}" -X utf8 -m unittest discover
                -s "${PROJECT_SOURCE_DIR}/tools/character" -p "test_asset*.py")
            set_tests_properties(studio_asset_studio studio_asset_worker PROPERTIES RUN_SERIAL TRUE
                TIMEOUT 420 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/out")
        endif()
        add_test(NAME studio_native COMMAND "${MAHA_NODE_COMMAND}" "${PROJECT_SOURCE_DIR}/tests/studio_native.mjs"
            "$<TARGET_FILE:MachStudio>" "$<TARGET_FILE:maha>")
        add_test(NAME studio_parity COMMAND "${MAHA_NODE_COMMAND}" "${PROJECT_SOURCE_DIR}/tests/studio_parity.mjs"
            "$<TARGET_FILE:MachStudio>" "$<TARGET_FILE:maha>")
        add_test(NAME studio_module_fields COMMAND "${MAHA_NODE_COMMAND}" "${PROJECT_SOURCE_DIR}/tests/studio_module_fields.mjs"
            "$<TARGET_FILE:maha>")
        add_test(NAME studio_verification COMMAND "${MAHA_NODE_COMMAND}" "${PROJECT_SOURCE_DIR}/tests/studio_verification.mjs"
            "$<TARGET_FILE:maha>")
        foreach(test IN ITEMS studio_jobs studio_prefab_overrides studio_asset_reimport studio_persistence studio_wiki)
            add_test(NAME ${test} COMMAND "${MAHA_NODE_COMMAND}" "${PROJECT_SOURCE_DIR}/tests/${test}.mjs"
                "$<TARGET_FILE:MachStudio>" "$<TARGET_FILE:maha>")
        endforeach()
        set_tests_properties(studio_native studio_parity studio_module_fields studio_jobs studio_verification
            studio_prefab_overrides studio_asset_reimport studio_persistence studio_wiki PROPERTIES TIMEOUT 1500 RUN_SERIAL TRUE
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/out")
    endif()
    add_executable(studio_prefab_tests "${PROJECT_SOURCE_DIR}/tests/prefab_tests.cpp")
    target_link_libraries(studio_prefab_tests PRIVATE maha_commands)
    if(TARGET assetcook)
        add_executable(game_content_tests "${PROJECT_SOURCE_DIR}/tests/game_content_tests.cpp")
        target_compile_options(game_content_tests PRIVATE /utf-8)
        target_link_libraries(game_content_tests PRIVATE maha_game_content maha_commands)
        add_test(NAME native_game_content COMMAND game_content_tests "${PROJECT_SOURCE_DIR}")
        add_executable(studio_character_tests "${PROJECT_SOURCE_DIR}/tests/studio_character.cpp")
        target_compile_options(studio_character_tests PRIVATE /utf-8)
        target_link_libraries(studio_character_tests PRIVATE studio_editor)
        add_test(NAME studio_character_authoring COMMAND studio_character_tests)
    endif()
    add_executable(studio_viewport_tests "${PROJECT_SOURCE_DIR}/tests/viewport_tests.cpp")
    target_link_libraries(studio_viewport_tests PRIVATE studio_viewport maha_commands)
    add_executable(play_session_tests "${PROJECT_SOURCE_DIR}/tests/studio_play.cpp")
    target_link_libraries(play_session_tests PRIVATE studio_play)
    add_test(NAME studio_authoring COMMAND "${CMAKE_COMMAND}"
        "-DMAHA_CLI=$<TARGET_FILE:maha>" "-DMAHA_SOURCE=${PROJECT_SOURCE_DIR}"
        "-DVIEWPORT_TESTS=$<TARGET_FILE:studio_viewport_tests>" "-DPREFAB_TESTS=$<TARGET_FILE:studio_prefab_tests>"
        -P "${PROJECT_SOURCE_DIR}/tests/studio_authoring.cmake")
    add_test(NAME studio_prefab_dx12 COMMAND "${CMAKE_COMMAND}"
        "-DMAHA_CLI=$<TARGET_FILE:maha>" -P "${PROJECT_SOURCE_DIR}/tests/prefab_cli.cmake")
    set_tests_properties(studio_prefab_dx12 PROPERTIES TIMEOUT 1200 RUN_SERIAL TRUE)
    add_test(NAME studio_play_dx12 COMMAND play_session_tests "${PROJECT_SOURCE_DIR}")
    set_tests_properties(studio_play_dx12 PROPERTIES TIMEOUT 1200 RUN_SERIAL TRUE)
    set_tests_properties(studio_authoring studio_prefab_dx12 studio_play_dx12 PROPERTIES
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/out")
endif()
