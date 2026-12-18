# ===================================================================================
# Copyright © 2026 Sackey Ezekiel Etrue
# Distributed under the terms of the Apache License, Version 2.0.
# ===================================================================================

#--------------------------------------------------------------------
# Find Test Framework   
#--------------------------------------------------------------------

find_package(Catch2 3 QUIET)

if(NOT Catch2_FOUND)
    include(FetchContent)

    FetchContent_Declare(
        Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG v3.7.0
        GIT_SHALLOW TRUE
    )

    FetchContent_MakeAvailable(Catch2)
endif()


#--------------------------------------------------------------------
# Configure Test    
#--------------------------------------------------------------------

# Build Catch2 in C++17 mode to enable C++17 features
if(TARGET Catch2)
  target_compile_features(Catch2 PRIVATE cxx_std_17)
endif()

# Add the Catch2 CMake module path so CTest integration works
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/vendor/Catch2/Cmake")

# Include Catch2 helper functions
include(Catch)

# Ensure that Catch2 sources and headers are not analyzed by any tools
set_target_properties(Catch2 PROPERTIES COMPILE_OPTIONS "" EXPORT_COMPILE_COMMANDS OFF UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 256)
set_target_properties(Catch2WithMain PROPERTIES EXPORT_COMPILE_COMMANDS OFF)
# set_target_properties(Catch2 Catch2WithMain PROPERTIES FOLDER "Dependencies")
get_target_property(CATCH2_INCLUDE_DIRS Catch2 INTERFACE_INCLUDE_DIRECTORIES)
target_include_directories(Catch2 SYSTEM INTERFACE ${CATCH2_INCLUDE_DIRS})

#--------------------------------------------------------------------
# Cora test function.
#--------------------------------------------------------------------

# add a new target which is a test
# example: cora_add_test(main-tests main.test.cpp ... Mytoml::Mytoml )
function(cora_add_test target)
    cmake_parse_arguments(CORA_TEST "" "" "SOURCES;DEPENDS" ${ARGN})

    # set a source group for the source files
    source_group("" FILES ${CORA_TEST_SOURCES})

    # create the target
    add_executable(${target} ${CORA_TEST_SOURCES})

    target_include_directories(${target} PRIVATE ${MYTOML_INCLUDE_BUILD_DIR})

    cora_configure_compiler("${target}")

    # set the target's folder (for IDEs that support it, e.g. Visual Studio)
    set_target_properties(${target} PROPERTIES FOLDER "Tests")

    set_target_properties(${target} PROPERTIES
        VS_DEBUGGER_WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} # set the Visual Studio startup path for debugging
        VS_DEBUGGER_COMMAND_ARGUMENTS "-b" # Break into debugger

        XCODE_GENERATE_SCHEME ON # Required to set arguments
        XCODE_SCHEME_ARGUMENTS "-b" # Break into debugger
    )

    # link the target to its dependencies
    target_link_libraries(${target} PRIVATE
        ${CORA_TEST_DEPENDS}
        Catch2::Catch2WithMain
    )
    target_compile_definitions(${target} PRIVATE
        CORA_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    )

    # If coverage is enabled for MSVC and we are linking statically, use /WHOLEARCHIVE
    # to make sure the linker doesn't discard unused code sections before coverage can be measured
    if(MYTOML_ENABLE_COVERAGE AND MSVC AND NOT BUILD_SHARED_LIBS)
        foreach(DEPENDENCY ${CORA_TEST_DEPENDS})
            target_link_options(${target} PRIVATE $<$<CONFIG:DEBUG>:/WHOLEARCHIVE:$<TARGET_LINKER_FILE:${DEPENDENCY}>>)
        endforeach()
    endif()

    # Delay test registration when cross compiling to avoid running crosscompiled app on host OS
    if(CMAKE_CROSSCOMPILING)
        set(CMAKE_CATCH_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)
    endif()

    # Enable support for UTF-8 characters in source code
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8)
    endif()

    # Add the test
    catch_discover_tests(${target} WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR})
endfunction()

#--------------------------------------------------------------------
# Add tests manually or recursively.
#--------------------------------------------------------------------

file(GLOB_RECURSE CORA_TEST_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Cora/*.test.cpp"
)

# cora_add_test(cora-cir-lowering-tests
#     SOURCES "${CORA_CIR_LOWERING_TEST}"
#     DEPENDS Cora::Compiler
# )

cora_add_test(cora-frontend-tests
    SOURCES ${CORA_TEST_SOURCES}
    DEPENDS Cora::Compiler
)

if(TARGET cora)
    add_dependencies(cora-frontend-tests cora)
    target_compile_definitions(cora-frontend-tests PRIVATE
        "CORA_EXECUTABLE=\"$<TARGET_FILE:cora>\""
    )
endif()

# ===================================================================================
