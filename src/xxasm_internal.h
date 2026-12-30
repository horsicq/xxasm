/* Copyright (c) 2026 hors<horsicq@gmail.com> */

#ifndef XXASM_INTERNAL_H
#define XXASM_INTERNAL_H
#include <xxasm/xxasm.h>
#include <xxfclib/memory/xx_memory.h>
#include <stdbool.h>

typedef struct xc_line {
    char *body;
    size_t number;
    size_t symbol; /* SIZE_MAX unless this line defines a symbol. */
    bool equ;
    size_t size;
    size_t ia64_prefix; /* Automatic boundary padding before the labeled operation. */
} xc_line;

typedef struct xc_context xc_context;
typedef int (*xc_expression_fn)(xc_context *, const char *, uint64_t *);
struct xc_context {
    void *spirv_state; /* SPIR-V ids and types (xxasm_spirv.c) */
    cdisasm_cpu_id processor;
    uint32_t mode;
    uint64_t pc;
    xxasm_encoding encoding;
    bool final;
    bool unresolved;       /* xc_eval sets this when a symbol is not known yet. */
    bool catalog_verified; /* Exact form and CPU verified by a catalog encoder. */
    size_t line;
    uint8_t bytes[32];
    size_t size;
    xxasm_error *error;
    xc_expression_fn evaluate;
    void *user;
    uint32_t revision;           /* MIPS ISA revision, 0 = CPU default. */
    uint32_t variant;            /* MIPS instruction encoding. */
    bool big_endian;             /* MIPS/PPC byte order for instructions and data. */
    uint32_t mips_last_flags;    /* Flags of the previous MIPS instruction (delay slots). */
    unsigned thumb_it;
    bool ia64_previous_stop;
    bool ia64_explicit;
    bool ia64_dependency_error;
    void *ia64_dependencies; /* Per-pass decoded sequence and source map. */
    xxasm_diagnostic_callback diagnostic;
    void *diagnostic_user;
    bool ia64_layout_probe;
    bool ia64_entry_join; /* The bundle being laid out starts at a label. */
    bool ia64_frame_known;
    bool ia64_frame_pending;
    uint8_t ia64_inputs, ia64_locals, ia64_outputs, ia64_rotating;
    uint8_t ia64_frame_check, ia64_default_frame_check; /* 0 GNU, 1 strict, 2 off */
    void *ia64_rot_aliases;      /* Source aliases, owned by this assembly. */
    size_t previous_size;        /* Bytes this source line produced in the previous pass. */
    void *mips_cache;            /* Per-assembly MIPS form probe cache (xc_mips_release). */
    uint64_t mips_family_add;    /* `family` directive: cdisasm family IDs (bit id-1). */
    bool mips_noat;              /* `.set noat`: macros may not use $at. */
    bool mips_reorder;           /* `.set reorder`: fill delay slots with nop. */
    bool mips_optional_operands; /* Second pass: omitted trailing numeric operands are 0. */
    uint64_t mips_family_remove;
    uint64_t ppc_features_remove;  /* PPC `fpu off` uses the public facility flags. */
    bool ppc_fragment;             /* Last expression used PPC/SPU @l, @h or PPC @ha. */
    bool location_expression;      /* Last expression explicitly used . or $ as PC. */
    bool ppc_vle;                  /* Explicit VLE instruction storage mode. */
    uint8_t m680x_dp;          /* Declarative 6809 direct-page context. */
    bool m680x_dp_known;
    bool m680x_dp_pending;
    bool z80_intel_syntax;       /* Explicit 8080/8085 source dialect. */
    bool default_undocumented;  /* Invocation policy restored by each processor directive. */
    bool undocumented;
    uint32_t mos65xx_state;       /* Architecture-local NATIVE/M16/X16 bits0/1/2. */
    uint32_t spu_features_remove;  /* SPU dpcompare/mfc source restrictions. */
    uint32_t m68k_features_remove; /* `fpu off` / `pmmu off` (M68K). */
    uint32_t tic6x_header;             /* TMS320C6000: header declared for the fetch packet at tic6x_packet, 0 = none */
    uint64_t tic6x_packet;
    uint64_t tic6x_end;                /* TMS320C6000: address after the last instruction (for `||`) */
    uint8_t tic6x_prev, tic6x_prev_p;  /* TMS320C6000: last instruction: 1 a 32-bit word, 2 compact; its header p-bit */
    uint8_t tic6x_back;                /* TMS320C6000: bytes from tic6x_end back to the byte with the word's p-bit */
    uint8_t tic6x_ii;                  /* TMS320C6000: iteration interval of the last SPLOOP */
    uint8_t tic6x_half;                /* TMS320C6000 big-endian: the first compact instruction of a word is assembled (bits in tic6x_low) */
    uint16_t tic6x_low;
    uint64_t microblaze_imm_end;       /* MicroBlaze: address after the last instruction (dead `imm` warning) */
    bool microblaze_imm_pending;       /* MicroBlaze: that instruction was an explicit `imm` statement */
    void *llvmbc_state;            /* LLVM bitstream assembler state (xxasm_llvmbc.c). */
    bool hexagon_open;                 /* Hexagon: inside `{ ... }` */
    size_t hexagon_length, hexagon_count; /* Hexagon: buffered packet text, instruction count */
    size_t hexagon_lines[16];          /* Hexagon: source line of each buffered instruction */
    char hexagon_packet[2048];         /* Hexagon: instructions of the open packet, one per line */
    uint8_t s390x_machine;             /* s390x `.machine`: CPU level + 1, 0 = the processor's. */
    uint64_t riscv_features_add[2];    /* RISC-V `.option arch` extension changes. */
    uint64_t riscv_features_remove[2];
    bool riscv_rvc;                   /* RISC-V: emit compressed forms (Zca). */
};

