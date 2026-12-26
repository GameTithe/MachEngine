if(DEFINED ENV{MAHA_AETHERFX_ROOT} AND NOT "$ENV{MAHA_AETHERFX_ROOT}" STREQUAL "")
    set(aetherfx_root "$ENV{MAHA_AETHERFX_ROOT}")
else()
    set(aetherfx_root "$ENV{USERPROFILE}/MachAI/AetherFX")
endif()
cmake_path(CONVERT "${aetherfx_root}" TO_CMAKE_PATH_LIST aetherfx_root NORMALIZE)
set(aetherfx_bin "${aetherfx_root}/build/src/capi")
if(NOT IS_ABSOLUTE "${aetherfx_root}" OR NOT EXISTS "${aetherfx_root}/src/capi/include/aetherfx/aetherfx.h"
   OR NOT EXISTS "${aetherfx_bin}/libaetherfx.lib" OR NOT EXISTS "${aetherfx_bin}/libaetherfx.dll"
   OR NOT EXISTS "${aetherfx_bin}/LICENSE-AetherFX.txt")
    message(FATAL_ERROR "AetherFX x64 runtime missing. Run pwsh -File tools/vfx/install.ps1 -RuntimeOnly")
endif()

add_library(aetherfx SHARED IMPORTED GLOBAL)
set_target_properties(aetherfx PROPERTIES
    IMPORTED_LOCATION "${aetherfx_bin}/libaetherfx.dll"
    IMPORTED_IMPLIB "${aetherfx_bin}/libaetherfx.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${aetherfx_root}/src/capi/include")
add_library(maha_vfx STATIC session.cpp draw.cpp)
target_link_libraries(maha_vfx PUBLIC maha_asset_ready PRIVATE aetherfx)
set_property(TARGET maha_vfx PROPERTY MAHA_AETHERFX_BIN "${aetherfx_bin}")

function(maha_link_vfx target)
    get_target_property(bin maha_vfx MAHA_AETHERFX_BIN)
    target_link_libraries(${target} PRIVATE maha_vfx)
    target_compile_definitions(${target} PRIVATE MAHA_PLAYER_HAS_VFX)
    add_custom_target(${target}_vfx_files
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${bin}/libaetherfx.dll" "${bin}/LICENSE-AetherFX.txt"
            "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
    add_dependencies(${target} ${target}_vfx_files)
endfunction()
