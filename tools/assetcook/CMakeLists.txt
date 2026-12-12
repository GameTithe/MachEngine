string(JSON cgltf_url GET "${maha_toolchain}" cgltf source_url)
string(JSON cgltf_sha256 GET "${maha_toolchain}" cgltf source_sha256)
string(JSON cgltf_revision GET "${maha_toolchain}" cgltf revision)
FetchContent_Declare(maha_cgltf URL "${cgltf_url}" URL_HASH "SHA256=${cgltf_sha256}"
    DOWNLOAD_EXTRACT_TIMESTAMP OFF SOURCE_SUBDIR unavailable)
FetchContent_MakeAvailable(maha_cgltf)

set(import_dir "${PROJECT_SOURCE_DIR}/modules/maha.assets/importers")
add_library(maha_asset_import STATIC "${import_dir}/gltf.cpp" "${import_dir}/gltf_geometry.cpp"
    "${import_dir}/gltf_material.cpp" "${import_dir}/gltf_animation.cpp" "${import_dir}/texture.cpp")
target_include_directories(maha_asset_import SYSTEM PRIVATE "${maha_cgltf_SOURCE_DIR}")
target_link_libraries(maha_asset_import PUBLIC maha_asset_ready PRIVATE ole32 windowscodecs)
target_compile_definitions(maha_asset_import PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)

add_library(maha_asset_cook_core STATIC cook.cpp)
target_link_libraries(maha_asset_cook_core PRIVATE maha_asset_import maha_resolver maha_world_core)
add_executable(assetcook main.cpp)
target_link_libraries(assetcook PRIVATE maha_asset_cook_core maha_resolver)
set(asset_manifest "${PROJECT_SOURCE_DIR}/modules/maha.assets/module.json")
set(material_schema "${PROJECT_SOURCE_DIR}/schemas/material/variants.schema.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${asset_manifest}" "${material_schema}")
file(READ "${asset_manifest}" asset_module)
string(JSON asset_module_version GET "${asset_module}" version)
file(SHA256 "${material_schema}" material_schema_sha256)
set(importer_sources gltf.cpp gltf.hpp gltf_detail.hpp gltf_geometry.cpp gltf_material.cpp gltf_animation.cpp texture.cpp texture.hpp)
list(TRANSFORM importer_sources PREPEND "${import_dir}/")
list(APPEND importer_sources "${CMAKE_CURRENT_SOURCE_DIR}/cook.cpp" "${PROJECT_SOURCE_DIR}/engine/kernel/kernel.cpp"
    "${PROJECT_SOURCE_DIR}/modules/maha.assets/src/ready.cpp" "${PROJECT_SOURCE_DIR}/engine/assets/ready.hpp")
set(importer_hashes "")
foreach(source_path IN LISTS importer_sources)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source_path}")
    file(SHA256 "${source_path}" source_hash)
    string(APPEND importer_hashes "${source_hash}")
endforeach()
string(SHA256 importer_sha256 "${importer_hashes}")
target_compile_definitions(maha_asset_cook_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    "MAHA_CGLTF_REVISION=\"${cgltf_revision}\""
    "MAHA_ASSET_IMPORTER_SHA256=\"${importer_sha256}\""
    "MAHA_ASSET_MODULE_VERSION=\"${asset_module_version}\""
    "MAHA_MATERIAL_SCHEMA_SHA256=\"${material_schema_sha256}\"")
