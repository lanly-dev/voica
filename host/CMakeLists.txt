cmake_minimum_required(VERSION 3.14)
project(voica C)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_C_STANDARD 99)

# Release builds are size-first: -Os, one section per function and data,
# gc-sections (dead_strip on Apple), no unwind tables and LTO cut the
# stripped Linux host from 574 KB to 189 KB (gcc 13). The Windows-only
# WASAPI trim in bridge.c takes voica.exe from 359 KB to 314 KB (MSVC
# 14.41); MSVC's own size options were measured and did not help.
# The options are scoped to the Release configuration so a Debug build on
# a multi-config generator (Xcode) keeps its debug info and backtraces.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
  string(REPLACE "-O3" "-Os" CMAKE_C_FLAGS_RELEASE "${CMAKE_C_FLAGS_RELEASE}")
  add_compile_options(
    "$<$<CONFIG:Release>:-ffunction-sections>"
    "$<$<CONFIG:Release>:-fdata-sections>"
    "$<$<CONFIG:Release>:-fno-asynchronous-unwind-tables>"
    "$<$<CONFIG:Release>:-fno-unwind-tables>"
    "$<$<CONFIG:Release>:-flto>")
  add_link_options("$<$<CONFIG:Release>:-flto>")
  if(APPLE)
    add_link_options("$<$<CONFIG:Release>:-Wl,-dead_strip>")
  else()
    add_link_options("$<$<CONFIG:Release>:-Wl,--gc-sections>")
  endif()
endif()

# --- WAMR (the runtime core) ---
set(WAMR_ROOT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/wasm-micro-runtime)

if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  set(WAMR_BUILD_PLATFORM "windows")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set(WAMR_BUILD_PLATFORM "darwin")
else()
  set(WAMR_BUILD_PLATFORM "linux")
endif()

if(NOT DEFINED WAMR_BUILD_TARGET)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)")
    set(WAMR_BUILD_TARGET "AARCH64")
  elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(WAMR_BUILD_TARGET "X86_64")
  else()
    set(WAMR_BUILD_TARGET "X86_32")
  endif()
endif()

# Interpreter only, no AOT/JIT, no libc/WASI — apps are freestanding and
# get everything through the "voica" bridge module. This is what keeps
# the host small.
set(WAMR_BUILD_INTERP 1)
set(WAMR_BUILD_FAST_INTERP 1)
set(WAMR_BUILD_AOT 0)
set(WAMR_BUILD_JIT 0)
set(WAMR_BUILD_FAST_JIT 0)
set(WAMR_BUILD_LIBC_BUILTIN 0)
set(WAMR_BUILD_LIBC_WASI 0)
set(WAMR_BUILD_MINI_LOADER 0)
set(WAMR_BUILD_SIMD 0)
set(WAMR_BUILD_MULTI_MODULE 0)
set(WAMR_BUILD_BULK_MEMORY 1)

include(${WAMR_ROOT_DIR}/build-scripts/runtime_lib.cmake)

add_library(vmlib STATIC ${WAMR_RUNTIME_LIB_SOURCE})

# --- version ---
# --version must report the release tag the binary was actually built from,
# so it cannot silently claim the old one after a release. A caller that
# knows the tag pins it with -DVOICA_VERSION (the release workflow passes
# the tag it is publishing, which a manual dispatch only creates later);
# otherwise git describe is that tag. A tree with no git history says
# "unknown" rather than inventing a number.
#
# This is a configure-time value: re-run cmake to pick up a new tag or
# commit. A -D pin is cached in the build directory — a fresh one, or
# -U VOICA_VERSION, goes back to git describe.
if(NOT DEFINED VOICA_VERSION)
  set(VOICA_VERSION "")
endif()
if(VOICA_VERSION STREQUAL "")
  find_package(Git QUIET)
  if(GIT_FOUND)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" describe --tags --always --dirty
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.."
      OUTPUT_VARIABLE VOICA_GIT_DESCRIBE
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
      RESULT_VARIABLE VOICA_GIT_RESULT)
    if(VOICA_GIT_RESULT EQUAL 0)
      set(VOICA_VERSION "${VOICA_GIT_DESCRIBE}")
    endif()
  endif()
endif()
if(VOICA_VERSION STREQUAL "")
  set(VOICA_VERSION "unknown")
endif()
string(REGEX REPLACE "^v" "" VOICA_VERSION "${VOICA_VERSION}")
message(STATUS "voica version: ${VOICA_VERSION}")

# --- Voica host ---
add_executable(voica main.c bridge.c)
target_compile_definitions(voica PRIVATE VOICA_VERSION="${VOICA_VERSION}")
target_include_directories(voica PRIVATE ${WAMR_ROOT_DIR}/core/iwasm/include)
target_link_libraries(voica vmlib)
if(NOT WIN32)
  target_link_libraries(voica -lm -ldl -lpthread)
else()
  # CommandLineToArgvW: read the real UTF-16 command line so a non-ASCII
  # path arrives as UTF-8 instead of the ANSI codepage.
  target_link_libraries(voica shell32)
endif()
