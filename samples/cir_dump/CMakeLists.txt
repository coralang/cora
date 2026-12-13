# ===================================================================================
# Copyright © 2026 Sackey Ezekiel Etrue
# Distributed under the terms of the Apache License, Version 2.0.
# ===================================================================================

add_executable(cora-cir-dump src/main.cpp)
target_link_libraries(cora-cir-dump
    PRIVATE
        Cora::AST
        Cora::AstGen
        Cora::CIR
        Cora::Parser
)
target_compile_definitions(cora-cir-dump PRIVATE
    "CORA_EXAMPLES_DIR=\"${PROJECT_SOURCE_DIR}/examples\""
    "CORA_CIR_OUTPUT_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\""
)
target_compile_features(cora-cir-dump PRIVATE cxx_std_20)
set_target_properties(cora-cir-dump PROPERTIES
    CXX_EXTENSIONS OFF
    FOLDER "Samples"
)
cora_configure_compiler(cora-cir-dump)
