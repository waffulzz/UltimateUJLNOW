cmake_minimum_required(VERSION 3.24)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
  set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Oldest macOS to run on")
endif()
project(UltimateUJLNOW C CXX)

# iOS / iPadOS: configure with -DCMAKE_SYSTEM_NAME=iOS (docs/ARCHITECTURE.md, "Platforms"); only the game itself.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(UJL_IOS ON)
  enable_language(OBJCXX)
else()
  set(UJL_IOS OFF)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (default Release)" FORCE)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

# Clang is the supported compiler: the generated code is tens of MB of C with huge functions.
if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
  message(WARNING "Compiler ${CMAKE_C_COMPILER_ID} is untested; configure with -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++")
endif()

# Generated recompiled code: tools/prepare.sh, or tools/ci_recomp_bundle.py unpack (ci/recomp.tar.gz) without ROMs
set(RECOMP_DIR "${CMAKE_SOURCE_DIR}/build/gen" CACHE PATH "Directory with generated recomp_*.c")
if(NOT EXISTS "${RECOMP_DIR}/recomp_files.cmake")
  message(FATAL_ERROR "No generated code in ${RECOMP_DIR}. Run tools/prepare.sh first.")
endif()
include("${RECOMP_DIR}/recomp_files.cmake")

# SDL3: the submodule, linked statically; the system's with UJL_SYSTEM_SDL or without the submodule
option(UJL_SYSTEM_SDL "Use the installed SDL3 instead of third_party/SDL" OFF)
if(NOT UJL_SYSTEM_SDL AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/SDL/CMakeLists.txt")
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  add_subdirectory(third_party/SDL EXCLUDE_FROM_ALL)
  set(UJL_SDL SDL3::SDL3-static)
else()
  find_package(SDL3 REQUIRED CONFIG)
  set(UJL_SDL SDL3::SDL3)
endif()

add_library(recomp STATIC ${RECOMP_SOURCES})
target_include_directories(recomp PUBLIC src/runtime "${RECOMP_DIR}")
target_compile_options(recomp PRIVATE -w -O2 -fno-strict-aliasing)

set(RUNTIME_SOURCES
  src/runtime/boot.c
  src/runtime/board.c
    src/runtime/cdxa.c
    src/runtime/disc.c
    src/runtime/audio.c src/runtime/h8.c src/runtime/c352.c
    src/runtime/autoplay.c src/runtime/glyphs.c
    src/runtime/asset_zip.c src/runtime/arcade_media.c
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
target_include_directories(runtime PRIVATE third_party/miniz)   # inflate for the setup screen's ZIP import (Unlicense)
target_compile_options(runtime PRIVATE -O2 -fno-strict-aliasing -Wall -Wno-unused-function)
target_link_libraries(runtime PUBLIC recomp ${UJL_SDL})
if(NOT WIN32)
  target_link_libraries(runtime PUBLIC m)
endif()
# Generated functions call runtime hooks and the other way round: declare the cycle so ELF linkers see both archives twice
target_link_libraries(recomp PRIVATE runtime)

# Headless test harness (software renderer, scripted presses, BMP shots)
if(NOT UJL_IOS)
  add_executable(ujlnow_probe src/probe_main.c)
  target_include_directories(ujlnow_probe PRIVATE src)
  target_link_libraries(ujlnow_probe PRIVATE runtime)
endif()

# Dear ImGui (third_party/imgui, MIT): the frontend's menu, drawn with OpenGL 3
set(IMGUI_DIR third_party/imgui)
add_library(imgui STATIC
  ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_link_libraries(imgui PUBLIC ${UJL_SDL})

# Frontend: OpenGL 3.3+ window (iOS: OpenGL ES 3.0), high-resolution renderer (hw_renderer.cpp replays gpu_rec's
# command stream)
set(UJL_FRONTEND_SOURCES src/frontend/main.cpp src/frontend/hw_renderer.cpp src/frontend/gl_funcs.cpp
  src/frontend/discord_rpc.cpp src/frontend/discs.cpp src/frontend/touch_pad.cpp)
if(UJL_IOS)
  set(UJL_IOS_BUNDLE_ID "io.github.waffulzz.UltimateUJLNOW" CACHE STRING "iOS bundle identifier")
  if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
    set(UJL_IOS_PLATFORM iPhoneSimulator)   # Info.plist CFBundleSupportedPlatforms
  else()
    set(UJL_IOS_PLATFORM iPhoneOS)
  endif()
  set(UJL_IOS_ICONS "${CMAKE_BINARY_DIR}/ios_res/AppIcon60x60@2x.png" "${CMAKE_BINARY_DIR}/ios_res/AppIcon60x60@3x.png")
  foreach(icon ${UJL_IOS_ICONS})
    configure_file(assets/icon/ujlnow_256.png "${icon}" COPYONLY)
  endforeach()
  add_executable(ujlnow MACOSX_BUNDLE ${UJL_FRONTEND_SOURCES} src/frontend/platform_ios.mm ${UJL_IOS_ICONS})
  set_source_files_properties(${UJL_IOS_ICONS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  target_compile_definitions(imgui PUBLIC IMGUI_IMPL_OPENGL_ES3 GLES_SILENCE_DEPRECATION)
  target_compile_options(ujlnow PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(ujlnow PRIVATE runtime imgui "-framework OpenGLES" "-framework UIKit" "-framework Foundation"
    "-framework UniformTypeIdentifiers" "-framework QuartzCore")
  set_target_properties(ujlnow PROPERTIES
    OUTPUT_NAME "UltimateUJLNOW"
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/assets/ios/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "${UJL_IOS_BUNDLE_ID}"
    MACOSX_BUNDLE_BUNDLE_NAME "Ultimate UJL NOW"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0"
    MACOSX_BUNDLE_BUNDLE_VERSION "1"
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${UJL_IOS_BUNDLE_ID}"
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2")
  if(NOT CMAKE_GENERATOR STREQUAL "Xcode")
    # Empty = unsigned, for sideloading tools that sign it themselves. Ad hoc (-) is enough for the simulator only.
    set(UJL_IOS_SIGN_IDENTITY "-" CACHE STRING "codesign identity for the .app (- = ad hoc, simulator only; empty = unsigned)")
    if(NOT UJL_IOS_SIGN_IDENTITY STREQUAL "")
      add_custom_command(TARGET ujlnow POST_BUILD
        COMMAND codesign --force --sign "${UJL_IOS_SIGN_IDENTITY}" --timestamp=none "$<TARGET_BUNDLE_DIR:ujlnow>" VERBATIM)
    endif()
  endif()
else()
  find_package(OpenGL REQUIRED)
  find_package(Threads REQUIRED)
  if(WIN32)
    enable_language(RC)
    set(UJL_RC assets/icon/ujlnow.rc)   # icon and the UTF-8 manifest
  endif()
  add_executable(ujlnow ${UJL_FRONTEND_SOURCES} ${UJL_RC})
  target_link_libraries(ujlnow PRIVATE runtime imgui OpenGL::GL Threads::Threads)
  if(WIN32)
    set_target_properties(ujlnow PROPERTIES WIN32_EXECUTABLE ON)   # no console window; the log is ujlnow.log
  endif()
  if(APPLE)
    target_compile_definitions(imgui PUBLIC GL_SILENCE_DEPRECATION)
  endif()
  if(MINGW)   # self-contained: no libc++ / libunwind DLLs beside it
    target_link_options(ujlnow PRIVATE -static)
    target_link_options(ujlnow_probe PRIVATE -static)
  endif()
endif()
target_include_directories(ujlnow PRIVATE src src/runtime)
target_compile_options(ujlnow PRIVATE -O2)

# Discord Rich Presence: the Discord application whose name shows after "Playing" (a public ID, not a secret).
# Defaults to UltimateUJL's application until this project has its own; the ID can be changed in Settings.
set(UJL_DISCORD_CLIENT_ID "1571578704587526204" CACHE STRING "Discord application ID for Rich Presence (empty = none)")
target_compile_definitions(ujlnow PRIVATE UJL_DISCORD_CLIENT_ID="${UJL_DISCORD_CLIENT_ID}")
