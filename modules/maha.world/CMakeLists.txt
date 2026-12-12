if(NOT TARGET maha_world_core)
    add_library(maha_world_core STATIC src/world.cpp)
    target_link_libraries(maha_world_core PUBLIC maha_kernel nlohmann_json::nlohmann_json)
endif()

add_library(MahaModule_maha_dworld STATIC src/module.cpp)
target_link_libraries(MahaModule_maha_dworld PUBLIC maha_world_core PRIVATE maha_module_host)
