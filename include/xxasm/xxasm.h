/* Copyright (c) 2026 hors<horsicq@gmail.com> */

#ifndef XXASM_H
#define XXASM_H

#include <stddef.h>
#include <stdint.h>
#include <xxasm/xxasm_config.h>
#include <cdisasm/cdisasm.h>
#include <xxfclib/io/xx_io.h>

#if defined(_WIN32) && !defined(XXASM_STATIC)
#ifdef XXASM_BUILDING_LIBRARY
#define XXASM_API __declspec(dllexport)
#else
#define XXASM_API __declspec(dllimport)
#endif
#else
#define XXASM_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum xxasm_encoding {
    XXASM_ENCODING_SHORTEST = 0,
    XXASM_ENCODING_LONGEST = 1
} xxasm_encoding;

/* xxasm_options.flags */
#define XXASM_FLAG_BIG_ENDIAN UINT32_C(1) /* MIPS/PPC: BE instructions/data. SPU: BE data only; instructions always BE. */
#define XXASM_FLAG_PPC_VLE UINT32_C(2)    /* PPC VLE instruction mode; instructions are always BE, data follows BIG_ENDIAN. */

typedef struct xxasm_options {
    cdisasm_cpu_id processor; /* cdisasm CPU catalog ID. */
    uint32_t mode;            /* cdisasm x86, ARM, MIPS, PPC or SPU mode, selected by CPU group. */
    uint64_t origin;
    xxasm_encoding encoding;
    size_t max_output_size; /* Zero selects the 64 MiB default limit. */
    uint32_t flags;         /* XXASM_FLAG_*; PPC/SPU data: clear = LE, BIG_ENDIAN = BE. */
    uint32_t revision;      /* MIPS ISA revision (cdisasm_mips_revision); 0 selects the CPU's own. */
    uint32_t variant;       /* MIPS instruction encoding (cdisasm_mips_encoding); 0 is standard. */
} xxasm_options;

typedef struct xxasm_result {
    uint8_t *data; /* Owned by this result; release with xxasm_result_free. */
    size_t size;
    uint64_t origin;
} xxasm_result;

typedef struct xxasm_error {
    size_t line; /* One-based source line, zero for API/I/O errors. */
    char message[256];
} xxasm_error;

/* Defaults: generic x86, 32-bit, origin 0, shortest encodings. */
XXASM_API void xxasm_options_init(xxasm_options *options);
/* Output is zeroed on entry and remains empty on error. Free prior output first.
 * Source is NUL-terminated. No external symbols, relocations or executable header.
 * Calls have independent state and can run concurrently. */
XXASM_API int xxasm_assemble(const char *source, const xxasm_options *options, xxasm_result *result, xxasm_error *error);
/* Reads source from the current cursor; borrows and does not close the device. */
XXASM_API int xxasm_assemble_io(xx_io_device *source, const xxasm_options *options, xxasm_result *result, xxasm_error *error);
XXASM_API int xxasm_result_write(const xxasm_result *result, xx_io_device *output, xxasm_error *error);
XXASM_API void xxasm_result_free(xxasm_result *result);
XXASM_API const char *xxasm_version_string(void);
/* Selects a named processor, as accepted by the `processor` directive, for
 * example "x64", "arm64", "mips32r2el", "micromips" or "octeon3". PPC names:
 * "ppc32", "601", "603", "604", "750", "7400", "7410", "7450", "7455",
 * "750cl", "gekko", "broadway", "ppc64", "970", "power4" through "power10"
 * ("g4" aliases "7450"). Server profiles default to mode64. PPC names default
 * to BE unless suffixed "le"; direct API callers set BIG_ENDIAN explicitly.
 * SPU names: "spu", "cell-spu", "spu12-dp"; mode32 and BE data by default.
 * SPU instruction storage is always BE; BIG_ENDIAN selects data byte order.
 * Sets processor, mode, revision, variant and the byte-order flag. Returns zero
 * for an unknown name, leaving options unchanged. */
XXASM_API int xxasm_options_set_processor(xxasm_options *options, const char *name);
/* Enumerates processor names: returns NULL past the end. description may be NULL. */
XXASM_API const char *xxasm_processor_name(size_t index, const char **description);
/* Returns 1 when this library was built with MIPS support. */
XXASM_API int xxasm_has_mips(void);
/* 1 when the Motorola 68000-family backend was built. */
XXASM_API int xxasm_has_m68k(void);
/* 1 when the PowerPC backend was built. */
XXASM_API int xxasm_has_ppc(void);
/* 1 when the separate SPU backend was built. */
XXASM_API int xxasm_has_spu(void);
/* Returns the installed library's build setting, independently of caller flags. */
XXASM_API int xxasm_has_extra_opcodes(void);

#ifdef __cplusplus
}
#endif
#endif
