cmake_minimum_required(VERSION 3.16)

project(lightfeather_engine VERSION 1.16.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W4 /permissive-)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    add_compile_options(-Wall -Wextra -pedantic)
endif()

find_package(Threads REQUIRED)

add_subdirectory(deps/lightfeather-math)
add_subdirectory(deps/lightfeather-input)
add_subdirectory(deps/lightfeather-renderer)
add_subdirectory(deps/lightfeather-data)
add_subdirectory(deps/lightfeather-ui)
add_subdirectory(deps/lightfeather-pathfinding)

add_library(lightfeather_engine STATIC
    include/lightfeather_assets.h
    include/lightfeather_asset_bundle.h
    include/lightfeather_audio.h
    include/lightfeather_debug_overlay.h
    include/lightfeather_engine.h
    include/lightfeather_gameplay.h
    include/lightfeather_jobs.h
    include/lightfeather_memory.h
    include/lightfeather_scene.h
    src/lightfeather_assets.cpp
    src/lightfeather_asset_bundle.cpp
    src/lightfeather_audio.cpp
    src/lightfeather_audio_internal.h
    src/lightfeather_audio_wav.cpp
    src/lightfeather_debug_overlay.cpp
    src/lightfeather_engine.cpp
    src/lightfeather_jobs.cpp
    src/lightfeather_gameplay.cpp
    src/lightfeather_memory.cpp
    src/lightfeather_scene.cpp
)

target_include_directories(lightfeather_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(lightfeather_engine PUBLIC lightfeather_math lightfeather_input lightfeather_renderer lightfeather_data lightfeather_ui lightfeather_pathfinding Threads::Threads ole32 uuid avrt windowscodecs)

option(LIGHTFEATHER_ENGINE_BUILD_TESTS "Build LightFeather Engine integration tests" OFF)
option(LIGHTFEATHER_ENGINE_BUILD_EXAMPLES "Build LightFeather Engine examples" ON)
option(LIGHTFEATHER_ENGINE_BUILD_TOOLS "Build LightFeather Engine content tools" ON)

if(LIGHTFEATHER_ENGINE_BUILD_TOOLS)
    add_executable(lightfeather_pack tools/pack/main.cpp)
    target_link_libraries(lightfeather_pack PRIVATE lightfeather_engine)
endif()

if(LIGHTFEATHER_ENGINE_BUILD_EXAMPLES)
    add_executable(lightfeather_minimal_3d examples/minimal_3d/main.cpp)
    target_link_libraries(lightfeather_minimal_3d PRIVATE lightfeather_engine)
endif()

if(LIGHTFEATHER_ENGINE_BUILD_TESTS)
    enable_testing()
    add_executable(lightfeather_engine_lifecycle_test tests/engine_lifecycle_test.cpp)
    target_link_libraries(lightfeather_engine_lifecycle_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_engine_lifecycle COMMAND lightfeather_engine_lifecycle_test)

    add_executable(lightfeather_asset_manager_test tests/asset_manager_test.cpp)
    target_link_libraries(lightfeather_asset_manager_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_asset_manager COMMAND lightfeather_asset_manager_test)

    add_executable(lightfeather_scene_test tests/scene_test.cpp)
    target_link_libraries(lightfeather_scene_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_scene COMMAND lightfeather_scene_test)

    add_executable(lightfeather_asset_bundle_test tests/asset_bundle_test.cpp)
    target_link_libraries(lightfeather_asset_bundle_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_asset_bundle COMMAND lightfeather_asset_bundle_test)

    add_executable(lightfeather_gameplay_test tests/gameplay_test.cpp)
    target_link_libraries(lightfeather_gameplay_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_gameplay COMMAND lightfeather_gameplay_test)

    add_executable(lightfeather_physics_bench tests/physics_bench.cpp)
    target_link_libraries(lightfeather_physics_bench PRIVATE lightfeather_engine)

    add_executable(lightfeather_job_system_test tests/job_system_test.cpp)
    target_link_libraries(lightfeather_job_system_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_job_system COMMAND lightfeather_job_system_test)

    add_executable(lightfeather_job_system_bench tests/job_system_bench.cpp)
    target_link_libraries(lightfeather_job_system_bench PRIVATE lightfeather_engine)

    add_executable(lightfeather_memory_arena_test tests/memory_arena_test.cpp)
    target_link_libraries(lightfeather_memory_arena_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_memory_arena COMMAND lightfeather_memory_arena_test)

    add_executable(lightfeather_memory_arena_bench tests/memory_arena_bench.cpp)
    target_link_libraries(lightfeather_memory_arena_bench PRIVATE lightfeather_engine)

    add_executable(lightfeather_renderer_batch_test tests/renderer_batch_test.cpp)
    target_link_libraries(lightfeather_renderer_batch_test PRIVATE lightfeather_engine)
    target_compile_definitions(lightfeather_renderer PRIVATE LIGHTFEATHER_RENDERER_TESTING)
    target_compile_definitions(lightfeather_renderer_batch_test PRIVATE LIGHTFEATHER_RENDERER_TESTING)
    add_test(NAME lightfeather_renderer_batch COMMAND lightfeather_renderer_batch_test)

    add_executable(lightfeather_audio_test tests/audio_test.cpp)
    target_link_libraries(lightfeather_audio_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_audio COMMAND lightfeather_audio_test)

    add_executable(lightfeather_audio_bench tests/audio_bench.cpp)
    target_link_libraries(lightfeather_audio_bench PRIVATE lightfeather_engine)

    add_executable(lightfeather_engine_3d_smoke_test tests/engine_3d_smoke_test.cpp)
    target_link_libraries(lightfeather_engine_3d_smoke_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_engine_3d_smoke COMMAND lightfeather_engine_3d_smoke_test)

    add_executable(lightfeather_engine_texture_animation_test tests/engine_texture_animation_test.cpp)
    target_link_libraries(lightfeather_engine_texture_animation_test PRIVATE lightfeather_engine)
    add_test(NAME lightfeather_engine_texture_animation COMMAND lightfeather_engine_texture_animation_test)

    if(LIGHTFEATHER_ENGINE_BUILD_EXAMPLES)
        add_test(NAME lightfeather_minimal_3d_smoke COMMAND lightfeather_minimal_3d --smoke)
    endif()

endif()
