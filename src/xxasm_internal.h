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
/* Range checks should be deferred while !ctx->final for unresolved layout. */
int xc_x86_decode_flags(const xc_context *ctx, cdisasm_decode_flags *flags);
int xc_encode_x86(xc_context *ctx, const xc_instruction *instruction);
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
int xc_encode_mos65xx(xc_context *ctx, const xc_instruction *instruction);
int xc_mos65xx_processor_valid(xc_context *ctx);
int xc_mos65xx_directive(xc_context *ctx, const char *word, const char *text);
int xc_encode_spu(xc_context *ctx, const xc_instruction *instruction);
int xc_spu_processor_valid(xc_context *ctx);
int xc_spu_option(xc_context *ctx, const char *option, const char *value);
int xc_encode_m68k(xc_context *ctx, const xc_instruction *instruction);
int xc_m68k_processor_valid(xc_context *ctx);
int xc_m68k_option(xc_context *ctx, const char *option, bool enable);
#endif
