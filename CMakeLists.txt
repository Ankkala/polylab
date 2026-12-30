cmake_minimum_required(VERSION 3.20)
project(polylab C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(PLOB_SANITIZE "Build with address and undefined-behaviour sanitizers" OFF)

# Determinism: IEEE 754 binary64, no contraction into fused multiply-add, no fast-math.
# The sources also say so with pragmas and check it at run time (dm_check_environment).
if(MSVC)
  add_compile_options(/fp:precise /fp:contract- /W4 /wd4996)
else()
  add_compile_options(-ffp-contract=off -fno-fast-math -Wall -Wextra -Wpedantic
                      -Wshadow -Wno-unused-parameter -Wstrict-prototypes)
  if(PLOB_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    add_link_options(-fsanitize=address,undefined)
  endif()
endif()

file(GLOB PLOB_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/*.c)
add_library(plob3d STATIC ${PLOB_SOURCES})
target_include_directories(plob3d PUBLIC ${CMAKE_SOURCE_DIR}/src)
if(NOT MSVC)
  target_link_libraries(plob3d PUBLIC m)
endif()

find_package(Threads REQUIRED)

file(GLOB PLOB_TOOL_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tools/*.c)
if(PLOB_TOOL_SOURCES)
  add_executable(plob ${PLOB_TOOL_SOURCES})
  target_include_directories(plob PRIVATE ${CMAKE_SOURCE_DIR}/tools)
  target_link_libraries(plob PRIVATE plob3d Threads::Threads)
endif()

# plob-studio: the desktop viewer (tools/studio), built when raylib is installed: its CMake
# package, else pkg-config, else a plain library search (Homebrew paths included).
option(PLOB_BUILD_STUDIO "Build plob-studio, the step-by-step viewer (needs raylib)" ON)
if(PLOB_BUILD_STUDIO)
  find_package(raylib QUIET)
  if(NOT TARGET raylib)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
      pkg_check_modules(RAYLIB QUIET IMPORTED_TARGET raylib)
      if(RAYLIB_FOUND)
        add_library(raylib INTERFACE IMPORTED)
        target_link_libraries(raylib INTERFACE PkgConfig::RAYLIB)
      endif()
    endif()
  endif()
  if(NOT TARGET raylib)
    find_path(RAYLIB_INCLUDE_DIR raylib.h PATHS /opt/homebrew/include /usr/local/include)
    find_library(RAYLIB_LIBRARY raylib PATHS /opt/homebrew/lib /usr/local/lib)
    if(RAYLIB_INCLUDE_DIR AND RAYLIB_LIBRARY)
      add_library(raylib UNKNOWN IMPORTED)
      set_target_properties(raylib PROPERTIES IMPORTED_LOCATION "${RAYLIB_LIBRARY}"
                                              INTERFACE_INCLUDE_DIRECTORIES "${RAYLIB_INCLUDE_DIR}")
    endif()
  endif()
  if(TARGET raylib)
    file(GLOB PLOB_STUDIO_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tools/studio/*.c)
    add_executable(plob-studio ${PLOB_STUDIO_SOURCES} ${CMAKE_SOURCE_DIR}/tools/png_read.c ${CMAKE_SOURCE_DIR}/tools/paths.c
                   ${CMAKE_SOURCE_DIR}/tools/matpreview.c ${CMAKE_SOURCE_DIR}/tools/matview.c ${CMAKE_SOURCE_DIR}/tools/render.c
                   ${CMAKE_SOURCE_DIR}/tools/render_font.c)
    target_include_directories(plob-studio PRIVATE ${CMAKE_SOURCE_DIR}/tools)
    target_link_libraries(plob-studio PRIVATE plob3d raylib Threads::Threads)
    if(APPLE)
      enable_language(OBJC)
      target_sources(plob-studio PRIVATE ${CMAKE_SOURCE_DIR}/tools/studio/input_mac.m)
      target_link_libraries(plob-studio PRIVATE "-framework Cocoa" "-framework IOKit" "-framework OpenGL" "-framework CoreVideo")
    endif()
  else()
    message(STATUS "raylib not found: not building plob-studio (install raylib, or -DPLOB_BUILD_STUDIO=OFF)")
  endif()
endif()

# Unit tests: one executable per tests/unit/test_*.c, each linking the library (and the renderer
# sources for test_render*).
enable_testing()
file(GLOB PLOB_TESTS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tests/unit/test_*.c)
foreach(t ${PLOB_TESTS})
  get_filename_component(name ${t} NAME_WE)
  if(name MATCHES "^test_render")
    file(GLOB RN_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tools/render*.c ${CMAKE_SOURCE_DIR}/tools/png*.c)
    add_executable(${name} ${t} ${RN_SOURCES})
    target_include_directories(${name} PRIVATE ${CMAKE_SOURCE_DIR}/tools)
  else()
    add_executable(${name} ${t})
  endif()
  target_link_libraries(${name} PRIVATE plob3d)
  if(name STREQUAL "test_conformance") # the longest: its parts side by side
    foreach(part models bakes materials builds)
      add_test(NAME ${name}_${part} COMMAND ${name} ${part} WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    endforeach()
  else()
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  endif()
endforeach()

# The command-line tool: `plob unused` finds these steps of its fixture and no others.
if(TARGET plob)
  add_test(NAME plob_unused COMMAND plob unused tests/unit/fixtures/unused.plob WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  set_tests_properties(plob_unused PROPERTIES PASS_REGULAR_EXPRESSION
    "^[^\n]*:4: select[^\n]*\n[^\n]*:5: paint[^\n]*\n[^\n]*:6: tag[^\n]*\n[^\n]*:12: select[^\n]*\n[^\n]*:15: snap[^\n]*\n[^\n]*: 5 of 14 steps unused")
endif()
