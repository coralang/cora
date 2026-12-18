# ===================================================================================
# Copyright © 2026 Sackey Ezekiel Etrue
# Distributed under the terms of the Apache License, Version 2.0.
# ===================================================================================

string(TOLOWER "${CMAKE_SYSTEM_NAME}" _cora_system_name)

if(_cora_system_name STREQUAL "windows")
    set(CORA_TARGET_PLATFORM "windows")
elseif(_cora_system_name STREQUAL "darwin")
    set(CORA_TARGET_PLATFORM "macos")
elseif(_cora_system_name STREQUAL "linux")
    set(CORA_TARGET_PLATFORM "linux")
elseif(_cora_system_name STREQUAL "android")
    set(CORA_TARGET_PLATFORM "android")
elseif(_cora_system_name STREQUAL "ios")
    set(CORA_TARGET_PLATFORM "ios")
elseif(_cora_system_name STREQUAL "freebsd")
    set(CORA_TARGET_PLATFORM "freebsd")
else()
    set(CORA_TARGET_PLATFORM "${_cora_system_name}")
endif()

set(CORA_PLATFORM_WINDOWS OFF)
set(CORA_PLATFORM_LINUX OFF)
set(CORA_PLATFORM_MACOS OFF)
if(CORA_TARGET_PLATFORM STREQUAL "windows")
    set(CORA_PLATFORM_WINDOWS ON)
elseif(CORA_TARGET_PLATFORM STREQUAL "linux")
    set(CORA_PLATFORM_LINUX ON)
elseif(CORA_TARGET_PLATFORM STREQUAL "macos")
    set(CORA_PLATFORM_MACOS ON)
endif()

message(STATUS "Cora target platform: ${CORA_TARGET_PLATFORM}")
# ===================================================================================
