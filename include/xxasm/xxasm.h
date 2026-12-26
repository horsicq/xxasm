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
/* VBA p-code: 0x80001000 | the xxbyte VBA mode (XXBYTE_VBA_MODE_*). */
#define XXASM_PROCESSOR_VBAPCODE(mode) (UINT32_C(0x80001000) | (uint32_t)(mode))
/* Excel 4.0 macro (XLM) formula tokens: 0x80002000 | the xxbyte XLM mode. */
#define XXASM_PROCESSOR_XLM UINT32_C(0x80002008)
/* UEFI HII IFR (forms package opcode) decoder: 0x8001F000 | the xxbyte IFR mode. */
#define XXASM_PROCESSOR_IFR(mode) (UINT32_C(0x8001F000) | (uint32_t)(mode))
/* Open Firmware FCode (IEEE 1275) decoder: 0x8001E000 | the xxbyte FCODE mode. */
#define XXASM_PROCESSOR_FCODE(mode) (UINT32_C(0x8001E000) | (uint32_t)(mode))
/* ACPI Machine Language (AML) decoder: 0x8001D000 | the xxbyte AML mode. */
#define XXASM_PROCESSOR_AML(mode) (UINT32_C(0x8001D000) | (uint32_t)(mode))
/* Z-machine story file code decoder: 0x8001A000 | the xxbyte ZMACHINE mode. */
#define XXASM_PROCESSOR_ZMACHINE(mode) (UINT32_C(0x8001A000) | (uint32_t)(mode))
/* TrueType hinting instruction decoder: 0x80010000 | the xxbyte TRUETYPE mode. */
#define XXASM_PROCESSOR_TRUETYPE(mode) (UINT32_C(0x80010000) | (uint32_t)(mode))
/* Tcl 8.6/9.0 bytecode decoder: 0x80009000 | the xxbyte TCL mode. */
#define XXASM_PROCESSOR_TCL(mode) (UINT32_C(0x80009000) | (uint32_t)(mode))
/* SPIR-V module decoder: 0x80012000 | the xxbyte SPIRV mode. */
#define XXASM_PROCESSOR_SPIRV(mode) (UINT32_C(0x80012000) | (uint32_t)(mode))
/* SpiderMonkey bytecode decoder: 0x8000C000 | the xxbyte SPIDERMONKEY mode. */
#define XXASM_PROCESSOR_SPIDERMONKEY(mode) (UINT32_C(0x8000C000) | (uint32_t)(mode))
/* Solana sBPF (SBPFv0-v4 instructions, programs and ELF executables) decoder: 0x80019000 | the xxbyte SBPF mode. */
#define XXASM_PROCESSOR_SBPF(mode) (UINT32_C(0x80019000) | (uint32_t)(mode))
/* Python pickle (protocols 0-5) decoder: 0x8000F000 | the xxbyte PICKLE mode. */
#define XXASM_PROCESSOR_PICKLE(mode) (UINT32_C(0x8000F000) | (uint32_t)(mode))
/* Neko VM bytecode (.n modules): 0x80008000 | the xxbyte NEKO mode. */
#define XXASM_PROCESSOR_NEKO(mode) (UINT32_C(0x80008000) | (uint32_t)(mode))
/* Move bytecode (Diem/Aptos/Sui CompiledModule and CompiledScript, binary versions 1-5) decoder: 0x80018000 | the xxbyte MOVE mode. */
#define XXASM_PROCESSOR_MOVE(mode) (UINT32_C(0x80018000) | (uint32_t)(mode))
/* Luau (Roblox) bytecode: 0x80003000 | the xxbyte LUAU mode. */
#define XXASM_PROCESSOR_LUAU(mode) (UINT32_C(0x80003000) | (uint32_t)(mode))
/* LLVM bitcode (bitstream) decoder: 0x80013000 | the xxbyte LLVMBC mode. */
#define XXASM_PROCESSOR_LLVMBC(mode) (UINT32_C(0x80013000) | (uint32_t)(mode))
/* Director Lingo bytecode decoder: 0x80015000 | the xxbyte LINGO mode. */
#define XXASM_PROCESSOR_LINGO(mode) (UINT32_C(0x80015000) | (uint32_t)(mode))
/* JavaScriptCore bytecode decoder: 0x8000D000 | the xxbyte JSC mode. */
#define XXASM_PROCESSOR_JSC(mode) (UINT32_C(0x8000D000) | (uint32_t)(mode))
/* Java Card bytecode (CAP files): 0x80005000 | the xxbyte JAVACARD mode. */
#define XXASM_PROCESSOR_JAVACARD(mode) (UINT32_C(0x80005000) | (uint32_t)(mode))
/* HashLink bytecode (Haxe .hl modules): 0x80007000 | the xxbyte HASHLINK mode. */
#define XXASM_PROCESSOR_HASHLINK(mode) (UINT32_C(0x80007000) | (uint32_t)(mode))
/* Harbour p-code decoder: 0x80004000 | the xxbyte HARBOUR mode. */
#define XXASM_PROCESSOR_HARBOUR(mode) (UINT32_C(0x80004000) | (uint32_t)(mode))
/* Glulx game file code decoder: 0x8001B000 | the xxbyte GLULX mode. */
#define XXASM_PROCESSOR_GLULX(mode) (UINT32_C(0x8001B000) | (uint32_t)(mode))
/* GameMaker VM bytecode (data.win CODE, bytecode 13-17) decoder: 0x8001C000 | the xxbyte GAMEMAKER mode. */
#define XXASM_PROCESSOR_GAMEMAKER(mode) (UINT32_C(0x8001C000) | (uint32_t)(mode))
/* AutoLISP FAS bytecode (FAS files, VLX bundles): 0x80014000 | the xxbyte FAS mode. */
#define XXASM_PROCESSOR_FAS(mode) (UINT32_C(0x80014000) | (uint32_t)(mode))
/* Emacs Lisp byte-code (.elc) decoder: 0x8000B000 | the xxbyte ELC mode. */
#define XXASM_PROCESSOR_ELC(mode) (UINT32_C(0x8000B000) | (uint32_t)(mode))
/* Dart bytecode (dart2bytecode) decoder: 0x8000E000 | the xxbyte DART mode. */
#define XXASM_PROCESSOR_DART(mode) (UINT32_C(0x8000E000) | (uint32_t)(mode))
/* CFF Type 2 and CFF2 charstring decoder: 0x80011000 | the xxbyte CFF mode. */
#define XXASM_PROCESSOR_CFF(mode) (UINT32_C(0x80011000) | (uint32_t)(mode))
/* classic BPF (BSD bpf, Linux socket filter and seccomp) decoder: 0x80016000 | the xxbyte CBPF mode. */
#define XXASM_PROCESSOR_CBPF(mode) (UINT32_C(0x80016000) | (uint32_t)(mode))
/* Bitcoin Script decoder: 0x80017000 | the xxbyte BTCSCRIPT mode. */
#define XXASM_PROCESSOR_BTCSCRIPT(mode) (UINT32_C(0x80017000) | (uint32_t)(mode))
/* AngelScript bytecode decoder: 0x8000A000 | the xxbyte ANGELSCRIPT mode. */
#define XXASM_PROCESSOR_ANGELSCRIPT(mode) (UINT32_C(0x8000A000) | (uint32_t)(mode))
/* Pawn AMX bytecode decoder: 0x80006000 | the xxbyte AMX mode. */
#define XXASM_PROCESSOR_AMX(mode) (UINT32_C(0x80006000) | (uint32_t)(mode))

