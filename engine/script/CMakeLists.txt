
add_library(maha_number_rule STATIC number_rule.cpp)
target_include_directories(maha_number_rule PUBLIC "${PROJECT_SOURCE_DIR}")
target_link_libraries(maha_number_rule PRIVATE Luau.Compiler Luau.VM)
target_compile_options(maha_number_rule PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")

add_library(maha_script STATIC api_registry.cpp detail/analysis.cpp detail/arena_luau.cpp detail/combat_luau.cpp runtime.cpp)
target_link_libraries(maha_script
    PUBLIC maha_world_core
    PRIVATE maha_resolver Luau.Analysis Luau.Compiler Luau.VM
)
