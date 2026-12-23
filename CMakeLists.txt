cmake_minimum_required(VERSION 3.20)

project(xxasm VERSION 0.9.0
    DESCRIPTION "Pure C flat-binary x86, ARM, MIPS, M68K, PowerPC and SPU assembler"
    LANGUAGES C)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(_xxasm_top_level OFF)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(_xxasm_top_level ON)
endif()

option(BUILD_SHARED_LIBS "Build xxasm as a shared library" OFF)
option(XXASM_BUILD_CLI "Build the xxasm command-line assembler" ON)
option(XXASM_BUILD_SAMPLES "Build the xxasm API sample programs" ${_xxasm_top_level})
# Regression tests live in the development tree only (not in published copies).
set(_xxasm_tests_default OFF)
if(_xxasm_top_level AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_xxasm.c")
    set(_xxasm_tests_default ON)
endif()
option(XXASM_BUILD_TESTS "Build xxasm regression tests" ${_xxasm_tests_default})
option(XXASM_BUILD_CATALOG_TESTS "Build the combined x86 and ARM reference-catalog audit tool" OFF)
option(XXASM_BUILD_PRIVATE_TESTS
    "Build local private x86 and ARM corpus tests when private_tests is present" OFF)
option(XXASM_INSTALL "Install xxasm and its CMake package" ${_xxasm_top_level})
option(XXASM_USE_EXTRA_OPCODES "Enable the additional xxasm opcode encoders" ON)
option(XXASM_ENABLE_X86 "Build the x86 assembler backend" ON)
option(XXASM_ENABLE_ARM "Build the ARM assembler backend" ON)
option(XXASM_ENABLE_MIPS "Build the MIPS assembler backend (requires cdisasm MIPS)" ON)
option(XXASM_ENABLE_M68K "Build the Motorola 68000-family assembler backend (requires cdisasm M68K)" ON)
option(XXASM_ENABLE_PPC "Build the PowerPC assembler backend (requires cdisasm PPC)" ON)
option(XXASM_ENABLE_MOS65XX "Build the MOS 6502/65C02/65816 assembler backend" ON)
option(XXASM_ENABLE_Z80 "Build the Intel 8080/8085, Z80/Z180 and SM83 assembler backend" ON)
option(XXASM_ENABLE_M680X "Build the Motorola 6800/6805/6809/68HC11/CPU12 assembler backend" ON)
option(XXASM_ENABLE_SPU "Build the separate SPU assembler backend (requires cdisasm SPU)" ON)
option(XXASM_BUILD_PACKAGE_TESTS "Run installed SPU package variant tests" ${_xxasm_tests_default})
option(XXASM_USE_SYSTEM_CDISASM "Find an installed cdisasm package" OFF)
option(XXASM_USE_SYSTEM_XXFCLIB "Find an installed xxfclib package" OFF)
option(XXASM_XXFCLIB_RUNTIME_ONLY
    "Build only the original xxfclib I/O and memory runtime sources" ON)
# Dependency checkouts: a sibling directory (the _mylibs tree, or dep/ when
# xxasm is itself a submodule), else this checkout's own dep/ submodules.
foreach(_xxasm_dependency cdisasm xxfclib)
    set(_xxasm_dependency_dir "${CMAKE_CURRENT_SOURCE_DIR}/../${_xxasm_dependency}")
    if(NOT EXISTS "${_xxasm_dependency_dir}/CMakeLists.txt" AND
       EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dep/${_xxasm_dependency}/CMakeLists.txt")
        set(_xxasm_dependency_dir "${CMAKE_CURRENT_SOURCE_DIR}/dep/${_xxasm_dependency}")
    endif()
    string(TOUPPER "${_xxasm_dependency}" _xxasm_dependency_upper)
    set(XXASM_${_xxasm_dependency_upper}_SOURCE_DIR "${_xxasm_dependency_dir}"
        CACHE PATH "${_xxasm_dependency} source directory")
endforeach()
unset(_xxasm_dependency)
unset(_xxasm_dependency_dir)
unset(_xxasm_dependency_upper)

if(XXASM_USE_EXTRA_OPCODES)
    set(XXASM_CONFIG_EXTRA_OPCODES 1)
else()
    set(XXASM_CONFIG_EXTRA_OPCODES 0)
endif()
option(XXASM_ENABLE_IA64 "Build the IA-64 bundle assembler backend" ON)
set(_xxasm_architectures X86 ARM MIPS M68K PPC SPU MOS65XX Z80 M680X IA64)
foreach(_xxasm_arch IN LISTS _xxasm_architectures)
    if(XXASM_ENABLE_${_xxasm_arch})
        set(XXASM_CONFIG_ENABLE_${_xxasm_arch} 1)
    else()
        set(XXASM_CONFIG_ENABLE_${_xxasm_arch} 0)
    endif()
endforeach()
if(BUILD_SHARED_LIBS)
    set(XXASM_CONFIG_SHARED 1)
else()
    set(XXASM_CONFIG_SHARED 0)
endif()
if(XXASM_INSTALL)
    install(SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/xxasm_install_variant.cmake")
endif()
include(cmake/Dependencies.cmake)
include(cmake/VBPcode.cmake)

# Register our install guard before dependency install rules can write files.
if(XXASM_INSTALL)
    configure_file(cmake/xxasm-variant.txt.in "${CMAKE_CURRENT_BINARY_DIR}/xxasm-variant.txt" @ONLY)
    configure_file(cmake/xxasm_install_variant.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/xxasm_install_variant.cmake" @ONLY)
endif()
configure_file(cmake/xxasm_config.h.in
    "${CMAKE_CURRENT_BINARY_DIR}/include/xxasm/xxasm_config.h" @ONLY)



add_library(xxasm
    include/xxasm/xxasm.h
    "${CMAKE_CURRENT_BINARY_DIR}/include/xxasm/xxasm_config.h"
    src/xxasm_internal.h
    src/xxasm.c
    src/xxasm_ia64.c
    src/xxasm_vbpcode.c
    src/xxasm_mips.c
    src/xxasm_m68k.c
    src/xxasm_ppc.c
    src/xxasm_spu.c
    src/xxasm_mos65xx.c
    src/xxasm_z80.c
    src/xxasm_m680x.c)
if(XXASM_ENABLE_MIPS)
    target_sources(xxasm PRIVATE src/xxasm_mips_forms.inc)
endif()
add_library(xxasm::xxasm ALIAS xxasm)
foreach(_xxasm_arch IN LISTS _xxasm_architectures)
    if(XXASM_ENABLE_${_xxasm_arch})
        string(TOLOWER "${_xxasm_arch}" _xxasm_component)
        set(_xxasm_target xxasm_${_xxasm_component})
        add_library(${_xxasm_target} INTERFACE)
        add_library(xxasm::${_xxasm_target} ALIAS ${_xxasm_target})
        target_link_libraries(${_xxasm_target} INTERFACE xxasm)
        list(APPEND _xxasm_component_targets ${_xxasm_target})
    endif()
endforeach()
if(XXASM_ENABLE_X86)
    target_sources(xxasm PRIVATE src/xxasm_x86.c)
endif()
if(XXASM_ENABLE_ARM)
    target_sources(xxasm PRIVATE src/xxasm_arm.c)
endif()
if(XXASM_ENABLE_X86 AND XXASM_USE_EXTRA_OPCODES)
    target_sources(xxasm PRIVATE src/xxasm_x86_extra.c
        src/xxasm_x86_extra_tables.inc
        src/xxasm_x86_string.inc)
endif()
if(XXASM_ENABLE_ARM AND XXASM_USE_EXTRA_OPCODES)
    target_sources(xxasm PRIVATE src/xxasm_arm_extra.c
        src/xxasm_arm_sve.inc
        src/xxasm_arm_native.inc
        src/xxasm_arm_scalar.inc
        src/xxasm_decimal.inc
        src/xxasm_arm_extra_generated.inc
        src/xxasm_arm_extra_transforms.inc
        src/xxasm_arm_extra_sysregs.inc)
endif()
target_compile_features(xxasm PUBLIC c_std_11)
set_target_properties(xxasm PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO
    VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR}
    POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(xxasm PRIVATE XXASM_BUILDING_LIBRARY)
if(NOT BUILD_SHARED_LIBS)
    target_compile_definitions(xxasm PUBLIC XXASM_STATIC)
endif()
target_include_directories(xxasm
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE src)
# The public API uses cdisasm CPU IDs and xx_io_device, so their includes and
# static/import definitions must propagate to every library consumer.
target_link_libraries(xxasm PUBLIC cdisasm::cdisasm
    $<BUILD_INTERFACE:xxfclib::xxfclib>)
if(_xxasm_bundled_xxfclib_runtime)
    target_link_libraries(xxasm PUBLIC
        $<INSTALL_INTERFACE:xxasm::xxfclib_runtime>)
else()
    target_link_libraries(xxasm PUBLIC
        $<INSTALL_INTERFACE:xxfclib::xxfclib>)
endif()
if(XXASM_CONFIG_USE_VBPCODE)
    add_library(xxasm_vbpcode INTERFACE)
    add_library(xxasm::xxasm_vbpcode ALIAS xxasm_vbpcode)
    target_link_libraries(xxasm_vbpcode INTERFACE xxasm)
    list(APPEND _xxasm_component_targets xxasm_vbpcode)
    target_link_libraries(xxasm PRIVATE xxbyte::xxbyte)
endif()
if(MSVC)
    target_compile_options(xxasm PRIVATE /W4 /utf-8)
    target_compile_definitions(xxasm PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(xxasm PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(XXASM_BUILD_CLI)
    add_executable(xxasm_cli tools/xxasm_cli.c)
    target_compile_features(xxasm_cli PRIVATE c_std_11)
    # A distinct import-library path lets MSBuild track xxasm.lib as an input.
    set_target_properties(xxasm_cli PROPERTIES
        OUTPUT_NAME xxasm ARCHIVE_OUTPUT_NAME xxasm_cli
        C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
    target_link_libraries(xxasm_cli PRIVATE xxasm::xxasm)
endif()

if(XXASM_BUILD_SAMPLES)
    add_subdirectory(samples)
endif()

if(XXASM_BUILD_TESTS)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_xxasm.c")
        message(FATAL_ERROR "XXASM_BUILD_TESTS is ON but tests/ is absent from this checkout")
    endif()
    enable_testing()
    if(XXASM_ENABLE_IA64)
        add_executable(xxasm_ia64_tests tests/test_ia64.c)
        target_link_libraries(xxasm_ia64_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_tests COMMAND xxasm_ia64_tests)
        set_tests_properties(xxasm_ia64_tests PROPERTIES LABELS ia64)
        add_executable(xxasm_ia64_state_tests tests/test_ia64_state.c)
        target_link_libraries(xxasm_ia64_state_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_state_tests COMMAND xxasm_ia64_state_tests)
        set_tests_properties(xxasm_ia64_state_tests PROPERTIES LABELS ia64)
        add_executable(xxasm_ia64_dependencies_tests tests/test_ia64_dependencies.c)
        target_link_libraries(xxasm_ia64_dependencies_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_dependencies_tests COMMAND xxasm_ia64_dependencies_tests)
        set_tests_properties(xxasm_ia64_dependencies_tests PROPERTIES LABELS ia64)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_ia64_dependencies_normalization.py")
            add_test(NAME xxasm_ia64_dependency_normalization_tests COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_ia64_dependencies_normalization.py")
            set_tests_properties(xxasm_ia64_dependency_normalization_tests PROPERTIES LABELS ia64)
        endif()
        set(XXASM_IA64_BINUTILS_ROOT "$ENV{HOME}/.cache/ia64vb-work/tools/binutils-2.40"
            CACHE PATH "Private IA-64 GNU 2.40 differential oracle")
        if(Python3_Interpreter_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/ia64_state_differential.py" AND
           EXISTS "${XXASM_IA64_BINUTILS_ROOT}/usr/bin/ia64-linux-gnu-as")
            add_test(NAME xxasm_ia64_state_gnu COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/ia64_state_differential.py"
                --adapter $<TARGET_FILE:xxasm_ia64_state_tests> --tools "${XXASM_IA64_BINUTILS_ROOT}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/ia64-state-gnu" --jobs 4)
            set_tests_properties(xxasm_ia64_state_gnu PROPERTIES LABELS "ia64;oracle" TIMEOUT 180)
            add_test(NAME xxasm_ia64_dependencies_gnu COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/ia64_dependencies_differential.py"
                --adapter $<TARGET_FILE:xxasm_ia64_dependencies_tests> --tools "${XXASM_IA64_BINUTILS_ROOT}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/ia64-dependencies-gnu" --jobs 4)
            set_tests_properties(xxasm_ia64_dependencies_gnu PROPERTIES LABELS "ia64;oracle" TIMEOUT 180)
        endif()
        add_executable(xxasm_ia64_format_boundaries_tests tests/test_ia64_format_boundaries.c)
        target_link_libraries(xxasm_ia64_format_boundaries_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_format_boundaries_tests COMMAND xxasm_ia64_format_boundaries_tests)
        set_tests_properties(xxasm_ia64_format_boundaries_tests PROPERTIES LABELS "ia64;catalog")
        add_executable(xxasm_ia64_format_boundaries_a1_tests tests/test_ia64_format_boundaries_a1.c)
        target_link_libraries(xxasm_ia64_format_boundaries_a1_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_format_boundaries_a1_tests COMMAND xxasm_ia64_format_boundaries_a1_tests)
        set_tests_properties(xxasm_ia64_format_boundaries_a1_tests PROPERTIES LABELS "ia64;catalog")
        add_executable(xxasm_ia64_format_boundaries_a2_tests tests/test_ia64_format_boundaries_a2.c)
        target_link_libraries(xxasm_ia64_format_boundaries_a2_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_format_boundaries_a2_tests COMMAND xxasm_ia64_format_boundaries_a2_tests)
        set_tests_properties(xxasm_ia64_format_boundaries_a2_tests PROPERTIES LABELS "ia64;catalog")
        add_executable(xxasm_ia64_format_boundaries_a3_tests tests/test_ia64_format_boundaries_a3.c)
        target_link_libraries(xxasm_ia64_format_boundaries_a3_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_format_boundaries_a3_tests COMMAND xxasm_ia64_format_boundaries_a3_tests)
        set_tests_properties(xxasm_ia64_format_boundaries_a3_tests PROPERTIES LABELS "ia64;catalog")
        add_executable(xxasm_ia64_format_boundaries_a4_tests tests/test_ia64_format_boundaries_a4.c)
        target_link_libraries(xxasm_ia64_format_boundaries_a4_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_format_boundaries_a4_tests COMMAND xxasm_ia64_format_boundaries_a4_tests)
        set_tests_properties(xxasm_ia64_format_boundaries_a4_tests PROPERTIES LABELS "ia64;catalog")
        foreach(_ia64_a5_batch IN ITEMS f x mb)
            add_executable(xxasm_ia64_format_boundaries_a5_${_ia64_a5_batch}_tests tests/test_ia64_format_boundaries_a5_${_ia64_a5_batch}.c)
            target_link_libraries(xxasm_ia64_format_boundaries_a5_${_ia64_a5_batch}_tests PRIVATE xxasm::xxasm)
            add_test(NAME xxasm_ia64_format_boundaries_a5_${_ia64_a5_batch}_tests COMMAND xxasm_ia64_format_boundaries_a5_${_ia64_a5_batch}_tests)
            set_tests_properties(xxasm_ia64_format_boundaries_a5_${_ia64_a5_batch}_tests PROPERTIES LABELS "ia64;catalog")
        endforeach()
        add_executable(xxasm_ia64_alias_boundaries_a6_tests tests/test_ia64_alias_boundaries_a6.c)
        target_link_libraries(xxasm_ia64_alias_boundaries_a6_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_alias_boundaries_a6_tests COMMAND xxasm_ia64_alias_boundaries_a6_tests)
        set_tests_properties(xxasm_ia64_alias_boundaries_a6_tests PROPERTIES LABELS "ia64;catalog")
        add_executable(xxasm_ia64_topics_a6_namespaces_tests tests/test_ia64_topics_a6_namespaces.c)
        target_link_libraries(xxasm_ia64_topics_a6_namespaces_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ia64_topics_a6_namespaces_tests COMMAND xxasm_ia64_topics_a6_namespaces_tests)
        set_tests_properties(xxasm_ia64_topics_a6_namespaces_tests PROPERTIES LABELS "ia64;catalog")
    endif()
    if(XXASM_CONFIG_USE_VBPCODE)
        add_executable(xxasm_vbpcode_tests tests/test_vbpcode.c)
        target_link_libraries(xxasm_vbpcode_tests PRIVATE xxasm::xxasm xxbyte::xxbyte)
        add_test(NAME xxasm_vbpcode_catalog COMMAND xxasm_vbpcode_tests)
        # GNU/LLVM ELF static links can inject allocator failure without runtime hooks.
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT BUILD_SHARED_LIBS AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            add_executable(xxasm_vbpcode_alloc_tests tests/test_vbpcode_alloc.c)
            target_link_libraries(xxasm_vbpcode_alloc_tests PRIVATE xxasm::xxasm)
            target_link_options(xxasm_vbpcode_alloc_tests PRIVATE
                "LINKER:--wrap=xx_mem_alloc" "LINKER:--wrap=xx_mem_realloc" "LINKER:--wrap=xx_mem_free")
            add_test(NAME xxasm_vbpcode_alloc COMMAND xxasm_vbpcode_alloc_tests)
        endif()
    endif()
    add_executable(xxasm_arch_selection_tests tests/test_arch_selection.c)
    target_link_libraries(xxasm_arch_selection_tests PRIVATE xxasm::xxasm)
    add_test(NAME xxasm_arch_selection_tests COMMAND xxasm_arch_selection_tests)
    if(XXASM_ENABLE_X86 OR XXASM_ENABLE_ARM)
        add_executable(xxasm_tests
            tests/test_xxasm.c
            tests/x86_vectors.inc
            tests/arm_vectors.inc)
        target_sources(xxasm_tests PRIVATE tests/extra_vectors.inc
            tests/extra_arm_regression.inc tests/extra_x86_regression.inc
            tests/extra_arm_native.inc tests/extra_arm_scalar.inc
            tests/extra_arm_llvm.inc)
        target_compile_features(xxasm_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_tests COMMAND xxasm_tests)
    endif()
    if(XXASM_ENABLE_MOS65XX)
        add_executable(xxasm_mos65xx_tests tests/test_mos65xx.c)
        target_compile_features(xxasm_mos65xx_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_mos65xx_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_mos65xx_tests COMMAND xxasm_mos65xx_tests)
        add_executable(xxasm_mos65xx_catalog_tests tests/test_mos65xx_catalog.c)
        target_compile_features(xxasm_mos65xx_catalog_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_mos65xx_catalog_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_mos65xx_catalog_audit COMMAND xxasm_mos65xx_catalog_tests)
        set_tests_properties(xxasm_mos65xx_tests xxasm_mos65xx_catalog_audit PROPERTIES LABELS mos65xx)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND AND EXISTS "${XXASM_CDISASM_SOURCE_DIR}/tools/data/mos65xx/validation/inventory.json")
            add_test(NAME xxasm_mos65xx_inventory_current COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mos65xx_inventory.py" --check --cdisasm "${XXASM_CDISASM_SOURCE_DIR}")
        endif()
    endif()
    if(XXASM_ENABLE_Z80)
        add_executable(xxasm_z80_tests tests/test_z80.c)
        target_compile_features(xxasm_z80_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_z80_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_z80_tests COMMAND xxasm_z80_tests)
        add_executable(xxasm_z80_catalog_tests tests/test_z80_catalog.c)
        target_compile_features(xxasm_z80_catalog_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_z80_catalog_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_z80_catalog_audit COMMAND xxasm_z80_catalog_tests)
        set_tests_properties(xxasm_z80_tests xxasm_z80_catalog_audit PROPERTIES LABELS z80)
        add_executable(xxasm_z80_ez80_catalog_tests tests/test_z80_ez80_catalog.c)
        target_compile_features(xxasm_z80_ez80_catalog_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_z80_ez80_catalog_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_z80_ez80_catalog_audit COMMAND xxasm_z80_ez80_catalog_tests)
        set_tests_properties(xxasm_z80_ez80_catalog_audit PROPERTIES LABELS "z80;ez80;catalog")
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND AND EXISTS "${XXASM_CDISASM_SOURCE_DIR}/tools/data/z80/validation/inventory.json")
            add_test(NAME xxasm_z80_inventory_current COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_z80_inventory.py" --check --cdisasm "${XXASM_CDISASM_SOURCE_DIR}")
        endif()
    endif()
    if(XXASM_ENABLE_M680X)
        add_executable(xxasm_m680x_tests tests/test_m680x.c)
        target_compile_features(xxasm_m680x_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_m680x_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_m680x_tests COMMAND xxasm_m680x_tests)
        add_executable(xxasm_m680x_catalog_tests tests/test_m680x_catalog.c)
        target_compile_features(xxasm_m680x_catalog_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_m680x_catalog_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_m680x_catalog_audit COMMAND xxasm_m680x_catalog_tests)
        set_tests_properties(xxasm_m680x_tests xxasm_m680x_catalog_audit PROPERTIES LABELS m680x)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND AND EXISTS "${XXASM_CDISASM_SOURCE_DIR}/tools/data/m680x/validation/inventory.json")
            add_test(NAME xxasm_m680x_inventory_current COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_m680x_inventory.py" --check --cdisasm "${XXASM_CDISASM_SOURCE_DIR}")
        endif()
    endif()
    if(XXASM_ENABLE_SPU)
        add_executable(xxasm_spu_tests tests/test_spu.c)
        target_compile_features(xxasm_spu_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_spu_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_spu_tests COMMAND xxasm_spu_tests)
        set_tests_properties(xxasm_spu_tests PROPERTIES LABELS spu)
        if((DEFINED cdisasm_USE_DISASM_FORMAT AND cdisasm_USE_DISASM_FORMAT)
                OR (NOT DEFINED cdisasm_USE_DISASM_FORMAT AND USE_DISASM_FORMAT))
            add_executable(xxasm_spu_catalog_tests tests/test_spu_catalog.c)
            target_compile_features(xxasm_spu_catalog_tests PRIVATE c_std_11)
            target_link_libraries(xxasm_spu_catalog_tests PRIVATE xxasm::xxasm)
            add_test(NAME xxasm_spu_catalog_audit COMMAND xxasm_spu_catalog_tests)
            set_tests_properties(xxasm_spu_catalog_audit PROPERTIES LABELS spu)
        endif()
    endif()
    if(XXASM_ENABLE_PPC)
        add_executable(xxasm_ppc_tests tests/test_ppc.c tests/ppc_vectors.inc)
        target_compile_features(xxasm_ppc_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_ppc_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ppc_tests COMMAND xxasm_ppc_tests)
        add_executable(xxasm_ppc_vle_tests tests/test_ppc_vle.c)
        target_compile_features(xxasm_ppc_vle_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_ppc_vle_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ppc_vle_tests COMMAND xxasm_ppc_vle_tests)
        add_executable(xxasm_ppc_qpx_tests tests/test_ppc_qpx.c)
        target_compile_features(xxasm_ppc_qpx_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_ppc_qpx_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ppc_qpx_tests COMMAND xxasm_ppc_qpx_tests)
        add_executable(xxasm_ppc_catalog_tests tests/test_ppc_catalog.c)
        target_compile_features(xxasm_ppc_catalog_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_ppc_catalog_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_ppc_catalog_audit COMMAND xxasm_ppc_catalog_tests)
        foreach(_ppc_suite IN ITEMS modern system atomic vle_job7 a2_job7 embedded_job7 server_job10 vsx_alias_job10 sprs_job11 sprs_job12 4xx_job12 sprs_job13 sync_e_job13 apu_job13 a2_job14 sprs_job14 power_job15 sprs_job15 power_alias_job15)
            add_executable(xxasm_ppc_${_ppc_suite}_tests tests/test_ppc_${_ppc_suite}.c)
            target_compile_features(xxasm_ppc_${_ppc_suite}_tests PRIVATE c_std_11)
            target_link_libraries(xxasm_ppc_${_ppc_suite}_tests PRIVATE xxasm::xxasm)
            add_test(NAME xxasm_ppc_${_ppc_suite}_tests COMMAND xxasm_ppc_${_ppc_suite}_tests)
        endforeach()
    endif()
    if(XXASM_ENABLE_M68K)
        add_executable(xxasm_m68k_tests tests/test_m68k.c tests/m68k_vectors.inc tests/m68k_gnu_vectors.inc)
        target_compile_features(xxasm_m68k_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_m68k_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_m68k_tests COMMAND xxasm_m68k_tests)
        # Round trip of every cdisasm M68K form: fails on wrong encodings.
        add_executable(xxasm_m68k_catalog_tests tests/test_m68k_catalog.c)
        target_compile_features(xxasm_m68k_catalog_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_m68k_catalog_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_m68k_catalog_audit COMMAND xxasm_m68k_catalog_tests)
    endif()
    if(XXASM_ENABLE_MIPS)
        add_executable(xxasm_mips_tests tests/test_mips.c tests/mips_vectors.inc tests/mips_gnu_vectors.inc)
        target_compile_features(xxasm_mips_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_mips_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_mips_tests COMMAND xxasm_mips_tests)
        # Catalog audit: fails on wrong encodings; gaps are reported only.
        add_executable(xxasm_mips_catalog_tests tests/test_mips_catalog.c)
        target_compile_features(xxasm_mips_catalog_tests PRIVATE c_std_11)
        target_link_libraries(xxasm_mips_catalog_tests PRIVATE xxasm::xxasm)
        add_test(NAME xxasm_mips_catalog_audit COMMAND xxasm_mips_catalog_tests --allow-gaps)
        # Robustness: another operand stream with twice the samples (about a
        # minute; `ctest -LE slow` skips it).
        add_test(NAME xxasm_mips_catalog_robustness COMMAND xxasm_mips_catalog_tests --allow-gaps --seed 7 --samples 12)
        set_tests_properties(xxasm_mips_catalog_robustness PROPERTIES LABELS slow)
        # The generated catalog must match the sibling cdisasm tables.
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND AND
           EXISTS "${XXASM_CDISASM_SOURCE_DIR}/tools/data/mips/llvm_instruction_inventory.json")
            add_test(NAME xxasm_mips_forms_current
                COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_mips_forms.py"
                    --check --cdisasm "${XXASM_CDISASM_SOURCE_DIR}")
        endif()
    endif()
endif()

if(XXASM_BUILD_TESTS AND XXASM_BUILD_PACKAGE_TESTS AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME xxasm_spu_package_matrix
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_DIR:PATH=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DCDISASM_SOURCE_DIR:PATH=${XXASM_CDISASM_SOURCE_DIR}"
            "-DXXFCLIB_SOURCE_DIR:PATH=${XXASM_XXFCLIB_SOURCE_DIR}"
            "-DWORK_DIR:PATH=${CMAKE_CURRENT_BINARY_DIR}/spu-package-tests"
            "-DGENERATOR:STRING=${CMAKE_GENERATOR}"
            "-DPLATFORM:STRING=${CMAKE_GENERATOR_PLATFORM}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/test_spu_package.cmake")
    set_tests_properties(xxasm_spu_package_matrix PROPERTIES LABELS "spu;package;install" RUN_SERIAL TRUE TIMEOUT 2400)
    add_test(NAME xxasm_mos65xx_package_matrix
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_DIR:PATH=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DCDISASM_SOURCE_DIR:PATH=${XXASM_CDISASM_SOURCE_DIR}"
            "-DXXFCLIB_SOURCE_DIR:PATH=${XXASM_XXFCLIB_SOURCE_DIR}"
            "-DWORK_DIR:PATH=${CMAKE_CURRENT_BINARY_DIR}/mos65xx-package-tests"
            "-DGENERATOR:STRING=${CMAKE_GENERATOR}"
            "-DPLATFORM:STRING=${CMAKE_GENERATOR_PLATFORM}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/test_mos65xx_package.cmake")
    set_tests_properties(xxasm_mos65xx_package_matrix PROPERTIES LABELS "mos65xx;package;install" RUN_SERIAL TRUE TIMEOUT 2400)
    add_test(NAME xxasm_z80_package_matrix
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_DIR:PATH=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DCDISASM_SOURCE_DIR:PATH=${XXASM_CDISASM_SOURCE_DIR}"
            "-DXXFCLIB_SOURCE_DIR:PATH=${XXASM_XXFCLIB_SOURCE_DIR}"
            "-DWORK_DIR:PATH=${CMAKE_CURRENT_BINARY_DIR}/z80-package-tests"
            "-DGENERATOR:STRING=${CMAKE_GENERATOR}"
            "-DPLATFORM:STRING=${CMAKE_GENERATOR_PLATFORM}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/test_z80_package.cmake")
    set_tests_properties(xxasm_z80_package_matrix PROPERTIES LABELS "z80;package;install" RUN_SERIAL TRUE TIMEOUT 2400)
    add_test(NAME xxasm_m680x_package_matrix
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_DIR:PATH=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DCDISASM_SOURCE_DIR:PATH=${XXASM_CDISASM_SOURCE_DIR}"
            "-DXXFCLIB_SOURCE_DIR:PATH=${XXASM_XXFCLIB_SOURCE_DIR}"
            "-DWORK_DIR:PATH=${CMAKE_CURRENT_BINARY_DIR}/m680x-package-tests"
            "-DGENERATOR:STRING=${CMAKE_GENERATOR}"
            "-DPLATFORM:STRING=${CMAKE_GENERATOR_PLATFORM}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/test_m680x_package.cmake")
    set_tests_properties(xxasm_m680x_package_matrix PROPERTIES LABELS "m680x;package;install" RUN_SERIAL TRUE TIMEOUT 2400)
endif()

if(XXASM_BUILD_CATALOG_TESTS AND NOT (XXASM_ENABLE_X86 AND XXASM_ENABLE_ARM))
    message(STATUS "Skipping the combined x86 and ARM reference-catalog audit in this architecture subset")
elseif(XXASM_BUILD_CATALOG_TESTS)
    if(NOT XXASM_USE_EXTRA_OPCODES)
        message(FATAL_ERROR "Catalog audits require XXASM_USE_EXTRA_OPCODES=ON")
    endif()
    if(NOT EXISTS "${XXASM_CDISASM_SOURCE_DIR}/src/arm/arm_generated_decoder.h")
        message(FATAL_ERROR "Catalog audits require the matching cdisasm reference source tree")
    endif()
    add_executable(xxasm_catalog_tests tests/test_catalog.c tests/catalog_generated.inc)
    target_compile_features(xxasm_catalog_tests PRIVATE c_std_11)
    target_link_libraries(xxasm_catalog_tests PRIVATE xxasm::xxasm)
    target_include_directories(xxasm_catalog_tests PRIVATE
        "${XXASM_CDISASM_SOURCE_DIR}/src/arm")
endif()

if(XXASM_BUILD_PRIVATE_TESTS)
    if(NOT IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/private_tests")
        message(FATAL_ERROR
            "XXASM_BUILD_PRIVATE_TESTS is ON but private_tests is absent")
    endif()
    enable_testing()
    add_subdirectory(private_tests)
endif()

if(XXASM_INSTALL)
    install(FILES LICENSE THIRD_PARTY_NOTICES.md README.md CHANGELOG.md
        DESTINATION "${CMAKE_INSTALL_DATADIR}/xxasm")
    install(FILES docs/coverage.md docs/mips_coverage.md docs/mips_gnu_coverage.md docs/m68k_coverage.md docs/m68k_coldfire_coverage.md docs/ppc_coverage.md docs/spu.md docs/mos65xx.md docs/z80.md docs/m680x.md docs/retro_coverage.md docs/vbpcode.md docs/ia64.md
        DESTINATION "${CMAKE_INSTALL_DATADIR}/xxasm/docs")
    install(FILES src/xxasm_x86_extra_manifest.json
        src/xxasm_arm_extra_sysregs.json tools/arm_extra_coverage.json
        DESTINATION "${CMAKE_INSTALL_DATADIR}/xxasm/catalogs")
    install(DIRECTORY LICENSES/
        DESTINATION "${CMAKE_INSTALL_DATADIR}/xxasm/licenses")
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/xxasm-variant.txt"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/xxasm")
    install(TARGETS xxasm ${_xxasm_component_targets} EXPORT xxasmTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    if(XXASM_BUILD_CLI)
        install(TARGETS xxasm_cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()
    install(DIRECTORY include/xxasm DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/include/xxasm/xxasm_config.h"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/xxasm")
    if(_xxasm_bundled_xxfclib_runtime)
        install(TARGETS xxasm_xxfclib_runtime EXPORT xxasmRuntimeTargets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
        install(EXPORT xxasmRuntimeTargets NAMESPACE xxasm:: DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/xxasm")
        foreach(_xxasm_header_dir buf io memory global rt strings sort)
            install(DIRECTORY
                "${XXASM_XXFCLIB_SOURCE_DIR}/include/xxfclib/${_xxasm_header_dir}"
                DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/xxfclib")
        endforeach()
        install(FILES "${XXASM_XXFCLIB_SOURCE_DIR}/include/xxfclib/xxfc_defs.h"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/xxfclib")
        install(FILES
            "${XXASM_XXFCLIB_SOURCE_DIR}/include/xxfclib/formats/xx_uniextract_enums.inc"
            "${XXASM_XXFCLIB_SOURCE_DIR}/include/xxfclib/formats/xx_format_gap_enums.inc"
            "${XXASM_XXFCLIB_SOURCE_DIR}/include/xxfclib/formats/xx_format_gap_aliases.inc"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/xxfclib/formats")
        install(FILES
            "${XXASM_XXFCLIB_SOURCE_DIR}/include/xxfclib/formats/audio/die_music/xx_die_music_enums.inc"
            DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/xxfclib/formats/audio/die_music")
        install(FILES "${XXASM_XXFCLIB_SOURCE_DIR}/LICENSE"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/xxasm/licenses/xxfclib")
    endif()
    configure_package_config_file(cmake/xxasmConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/xxasmConfig.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/xxasm")
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/xxasmConfigVersion.cmake"
        VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
    install(EXPORT xxasmTargets NAMESPACE xxasm::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/xxasm")
    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/xxasmConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/xxasmConfigVersion.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/xxasm")
endif()

if(XXASM_BUILD_TESTS AND XXASM_BUILD_PACKAGE_TESTS AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME xxasm_ia64_package COMMAND "${CMAKE_COMMAND}"
        "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
        "-DCDISASM_SOURCE_DIR=${XXASM_CDISASM_SOURCE_DIR}"
        "-DXXFCLIB_SOURCE_DIR=${XXASM_XXFCLIB_SOURCE_DIR}"
        "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/ia64-package"
        "-DGENERATOR=${CMAKE_GENERATOR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/test_ia64_package.cmake")
    set_tests_properties(xxasm_ia64_package PROPERTIES LABELS "ia64;package" TIMEOUT 1200 RUN_SERIAL TRUE)
endif()
