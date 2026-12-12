add_library(MahaModule_maha_dcamera_dfirst_uperson STATIC src/first_person.cpp src/module.cpp)
target_link_libraries(MahaModule_maha_dcamera_dfirst_uperson
    PUBLIC maha_camera_view
    PRIVATE MahaModule_maha_dmove_dcharacter maha_module_host)
