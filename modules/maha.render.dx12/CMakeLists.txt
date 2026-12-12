add_library(MahaModule_maha_drender_ddx12 STATIC
    src/backend.cpp
    "${CMAKE_CURRENT_LIST_DIR}/../../engine/render/dx12_renderer.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/../../engine/render/dx12_scene.cpp"
)
target_link_libraries(MahaModule_maha_drender_ddx12 PUBLIC maha_render_graph PRIVATE d3d12 dxgi d3dcompiler)
target_compile_features(MahaModule_maha_drender_ddx12 PUBLIC cxx_std_23)
set_target_properties(MahaModule_maha_drender_ddx12 PROPERTIES CXX_EXTENSIONS OFF)
