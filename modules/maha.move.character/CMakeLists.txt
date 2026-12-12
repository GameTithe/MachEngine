add_library(MahaModule_maha_dmove_dcharacter STATIC src/motor.cpp src/module.cpp)
target_link_libraries(MahaModule_maha_dmove_dcharacter
    PUBLIC MahaModule_maha_dphysics_djolt PRIVATE maha_module_host)
