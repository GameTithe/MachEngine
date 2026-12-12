if(NOT TARGET maha_input_core)
    add_library(maha_input_core STATIC src/actions.cpp)
    target_link_libraries(maha_input_core PUBLIC maha_kernel nlohmann_json::nlohmann_json
        PRIVATE maha_module_host maha_camera_view)
endif()

add_library(MahaModule_maha_dinput STATIC src/module.cpp)
target_link_libraries(MahaModule_maha_dinput PUBLIC maha_input_core PRIVATE maha_module_host)
