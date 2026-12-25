cmake_minimum_required(VERSION 3.16)

project(lightfeather_engine VERSION 1.3.0 LANGUAGES CXX)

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
