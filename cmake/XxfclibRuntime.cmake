# This is an ordinary hosted static library of unmodified upstream sources.
# It avoids building unrelated file-format readers and compression engines.
set(_xxasm_xxfc_sources
    src/buf/xx_buf.c
    src/buf/xx_buf_text.c
    src/io/xx_io.c
    src/io/xx_io_buffer.c
    src/io/xx_io_file.c
    src/io/xx_io_mem.c
    src/io/xx_io_memory_only.c
    src/io/xx_io_sub.c
    src/io/xx_io_process.c
    src/memory/xx_memory.c
    src/memory/xx_memory_rt.c
    src/memory/platforms/xx_memory_sse2.c
    src/memory/platforms/xx_memory_avx2.c
    src/global/xx_global.c
    src/global/platforms/xx_global_cpu.c
    src/rt/xx_rt.c
    src/sort/xx_sort.c
    src/sort/platforms/xx_sort_sse2.c
    src/sort/platforms/xx_sort_avx2.c
    src/rt/xx_rt_fp.c
    src/rt/xx_rt_math.c
    src/strings/xx_string.c)
if(WIN32)
    set(_xxasm_xxfc_platform windows)
else()
    set(_xxasm_xxfc_platform posix)
endif()
foreach(_xxasm_xxfc_module io memory global rt sort)
    list(APPEND _xxasm_xxfc_sources
        "src/${_xxasm_xxfc_module}/platforms/xx_${_xxasm_xxfc_module}_${_xxasm_xxfc_platform}.c")
endforeach()
list(APPEND _xxasm_xxfc_sources
    "src/strings/platforms/xx_string_${_xxasm_xxfc_platform}.c")
# The VBA p-code listing (xxbyte) decodes project strings in their code page.
option(XXASM_USE_VBAPCODE "Use an available compatible xxbyte VBA p-code decoder" ON)
if(XXASM_USE_VBAPCODE AND EXISTS "${XXASM_XXFCLIB_SOURCE_DIR}/cmake/xxfclib_codepages.cmake")
    include("${XXASM_XXFCLIB_SOURCE_DIR}/cmake/xxfclib_codepages.cmake")
    set(_xxasm_xxfc_codepage_sources ${XXFC_CODEPAGE_SOURCES})
else()
    set(_xxasm_xxfc_codepage_sources "")
endif()
list(TRANSFORM _xxasm_xxfc_sources PREPEND "${XXASM_XXFCLIB_SOURCE_DIR}/")
foreach(_xxasm_xxfc_source IN LISTS _xxasm_xxfc_sources)
    if(NOT EXISTS "${_xxasm_xxfc_source}")
        message(FATAL_ERROR "Required xxfclib runtime source missing: ${_xxasm_xxfc_source}")
    endif()
endforeach()
add_library(xxasm_xxfclib_runtime STATIC ${_xxasm_xxfc_sources} ${_xxasm_xxfc_codepage_sources})
add_library(xxfclib::xxfclib ALIAS xxasm_xxfclib_runtime)
set_target_properties(xxasm_xxfclib_runtime PROPERTIES
    EXPORT_NAME xxfclib_runtime
    POSITION_INDEPENDENT_CODE ON
    C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
target_compile_features(xxasm_xxfclib_runtime PUBLIC c_std_11)
target_compile_definitions(xxasm_xxfclib_runtime PUBLIC XXFC_STATIC)
target_include_directories(xxasm_xxfclib_runtime PUBLIC
    $<BUILD_INTERFACE:${XXASM_XXFCLIB_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
if(MSVC)
    target_compile_definitions(xxasm_xxfclib_runtime PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(xxasm_xxfclib_runtime PRIVATE /utf-8)
    if(CMAKE_C_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|X86|x86)$")
        set_property(SOURCE "${XXASM_XXFCLIB_SOURCE_DIR}/src/memory/platforms/xx_memory_avx2.c"
            APPEND PROPERTY COMPILE_OPTIONS /arch:AVX2)
    endif()
endif()
if(WIN32)
    target_link_libraries(xxasm_xxfclib_runtime PUBLIC kernel32)
else()
    find_package(Threads REQUIRED)
    target_compile_definitions(xxasm_xxfclib_runtime PRIVATE
        _POSIX_C_SOURCE=200809L _FILE_OFFSET_BITS=64)
    target_link_libraries(xxasm_xxfclib_runtime PUBLIC Threads::Threads m ${CMAKE_DL_LIBS})
endif()
unset(_xxasm_xxfc_sources)
unset(_xxasm_xxfc_platform)
unset(_xxasm_xxfc_module)
unset(_xxasm_xxfc_source)

# SIMD flags apply only to the runtime-dispatched sorting translation units.
include("${XXASM_XXFCLIB_SOURCE_DIR}/cmake/xxfclib_sort_simd.cmake")
xxfclib_configure_sort_simd_sources("${XXASM_XXFCLIB_SOURCE_DIR}")
