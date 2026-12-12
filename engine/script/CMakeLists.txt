
add_library(maha_script STATIC api_registry.cpp detail/analysis.cpp detail/arena_luau.cpp detail/combat_luau.cpp runtime.cpp)
target_link_libraries(maha_script
    PUBLIC maha_world_core
    PRIVATE maha_resolver Luau.Analysis Luau.Compiler Luau.VM
)
