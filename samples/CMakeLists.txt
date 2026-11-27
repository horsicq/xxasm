cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(xxasm_samples LANGUAGES C)
    find_package(xxasm CONFIG REQUIRED)
endif()

add_executable(xxasm_assemble_file assemble_file.c)
target_compile_features(xxasm_assemble_file PRIVATE c_std_11)
set_target_properties(xxasm_assemble_file PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
target_link_libraries(xxasm_assemble_file PRIVATE xxasm::xxasm)
