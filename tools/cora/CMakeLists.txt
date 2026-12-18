# ===================================================================================
# Copyright © 2026 Sackey Ezekiel Etrue
# Distributed under the terms of the Apache License, Version 2.0.
# ===================================================================================

add_executable(cora src/main.cpp)
target_link_libraries(cora
    PRIVATE
        Cora::Driver
        Cora::argparse
)
target_include_directories(cora
    PRIVATE
        $<BUILD_INTERFACE:${CORA_GENERATED_INCLUDE_DIR}>
)
target_compile_features(cora PRIVATE cxx_std_20)
set_target_properties(cora PROPERTIES
    CXX_EXTENSIONS OFF
    FOLDER "Tools"
)
cora_configure_compiler(cora)

install(TARGETS cora
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)
