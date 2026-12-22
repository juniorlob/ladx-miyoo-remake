cmake_minimum_required(VERSION 3.16)
project(ladx_miyoo_remake C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(SDL2 REQUIRED)

add_executable(ladx
    src/main.c
    src/rom_loader.c
    src/la_controls.c
    src/platform_sdl.cpp
    runtime/src/gbrt.c
    runtime/src/interpreter.c
    runtime/src/ppu.c
    runtime/src/audio.c
    runtime/src/hwtrace.c
    runtime/src/menu_gui_stubs.c
    runtime/src/asset_viewer_stubs.c
)

target_include_directories(ladx PRIVATE
    runtime/include
    runtime/src
    src
    ${SDL2_INCLUDE_DIRS}
)

target_compile_definitions(ladx PRIVATE
    GB_HAS_SDL2
    "GBRT_WINDOW_TITLE=\"Link's Awakening DX - Miyoo Remake\""
)

if(UNIX AND NOT APPLE AND NOT ANDROID)
    target_compile_definitions(ladx PRIVATE GB_PLATFORM_LINUX)
endif()

target_link_libraries(ladx PRIVATE ${SDL2_LIBRARIES})

if(UNIX)
    target_link_libraries(ladx PRIVATE m pthread dl)
endif()
