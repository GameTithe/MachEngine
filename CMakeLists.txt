cmake_minimum_required(VERSION 3.25)
project(MachEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(maha_kernel STATIC engine/kernel/kernel.cpp)
target_include_directories(maha_kernel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

include(CTest)
if(BUILD_TESTING)
    add_executable(maha_build_smoke tests/build_smoke.cpp)
    add_test(NAME build_smoke COMMAND maha_build_smoke)
    add_executable(kernel_tests tests/kernel_tests.cpp)
    target_link_libraries(kernel_tests PRIVATE maha_kernel)
    add_test(NAME kernel_contracts COMMAND kernel_tests)
endif()
