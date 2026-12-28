cmake_minimum_required(VERSION 3.16)
project(ujapi CXX)

# The game is 32-bit: so are its launcher and the DLL loaded into it.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "ujapi is 32-bit: MSVC with -A Win32, or the i686 MinGW toolchain (cmake/mingw-i686.cmake)")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_compile_options(/utf-8 /W4)
else()
    add_compile_options(-Wall -Wextra)
    add_link_options(-static -static-libgcc -static-libstdc++ -s)
endif()

add_executable(ujapi src/launcher/main.cpp)
target_link_libraries(ujapi PRIVATE version)
if(NOT MSVC)
    target_link_options(ujapi PRIVATE -municode)
endif()

add_library(ujapi_dll SHARED
    src/hook/dllmain.cpp
    src/hook/patch.cpp
    src/hook/text.cpp
    src/hook/paths.cpp
    src/hook/chat.cpp
    src/hook/glyphs.cpp
    src/hook/sysfont.cpp
    src/hook/config.cpp
    src/hook/render.cpp
    src/hook/stages.cpp
    src/load/load.cpp
    src/load/strings.cpp
    src/load/fields.cpp
    src/load/pictures.cpp
    src/load/jpeg.cpp
    src/load/normals.cpp
    src/load/silence.cpp
    src/d3d11/direct3d.cpp
    src/d3d11/device.cpp
    src/d3d11/resources.cpp
    src/d3d11/frame.cpp
    src/d3d11/gpu.cpp
    src/d3d11/hlsl.cpp
    src/vk/vk.cpp)
set_target_properties(ujapi_dll PROPERTIES OUTPUT_NAME ujapi PREFIX "")
# Vulkan's headers (its loader, vulkan-1.dll, is taken at run time).
target_include_directories(ujapi_dll PRIVATE third_party/vulkan/include)
if(NOT MSVC)
    # Vulkan's structures are made as {sType} and filled after.
    set_source_files_properties(src/vk/vk.cpp PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
endif()
target_link_libraries(ujapi_dll PRIVATE d2d1 dwrite gdi32 dxguid)

# Tests in a Windows VM (tests/windows): typing as a keyboard does.
add_executable(ujapi_type EXCLUDE_FROM_ALL tests/windows/type.cpp)
set_target_properties(ujapi_type PROPERTIES OUTPUT_NAME type)
if(NOT MSVC)
    target_link_options(ujapi_type PRIVATE -municode)
endif()
