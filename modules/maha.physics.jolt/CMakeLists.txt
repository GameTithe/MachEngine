if(NOT TARGET Jolt)
    string(JSON jolt_url GET "${maha_toolchain}" jolt source_url)
    string(JSON jolt_hash GET "${maha_toolchain}" jolt source_sha256)
    set(USE_STATIC_MSVC_RUNTIME_LIBRARY "${MAHA_STATIC_PLAYER_RUNTIME}" CACHE BOOL "" FORCE)
    foreach(setting IN ITEMS JPH_BUILD_SHARED_LIBS OVERRIDE_CXX_FLAGS INTERPROCEDURAL_OPTIMIZATION
            ENABLE_INSTALL ENABLE_ALL_WARNINGS JPH_USE_DX12 JPH_USE_VK JPH_USE_MTL JPH_USE_CPU_COMPUTE
            USE_SSE4_1 USE_SSE4_2 USE_AVX USE_AVX2 USE_AVX512 USE_LZCNT USE_TZCNT USE_F16C USE_FMADD)
        set(${setting} OFF CACHE BOOL "" FORCE)
    endforeach()
    FetchContent_Declare(jolt URL "${jolt_url}" URL_HASH "SHA256=${jolt_hash}"
        DOWNLOAD_EXTRACT_TIMESTAMP OFF SOURCE_SUBDIR Build)
    FetchContent_MakeAvailable(jolt)
endif()

add_library(MahaModule_maha_dphysics_djolt STATIC src/adapter.cpp)
target_link_libraries(MahaModule_maha_dphysics_djolt PUBLIC maha_world_core PRIVATE maha_module_host Jolt)
