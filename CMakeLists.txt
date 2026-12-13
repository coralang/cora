# ===================================================================================
# Copyright © 2026 Sackey Ezekiel Etrue
# Distributed under the terms of the Apache License, Version 2.0.
# ===================================================================================

cmake_minimum_required(VERSION 3.16...4.1)

#------------------------------------------------------------------------------------
# Project and version.
#------------------------------------------------------------------------------------

project(Cora VERSION 0.1.0 LANGUAGES C CXX ASM)

include(GNUInstallDirs)
include(CTest)

option(CORA_ENABLE_WARNINGS "Enable strict compiler warnings" ON)
option(CORA_ENABLE_NATIVE_OPTIMIZATIONS
    "Optimize for the build host (disabled when cross-compiling)" OFF
)
option(CORA_BUILD_TOOLS "Build Cora command-line tools" ON)
option(CORA_BUILD_SAMPLES "Build Cora sample programs" ON)
option(CORA_BUILD_BENCHMARKS "Build Cora microbenchmarks" OFF)
option(CORA_ENABLE_CLANG_TIDY "Run clang-tidy while compiling" OFF)
set(CLANG_FORMAT_EXECUTABLE "clang-format" CACHE STRING
    "clang-format executable used by the format and format-check targets"
)
set(CLANG_TIDY_EXECUTABLE "clang-tidy" CACHE STRING
    "clang-tidy executable used by CORA_ENABLE_CLANG_TIDY and the tidy target"
)
set(RUN_CLANG_TIDY_EXECUTABLE "run-clang-tidy" CACHE STRING
    "run-clang-tidy executable used by the tidy target when available"
)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL
    "Generate compile_commands.json for clang-tidy" FORCE
)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin/$<CONFIG>")

#------------------------------------------------------------------------------------
# Platform and compiler configuration.
#------------------------------------------------------------------------------------

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CoraArchitecture)
include(CoraPlatforms)
include(CoraCompilers)

