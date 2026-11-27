cmake_minimum_required(VERSION 3.21)
cmake_policy(SET CMP0091 NEW)

project(project_planet VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/utf-8 /W4 /permissive-)
endif()

include(FetchContent)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

add_library(project_planet SHARED
    src/planet_plugin.cpp
    src/solar/ephemeris.cpp
    src/solar/solar_renderer.cpp
    src/moon/lunar_topology.cpp
    src/moon/lunar_name_gen.cpp
    src/moon/lunar_renderer.cpp
    src/ui/planet_hud.cpp
)

target_include_directories(project_planet PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(project_planet PRIVATE nlohmann_json::nlohmann_json)
if(WIN32)
    target_compile_definitions(project_planet PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    set_target_properties(project_planet PROPERTIES PREFIX "")
    target_link_libraries(project_planet PRIVATE d3d11 d3dcompiler dxgi windowscodecs ole32 gdi32)
endif()

set_target_properties(project_planet PROPERTIES OUTPUT_NAME "project_planet")

add_custom_command(TARGET project_planet POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E rm -f "$<TARGET_FILE_DIR:project_planet>/plugin.json"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/descriptor.plg" "$<TARGET_FILE_DIR:project_planet>/descriptor.plg"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/logo.png" "$<TARGET_FILE_DIR:project_planet>/logo.png"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/interface" "$<TARGET_FILE_DIR:project_planet>/interface"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/gfx" "$<TARGET_FILE_DIR:project_planet>/gfx"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/localisation" "$<TARGET_FILE_DIR:project_planet>/localisation"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:project_planet>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/planets" "$<TARGET_FILE_DIR:project_planet>/planets"
    COMMENT "Staging standalone Project Planet plugin bundle"
)
