# TPMExtractor - CMake build. Copyright 2026 TPMExtractor contributors.
# Licensed under the Apache License, Version 2.0 (see LICENSE).
#
#   cmake -S . -B build/cmake -DCMAKE_BUILD_TYPE=Release && cmake --build build/cmake
#   cmake -S . -B build/asan -DTPMX_SANITIZE=ON            (ASan + UBSan, every target)
#   cmake -S . -B build/mingw64 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mingw64.cmake
#   ctest --test-dir build/cmake --output-on-failure        (unit and end-to-end tests)
#
# Without CMake: the plain Makefile builds the same targets (`make`, `make check`).
# Visual Studio: TPMExtractor.sln / TPMExtractor.vcxproj.

cmake_minimum_required(VERSION 3.16)
project(TPMExtractor VERSION 0.70.0 LANGUAGES C CXX)

option(TPMX_SANITIZE "Build every target with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(TPMX_WERROR "Treat compiler warnings as errors" OFF)
option(TPMX_FUZZ "Build the fuzz targets tests/fuzz_*.cpp (with clang: libFuzzer; see tests/CMakeLists.txt)" OFF)
option(TPMX_FUZZ_REPLAY "Link the fuzz targets with the replay driver even with clang" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------------------------
# Flags for every target in this directory and below (tests/ included).
if(MSVC)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS _MBCS)
  add_compile_options(/W3)
  if(TPMX_WERROR)
    add_compile_options(/WX)
  endif()
  if(TPMX_SANITIZE)
    add_compile_options(/Zi /fsanitize=address)  # MSVC has no UBSan
    add_link_options(/DEBUG)
  endif()
else()
  # -ffp-contract=off: no fused multiply-add, so float results (and the %f text written from
  # them) are the same on every compiler and CPU, as with MSVC's default /fp:precise.
  add_compile_options(-Wall -Wextra -ffp-contract=off)
  if(TPMX_WERROR)
    add_compile_options(-Werror)
  endif()
  # 32-bit x86: SSE2 single-precision arithmetic like MSVC's /arch:SSE2, not x87 extended precision.
  if(CMAKE_SIZEOF_VOID_P EQUAL 4 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^([iI][3-6]86|x86|X86|x86_64|AMD64)$")
    add_compile_options(-msse2 -mfpmath=sse)
  endif()
  if(TPMX_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
  endif()
  # libFuzzer steers by the coverage of the code under test, so every target is instrumented,
  # not only the fuzz targets (which link with -fsanitize=fuzzer, tests/CMakeLists.txt).
  # AppleClang and Windows/MinGW toolchains do not ship libFuzzer consistently, so only
  # non-Windows upstream Clang enables fuzzer instrumentation (others use the replay driver).
  if(TPMX_FUZZ AND NOT MSVC AND NOT MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND NOT TPMX_FUZZ_REPLAY)
    add_compile_options($<$<COMPILE_LANG_AND_ID:CXX,Clang>:-fsanitize=fuzzer-no-link>
                        $<$<COMPILE_LANG_AND_ID:C,Clang>:-fsanitize=fuzzer-no-link>)
    add_link_options(-fsanitize=fuzzer-no-link)
  endif()
  if(MINGW)
    add_link_options(-static)  # no libstdc++/libgcc DLLs next to the .exe
  endif()
endif()

# ---------------------------------------------------------------------------------------------
# tpmx_core: portable library modules built so far (switched to GLOB + tpmextractor once
# main.cpp is ported).
add_library(tpmx_core STATIC
  bmp.cpp
  image.cpp
  log.cpp
  options.cpp
  platform.cpp
  textout.cpp)
target_include_directories(tpmx_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
