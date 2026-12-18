# ===================================================================================
# Copyright © 2026 Sackey Ezekiel Etrue
# Distributed under the terms of the Apache License, Version 2.0.
# ===================================================================================

include(CheckCXXCompilerFlag)

function(cora_configure_compiler target)
    if(CORA_ENABLE_WARNINGS)
        if(MSVC)
            target_compile_options("${target}" PRIVATE /W4 /permissive- /WX)
        elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options("${target}" PRIVATE
                -Wall
                -Wextra
                -Wpedantic
                -Werror
            )
        endif()
    endif()

    if(CORA_ENABLE_NATIVE_OPTIMIZATIONS AND NOT CMAKE_CROSSCOMPILING)
        if(MSVC AND CORA_ARCH_X86)
            check_cxx_compiler_flag("/arch:AVX2" CORA_HAS_ARCH_AVX2)
            if(CORA_HAS_ARCH_AVX2)
                target_compile_options("${target}" PRIVATE /arch:AVX2)
            endif()
        elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            if(CORA_ARCH_X86)
                check_cxx_compiler_flag("-march=native" CORA_HAS_MARCH_NATIVE)
                if(CORA_HAS_MARCH_NATIVE)
                    target_compile_options("${target}" PRIVATE -march=native)
                endif()
            elseif(CORA_ARCH_ARM)
                check_cxx_compiler_flag("-mcpu=native" CORA_HAS_MCPU_NATIVE)
                if(CORA_HAS_MCPU_NATIVE)
                    target_compile_options("${target}" PRIVATE -mcpu=native)
                endif()
            endif()
        endif()
    endif()
endfunction()
# ===================================================================================
