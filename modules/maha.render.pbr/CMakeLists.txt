set(material_path "${PROJECT_SOURCE_DIR}/shaders/pbr/material.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${material_path}")
file(READ "${material_path}" pbr_material_source)
configure_file(src/shader.hpp.in shader.hpp @ONLY)

add_library(MahaModule_maha_drender_dpbr STATIC src/ibl.cpp src/module.cpp src/pbr.cpp)
target_include_directories(MahaModule_maha_drender_dpbr PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(MahaModule_maha_drender_dpbr PUBLIC maha_kernel nlohmann_json::nlohmann_json
    PRIVATE maha_module_host maha_resolver)
