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

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/viewport.cpp")
    add_library(studio_viewport STATIC viewport.cpp ../player/asset_render_session.cpp)
    target_compile_definitions(studio_viewport PRIVATE MAHA_PLAYER_HAS_ANIMATION)
    target_link_libraries(studio_viewport PUBLIC studio_imgui maha_asset_ready maha_world_core maha_camera_view
        maha_module_host MahaModule_maha_dassets MahaModule_maha_danimation maha_animation_core
        MahaModule_maha_drender_dpbr MahaModule_maha_drender_dtoon)
    if(BUILD_TESTING AND EXISTS "${PROJECT_SOURCE_DIR}/tests/viewport_tests.cpp")
        add_executable(studio_viewport_tests "${PROJECT_SOURCE_DIR}/tests/viewport_tests.cpp")
        target_link_libraries(studio_viewport_tests PRIVATE studio_viewport maha_commands)
    endif()
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/play_session.cpp")
    add_library(studio_play STATIC play_session.cpp)
    target_link_libraries(studio_play PUBLIC maha_commands user32)
    if(BUILD_TESTING AND EXISTS "${PROJECT_SOURCE_DIR}/tests/studio_play.cpp")
        add_executable(play_session_tests "${PROJECT_SOURCE_DIR}/tests/studio_play.cpp")
        target_link_libraries(play_session_tests PRIVATE studio_play)
    endif()
endif()

add_library(studio_compositor STATIC compositor.cpp)
target_link_libraries(studio_compositor PUBLIC studio_imgui MahaModule_maha_drender_ddx12
    PRIVATE windowscodecs ole32 crypt32)
