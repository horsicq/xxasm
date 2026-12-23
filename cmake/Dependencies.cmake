# Existing parent-project targets always take priority over discovery/building.
if(NOT TARGET cdisasm::cdisasm)
    if(XXASM_USE_SYSTEM_CDISASM)
        find_package(cdisasm CONFIG REQUIRED)
    else()
        if(NOT EXISTS "${XXASM_CDISASM_SOURCE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR "cdisasm source not found: ${XXASM_CDISASM_SOURCE_DIR}")
        endif()
        # Normal variables keep these embedded defaults local to this project.
        set(CDISASM_BUILD_SHARED_LIBS OFF)
        set(CDISASM_BUILD_EXAMPLES OFF)
        set(CDISASM_BUILD_FUZZERS OFF)
        set(CDISASM_BUILD_PACKAGE_TESTS OFF)
        set(CDISASM_VERIFY_GENERATED OFF)
        foreach(_xxasm_arch IN LISTS _xxasm_architectures)
            set(USE_ARCH_${_xxasm_arch} ${XXASM_ENABLE_${_xxasm_arch}})
        endforeach()
        set(USE_DISASM_FORMAT ON)
        set(USE_EXTRA_OPCODES ON)
        set(_xxasm_saved_build_testing "${BUILD_TESTING}")
        set(BUILD_TESTING OFF)
        set(_xxasm_saved_pic "${CMAKE_POSITION_INDEPENDENT_CODE}")
        set(CMAKE_POSITION_INDEPENDENT_CODE ON)
        if(XXASM_INSTALL)
            add_subdirectory("${XXASM_CDISASM_SOURCE_DIR}"
                "${CMAKE_CURRENT_BINARY_DIR}/_deps/cdisasm")
        else()
            add_subdirectory("${XXASM_CDISASM_SOURCE_DIR}"
                "${CMAKE_CURRENT_BINARY_DIR}/_deps/cdisasm" EXCLUDE_FROM_ALL)
        endif()
        set(CMAKE_POSITION_INDEPENDENT_CODE "${_xxasm_saved_pic}")
        unset(_xxasm_saved_pic)
        set(BUILD_TESTING "${_xxasm_saved_build_testing}")
        unset(_xxasm_saved_build_testing)
    endif()
endif()

foreach(_xxasm_arch IN ITEMS X86 ARM MIPS M68K)
    string(TOLOWER "${_xxasm_arch}" _xxasm_arch_lower)
    if(XXASM_ENABLE_${_xxasm_arch} AND NOT TARGET cdisasm::cdisasm_${_xxasm_arch_lower})
        message(FATAL_ERROR "XXASM_ENABLE_${_xxasm_arch} requires cdisasm::cdisasm_${_xxasm_arch_lower}")
    endif()
endforeach()

set(_xxasm_bundled_xxfclib_runtime OFF)
if(NOT TARGET xxfclib::xxfclib)
    if(XXASM_USE_SYSTEM_XXFCLIB)
        find_package(xxfclib CONFIG REQUIRED)
    elseif(XXASM_XXFCLIB_RUNTIME_ONLY)
        include("${CMAKE_CURRENT_LIST_DIR}/XxfclibRuntime.cmake")
        set(_xxasm_bundled_xxfclib_runtime ON)
    else()
        if(NOT EXISTS "${XXASM_XXFCLIB_SOURCE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR "xxfclib source not found: ${XXASM_XXFCLIB_SOURCE_DIR}")
        endif()
        set(XXFC_BUILD_TESTS OFF)
        set(XXFC_BUILD_SAMPLES OFF)
        set(XXFC_BUILD_DIE_ENGINE OFF)
        add_subdirectory("${XXASM_XXFCLIB_SOURCE_DIR}"
            "${CMAKE_CURRENT_BINARY_DIR}/_deps/xxfclib" EXCLUDE_FROM_ALL)
    endif()
endif()

# PPC's public form recipes are part of the encoder contract. Check external
# and parent-provided dependencies too; source builds also get a compile-time
# configuration check in xxasm_ppc.c.
if(XXASM_ENABLE_PPC AND NOT TARGET cdisasm::cdisasm_ppc)
    message(FATAL_ERROR "XXASM_ENABLE_PPC requires a PPC-enabled cdisasm with the public form API (cdisasm::cdisasm_ppc)")
endif()
if(XXASM_ENABLE_PPC)
    get_target_property(_xxasm_cdisasm_imported cdisasm::cdisasm IMPORTED)
    if(_xxasm_cdisasm_imported)
        include(CheckCSourceCompiles)
        set(_xxasm_saved_required_libraries "${CMAKE_REQUIRED_LIBRARIES}")
        set(CMAKE_REQUIRED_LIBRARIES cdisasm::cdisasm)
        check_c_source_compiles("#include <cdisasm/cdisasm_ppc.h>
            #if !USE_ARCH_PPC
            #error PPC is disabled
            #endif
            int main(void) {
                unsigned char b[8]; unsigned int w[2] = {0, 0};
                const cdisasm_ppc_form *f = cdisasm_ppc_forms();
                const cdisasm_ppc_alias *a = cdisasm_ppc_aliases();
                return !a + cdisasm_ppc_spr_from_name(CDISASM_PPC_CPU_PPC32, \"tbl\", 1)
                    + cdisasm_ppc_form_valid(f, CDISASM_PPC_CPU_PPC32, 32, 0, w)
                    + cdisasm_ppc_form_sample(CDISASM_PPC_CPU_PPC32, 32, 0, 0, 1, b);
            }" XXASM_CDISASM_HAS_PPC_FORM_API)
        set(CMAKE_REQUIRED_LIBRARIES "${_xxasm_saved_required_libraries}")
        unset(_xxasm_saved_required_libraries)
        if(NOT XXASM_CDISASM_HAS_PPC_FORM_API)
            message(FATAL_ERROR "The external cdisasm lacks the enabled PPC public form/alias API required by xxasm")
        endif()
    endif()
    unset(_xxasm_cdisasm_imported)
endif()

# The SPU encoder consumes only cdisasm's public typed form/alias/channel API.
# Imported dependencies are link-checked at configure time; parent source
# targets are checked by the same public contract when xxasm_spu.c compiles.
if(XXASM_ENABLE_SPU AND NOT TARGET cdisasm::cdisasm_spu)
    message(FATAL_ERROR "XXASM_ENABLE_SPU requires an SPU-enabled cdisasm with the public form API (cdisasm::cdisasm_spu)")
endif()
if(XXASM_ENABLE_SPU)
    get_target_property(_xxasm_cdisasm_imported cdisasm::cdisasm IMPORTED)
    if(_xxasm_cdisasm_imported)
        include(CheckCSourceCompiles)
        set(_xxasm_saved_required_libraries "${CMAKE_REQUIRED_LIBRARIES}")
        set(CMAKE_REQUIRED_LIBRARIES cdisasm::cdisasm)
        # Recheck if a caller changes its installed dependency in an existing build.
        unset(XXASM_CDISASM_HAS_SPU_FORM_API CACHE)
        check_c_source_compiles("#include <cdisasm/cdisasm_spu.h>
            #if !USE_ARCH_SPU
            #error SPU is disabled
            #endif
            int main(void) {
                uint32_t word = 0;
                const cdisasm_spu_form *f = cdisasm_spu_forms();
                const cdisasm_spu_alias *a = cdisasm_spu_aliases();
                cdisasm_spu_instruction i;
                const uint8_t bytes[4] = {0x18, 0x01, 0x42, 0x03};
                return !a + !cdisasm_spu_profiles() + !cdisasm_spu_channels()
                    + cdisasm_spu_field_set(&word, &f->operand[0], 3)
                    + cdisasm_spu_form_available(f, CDISASM_SPU_CPU_SPU, 32, 0)
                    + cdisasm_spu_form_valid(f, CDISASM_SPU_CPU_SPU, 32, 0, word)
                    + cdisasm_spu_channel_from_name(CDISASM_SPU_CPU_CELL_SPU, \"MFC_Cmd\", 1)
                    + cdisasm_spu_decode(CDISASM_SPU_CPU_SPU, 32, bytes, 4, 0, 0, &i);
            }" XXASM_CDISASM_HAS_SPU_FORM_API)
        set(CMAKE_REQUIRED_LIBRARIES "${_xxasm_saved_required_libraries}")
        unset(_xxasm_saved_required_libraries)
        if(NOT XXASM_CDISASM_HAS_SPU_FORM_API)
            message(FATAL_ERROR "The external cdisasm lacks the enabled SPU public form/alias/channel API required by xxasm")
        endif()
    endif()
    unset(_xxasm_cdisasm_imported)
endif()

# MOS encoding consumes only the installed public recipe API.
if(XXASM_ENABLE_MOS65XX AND NOT TARGET cdisasm::cdisasm_mos65xx)
    message(FATAL_ERROR "XXASM_ENABLE_MOS65XX requires cdisasm::cdisasm_mos65xx with its public form API")
endif()
if(XXASM_ENABLE_MOS65XX)
    get_target_property(_xxasm_mos_imported cdisasm::cdisasm IMPORTED)
    if(_xxasm_mos_imported)
        include(CheckCSourceCompiles)
        set(_xxasm_mos_required "${CMAKE_REQUIRED_LIBRARIES}")
        set(CMAKE_REQUIRED_LIBRARIES cdisasm::cdisasm)
        unset(XXASM_CDISASM_HAS_MOS65XX_API CACHE)
        check_c_source_compiles("#include <cdisasm/cdisasm_mos65xx.h>
            #if !USE_ARCH_MOS65XX
            #error MOS65XX is disabled
            #endif
            #if defined(CDISASM_MOS65XX_CPU_6502_UNDOC) || !defined(CDISASM_MOS65XX_DECODE_UNDOCUMENTED) || !defined(CDISASM_MOS65XX_FLAG_UNDOCUMENTED)
            #error MOS65XX requires the flag-based opcode catalog
            #endif
            int main(void) { return !cdisasm_mos65xx_forms() + !cdisasm_mos65xx_form_count(); }"
            XXASM_CDISASM_HAS_MOS65XX_API)
        set(CMAKE_REQUIRED_LIBRARIES "${_xxasm_mos_required}")
        if(NOT XXASM_CDISASM_HAS_MOS65XX_API)
            message(FATAL_ERROR "The external cdisasm lacks the enabled MOS65XX public form API required by xxasm")
        endif()
        unset(_xxasm_mos_required)
    endif()
    unset(_xxasm_mos_imported)
endif()

if(XXASM_ENABLE_Z80 AND NOT TARGET cdisasm::cdisasm_z80)
    message(FATAL_ERROR "XXASM_ENABLE_Z80 requires cdisasm::cdisasm_z80 with its public form API")
endif()
if(XXASM_ENABLE_M680X AND NOT TARGET cdisasm::cdisasm_m680x)
    message(FATAL_ERROR "XXASM_ENABLE_M680X requires cdisasm::cdisasm_m680x with its public form API")
endif()
if(XXASM_ENABLE_Z80)
    get_target_property(_xxasm_mos_imported cdisasm::cdisasm IMPORTED)
    if(_xxasm_mos_imported)
        include(CheckCSourceCompiles)
        set(_xxasm_mos_required "${CMAKE_REQUIRED_LIBRARIES}")
        set(CMAKE_REQUIRED_LIBRARIES cdisasm::cdisasm)
        unset(XXASM_CDISASM_HAS_Z80_API CACHE)
        check_c_source_compiles("#include <cdisasm/cdisasm_z80.h>
            #if !USE_ARCH_Z80
            #error Z80 is disabled
            #endif
            #if defined(CDISASM_Z80_CPU_Z80_UNDOC) || !defined(CDISASM_Z80_DECODE_UNDOCUMENTED) || !defined(CDISASM_Z80_FLAG_UNDOCUMENTED)
            #error Z80 requires the flag-based opcode catalog
            #endif
            int main(void) { return !cdisasm_z80_forms() + !cdisasm_z80_form_count(); }"
            XXASM_CDISASM_HAS_Z80_API)
        set(CMAKE_REQUIRED_LIBRARIES "${_xxasm_mos_required}")
        if(NOT XXASM_CDISASM_HAS_Z80_API)
            message(FATAL_ERROR "The external cdisasm lacks the enabled Z80 public form API required by xxasm")
        endif()
        unset(_xxasm_mos_required)
    endif()
    unset(_xxasm_mos_imported)
endif()
if(XXASM_ENABLE_M680X)
    get_target_property(_xxasm_mos_imported cdisasm::cdisasm IMPORTED)
    if(_xxasm_mos_imported)
        include(CheckCSourceCompiles)
        set(_xxasm_mos_required "${CMAKE_REQUIRED_LIBRARIES}")
        set(CMAKE_REQUIRED_LIBRARIES cdisasm::cdisasm)
        unset(XXASM_CDISASM_HAS_M680X_API CACHE)
        check_c_source_compiles("#include <cdisasm/cdisasm_m680x.h>
            #if !USE_ARCH_M680X
            #error M680X is disabled
            #endif
            int main(void) { return !cdisasm_m680x_forms() + !cdisasm_m680x_form_count(); }"
            XXASM_CDISASM_HAS_M680X_API)
        set(CMAKE_REQUIRED_LIBRARIES "${_xxasm_mos_required}")
        if(NOT XXASM_CDISASM_HAS_M680X_API)
            message(FATAL_ERROR "The external cdisasm lacks the enabled M680X public form API required by xxasm")
        endif()
        unset(_xxasm_mos_required)
    endif()
    unset(_xxasm_mos_imported)
endif()

# IA64 needs checked semantic recipes, aliases, operands and placement, not
# merely the architecture header. Imported dependencies are link checked.
if(XXASM_ENABLE_IA64)
    if(NOT TARGET cdisasm::cdisasm_ia64)
        message(FATAL_ERROR "XXASM_ENABLE_IA64 requires cdisasm::cdisasm_ia64 and its checked recipe API")
    endif()
    get_target_property(_xxasm_ia64_imported cdisasm::cdisasm IMPORTED)
    if(_xxasm_ia64_imported)
        include(CheckCSourceCompiles)
        set(_xxasm_ia64_required "${CMAKE_REQUIRED_LIBRARIES}")
        set(CMAKE_REQUIRED_LIBRARIES cdisasm::cdisasm)
        unset(XXASM_CDISASM_HAS_IA64_API CACHE)
        check_c_source_compiles("#include <cdisasm/cdisasm_ia64.h>
            #if !USE_ARCH_IA64
            #error IA64 disabled
            #endif
            int main(void) {
                uint64_t v[6]={0},w=0,l=0;
                cdisasm_ia64_frame frame={0}; cdisasm_ia64_register_state reg={0};
                cdisasm_ia64_dependency_report report={0};
                return !cdisasm_ia64_forms() + !cdisasm_ia64_aliases()
                    + cdisasm_ia64_analyze_dependencies(0,0,0,0,0,&report)
                    + !cdisasm_ia64_dependency_resource_name(1)
                    + cdisasm_ia64_frame_validate(&frame)
                    + cdisasm_ia64_frame_map_register(&frame,CDISASM_IA64_OP_GR,0,&reg)
                    + !cdisasm_ia64_symbols()
                    + cdisasm_ia64_alias_expand_values(1,v,2,0,v,3)
                    + cdisasm_ia64_form_encode(1,v,1,0,&w,&l)
                    + cdisasm_ia64_check_operands(1,v,1,0)
                    + cdisasm_ia64_native_profiles(1,v,1)
                    + cdisasm_ia64_check_placement(1,0,0,1,0);
            }" XXASM_CDISASM_HAS_IA64_API)
        set(CMAKE_REQUIRED_LIBRARIES "${_xxasm_ia64_required}")
        if(NOT XXASM_CDISASM_HAS_IA64_API)
            message(FATAL_ERROR "cdisasm lacks the checked IA64 recipe API required by xxasm")
        endif()
    endif()
endif()
