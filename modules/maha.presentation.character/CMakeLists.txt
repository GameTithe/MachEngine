add_library(MahaModule_maha_dpresentation_dcharacter STATIC src/presentation.cpp src/module.cpp)
target_link_libraries(MahaModule_maha_dpresentation_dcharacter
    PUBLIC maha_camera_view nlohmann_json::nlohmann_json
    PRIVATE maha_module_host)
