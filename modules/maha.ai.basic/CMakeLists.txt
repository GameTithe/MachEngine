set(script_file "${CMAKE_CURRENT_SOURCE_DIR}/enemy.luau")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${script_file}")
file(READ "${script_file}" enemy_source)
configure_file(source.hpp.in generated/enemy_source.hpp @ONLY)

add_library(MahaModule_maha_dai_dbasic STATIC module.cpp)
target_include_directories(MahaModule_maha_dai_dbasic PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(MahaModule_maha_dai_dbasic PRIVATE maha_module_host)
