cmake_minimum_required(VERSION 3.16)

project(lightfeather_engine VERSION 1.6.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W4 /permissive-)
else()
    add_compile_options(-Wall -Wextra -pedantic)
endif()

add_subdirectory(deps/lightfeather-math)
add_subdirectory(deps/lightfeather-input)
add_subdirectory(deps/lightfeather-renderer)
add_subdirectory(deps/lightfeather-data)
add_subdirectory(deps/lightfeather-ui)

add_library(lightfeather_engine STATIC
    include/lightfeather_engine.h
    src/lightfeather_engine.cpp
)

target_include_directories(lightfeather_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(lightfeather_engine PUBLIC lightfeather_math lightfeather_input lightfeather_renderer lightfeather_data lightfeather_ui)

option(LIGHTFEATHER_ENGINE_BUILD_TESTS "Build LightFeather Engine integration tests" OFF)
if(LIGHTFEATHER_ENGINE_BUILD_TESTS)
    enable_testing()
    add_executable(lightfeather_engine_lifecycle_test tests/engine_lifecycle_test.cpp)
    target_link_libraries(lightfeather_engine_lifecycle_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_engine_lifecycle COMMAND lightfeather_engine_lifecycle_test)
endif()
