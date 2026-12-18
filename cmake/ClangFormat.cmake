# ===================================================================
# clang-format script
#
# Variables:
#   CLANG_FORMAT_FIX  - ON to rewrite files in place, OFF to check only
# ===================================================================

if(NOT DEFINED PROJECT_SOURCE_DIR OR PROJECT_SOURCE_DIR STREQUAL "")
    get_filename_component(PROJECT_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

if(NOT DEFINED PROJECT_BINARY_DIR OR PROJECT_BINARY_DIR STREQUAL "")
    set(PROJECT_BINARY_DIR "${PROJECT_SOURCE_DIR}/build")
endif()

if(NOT DEFINED CLANG_FORMAT_FIX)
    set(CLANG_FORMAT_FIX OFF)
endif()

set(_clang_format_candidates)
if(DEFINED CLANG_FORMAT_EXECUTABLE AND NOT CLANG_FORMAT_EXECUTABLE STREQUAL "")
    list(APPEND _clang_format_candidates "${CLANG_FORMAT_EXECUTABLE}")
endif()
list(APPEND _clang_format_candidates
    clang-format clang-format-18 clang-format-17 clang-format-16 clang-format-15
)

find_program(CLANG_FORMAT_BIN NAMES ${_clang_format_candidates})
if(NOT CLANG_FORMAT_BIN)
    message(FATAL_ERROR
        "clang-format executable not found. Set CLANG_FORMAT_EXECUTABLE or install clang-format."
    )
endif()

file(GLOB_RECURSE FORMAT_FILES
    LIST_DIRECTORIES false
    "${PROJECT_SOURCE_DIR}/include/*.h"
    "${PROJECT_SOURCE_DIR}/include/*.hpp"
    "${PROJECT_SOURCE_DIR}/src/*.h"
    "${PROJECT_SOURCE_DIR}/src/*.hpp"
    "${PROJECT_SOURCE_DIR}/src/*.cpp"
    "${PROJECT_SOURCE_DIR}/tools/*.h"
    "${PROJECT_SOURCE_DIR}/tools/*.hpp"
    "${PROJECT_SOURCE_DIR}/tools/*.cpp"
    "${PROJECT_SOURCE_DIR}/tests/*.h"
    "${PROJECT_SOURCE_DIR}/tests/*.hpp"
    "${PROJECT_SOURCE_DIR}/tests/*.cpp"
    "${PROJECT_SOURCE_DIR}/benchmarks/*.h"
    "${PROJECT_SOURCE_DIR}/benchmarks/*.hpp"
    "${PROJECT_SOURCE_DIR}/benchmarks/*.cpp"
)

if(FORMAT_FILES STREQUAL "")
    message(STATUS "No source files found for clang-format")
    return()
endif()

if(CLANG_FORMAT_FIX)
    set(_format_failed OFF)
    foreach(_file IN LISTS FORMAT_FILES)
        execute_process(
            COMMAND "${CLANG_FORMAT_BIN}" -style=file -i "${_file}"
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            RESULT_VARIABLE _clang_format_result
            ERROR_VARIABLE _clang_format_stderr
        )
        if(NOT _clang_format_result EQUAL 0)
            message(SEND_ERROR "clang-format -i failed for ${_file}:\n${_clang_format_stderr}")
            set(_format_failed ON)
        endif()
    endforeach()
    if(_format_failed)
        message(FATAL_ERROR "clang-format -i failed")
    endif()
    list(LENGTH FORMAT_FILES _format_file_count)
    message(STATUS "clang-format applied to ${_format_file_count} files")
    return()
endif()

set(_format_check_failed OFF)
foreach(_file IN LISTS FORMAT_FILES)
    execute_process(
        COMMAND "${CLANG_FORMAT_BIN}" -style=file --dry-run --Werror "${_file}"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        RESULT_VARIABLE _clang_format_result
        OUTPUT_VARIABLE _clang_format_stdout
        ERROR_VARIABLE _clang_format_stderr
    )
    if(NOT _clang_format_result EQUAL 0)
        if(_clang_format_stdout)
            message("${_clang_format_stdout}")
        endif()
        if(_clang_format_stderr)
            message("${_clang_format_stderr}")
        endif()
        message(SEND_ERROR "Formatting mismatch: ${_file}")
        set(_format_check_failed ON)
    endif()
endforeach()

if(_format_check_failed)
    message(FATAL_ERROR "clang-format check failed")
endif()

message(STATUS "clang-format check passed")
