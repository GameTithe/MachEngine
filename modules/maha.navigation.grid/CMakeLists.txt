add_library(MahaModule_maha_dnavigation_dgrid STATIC src/grid.cpp src/module.cpp)
target_link_libraries(MahaModule_maha_dnavigation_dgrid
    PUBLIC MahaModule_maha_dphysics_djolt PRIVATE maha_module_host)
