set(script_file "${CMAKE_CURRENT_SOURCE_DIR}/round.luau")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${script_file}")
file(READ "${script_file}" round_source)
configure_file(source.hpp.in generated/round_source.hpp @ONLY)

add_library(MahaModule_game_drules_darena STATIC module.cpp)
target_include_directories(MahaModule_game_drules_darena PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(MahaModule_game_drules_darena PRIVATE maha_module_host)