#ifdef __cplusplus
extern "C" {
#endif
XXASM_API int xxasm_has_vbpcode(void);
XXASM_API int xxasm_has_vbapcode(void);
XXASM_API int xxasm_has_xlm(void);
XXASM_API int xxasm_has_ifr(void);
XXASM_API int xxasm_has_fcode(void);
XXASM_API int xxasm_has_aml(void);
XXASM_API int xxasm_has_zmachine(void);
XXASM_API int xxasm_has_truetype(void);
XXASM_API int xxasm_has_tcl(void);
XXASM_API int xxasm_has_spirv(void);
XXASM_API int xxasm_has_spidermonkey(void);
XXASM_API int xxasm_has_sbpf(void);
XXASM_API int xxasm_has_pickle(void);
XXASM_API int xxasm_has_neko(void);
XXASM_API int xxasm_has_move(void);
XXASM_API int xxasm_has_luau(void);
XXASM_API int xxasm_has_llvmbc(void);
XXASM_API int xxasm_has_lingo(void);
XXASM_API int xxasm_has_jsc(void);
XXASM_API int xxasm_has_javacard(void);
XXASM_API int xxasm_has_hashlink(void);
XXASM_API int xxasm_has_harbour(void);
XXASM_API int xxasm_has_glulx(void);
XXASM_API int xxasm_has_gamemaker(void);
XXASM_API int xxasm_has_fas(void);
XXASM_API int xxasm_has_elc(void);
XXASM_API int xxasm_has_dart(void);
XXASM_API int xxasm_has_cff(void);
XXASM_API int xxasm_has_cbpf(void);
XXASM_API int xxasm_has_btcscript(void);
XXASM_API int xxasm_has_angelscript(void);
XXASM_API int xxasm_has_amx(void);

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
XXASM_API int xxasm_has_xgate(void);
XXASM_API int xxasm_has_tic6x(void);
XXASM_API int xxasm_has_tic54x(void);
XXASM_API int xxasm_has_tic4x(void);
XXASM_API int xxasm_has_s12z(void);
XXASM_API int xxasm_has_or1k(void);
XXASM_API int xxasm_has_microblaze(void);
XXASM_API int xxasm_has_m32c(void);
XXASM_API int xxasm_has_csky(void);
XXASM_API int xxasm_has_arc(void);
XXASM_API int xxasm_has_z8000(void);
XXASM_API int xxasm_has_xtensa(void);
XXASM_API int xxasm_has_xcore(void);
XXASM_API int xxasm_has_ve(void);
XXASM_API int xxasm_has_vax(void);
XXASM_API int xxasm_has_v850(void);
XXASM_API int xxasm_has_tricore(void);
XXASM_API int xxasm_has_sparc(void);
XXASM_API int xxasm_has_sh(void);
XXASM_API int xxasm_has_rx(void);
XXASM_API int xxasm_has_rl78(void);
XXASM_API int xxasm_has_pdp11(void);
XXASM_API int xxasm_has_ns32k(void);
XXASM_API int xxasm_has_msp430(void);
XXASM_API int xxasm_has_mcs51(void);
XXASM_API int xxasm_has_m32r(void);
XXASM_API int xxasm_has_lanai(void);
XXASM_API int xxasm_has_hppa(void);
XXASM_API int xxasm_has_hexagon(void);
XXASM_API int xxasm_has_h8300(void);
XXASM_API int xxasm_has_cris(void);
XXASM_API int xxasm_has_avr(void);
XXASM_API int xxasm_has_amdgpu(void);
XXASM_API int xxasm_has_alpha(void);
XXASM_API int xxasm_has_loongarch(void);
XXASM_API int xxasm_has_s390x(void);
XXASM_API int xxasm_has_riscv(void);
/* Returns the installed library's build setting, independently of caller flags. */
XXASM_API int xxasm_has_extra_opcodes(void);

#ifdef __cplusplus
}
#endif
#endif
