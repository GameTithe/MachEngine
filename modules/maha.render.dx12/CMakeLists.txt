add_library(MahaModule_maha_drender_ddx12 STATIC
    src/backend.cpp
    "${CMAKE_CURRENT_LIST_DIR}/../../engine/render/dx12_renderer.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../../engine/render/dx12_scene.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../../engine/render/dx12_vfx.cpp"
)
target_link_libraries(MahaModule_maha_drender_ddx12 PUBLIC maha_render_graph PRIVATE d3d12 dxgi d3dcompiler)
target_compile_features(MahaModule_maha_drender_ddx12 PUBLIC cxx_std_23)
if(NOT MAHA_STATIC_PLAYER_RUNTIME)
    target_compile_definitions(MahaModule_maha_drender_ddx12 PRIVATE MAHA_DEVELOPMENT_OVERLAY)
endif()
set_target_properties(MahaModule_maha_drender_ddx12 PROPERTIES CXX_EXTENSIONS OFF)
