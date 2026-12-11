cmake_minimum_required(VERSION 3.25)
project(MachEngine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
if(BUILD_TESTING)
    add_executable(maha_build_smoke tests/build_smoke.cpp)
    add_test(NAME build_smoke COMMAND maha_build_smoke)
endif()