if(CORA_ENABLE_CLANG_TIDY)
    find_program(CORA_CLANG_TIDY_PROGRAM NAMES
        "${CLANG_TIDY_EXECUTABLE}" clang-tidy clang-tidy-18 clang-tidy-17
    )
    if(NOT CORA_CLANG_TIDY_PROGRAM)
        message(FATAL_ERROR
            "CORA_ENABLE_CLANG_TIDY is ON, but clang-tidy was not found"
        )
    endif()
    set(CMAKE_CXX_CLANG_TIDY "${CORA_CLANG_TIDY_PROGRAM}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

#------------------------------------------------------------------------------------
# Vendored third-party libraries (deps/).
#------------------------------------------------------------------------------------

set(CORA_BLAKE3_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/blake3/c")
add_library(cora_blake3 STATIC
    "${CORA_BLAKE3_DIR}/blake3.c"
    "${CORA_BLAKE3_DIR}/blake3_dispatch.c"
    "${CORA_BLAKE3_DIR}/blake3_portable.c"
)
add_library(Cora::blake3 ALIAS cora_blake3)
target_include_directories(cora_blake3
    PUBLIC
        $<BUILD_INTERFACE:${CORA_BLAKE3_DIR}>
)
target_compile_features(cora_blake3 PUBLIC c_std_99)
set_target_properties(cora_blake3 PROPERTIES
    C_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    FOLDER "Dependencies"
    EXPORT_NAME blake3
)

if(CORA_TARGET_ARCH STREQUAL "x86_64")
    if(MSVC AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
        enable_language(ASM_MASM)
        target_sources(cora_blake3 PRIVATE
            "${CORA_BLAKE3_DIR}/blake3_avx2_x86-64_windows_msvc.asm"
            "${CORA_BLAKE3_DIR}/blake3_avx512_x86-64_windows_msvc.asm"
            "${CORA_BLAKE3_DIR}/blake3_sse2_x86-64_windows_msvc.asm"
            "${CORA_BLAKE3_DIR}/blake3_sse41_x86-64_windows_msvc.asm"
        )
    elseif(WIN32 OR CYGWIN)
        target_sources(cora_blake3 PRIVATE
            "${CORA_BLAKE3_DIR}/blake3_avx2_x86-64_windows_gnu.S"
            "${CORA_BLAKE3_DIR}/blake3_avx512_x86-64_windows_gnu.S"
            "${CORA_BLAKE3_DIR}/blake3_sse2_x86-64_windows_gnu.S"
            "${CORA_BLAKE3_DIR}/blake3_sse41_x86-64_windows_gnu.S"
        )
    elseif(UNIX)
        target_sources(cora_blake3 PRIVATE
            "${CORA_BLAKE3_DIR}/blake3_avx2_x86-64_unix.S"
            "${CORA_BLAKE3_DIR}/blake3_avx512_x86-64_unix.S"
            "${CORA_BLAKE3_DIR}/blake3_sse2_x86-64_unix.S"
            "${CORA_BLAKE3_DIR}/blake3_sse41_x86-64_unix.S"
        )
    else()
        target_compile_definitions(cora_blake3 PRIVATE
            BLAKE3_USE_NEON=0 BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512
        )
    endif()
elseif(CORA_ARCH_ARM)
    target_sources(cora_blake3 PRIVATE "${CORA_BLAKE3_DIR}/blake3_neon.c")
    target_compile_definitions(cora_blake3 PRIVATE BLAKE3_USE_NEON=1)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        set_source_files_properties("${CORA_BLAKE3_DIR}/blake3_neon.c"
            PROPERTIES COMPILE_FLAGS "-mfpu=neon"
        )
    endif()
else()
    target_compile_definitions(cora_blake3 PRIVATE
        BLAKE3_USE_NEON=0 BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512
    )
endif()

if(MSVC AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_options(cora_blake3 PRIVATE $<$<COMPILE_LANGUAGE:C>:/W0>)
elseif(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(cora_blake3 PRIVATE $<$<COMPILE_LANGUAGE:C>:-w>)
endif()

install(TARGETS cora_blake3
    EXPORT CoraTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)

add_library(cora_argparse INTERFACE)
add_library(Cora::argparse ALIAS cora_argparse)
target_include_directories(cora_argparse SYSTEM INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/deps/argparse>
)
target_compile_features(cora_argparse INTERFACE cxx_std_17)

#------------------------------------------------------------------------------------
# Configure-time CoraVersion.h generation.
#------------------------------------------------------------------------------------

set(CORA_GIT_HASH "")
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE CORA_GIT_HASH
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _cora_git_res
    )
    if(NOT _cora_git_res EQUAL 0)
        set(CORA_GIT_HASH "")
    endif()
endif()
if(NOT CORA_GIT_HASH)
    if(DEFINED ENV{SOURCE_DATE_EPOCH} AND NOT "$ENV{SOURCE_DATE_EPOCH}" STREQUAL "")
        set(CORA_GIT_HASH "$ENV{SOURCE_DATE_EPOCH}")
    else()
        set(CORA_GIT_HASH "unknown")
    endif()
endif()

if(CMAKE_BUILD_TYPE)
    set(CORA_BUILD_CONFIG "${CMAKE_BUILD_TYPE}")
elseif(CMAKE_CONFIGURATION_TYPES)
    set(CORA_BUILD_CONFIG "MultiConfig")
else()
    set(CORA_BUILD_CONFIG "Default")
endif()

set(_cora_ver_tool "${PROJECT_BINARY_DIR}/cora_version_hash_tool${CMAKE_EXECUTABLE_SUFFIX}")
set(CORA_FRONTEND_VERSION_HASH "")
if(NOT CMAKE_CROSSCOMPILING)
    try_compile(_cora_ver_tool_built
        "${PROJECT_BINARY_DIR}/version_hash_try_compile"
        SOURCES
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/cora_version_hash.c"
            "${CORA_BLAKE3_DIR}/blake3.c"
            "${CORA_BLAKE3_DIR}/blake3_dispatch.c"
            "${CORA_BLAKE3_DIR}/blake3_portable.c"
        COMPILE_DEFINITIONS
            -DBLAKE3_USE_NEON=0
            -DBLAKE3_NO_SSE2
            -DBLAKE3_NO_SSE41
            -DBLAKE3_NO_AVX2
            -DBLAKE3_NO_AVX512
            "-I${CORA_BLAKE3_DIR}"
        COPY_FILE "${_cora_ver_tool}"
    )
    if(_cora_ver_tool_built AND EXISTS "${_cora_ver_tool}")
        execute_process(
            COMMAND "${_cora_ver_tool}" "${CORA_GIT_HASH}" "${CORA_BUILD_CONFIG}"
            OUTPUT_VARIABLE CORA_FRONTEND_VERSION_HASH
            OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _cora_ver_run_res
        )
        if(NOT _cora_ver_run_res EQUAL 0)
            set(CORA_FRONTEND_VERSION_HASH "")
        endif()
    endif()
endif()
if(NOT CORA_FRONTEND_VERSION_HASH)
    message(FATAL_ERROR "Failed to compute CORA_FRONTEND_VERSION_HASH with BLAKE3")
endif()

set(CORA_GENERATED_INCLUDE_DIR "${PROJECT_BINARY_DIR}/generated/include")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/CoraVersion.h.in"
    "${CORA_GENERATED_INCLUDE_DIR}/Cora/CoraVersion.h"
    @ONLY
)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/CoraVersion.h.in"
    "${CORA_GENERATED_INCLUDE_DIR}/CoraVersion.h"
    @ONLY
)

#------------------------------------------------------------------------------------
# Project subdirectories.
#------------------------------------------------------------------------------------

add_subdirectory(src)

if(CORA_BUILD_TOOLS)
    add_subdirectory(tools)
endif()

if(CORA_BUILD_SAMPLES)
    add_subdirectory(samples)
endif()

if(BUILD_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()

include(CMakePackageConfigHelpers)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CoraConfig.cmake.in"
    "${PROJECT_BINARY_DIR}/CoraConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Cora"
)
write_basic_package_version_file(
    "${PROJECT_BINARY_DIR}/CoraConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion
)
install(FILES
    "${PROJECT_BINARY_DIR}/CoraConfig.cmake"
    "${PROJECT_BINARY_DIR}/CoraConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Cora"
)

#------------------------------------------------------------------------------------
# clang-format and clang-tidy targets.
#------------------------------------------------------------------------------------

add_custom_target(format
    COMMAND "${CMAKE_COMMAND}"
        "-DPROJECT_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DPROJECT_BINARY_DIR=${PROJECT_BINARY_DIR}"
        "-DCLANG_FORMAT_EXECUTABLE=${CLANG_FORMAT_EXECUTABLE}"
        "-DCLANG_FORMAT_FIX=ON"
        -P "${PROJECT_SOURCE_DIR}/cmake/ClangFormat.cmake"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    COMMENT "Applying clang-format"
    VERBATIM
)

add_custom_target(format-check
    COMMAND "${CMAKE_COMMAND}"
        "-DPROJECT_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DPROJECT_BINARY_DIR=${PROJECT_BINARY_DIR}"
        "-DCLANG_FORMAT_EXECUTABLE=${CLANG_FORMAT_EXECUTABLE}"
        "-DCLANG_FORMAT_FIX=OFF"
        -P "${PROJECT_SOURCE_DIR}/cmake/ClangFormat.cmake"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    COMMENT "Checking clang-format"
    VERBATIM
)

add_custom_target(tidy
    COMMAND "${CMAKE_COMMAND}"
        "-DPROJECT_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DPROJECT_BINARY_DIR=${PROJECT_BINARY_DIR}"
        "-DCLANG_TIDY_EXECUTABLE=${CLANG_TIDY_EXECUTABLE}"
        "-DRUN_CLANG_TIDY_EXECUTABLE=${RUN_CLANG_TIDY_EXECUTABLE}"
        -P "${PROJECT_SOURCE_DIR}/cmake/ClangTidy.cmake"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
    COMMENT "Running clang-tidy"
    VERBATIM
)

# ===================================================================================
