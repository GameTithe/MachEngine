set(rule_file "${CMAKE_CURRENT_SOURCE_DIR}/melee.luau")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${rule_file}")
file(READ "${rule_file}" maha_melee_rules)
configure_file(rules_source.hpp.in generated/maha/melee_rules_source.hpp @ONLY)

add_library(MahaModule_maha_dcombat_dmelee STATIC src/melee.cpp src/module.cpp)
target_include_directories(MahaModule_maha_dcombat_dmelee PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(MahaModule_maha_dcombat_dmelee
    PUBLIC maha_kernel maha_animation_core
    PRIVATE maha_script maha_module_host MahaModule_maha_dphysics_djolt)