typedef struct xc_instruction {
    char *mnemonic;
    char *operands[8];
    size_t count;
    int width;                 /* 0 auto, 1 short/.n, 2 long/near/.w. */
    int direction;             /* 0 default, 1 {load}, 2 {store}. */
    int address_size;          /* 0 default, 16 a16, 32 a32, 64 a64. */
    bool rex;                  /* Explicit {rex}, only legal in x86-64. */
    int lock;                  /* Explicit LOCK prefix. */
    int repeat;                /* 0 none, 2 F2, 3 F3. */
    int segment;               /* Explicit segment prefix byte, or zero. */
    int operand_size;          /* Explicit o16/o32/o64 operand size, or zero. */
    int encoding_space;        /* 0 auto, 1 legacy, 2 VEX, 3 EVEX, 4 XOP, 5 REX2. */
    int nd;                    /* -1 automatic APX NDD, 0 disabled, 1 enabled. */
    bool nf;                   /* APX no-flags selector. */
    bool zu;                   /* APX zero-upper selector. */
    const char *original_text; /* Borrowed source line, intact during encoding. */
} xc_instruction;

#define XC_IS_VB(ctx) ((ctx)->processor == XXASM_PROCESSOR_VB5PCODE || (ctx)->processor == XXASM_PROCESSOR_VB6PCODE)
int xc_encode_vbpcode(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
#define XC_IS_VBA(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80001000))
int xc_encode_vbapcode(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_vbapcode_processor_valid(xc_context *ctx);
#define XC_IS_XLM(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80002000))
int xc_encode_xlm(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_xlm_processor_valid(xc_context *ctx);
#define XC_IS_IFR(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8001F000))
int xc_encode_ifr(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_ifr_processor_valid(xc_context *ctx);
#define XC_IS_FCODE(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8001E000))
int xc_encode_fcode(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_fcode_processor_valid(xc_context *ctx);
#define XC_IS_AML(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8001D000))
int xc_encode_aml(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_aml_processor_valid(xc_context *ctx);
#define XC_IS_ZMACHINE(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8001A000))
int xc_encode_zmachine(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_zmachine_processor_valid(xc_context *ctx);
#define XC_IS_TRUETYPE(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80010000))
int xc_encode_truetype(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_truetype_processor_valid(xc_context *ctx);
#define XC_IS_TCL(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80009000))
int xc_encode_tcl(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_tcl_processor_valid(xc_context *ctx);
#define XC_IS_SPIRV(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80012000))
int xc_encode_spirv(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_spirv_processor_valid(xc_context *ctx);
void xc_spirv_reset(xc_context *ctx);
void xc_spirv_release(xc_context *ctx);
#define XC_IS_SPIDERMONKEY(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8000C000))
int xc_encode_spidermonkey(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_spidermonkey_processor_valid(xc_context *ctx);
#define XC_IS_SBPF(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80019000))
int xc_encode_sbpf(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_sbpf_processor_valid(xc_context *ctx);
#define XC_IS_PICKLE(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8000F000))
int xc_encode_pickle(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_pickle_processor_valid(xc_context *ctx);
#define XC_IS_NEKO(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80008000))
int xc_encode_neko(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_neko_processor_valid(xc_context *ctx);
#define XC_IS_MOVE(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80018000))
int xc_encode_move(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_move_processor_valid(xc_context *ctx);
#define XC_IS_LUAU(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80003000))
int xc_encode_luau(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_luau_processor_valid(xc_context *ctx);
#define XC_IS_LLVMBC(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80013000))
int xc_encode_llvmbc(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_llvmbc_processor_valid(xc_context *ctx);
#define XC_IS_LINGO(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80015000))
int xc_encode_lingo(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_lingo_processor_valid(xc_context *ctx);
#define XC_IS_JSC(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8000D000))
int xc_encode_jsc(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_jsc_processor_valid(xc_context *ctx);
#define XC_IS_JAVACARD(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80005000))
int xc_encode_javacard(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_javacard_processor_valid(xc_context *ctx);
#define XC_IS_HASHLINK(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80007000))
int xc_encode_hashlink(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_hashlink_processor_valid(xc_context *ctx);
#define XC_IS_HARBOUR(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80004000))
int xc_encode_harbour(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_harbour_processor_valid(xc_context *ctx);
#define XC_IS_GLULX(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8001B000))
int xc_encode_glulx(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_glulx_processor_valid(xc_context *ctx);
#define XC_IS_GAMEMAKER(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8001C000))
int xc_encode_gamemaker(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_gamemaker_processor_valid(xc_context *ctx);
#define XC_IS_FAS(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80014000))
int xc_encode_fas(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_fas_processor_valid(xc_context *ctx);
#define XC_IS_ELC(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8000B000))
int xc_encode_elc(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_elc_processor_valid(xc_context *ctx);
#define XC_IS_DART(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8000E000))
int xc_encode_dart(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_dart_processor_valid(xc_context *ctx);
#define XC_IS_CFF(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80011000))
int xc_encode_cff(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_cff_processor_valid(xc_context *ctx);
#define XC_IS_CBPF(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80016000))
int xc_encode_cbpf(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_cbpf_processor_valid(xc_context *ctx);
#define XC_IS_BTCSCRIPT(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80017000))
int xc_encode_btcscript(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_btcscript_processor_valid(xc_context *ctx);
#define XC_IS_ANGELSCRIPT(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x8000A000))
int xc_encode_angelscript(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_angelscript_processor_valid(xc_context *ctx);
#define XC_IS_AMX(ctx) (((ctx)->processor & UINT32_C(0xFFFFF000)) == UINT32_C(0x80006000))
int xc_encode_amx(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size);
int xc_amx_processor_valid(xc_context *ctx);
int xc_vb_target(xc_context *ctx, const char *text, uint64_t *value);
int xc_ia64_processor_valid(xc_context *ctx);
int xc_ia64_is_code(const char *text);
void xc_ia64_reset(xc_context *ctx);
int xc_ia64_directive(xc_context *ctx, const char *name, char *text);
int xc_ia64_run(xc_context *ctx, xc_line *lines, size_t count, size_t *used);
int xc_ia64_patch_stop(xc_context *ctx);
void xc_ia64_bind_prefix(xc_context *ctx, xc_line *first, uint64_t start);
int xc_ia64_entry_label(xc_context *ctx, xc_line *first, uint64_t start);
int xc_append(xc_context *ctx, const void *bytes, size_t size);
void xc_bind_symbol(xc_context *ctx, size_t index, uint64_t value);
/* Does the source declare a symbol of this name anywhere? */
int xc_symbol_declared(xc_context *ctx, const char *name);
int xc_error(xc_context *ctx, const char *format, ...);
int xc_eval(xc_context *ctx, const char *text, uint64_t *value);
int xc_emit(xc_context *ctx, uint64_t value, unsigned size);
int xc_equal(const char *left, const char *right);
char *xc_trim(char *text);
/* Splits top-level commas, respecting strings and []/()/{}, in place.
 * Returns -1 on unbalanced syntax or too many operands. */
int xc_split(char *text, char **parts, size_t capacity);
/* Last matching delimiter outside quoted strings, or NULL. */
const char *xc_last_unquoted(const char *text, const char *delimiters);
/* Range checks should be deferred while !ctx->final for unresolved layout. */
int xc_x86_decode_flags(const xc_context *ctx, cdisasm_decode_flags *flags);
int xc_encode_x86(xc_context *ctx, const xc_instruction *instruction);
int xc_thumb_predicate(xc_context *ctx, xc_instruction *instruction);
int xc_encode_arm(xc_context *ctx, const xc_instruction *instruction);
/* Optional native catalog encoders: 1 success, -1 no matching form,
 * 0 malformed input/error. A -1 result must not leave an error behind. */
int xc_encode_x86_extra(xc_context *ctx, const xc_instruction *instruction);
int xc_encode_arm_extra(xc_context *ctx, const xc_instruction *instruction);
/* MIPS catalog encoder; every result is decoded and checked by cdisasm. */
int xc_encode_mips(xc_context *ctx, const xc_instruction *instruction);
int xc_mips_processor_valid(xc_context *ctx);
void xc_mips_release(xc_context *ctx);
/* Directive `family NAME, ...` (add) or `nofamily NAME, ...` (remove). */
int xc_mips_family_directive(xc_context *ctx, char *text, bool add);
int xc_encode_ppc(xc_context *ctx, const xc_instruction *instruction);
int xc_ppc_processor_valid(xc_context *ctx);
int xc_encode_m680x(xc_context *ctx, const xc_instruction *instruction);
int xc_m680x_processor_valid(xc_context *ctx);
int xc_m680x_directive(xc_context *ctx, const char *word, const char *text);
int xc_encode_z80(xc_context *ctx, const xc_instruction *instruction);
int xc_z80_processor_valid(xc_context *ctx);
int xc_z80_directive(xc_context *ctx, const char *word, const char *text);
int xc_encode_xgate(xc_context *ctx, const xc_instruction *instruction);
int xc_xgate_processor_valid(xc_context *ctx);
int xc_encode_tic6x(xc_context *ctx, const char *word, const char *text);
int xc_tic6x_processor_valid(xc_context *ctx);
void xc_tic6x_reset(xc_context *ctx);
int xc_tic6x_finish(xc_context *ctx);
int xc_tic6x_set_parallel(xc_context *ctx, size_t back);
int xc_tic6x_set_high_half(xc_context *ctx, uint16_t bits);
int xc_encode_tic54x(xc_context *ctx, const char *word, const char *text);
int xc_tic54x_processor_valid(xc_context *ctx);
int xc_encode_tic4x(xc_context *ctx, const char *word, const char *text);
int xc_tic4x_processor_valid(xc_context *ctx);
int xc_encode_s12z(xc_context *ctx, const xc_instruction *instruction);
int xc_s12z_processor_valid(xc_context *ctx);
int xc_encode_or1k(xc_context *ctx, const char *word, const char *text);
int xc_or1k_processor_valid(xc_context *ctx);
int xc_encode_microblaze(xc_context *ctx, const char *word, const char *text);
int xc_microblaze_processor_valid(xc_context *ctx);
int xc_encode_m32c(xc_context *ctx, const char *word, const char *text);
int xc_m32c_processor_valid(xc_context *ctx);
int xc_encode_csky(xc_context *ctx, const char *word, const char *text);
int xc_csky_processor_valid(xc_context *ctx);
int xc_encode_arc(xc_context *ctx, const char *word, const char *text);
int xc_arc_processor_valid(xc_context *ctx);
int xc_encode_z8000(xc_context *ctx, const xc_instruction *instruction);
int xc_z8000_processor_valid(xc_context *ctx);
int xc_encode_xtensa(xc_context *ctx, const xc_instruction *instruction);
int xc_xtensa_processor_valid(xc_context *ctx);
int xc_encode_xcore(xc_context *ctx, const char *mnemonic, const char *operands);
int xc_xcore_processor_valid(xc_context *ctx);
int xc_encode_ve(xc_context *ctx, const char *mnemonic, const char *operands);
int xc_ve_processor_valid(xc_context *ctx);
int xc_encode_vax(xc_context *ctx, const xc_instruction *instruction);
int xc_vax_processor_valid(xc_context *ctx);
int xc_encode_v850(xc_context *ctx, const char *word, const char *text);
int xc_v850_processor_valid(xc_context *ctx);
int xc_encode_tricore(xc_context *ctx, const char *mnemonic, const char *text);
int xc_tricore_processor_valid(xc_context *ctx);
int xc_encode_sparc(xc_context *ctx, const xc_instruction *instruction);
int xc_sparc_processor_valid(xc_context *ctx);
int xc_sparc_register_directive(xc_context *ctx, const char *text);
int xc_sparc_data_size(xc_context *ctx, const char *word);
int xc_encode_sh(xc_context *ctx, const char *word, const char *text);
int xc_sh_processor_valid(xc_context *ctx);
int xc_encode_rx(xc_context *ctx, const char *word, const char *text);
int xc_rx_processor_valid(xc_context *ctx);
int xc_encode_rl78(xc_context *ctx, const char *word, const char *text);
int xc_rl78_processor_valid(xc_context *ctx);
int xc_encode_pdp11(xc_context *ctx, const xc_instruction *instruction);
int xc_pdp11_processor_valid(xc_context *ctx);
int xc_encode_ns32k(xc_context *ctx, const xc_instruction *instruction);
int xc_ns32k_processor_valid(xc_context *ctx);
int xc_encode_msp430(xc_context *ctx, const xc_instruction *instruction);
int xc_msp430_processor_valid(xc_context *ctx);
int xc_encode_mcs51(xc_context *ctx, const xc_instruction *instruction);
int xc_mcs51_processor_valid(xc_context *ctx);
int xc_encode_m32r(xc_context *ctx, const char *word, const char *text);
int xc_m32r_processor_valid(xc_context *ctx);
int xc_encode_lanai(xc_context *ctx, const xc_instruction *instruction);
int xc_lanai_processor_valid(xc_context *ctx);
int xc_encode_hppa(xc_context *ctx, const char *word, const char *text);
int xc_hppa_processor_valid(xc_context *ctx);
int xc_hexagon_statement(xc_context *ctx, const char *word, const char *rest);
int xc_hexagon_processor_valid(xc_context *ctx);
int xc_hexagon_finish(xc_context *ctx);
void xc_hexagon_reset(xc_context *ctx);
int xc_encode_h8300(xc_context *ctx, const char *word, const char *text);
int xc_h8300_processor_valid(xc_context *ctx);
int xc_encode_cris(xc_context *ctx, const char *word, const char *text);
int xc_cris_processor_valid(xc_context *ctx);
int xc_encode_avr(xc_context *ctx, const xc_instruction *instruction);
int xc_avr_processor_valid(xc_context *ctx);
int xc_encode_amdgpu(xc_context *ctx, const char *mnemonic, const char *operands);
int xc_amdgpu_processor_valid(xc_context *ctx);
int xc_encode_alpha(xc_context *ctx, const xc_instruction *instruction);
int xc_alpha_processor_valid(xc_context *ctx);
int xc_encode_loongarch(xc_context *ctx, const xc_instruction *instruction);
int xc_loongarch_processor_valid(xc_context *ctx);
int xc_encode_s390x(xc_context *ctx, const xc_instruction *instruction);
int xc_s390x_processor_valid(xc_context *ctx);
int xc_s390x_machine(xc_context *ctx, char *text);
int xc_s390x_statement(xc_context *ctx, char *word, char *text);
int xc_encode_riscv(xc_context *ctx, const xc_instruction *instruction);
int xc_riscv_processor_valid(xc_context *ctx);
int xc_riscv_option(xc_context *ctx, char *text);
void xc_riscv_reset(xc_context *ctx);
int xc_encode_mos65xx(xc_context *ctx, const xc_instruction *instruction);
int xc_mos65xx_processor_valid(xc_context *ctx);
int xc_mos65xx_directive(xc_context *ctx, const char *word, const char *text);
int xc_encode_spu(xc_context *ctx, const xc_instruction *instruction);
int xc_spu_processor_valid(xc_context *ctx);
int xc_spu_option(xc_context *ctx, const char *option, const char *value);
int xc_encode_m68k(xc_context *ctx, const xc_instruction *instruction);
int xc_m68k_processor_valid(xc_context *ctx);
int xc_m68k_option(xc_context *ctx, const char *option, bool enable);
void xc_llvmbc_reset(xc_context *ctx);
int xc_llvmbc_finish(xc_context *ctx);
void xc_llvmbc_release(xc_context *ctx);
#endif
