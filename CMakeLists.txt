cmake_minimum_required(VERSION 3.25)
project(DragonFlight VERSION 1.8.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

set(DF_COMMONLIB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/extern/CommonLibSSE-NG" CACHE PATH "CommonLibSSE-NG checkout")

if(MSVC)
  file(TO_NATIVE_PATH "${DF_COMMONLIB_DIR}" DF_CLIB_NATIVE)
  file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" DF_SRC_NATIVE)
  add_compile_options(
    "/d1trimfile:${DF_CLIB_NATIVE}\\"
    "/d1trimfile:${DF_COMMONLIB_DIR}/"
    "/d1trimfile:${DF_SRC_NATIVE}\\"
    "/d1trimfile:${CMAKE_CURRENT_SOURCE_DIR}/"
  )
endif()

set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_SE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_VR OFF CACHE BOOL "" FORCE)
set(COMMONLIB_ENABLE_IPO OFF CACHE BOOL "" FORCE)
set(SKSE_SUPPORT_PATCH_SAFETY OFF CACHE BOOL "" FORCE)
add_subdirectory("${DF_COMMONLIB_DIR}" CommonLib EXCLUDE_FROM_ALL)

add_library(DragonFlight SHARED
  src/main.cpp
  src/config.cpp
  src/input.cpp
  src/flight.cpp
  src/flight_frame.cpp
  src/frame.cpp
  src/probe.cpp
  src/procedural.cpp
  src/hooks.cpp
  src/hud.cpp
  src/detour.cpp
  src/smp.cpp
  src/sound.cpp
  src/voice.cpp
  src/wake.cpp
  src/perf.cpp
  src/treeshake.cpp
  src/audio.cpp
  src/watchdog.cpp
  src/testtools.cpp
)
target_link_libraries(DragonFlight PRIVATE CommonLibSSE::CommonLibSSE)
target_include_directories(DragonFlight PRIVATE src)
target_precompile_headers(DragonFlight PRIVATE src/pch.h)
target_compile_definitions(DragonFlight PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
  target_link_options(DragonFlight PRIVATE "/PDBALTPATH:DragonFlight.pdb")
endif()
