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

/* Separate bytecode IDs: these are not cdisasm CPU IDs. */
#define XXASM_PROCESSOR_VB5PCODE UINT32_C(0x80000005)
#define XXASM_PROCESSOR_VB6PCODE UINT32_C(0x80000006)

#ifdef __cplusplus
extern "C" {
#endif
XXASM_API int xxasm_has_vbpcode(void);

typedef enum xxasm_encoding {
    XXASM_ENCODING_SHORTEST = 0,
    XXASM_ENCODING_LONGEST = 1
} xxasm_encoding;

/* xxasm_options.flags */
#define XXASM_FLAG_BIG_ENDIAN UINT32_C(1) /* MIPS/PPC: BE instructions/data. SPU: BE data only; instructions always BE. */
#define XXASM_FLAG_MOS65XX_NATIVE UINT32_C(4)
#define XXASM_FLAG_MOS65XX_M16 UINT32_C(8)
#define XXASM_FLAG_MOS65XX_X16 UINT32_C(16)
#define XXASM_FLAG_MOS65XX_STATE_MASK UINT32_C(28)
/* Intel mnemonic dialect, only for the 8080/8085 profiles. */
#define XXASM_FLAG_Z80_INTEL_SYNTAX UINT32_C(32)
/* Supported undocumented opcodes are enabled by default for every processor.
 * Set NO_UNDOCUMENTED to disable catalog-gated forms. The two flags conflict. */
#define XXASM_FLAG_UNDOCUMENTED UINT32_C(64)
#define XXASM_FLAG_NO_UNDOCUMENTED UINT32_C(128)
/* IA-64 defaults to GNU source-frame alias checks; numeric registers retain
 * their stateless encoding behavior. STRICT also checks numeric stacked GRs
 * after alloc/.regstk. NO_FRAME_CHECK suppresses frame-bound diagnostics.
 * These flags conflict. They do not change xxasm_options' ABI. */
#define XXASM_FLAG_IA64_STRICT_FRAME UINT32_C(256)
#define XXASM_FLAG_IA64_NO_FRAME_CHECK UINT32_C(512)
/* Promote IA-64 explicit dependency diagnostics (definite or possible) to
 * errors. Automatic packing still inserts stops for supported dependencies. */
#define XXASM_FLAG_IA64_DEPENDENCY_ERROR UINT32_C(1024)
#define XXASM_FLAG_PPC_VLE UINT32_C(2)    /* PPC VLE instruction mode; instructions are always BE, data follows BIG_ENDIAN. */

typedef struct xxasm_options {
    cdisasm_cpu_id processor; /* cdisasm CPU catalog ID. */
    uint32_t mode;            /* CPU-group mode. For eZ80: 16 (Z80), 24 (ADL), or 0 (profile default). */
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

#define XXASM_DIAGNOSTIC_WARNING 1u
#define XXASM_DIAGNOSTIC_ERROR 2u
typedef struct xxasm_diagnostic {
    size_t line, related_line; /* One-based consumer/producer source lines. */
    uint32_t resource_id, resource_index; /* IA-64 public dependency resource. */
    uint8_t severity, kind, confidence; /* CDISASM_IA64_DEP_* when applicable. */
    uint8_t semantics; /* CDISASM_IA64_DEP_DATA/INSTR/SPECIAL: a srlz is needed, not a stop. */
    char message[256];
} xxasm_diagnostic;
typedef void (*xxasm_diagnostic_callback)(const xxasm_diagnostic *diagnostic, void *user);

/* Defaults to x86-32 when built, then ARM A32, then the first enabled profile.
 * Origin is zero and encodings are shortest. */
XXASM_API void xxasm_options_init(xxasm_options *options);
/* Output is zeroed on entry and remains empty on error. Free prior output first.
 * Source is NUL-terminated. No external symbols, relocations or executable header.
 * Calls have independent state and can run concurrently. */
XXASM_API int xxasm_assemble(const char *source, const xxasm_options *options, xxasm_result *result, xxasm_error *error);
/* Additive diagnostic sink. Called once per supported dependency violation
 * during final emission; error remains empty on successful assembly. Passing
 * NULL suppresses warnings, as the original entry points do. No global sink. */
XXASM_API int xxasm_assemble_with_diagnostics(const char *source, const xxasm_options *options, xxasm_result *result,
                                             xxasm_error *error, xxasm_diagnostic_callback callback, void *user);
/* Reads source from the current cursor; borrows and does not close the device. */
XXASM_API int xxasm_assemble_io(xx_io_device *source, const xxasm_options *options, xxasm_result *result, xxasm_error *error);
XXASM_API int xxasm_assemble_io_with_diagnostics(xx_io_device *source, const xxasm_options *options, xxasm_result *result,
                                                xxasm_error *error, xxasm_diagnostic_callback callback, void *user);
XXASM_API int xxasm_result_write(const xxasm_result *result, xx_io_device *output, xxasm_error *error);
XXASM_API void xxasm_result_free(xxasm_result *result);
XXASM_API const char *xxasm_version_string(void);
/* Selects a named processor, as accepted by the `processor` directive, for
 * example "x64", "arm64", "mips32r2el", "micromips" or "octeon3". PPC names:
 * "ppc32", "601", "603", "604", "750", "7400", "7410", "7450", "7455",
 * "750cl", "gekko", "broadway", "ppc64", "970", "power4" through "power10"
 * ("g4" aliases "7450"). Server profiles default to mode64. PPC names default
 * to BE unless suffixed "le"; direct API callers set BIG_ENDIAN explicitly.
 * MOS names include "6502", "65c02", "r65c02", "w65c02s", "65816",
 * "65802", "65ce02" and "huc6280". The undocumented-opcode policy is global
 * and is preserved when a processor is selected.
 * Their mode16/24 is code address width; see docs/mos65xx.md for E/M/X flags.
 * "ez80" defaults to mode16, "ez80-adl" to mode24; .adl changes source state.
 * "hd6309" includes community-documented, not manufacturer-documented
 * enhanced instructions, available in both emulation and native execution modes.
 * SPU names: "spu", "cell-spu", "spu12-dp"; mode32 and BE data by default.
 * SPU instruction storage is always BE; BIG_ENDIAN selects data byte order.
 * Sets processor, mode, revision, variant and the byte-order flag. Returns zero
 * for an unknown name, leaving options unchanged. */
XXASM_API int xxasm_options_set_processor(xxasm_options *options, const char *name);
/* Enumerates processor names: returns NULL past the end. description may be NULL. */
XXASM_API const char *xxasm_processor_name(size_t index, const char **description);
/* Return 1 when the corresponding assembler backend is built. */
XXASM_API int xxasm_has_x86(void);
XXASM_API int xxasm_has_arm(void);
/* Returns 1 when this library was built with MIPS support. */
XXASM_API int xxasm_has_mips(void);
/* 1 when the Motorola 68000-family backend was built. */
XXASM_API int xxasm_has_m68k(void);
/* 1 when the PowerPC backend was built. */
XXASM_API int xxasm_has_ppc(void);
/* 1 when the separate SPU backend was built. */
XXASM_API int xxasm_has_spu(void);
/* MOS 6502/65C02/65816: little-endian data; mode16/24 is address width.
 * 65816 flags explicitly declare E/M/X. Processor selection resets state. */
XXASM_API int xxasm_has_mos65xx(void);
XXASM_API int xxasm_has_z80(void);
XXASM_API int xxasm_has_m680x(void);
XXASM_API int xxasm_has_ia64(void);
/* Returns the installed library's build setting, independently of caller flags. */
XXASM_API int xxasm_has_extra_opcodes(void);

#ifdef __cplusplus
}
#endif
#endif
