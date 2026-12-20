cmake_minimum_required(VERSION 3.26)
project(AudioPreviewForExplorer VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(WPV_BUILD_TESTS "Build tests" ON)
option(WPV_BUILD_SHELL_EXTENSION "Build shell extension" ON)

if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  add_compile_options(/utf-8 /W4 /sdl /guard:cf $<$<CONFIG:Release>:/Gy> $<$<CONFIG:Release>:/Gw>)
  add_link_options(/DYNAMICBASE /NXCOMPAT /GUARD:CF $<$<CONFIG:Release>:/OPT:REF,ICF>)
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

add_subdirectory(src/Common)
add_subdirectory(src/AudioEngine)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
  # Keep the DSP loops optimized for speed. Favor size in the shell and tools.
  string(REPLACE "/O2" "/O1" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
endif()
add_subdirectory(src/Cache)
add_subdirectory(src/ShellExtension)
add_subdirectory(tools/waveform-test-cli)
add_subdirectory(tools/thumbnail-smoke-cli)
add_subdirectory(tools/com-thumbnail-smoke-cli)
add_subdirectory(tools/preview-smoke-cli)
add_subdirectory(installer/native)

if(WPV_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests/unit)
endif()
