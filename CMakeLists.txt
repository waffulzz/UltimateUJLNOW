cmake_minimum_required(VERSION 3.24)
project(UltimateUJLNOW C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (default Release)" FORCE)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

# Clang is the supported compiler: the generated code is tens of MB of C with huge functions.
if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
  message(WARNING "Compiler ${CMAKE_C_COMPILER_ID} is untested; configure with -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++")
endif()

# Generated recompiled code (produced from the user's own ROM set by tools/prepare.sh)
set(RECOMP_DIR "${CMAKE_SOURCE_DIR}/build/gen" CACHE PATH "Directory with generated recomp_*.c")
if(NOT EXISTS "${RECOMP_DIR}/recomp_files.cmake")
  message(FATAL_ERROR "No generated code in ${RECOMP_DIR}. Run tools/prepare.sh first.")
endif()
include("${RECOMP_DIR}/recomp_files.cmake")

find_package(SDL3 REQUIRED CONFIG)

add_library(recomp STATIC ${RECOMP_SOURCES})
target_include_directories(recomp PUBLIC src/runtime "${RECOMP_DIR}")
target_compile_options(recomp PRIVATE -w -O2 -fno-strict-aliasing)

set(RUNTIME_SOURCES
  src/runtime/boot.c
  src/runtime/board.c
    src/runtime/cdxa.c
  src/runtime/mem.c
  src/runtime/cpu.c
  src/runtime/pause.c
  src/runtime/asset_memory.c
  src/runtime/bios.c
  src/runtime/gte.c
  src/runtime/gpu.c
  src/runtime/gpu_soft.c
  src/runtime/gpu_rec.c
  src/runtime/mdec.c
  src/runtime/sio.c
  src/runtime/unmapped.c
)
add_library(runtime STATIC ${RUNTIME_SOURCES})
target_include_directories(runtime PUBLIC src/runtime "${RECOMP_DIR}")
target_compile_options(runtime PRIVATE -O2 -fno-strict-aliasing -Wall -Wno-unused-function)
target_link_libraries(runtime PUBLIC SDL3::SDL3 m)

# Headless test harness (software renderer, scripted presses, BMP shots)
add_executable(ujlnow_probe src/probe_main.c)
target_include_directories(ujlnow_probe PRIVATE src)
target_link_libraries(ujlnow_probe PRIVATE runtime recomp runtime)
