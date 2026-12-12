set(schema_kinds module project preset lock plan)
list(APPEND schema_kinds material_variants)
set(schema_source "")

foreach(kind IN LISTS schema_kinds)
    set(schema_file "${CMAKE_CURRENT_SOURCE_DIR}/${kind}.schema.json")
    if(kind STREQUAL "material_variants")
        set(schema_file "${CMAKE_CURRENT_SOURCE_DIR}/material/variants.schema.json")
    endif()
    file(READ "${schema_file}" schema_json)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${schema_file}")
    string(APPEND schema_source
        "inline constexpr std::string_view ${kind} = R\"MAHA_SCHEMA(${schema_json})MAHA_SCHEMA\";\n")
endforeach()

set(generated_include "${CMAKE_CURRENT_BINARY_DIR}/include")
configure_file(schema_resources.hpp.in "${generated_include}/maha/schema_resources.hpp" @ONLY)
add_library(maha_schema_resources INTERFACE)
target_include_directories(maha_schema_resources INTERFACE "${generated_include}")
