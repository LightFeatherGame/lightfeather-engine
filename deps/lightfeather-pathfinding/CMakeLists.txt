cmake_minimum_required(VERSION 3.16)

project(lightfeather_pathfinding VERSION 1.1.0 LANGUAGES CXX)

add_library(lightfeather_pathfinding INTERFACE)
target_include_directories(lightfeather_pathfinding INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(lightfeather_pathfinding INTERFACE cxx_std_17)

option(LIGHTFEATHER_PATHFINDING_BUILD_TESTS "Build LightFeather Pathfinding tests" OFF)
if(LIGHTFEATHER_PATHFINDING_BUILD_TESTS)
    enable_testing()
    add_executable(lightfeather_pathfinding_test tests/pathfinding_test.cpp)
    target_link_libraries(lightfeather_pathfinding_test PRIVATE lightfeather_pathfinding)
    target_compile_features(lightfeather_pathfinding_test PRIVATE cxx_std_17)
    add_test(NAME lightfeather_pathfinding COMMAND lightfeather_pathfinding_test)
endif()
