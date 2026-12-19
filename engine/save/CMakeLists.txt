add_library(maha_save_slot STATIC slot.cpp arena_codec.cpp)
target_link_libraries(maha_save_slot PUBLIC maha_kernel maha_resolver PRIVATE shell32 ole32)
target_compile_features(maha_save_slot PUBLIC cxx_std_23)
