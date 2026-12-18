# ===================================================================================
# Copyright © 2026 Sackey Ezekiel Etrue
# Distributed under the terms of the Apache License, Version 2.0.
# ===================================================================================

string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _cora_processor)

if(_cora_processor MATCHES "^(x86_64|amd64|x64)$")
    set(CORA_TARGET_ARCH "x86_64")
elseif(_cora_processor MATCHES "^(i[3-6]86|x86)$")
    set(CORA_TARGET_ARCH "x86")
elseif(_cora_processor MATCHES "^(aarch64|arm64)$")
    set(CORA_TARGET_ARCH "aarch64")
elseif(_cora_processor MATCHES "^arm")
    set(CORA_TARGET_ARCH "arm")
elseif(_cora_processor MATCHES "^(riscv32|riscv64)$")
    set(CORA_TARGET_ARCH "${_cora_processor}")
elseif(_cora_processor MATCHES "^wasm")
    set(CORA_TARGET_ARCH "${_cora_processor}")
else()
    set(CORA_TARGET_ARCH "unknown")
endif()

set(CORA_ARCH_X86 OFF)
set(CORA_ARCH_ARM OFF)
if(CORA_TARGET_ARCH MATCHES "^x86")
    set(CORA_ARCH_X86 ON)
elseif(CORA_TARGET_ARCH MATCHES "^(arm|aarch64)$")
    set(CORA_ARCH_ARM ON)
endif()

message(STATUS "Cora target architecture: ${CORA_TARGET_ARCH}")
# ===================================================================================
