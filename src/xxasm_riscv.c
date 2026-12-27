/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* RISC-V encoder.
 *
 * There is no instruction catalog of its own: the encoder walks cdisasm's
 * generated form table (cdisasm_riscv_forms()), scatters the operand values
 * into the form's bit segments, and accepts a candidate only when cdisasm
 * decodes it back to the same instruction with the same operand values
 * under the selected extensions. Syntax is GNU's ("addi a0,a1,-1",
 * "lw a0,8(sp)", "vadd.vv v1,v2,v3,v0.t", "vsetvli t0,a0,e32,m2,ta,ma").
 * Branch and jump operands are target addresses. The pseudo-instructions of
 * the Unprivileged ISA (li, la, mv, j, call, ret, csrr, ...) expand to
 * their base instructions, and with Zca a 32-bit instruction is emitted in
 * its compressed form when one exists (`.option norvc` disables this), the
 * shortest verified encoding not shorter than the previous pass. */
#include "xxasm_internal.h"
#include "xxasm_float.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_RISCV

#include <cdisasm/cdisasm_riscv.h>

#define XR_TEXT 160

enum { XR_NONE, XR_X, XR_F, XR_V, XR_IMM, XR_MEM, XR_BASE, XR_NAME, XR_MASK, XR_VTYPE };

typedef struct xr_operand {
    int kind;
    int reg;         /* X/F/V/BASE register */
    uint64_t value;  /* IMM/MEM value, VTYPE */
    bool unresolved;
    bool has_offset; /* MEM: written offset (else 0) */
    char name[24];   /* Special spelling, retained also for declared IMM symbols. */
    char text[XR_TEXT];
} xr_operand;

static const char *const xr_x_abi[32] = {"zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1", "a2", "a3", "a4", "a5",
                                         "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};
static const char *const xr_f_abi[32] = {"ft0", "ft1", "ft2", "ft3", "ft4", "ft5", "ft6", "ft7", "fs0", "fs1", "fa0",
                                         "fa1", "fa2", "fa3", "fa4", "fa5", "fa6", "fa7", "fs2", "fs3", "fs4", "fs5",
                                         "fs6", "fs7", "fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11"};

static void xr_lower(char *text)
{
    for (; *text; ++text) *text = (char)tolower((unsigned char)*text);
}

static void xr_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static int xr_register(const char *token, int *reg)
{
    char t[16];
    int i;
    if (strlen(token) >= sizeof(t)) return XR_NONE;
    xr_copy(t, sizeof(t), token);
    xr_lower(t);
    if ((t[0] == 'x' || t[0] == 'f' || t[0] == 'v') && isdigit((unsigned char)t[1])) {
        char *end;
        long n = strtol(t + 1, &end, 10);
        if (!*end && n >= 0 && n < 32 && (t[1] != '0' || !t[2])) {
            *reg = (int)n;
            return t[0] == 'x' ? XR_X : t[0] == 'f' ? XR_F : XR_V;
        }
    }
    if (!strcmp(t, "fp")) return *reg = 8, XR_X;
    for (i = 0; i < 32; ++i) {
        if (!strcmp(t, xr_x_abi[i])) return *reg = i, XR_X;
        if (!strcmp(t, xr_f_abi[i])) return *reg = i, XR_F;
    }
    return XR_NONE;
}

static int xr_eval(xc_context *ctx, const char *text, uint64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    int ok;
    ctx->unresolved = false;
    ok = xc_eval(ctx, text, value);
    *unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    return ok;
}

/* %hi(expr) / %lo(expr) relocation operators. */
static int xr_value(xc_context *ctx, const char *text, uint64_t *value, bool *unresolved)
{
    char inner[XR_TEXT];
    size_t n = strlen(text);
    if ((!strncmp(text, "%hi(", 4) || !strncmp(text, "%lo(", 4)) && n > 5 && text[n - 1] == ')') {
        uint64_t v;
        xr_copy(inner, sizeof(inner), text + 4);
        inner[strlen(inner) - 1] = 0;
        if (!xr_eval(ctx, inner, &v, unresolved)) return 0;
        if (text[1] == 'h') *value = ((v + 0x800u) >> 12) & 0xfffffu;
        else *value = (uint64_t)(((int64_t)(v << 52)) >> 52);
        return 1;
    }
    return xr_eval(ctx, text, value, unresolved);
}

static int xr_csr_number(const char *name, uint32_t xlen);
static int xr_fence_set(const char *name);
static int xr_rounding(const char *name);
static int xr_fli(const char *name);

/* Operand words that are names, not expressions. */
static bool xr_is_name(const char *t)
{
    static const char *const vtype[] = {"e8", "e16", "e32", "e64", "m1", "m2", "m4", "m8", "mf2", "mf4", "mf8", "ta", "tu", "ma", "mu"};
    size_t i;
    for (i = 0; i < sizeof(vtype) / sizeof(vtype[0]); ++i)
        if (!strcmp(t, vtype[i])) return true;
    if (xr_rounding(t) >= 0) return true;
    if (strspn(t, "iorw") == strlen(t) && xr_fence_set(t) > 0) return true;
    if ((strchr(t, '.') || !strcmp(t, "min") || !strcmp(t, "inf") || !strcmp(t, "nan")) && xr_fli(t) >= 0) return true;
    return xr_csr_number(t, 64) >= 0 || xr_csr_number(t, 32) >= 0;
}

static int xr_parse(xc_context *ctx, const char *source, xr_operand *op)
{
    char text[XR_TEXT];
    size_t n;
    int reg, kind;
    memset(op, 0, sizeof(*op));
    if (strlen(source) >= sizeof(text)) return xc_error(ctx, "RISC-V operand too long");
    xr_copy(text, sizeof(text), source);
    xr_copy(op->text, sizeof(op->text), xc_trim(text));
    xr_copy(text, sizeof(text), op->text);
    n = strlen(text);
    if (!n) return xc_error(ctx, "empty operand");
    kind = xr_register(text, &reg);
    if (kind != XR_NONE) {
        op->kind = kind;
        op->reg = reg;
        return 1;
    }
    {
        char lower[XR_TEXT];
        xr_copy(lower, sizeof(lower), text);
        xr_lower(lower);
        if (!strcmp(lower, "v0.t")) return op->kind = XR_MASK, 1;
    }
    if (text[n - 1] == ')') {
        /* offset(reg) or (reg) */
        char *open = strrchr(text, '(');
        if (open) {
            char inner[XR_TEXT];
            xr_copy(inner, sizeof(inner), open + 1);
            inner[strlen(inner) - 1] = 0;
            if (xr_register(xc_trim(inner), &reg) == XR_X) {
                *open = 0;
                op->reg = reg;
                if (!*xc_trim(text)) {
                    op->kind = XR_BASE;
                    return 1;
                }
                op->kind = XR_MEM;
                op->has_offset = true;
                return xr_value(ctx, xc_trim(text), &op->value, &op->unresolved);
            }
        }
    }
    {
        /* Names: CSRs, rounding modes, fence sets, fli constants, vtype parts. */
        char lower[XR_TEXT];
        xr_copy(lower, sizeof(lower), text);
        xr_lower(lower);
        if (strlen(lower) < sizeof(op->name) && xr_is_name(lower)) {
            xr_copy(op->name, sizeof(op->name), lower);
            /* A word can name both a source symbol and a special operand.
             * Keep both interpretations until the form supplies its role. */
            if (xc_symbol_declared(ctx, op->text)) {
                op->kind = XR_IMM;
                return xr_value(ctx, op->text, &op->value, &op->unresolved);
            }
            op->kind = XR_NAME;
            return 1;
        }
    }
    op->kind = XR_IMM;
    return xr_value(ctx, text, &op->value, &op->unresolved);
}

/* ---- features ------------------------------------------------------------------ */

static void xr_features(const xc_context *ctx, cdisasm_riscv_features *features)
{
    unsigned w;
    if (!cdisasm_riscv_cpu_features(ctx->processor, features)) memset(features, 0, sizeof(*features));
    for (w = 0; w < CDISASM_RISCV_FEATURE_WORDS; ++w) {
        features->bits[w] |= ctx->riscv_features_add[w];
        features->bits[w] &= ~ctx->riscv_features_remove[w];
    }
}

static int xr_has(const cdisasm_riscv_features *features, const char *name)
{
    int bit = cdisasm_riscv_feature_from_name(name);
    return bit >= 0 && ((features->bits[bit / 64] >> (bit % 64)) & 1u);
}

static int xr_rv64(const cdisasm_riscv_features *features)
{
    return xr_has(features, "rv64");
}

/* ---- encoding ------------------------------------------------------------------ */

static unsigned xr_bits(const cdisasm_riscv_form_operand *spec)
{
    unsigned i, bits = spec->shift;
    for (i = 0; i < spec->segment_count; ++i) bits += spec->segment[i].width;
    return bits;
}

/* Scatters `value` (already shifted right by spec->shift) into the word. */
static void xr_scatter(uint32_t *word, const cdisasm_riscv_form_operand *spec, uint64_t value)
{
    unsigned i, remaining = xr_bits(spec) - spec->shift;
    for (i = 0; i < spec->segment_count; ++i) {
        unsigned width = spec->segment[i].width;
        uint32_t part, mask = ((UINT32_C(1) << width) - 1u);
        remaining -= width;
        part = (uint32_t)(value >> remaining) & mask;
        *word = (*word & ~(mask << spec->segment[i].lsb)) | (part << spec->segment[i].lsb);
    }
}

static bool xr_fits_signed(int64_t value, unsigned bits)
{
    int64_t limit = (int64_t)1 << (bits - 1);
    return bits >= 64 || (value >= -limit && value < limit);
}

static bool xr_fits_unsigned(uint64_t value, unsigned bits)
{
    return bits >= 64 || value < (UINT64_C(1) << bits);
}

/* Immediate into an operand; 0 when it does not fit. */
static int xr_put_immediate(uint32_t *word, const cdisasm_riscv_form_operand *spec, int64_t value, bool is_signed, bool unresolved)
{
    unsigned bits = xr_bits(spec);
    if (unresolved) value = 0;
    if (spec->shift && (value & ((INT64_C(1) << spec->shift) - 1))) return 0;
    if (is_signed ? !xr_fits_signed(value, bits) : (value < 0 || !xr_fits_unsigned((uint64_t)value, bits))) return 0;
    xr_scatter(word, spec, (uint64_t)value >> spec->shift);
    return 1;
}

/* CSR name -> number, from cdisasm's table (no shared cache: reentrant). */
static int xr_csr_number(const char *name, uint32_t xlen)
{
    return cdisasm_riscv_csr_from_name(name, xlen);
}

static int xr_fence_set(const char *name)
{
    int value = 0;
    if (!strcmp(name, "0")) return 0;
    for (; *name; ++name) {
        int bit = *name == 'i' ? 8 : *name == 'o' ? 4 : *name == 'r' ? 2 : *name == 'w' ? 1 : -1;
        if (bit < 0 || (value & bit)) return -1;
        value |= bit;
    }
    return value ? value : -1;
}

static int xr_rounding(const char *name)
{
    static const char *const modes[8] = {"rne", "rtz", "rdn", "rup", "rmm", NULL, NULL, "dyn"};
    int i;
    for (i = 0; i < 8; ++i)
        if (modes[i] && !strcmp(name, modes[i])) return i;
    return -1;
}

static int xr_fli(const char *name)
{
    static const char *const values[32] = {"-1.0", "min", "1.52587890625e-05", "3.0517578125e-05", "0.00390625", "0.0078125", "0.0625", "0.125",
                                           "0.25", "0.3125", "0.375", "0.4375", "0.5", "0.625", "0.75", "0.875",
                                           "1.0", "1.25", "1.5", "1.75", "2.0", "2.5", "3.0", "4.0",
                                           "8.0", "16.0", "128.0", "256.0", "32768.0", "65536.0", "inf", "nan"};
    int i;
    char *end;
    double v = xc_strtod_c(name, &end);
    for (i = 0; i < 32; ++i)
        if (!strcmp(name, values[i])) return i;
    if (end != name && !*end)
        for (i = 0; i < 32; ++i)
            if (i != 1 && i < 30 && xc_strtod_c(values[i], NULL) == v) return i;
    return -1;
}

typedef struct xr_build {
    uint32_t word;
    uint64_t address;
    uint32_t xlen;
} xr_build;

/* One source operand into form operand `spec`: 1 ok, 0 does not fit. */
static int xr_encode_operand(xc_context *ctx, xr_build *b, const cdisasm_riscv_form_operand *spec, const xr_operand *op)
{
    uint64_t v = op->value;
    switch (spec->kind) {
        case CDISASM_RISCV_OP_X: case CDISASM_RISCV_OP_XP:
            if (op->kind != XR_X) return 0;
            xr_scatter(&b->word, spec, (uint64_t)op->reg);
            return 1;
        case CDISASM_RISCV_OP_XC:
            if (op->kind != XR_X || op->reg < 8 || op->reg > 15) return 0;
            xr_scatter(&b->word, spec, (uint64_t)(op->reg - 8));
            return 1;
        case CDISASM_RISCV_OP_F:
            if (op->kind != XR_F) return 0;
            xr_scatter(&b->word, spec, (uint64_t)op->reg);
            return 1;
        case CDISASM_RISCV_OP_FC:
            if (op->kind != XR_F || op->reg < 8 || op->reg > 15) return 0;
            xr_scatter(&b->word, spec, (uint64_t)(op->reg - 8));
            return 1;
        case CDISASM_RISCV_OP_V:
            if (op->kind != XR_V) return 0;
            xr_scatter(&b->word, spec, (uint64_t)op->reg);
            return 1;
        case CDISASM_RISCV_OP_V0: return op->kind == XR_V && op->reg == 0;
        case CDISASM_RISCV_OP_BASE: case CDISASM_RISCV_OP_BASEC: case CDISASM_RISCV_OP_BASESP:
            if (op->kind != XR_BASE) return 0;
            if (spec->kind == CDISASM_RISCV_OP_BASESP) return op->reg == 2;
            if (spec->kind == CDISASM_RISCV_OP_BASEC) {
                if (op->reg < 8 || op->reg > 15) return 0;
                xr_scatter(&b->word, spec, (uint64_t)(op->reg - 8));
                return 1;
            }
            xr_scatter(&b->word, spec, (uint64_t)op->reg);
            return 1;
        case CDISASM_RISCV_OP_LIT: {
            static const int regs[6] = {2, -1, 0, 0, 1, 5};
            if (spec->aux == CDISASM_RISCV_LIT_RTZ) return !strcmp(op->name, "rtz");
            if (spec->aux < 6 && regs[spec->aux] >= 0) return (op->kind == XR_X || op->kind == XR_V) && op->reg == regs[spec->aux];
            return 0;
        }
        case CDISASM_RISCV_OP_MEM:
            if (op->kind != XR_MEM && op->kind != XR_IMM) return 0;
            return xr_put_immediate(&b->word, spec, (int64_t)v, spec->aux == 0, op->unresolved);
        case CDISASM_RISCV_OP_SIMM: case CDISASM_RISCV_OP_SIMM5:
            if (op->kind != XR_IMM) return 0;
            return xr_put_immediate(&b->word, spec, (int64_t)v, true, op->unresolved);
        case CDISASM_RISCV_OP_NZSIMM:
            if (op->kind != XR_IMM || (!op->unresolved && !v)) return 0;
            return xr_put_immediate(&b->word, spec, op->unresolved ? (int64_t)1 << spec->shift : (int64_t)v, true, false);
        case CDISASM_RISCV_OP_UIMM: case CDISASM_RISCV_OP_UIMM5: case CDISASM_RISCV_OP_ZIMM:
            if (op->kind != XR_IMM) return 0;
            return xr_put_immediate(&b->word, spec, (int64_t)v, false, op->unresolved);
        case CDISASM_RISCV_OP_NZUIMM:
            if (op->kind != XR_IMM || (!op->unresolved && !v)) return 0;
            return xr_put_immediate(&b->word, spec, op->unresolved ? (int64_t)1 << spec->shift : (int64_t)v, false, false);
        case CDISASM_RISCV_OP_HI:
            if (op->kind != XR_IMM) return 0;
            if (op->unresolved) v = 0;
            if (v > 0xfffffu) return 0;
            xr_scatter(&b->word, spec, v);
            return 1;
        case CDISASM_RISCV_OP_CHI: {
            int64_t s;
            if (op->kind != XR_IMM) return 0;
            if (op->unresolved) v = 1;
            s = (int64_t)(((int64_t)(v << 44)) >> 44); /* 20-bit value, sign-extended */
            if (v > 0xfffffu || !s || s < -32 || s > 31) return 0;
            xr_scatter(&b->word, spec, (uint64_t)s & 0x3fu);
            return 1;
        }
        case CDISASM_RISCV_OP_TARGET: {
            int64_t offset;
            if (op->kind != XR_IMM) return 0;
            offset = op->unresolved ? 0 : (int64_t)(v - b->address);
            if (b->xlen == 32) offset = (int64_t)(int32_t)(uint32_t)offset;
            return xr_put_immediate(&b->word, spec, offset, true, false);
        }
        case CDISASM_RISCV_OP_CSR: {
            int code = op->name[0] ? xr_csr_number(op->name, b->xlen) : -1;
            if (code < 0 && op->kind == XR_IMM) {
                if (!op->unresolved && op->value > 0xfff) return 0;
                code = op->unresolved ? 0 : (int)op->value;
            }
            if (code < 0 || code > 0xfff) return 0;
            xr_scatter(&b->word, spec, (uint64_t)code);
            return 1;
        }
        case CDISASM_RISCV_OP_RM: {
            int mode = op->name[0] ? xr_rounding(op->name) : -1;
            if (mode < 0) return 0;
            xr_scatter(&b->word, spec, (uint64_t)mode);
            return 1;
        }
        case CDISASM_RISCV_OP_FENCE: {
            int set = op->name[0] ? xr_fence_set(op->name) : -1;
            if (set < 0 && op->kind == XR_IMM && !op->value) set = 0;
            if (set < 0) return 0;
            xr_scatter(&b->word, spec, (uint64_t)set);
            return 1;
        }
        case CDISASM_RISCV_OP_FLI: {
            int index = op->name[0] ? xr_fli(op->name) : -1;
            if (index < 0) return 0;
            xr_scatter(&b->word, spec, (uint64_t)index);
            return 1;
        }
        case CDISASM_RISCV_OP_VM:
            if (op->kind != XR_MASK) return 0;
            xr_scatter(&b->word, spec, 0);
            return 1;
        case CDISASM_RISCV_OP_VTYPEI:
            if (op->kind != XR_VTYPE && op->kind != XR_IMM) return 0;
            if (!xr_fits_unsigned(op->value, xr_bits(spec))) return 0;
            xr_scatter(&b->word, spec, op->value);
            return 1;
        default: (void)ctx; return 0;
    }
}

/* Defaults for operands the source may omit: dyn rounding, no mask. */
static int xr_optional(const cdisasm_riscv_form_operand *spec, xr_build *b)
{
    if (spec->kind == CDISASM_RISCV_OP_RM) return xr_scatter(&b->word, spec, 7), 1;
    if (spec->kind == CDISASM_RISCV_OP_VM) return xr_scatter(&b->word, spec, 1), 1;
    return 0;
}

static bool xr_same(const xr_operand *op, const cdisasm_riscv_operand *d, uint64_t address, uint32_t xlen)
{
    switch (d->type) {
        case CDISASM_RISCV_OP_X: case CDISASM_RISCV_OP_XC: case CDISASM_RISCV_OP_XP: return op->kind == XR_X && op->reg == d->reg;
        case CDISASM_RISCV_OP_F: case CDISASM_RISCV_OP_FC: return op->kind == XR_F && op->reg == d->reg;
        case CDISASM_RISCV_OP_V: return op->kind == XR_V && op->reg == d->reg;
        case CDISASM_RISCV_OP_BASE: case CDISASM_RISCV_OP_BASEC: case CDISASM_RISCV_OP_BASESP: return op->kind == XR_BASE && op->reg == d->reg;
        case CDISASM_RISCV_OP_TARGET:
            return op->unresolved || ((op->value - address) & (xlen == 32 ? UINT64_C(0xffffffff) : UINT64_MAX)) ==
                                         ((uint64_t)d->imm & (xlen == 32 ? UINT64_C(0xffffffff) : UINT64_MAX));
        case CDISASM_RISCV_OP_SIMM: case CDISASM_RISCV_OP_UIMM: case CDISASM_RISCV_OP_NZSIMM: case CDISASM_RISCV_OP_NZUIMM: case CDISASM_RISCV_OP_ZIMM:
        case CDISASM_RISCV_OP_SIMM5: case CDISASM_RISCV_OP_UIMM5: case CDISASM_RISCV_OP_MEM: case CDISASM_RISCV_OP_HI: case CDISASM_RISCV_OP_CHI:
            return op->unresolved || (uint64_t)d->imm == op->value || (d->type == CDISASM_RISCV_OP_MEM && op->kind == XR_BASE && !d->imm);
        default: return true;
    }
}

/* Tries form `form` with the source operands; 1 with *word set. */
static int xr_try(xc_context *ctx, uint32_t index, const cdisasm_riscv_form *form, const xr_operand *ops, size_t count,
                  const cdisasm_riscv_features *features, uint32_t *word)
{
    xr_build b;
    unsigned i;
    size_t k = 0;
    cdisasm_riscv_instruction decoded;
    uint8_t bytes[4];
    const xr_operand *mapped[CDISASM_RISCV_MAX_OPERANDS] = {NULL};
    b.word = form->match;
    b.address = ctx->pc + ctx->size;
    b.xlen = xr_rv64(features) ? 64 : 32;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_riscv_form_operand *spec = &form->operand[i];
        /* Memory: "8(a0)" fills MEM and BASE; "(a0)" fills BASE with a zero offset. */
        if (spec->kind == CDISASM_RISCV_OP_MEM) {
            if (k < count && ops[k].kind == XR_MEM) {
                xr_operand base = ops[k];
                if (!xr_encode_operand(ctx, &b, spec, &ops[k])) return 0;
                mapped[i] = &ops[k];
                base.kind = XR_BASE;
                if (i + 1 >= form->operand_count || !xr_encode_operand(ctx, &b, &form->operand[i + 1], &base)) return 0;
                ++i;
                ++k;
                continue;
            }
            if (k < count && ops[k].kind == XR_BASE) {
                xr_operand zero;
                memset(&zero, 0, sizeof(zero));
                zero.kind = XR_IMM;
                if (!xr_encode_operand(ctx, &b, spec, &zero)) return 0;
                continue; /* BASE follows */
            }
            return 0;
        }
        if (k >= count) {
            if (!xr_optional(spec, &b)) return 0;
            continue;
        }
        if (!xr_encode_operand(ctx, &b, spec, &ops[k])) {
            if (xr_optional(spec, &b)) continue;
            return 0;
        }
        mapped[i] = &ops[k];
        ++k;
    }
    if (k != count) return 0;
    for (i = 0; i < form->constraint_count; ++i) {
        const cdisasm_riscv_constraint *c = &form->constraint[i];
        uint32_t field = (b.word >> c->lsb) & ((UINT32_C(1) << c->width) - 1u);
        if (c->not_equal ? field == c->value : field != c->value) return 0;
    }
    bytes[0] = (uint8_t)b.word, bytes[1] = (uint8_t)(b.word >> 8), bytes[2] = (uint8_t)(b.word >> 16), bytes[3] = (uint8_t)(b.word >> 24);
    if (cdisasm_riscv_decode_features(features, bytes, form->length, b.address, &decoded) != form->length) return 0;
    /* An overlay (lpad over auipc zero: a more specific form of the same bits) is
     * the same encoding; otherwise the decoded form must be this one with the
     * same operand values. */
    if (decoded.form_id != index) {
        const cdisasm_riscv_form *other = &cdisasm_riscv_forms()[decoded.form_id];
        if ((other->mask & form->mask) != form->mask || other->length != form->length) return 0;
    } else {
        for (i = 0; i < form->operand_count; ++i)
            if (mapped[i] && ctx->final && !xr_same(mapped[i], &decoded.operand[i], b.address, b.xlen)) return 0;
    }
    *word = b.word;
    return 1;
}

typedef struct xr_best {
    uint32_t word;
    unsigned length;
    bool found;
} xr_best;

static void xr_consider(xc_context *ctx, xr_best *best, uint32_t word, unsigned length)
{
    size_t minimum = ctx->previous_size;
    if (!best->found || (best->length < minimum ? length > best->length : (length >= minimum && length < best->length))) {
        best->word = word;
        best->length = length;
        best->found = true;
    }
}

/* Whether a form exists under `features` (all required, none excluded, one of `any`). */
static bool xr_form_available(const cdisasm_riscv_form *form, const cdisasm_riscv_features *features)
{
    unsigned w;
    bool any = false, hit = false;
    for (w = 0; w < CDISASM_RISCV_FEATURE_WORDS; ++w) {
        if ((form->features[w] & features->bits[w]) != form->features[w] || (form->excluded[w] & features->bits[w])) return false;
        if (form->any[w]) any = true, hit = hit || (form->any[w] & features->bits[w]) != 0;
    }
    return !any || hit;
}

static int xr_search(xc_context *ctx, const char *name, const xr_operand *ops, size_t count, const cdisasm_riscv_features *features, xr_best *best,
                     bool *named)
{
    const cdisasm_riscv_form *forms = cdisasm_riscv_forms();
    uint32_t total = cdisasm_riscv_form_count(), index;
    for (index = 0; index < total; ++index) {
        uint32_t word;
        if (strcmp(cdisasm_riscv_name(forms[index].name_id), name)) continue;
        *named = true;
        if (forms[index].length == 2 && !ctx->riscv_rvc && strncmp(name, "c.", 2)) continue;
        if (!xr_form_available(&forms[index], features)) continue;
        if (xr_try(ctx, index, &forms[index], ops, count, features, &word)) xr_consider(ctx, best, word, forms[index].length);
    }
    return 1;
}

/* Compressed equivalents of 32-bit instructions (the RVC expansion table of
 * the Unprivileged ISA, chapter 26): base mnemonic, compressed mnemonic and
 * the base operands the compressed operands come from ("0,0,1": rd = rs1). */
static const struct {
    const char *base;
    const char *compressed;
    const char *operands;
} xr_compressions[] = {
    {"addi", "c.addi4spn", "0,1,2"}, {"addi", "c.nop", "z,z,k0"}, {"addi", "c.addi", "0,0,1"}, {"addiw", "c.addiw", "0,0,1"},
    {"addi", "c.li", "0,z,1"}, {"addi", "c.addi16sp", "0,0,1"}, {"lui", "c.lui", "0,1"}, {"srli", "c.srli", "0,0,1"},
    {"srai", "c.srai", "0,0,1"}, {"andi", "c.andi", "0,0,1"}, {"sub", "c.sub", "0,0,1"}, {"xor", "c.xor", "0,0,1"},
    {"or", "c.or", "0,0,1"}, {"and", "c.and", "0,0,1"}, {"subw", "c.subw", "0,0,1"}, {"addw", "c.addw", "0,0,1"},
    {"mul", "c.mul", "0,0,1"}, {"jal", "c.j", "z,0"}, {"jal", "c.jal", "r,0"}, {"beq", "c.beqz", "0,z,1"},
    {"bne", "c.bnez", "0,z,1"}, {"slli", "c.slli", "0,0,1"}, {"jalr", "c.jr", "z,m,b0"}, {"jalr", "c.jalr", "r,m,b0"},
    {"add", "c.mv", "0,z,1"}, {"addi", "c.mv", "0,1,k0"}, {"add", "c.add", "0,0,1"}, {"ebreak", "c.ebreak", ""},
    {"andi", "c.zext.b", "0,0,k255"}, {"sext.b", "c.sext.b", "0,0"}, {"zext.h", "c.zext.h", "0,0"}, {"sext.h", "c.sext.h", "0,0"},
    {"add.uw", "c.zext.w", "0,0,z"}, {"xori", "c.not", "0,0,k-1"},
    {"lw", "c.lw", "0,1"}, {"ld", "c.ld", "0,1"}, {"flw", "c.flw", "0,1"}, {"fld", "c.fld", "0,1"},
    {"sw", "c.sw", "0,1"}, {"sd", "c.sd", "0,1"}, {"fsw", "c.fsw", "0,1"}, {"fsd", "c.fsd", "0,1"},
    {"lw", "c.lwsp", "0,1"}, {"ld", "c.ldsp", "0,1"}, {"flw", "c.flwsp", "0,1"}, {"fld", "c.fldsp", "0,1"},
    {"sw", "c.swsp", "0,1"}, {"sd", "c.sdsp", "0,1"}, {"fsw", "c.fswsp", "0,1"}, {"fsd", "c.fsdsp", "0,1"},
    {"lbu", "c.lbu", "0,1"}, {"lhu", "c.lhu", "0,1"}, {"lh", "c.lh", "0,1"}, {"sb", "c.sb", "0,1"}, {"sh", "c.sh", "0,1"},
};

static bool xr_same_operand(const xr_operand *a, const xr_operand *b)
{
    return a->kind == b->kind && a->reg == b->reg && a->value == b->value;
}

/* Builds the compressed operand list of `name` from the base operands; 0 when they do not match. */
static int xr_compress_operands(const char *pattern, const xr_operand *ops, size_t count, xr_operand *out, size_t *out_count)
{
    const char *p = pattern;
    size_t used = 0, n = 0;
    bool seen[8] = {false};
    const xr_operand *slot[8] = {NULL};
    while (*p) {
        size_t position = used++;
        if (position >= count) return 0;
        if (*p >= '0' && *p <= '9') {
            unsigned k = (unsigned)(*p - '0');
            if (seen[k]) {
                if (!xr_same_operand(slot[k], &ops[position])) return 0;
            } else {
                seen[k] = true;
                slot[k] = &ops[position];
                out[k] = ops[position];
                if (k + 1 > n) n = k + 1;
            }
            ++p;
        } else if (*p == 'z' || *p == 'r') {
            if (ops[position].kind != XR_X || ops[position].reg != (*p == 'z' ? 0 : 1)) return 0;
            ++p;
        } else if (*p == 'm') {
            /* jalr rd,0(rs1): offset 0 and base -> c.jr/c.jalr rs1 */
            if (ops[position].kind == XR_MEM) {
                if (ops[position].value || ops[position].unresolved) return 0;
            } else if (ops[position].kind != XR_BASE) {
                return 0;
            }
            p += 1;
            if (*p == ',') ++p;
            if (p[0] == 'b') {
                out[p[1] - '0'] = ops[position];
                out[p[1] - '0'].kind = XR_X;
                if ((size_t)(p[1] - '0') + 1 > n) n = (size_t)(p[1] - '0') + 1;
                p += 2;
            }
            continue;
        } else if (*p == 'k') {
            long long v = strtoll(p + 1, NULL, 10);
            if (ops[position].kind != XR_IMM || ops[position].unresolved || (int64_t)ops[position].value != v) return 0;
            ++p;
            while (*p == '-' || isdigit((unsigned char)*p)) ++p;
        } else {
            return 0;
        }
        if (*p == ',') ++p;
    }
    if (used != count) return 0;
    *out_count = n;
    return 1;
}

static int xr_encode_name(xc_context *ctx, const char *name, xr_operand *ops, size_t count, const cdisasm_riscv_features *features,
                          xr_best *best, bool *named)
{
    size_t i;
    if (!xr_search(ctx, name, ops, count, features, best, named)) return 0;
    if (ctx->riscv_rvc && xr_has(features, "zca"))
        for (i = 0; i < sizeof(xr_compressions) / sizeof(xr_compressions[0]); ++i) {
            xr_operand compressed[CDISASM_RISCV_MAX_OPERANDS];
            size_t n = 0;
            bool unused = false;
            if (strcmp(xr_compressions[i].base, name)) continue;
            memset(compressed, 0, sizeof(compressed));
            if (!xr_compress_operands(xr_compressions[i].operands, ops, count, compressed, &n)) continue;
            /* sp-relative forms name sp implicitly; addi4spn/addi16sp keep it as an operand. */
            if (!xr_search(ctx, xr_compressions[i].compressed, compressed, n, features, best, &unused)) return 0;
        }
    return 1;
}

/* ---- pseudo-instructions ------------------------------------------------------ */

/* name, operand count, expansion ($0.. are the source operands, ';' separates instructions). */
static const struct {
    const char *name;
    int count;
    const char *expansion;
} xr_pseudos[] = {
    {"nop", 0, "addi zero,zero,0"}, {"mv", 2, "addi $0,$1,0"}, {"not", 2, "xori $0,$1,-1"}, {"neg", 2, "sub $0,zero,$1"},
    {"negw", 2, "subw $0,zero,$1"}, {"sext.w", 2, "addiw $0,$1,0"}, {"seqz", 2, "sltiu $0,$1,1"}, {"snez", 2, "sltu $0,zero,$1"},
    {"sltz", 2, "slt $0,$1,zero"}, {"sgtz", 2, "slt $0,zero,$1"}, {"zext.b", 2, "andi $0,$1,255"}, {"zext.w", 2, "add.uw $0,$1,zero"},
    {"beqz", 2, "beq $0,zero,$1"}, {"bnez", 2, "bne $0,zero,$1"}, {"blez", 2, "bge zero,$0,$1"}, {"bgez", 2, "bge $0,zero,$1"},
    {"bltz", 2, "blt $0,zero,$1"}, {"bgtz", 2, "blt zero,$0,$1"}, {"bgt", 3, "blt $1,$0,$2"}, {"ble", 3, "bge $1,$0,$2"},
    {"bgtu", 3, "bltu $1,$0,$2"}, {"bleu", 3, "bgeu $1,$0,$2"}, {"j", 1, "jal zero,$0"}, {"jal", 1, "jal ra,$0"},
    {"jr", 1, "jalr zero,0($0)"}, {"jalr", 1, "jalr ra,0($0)"}, {"ret", 0, "jalr zero,0(ra)"},
    {"fence", 0, "fence iorw,iorw"}, {"unimp", 0, "csrrw zero,cycle,zero"},
    {"rdinstret", 1, "csrrs $0,instret,zero"}, {"rdcycle", 1, "csrrs $0,cycle,zero"}, {"rdtime", 1, "csrrs $0,time,zero"},
    {"rdinstreth", 1, "csrrs $0,instreth,zero"}, {"rdcycleh", 1, "csrrs $0,cycleh,zero"}, {"rdtimeh", 1, "csrrs $0,timeh,zero"},
    {"csrr", 2, "csrrs $0,$1,zero"}, {"csrw", 2, "csrrw zero,$0,$1"}, {"csrs", 2, "csrrs zero,$0,$1"}, {"csrc", 2, "csrrc zero,$0,$1"},
    {"csrwi", 2, "csrrwi zero,$0,$1"}, {"csrsi", 2, "csrrsi zero,$0,$1"}, {"csrci", 2, "csrrci zero,$0,$1"},
    {"frcsr", 1, "csrrs $0,fcsr,zero"}, {"fscsr", 2, "csrrw $0,fcsr,$1"}, {"fscsr", 1, "csrrw zero,fcsr,$0"},
    {"frrm", 1, "csrrs $0,frm,zero"}, {"fsrm", 2, "csrrw $0,frm,$1"}, {"fsrm", 1, "csrrw zero,frm,$0"},
    {"frflags", 1, "csrrs $0,fflags,zero"}, {"fsflags", 2, "csrrw $0,fflags,$1"}, {"fsflags", 1, "csrrw zero,fflags,$0"},
    {"fsrmi", 2, "csrrwi $0,frm,$1"}, {"fsrmi", 1, "csrrwi zero,frm,$0"}, {"fsflagsi", 2, "csrrwi $0,fflags,$1"}, {"fsflagsi", 1, "csrrwi zero,fflags,$0"},
    {"fmv.s", 2, "fsgnj.s $0,$1,$1"}, {"fabs.s", 2, "fsgnjx.s $0,$1,$1"}, {"fneg.s", 2, "fsgnjn.s $0,$1,$1"},
    {"fmv.d", 2, "fsgnj.d $0,$1,$1"}, {"fabs.d", 2, "fsgnjx.d $0,$1,$1"}, {"fneg.d", 2, "fsgnjn.d $0,$1,$1"},
    {"fmv.h", 2, "fsgnj.h $0,$1,$1"}, {"fabs.h", 2, "fsgnjx.h $0,$1,$1"}, {"fneg.h", 2, "fsgnjn.h $0,$1,$1"},
    {"fmv.q", 2, "fsgnj.q $0,$1,$1"}, {"fabs.q", 2, "fsgnjx.q $0,$1,$1"}, {"fneg.q", 2, "fsgnjn.q $0,$1,$1"},
    {"sfence.vma", 0, "sfence.vma zero,zero"}, {"sfence.vma", 1, "sfence.vma $0,zero"},
    {"hfence.vvma", 0, "hfence.vvma zero,zero"}, {"hfence.vvma", 1, "hfence.vvma $0,zero"},
    {"hfence.gvma", 0, "hfence.gvma zero,zero"}, {"hfence.gvma", 1, "hfence.gvma $0,zero"},
    {"vmmv.m", 2, "vmand.mm $0,$1,$1"}, {"vmnot.m", 2, "vmnand.mm $0,$1,$1"}, {"vmclr.m", 1, "vmxor.mm $0,$0,$0"}, {"vmset.m", 1, "vmxnor.mm $0,$0,$0"},
    {"vneg.v", 2, "vrsub.vx $0,$1,zero"}, {"vneg.v", 3, "vrsub.vx $0,$1,zero,$2"}, {"vnot.v", 2, "vxor.vi $0,$1,-1"}, {"vnot.v", 3, "vxor.vi $0,$1,-1,$2"},
    {"vwcvt.x.x.v", 2, "vwadd.vx $0,$1,zero"}, {"vwcvt.x.x.v", 3, "vwadd.vx $0,$1,zero,$2"},
    {"vwcvtu.x.x.v", 2, "vwaddu.vx $0,$1,zero"}, {"vwcvtu.x.x.v", 3, "vwaddu.vx $0,$1,zero,$2"},
    {"vncvt.x.x.w", 2, "vnsrl.wx $0,$1,zero"}, {"vncvt.x.x.w", 3, "vnsrl.wx $0,$1,zero,$2"},
    {"vfneg.v", 2, "vfsgnjn.vv $0,$1,$1"}, {"vfneg.v", 3, "vfsgnjn.vv $0,$1,$1,$2"}, {"vfabs.v", 2, "vfsgnjx.vv $0,$1,$1"}, {"vfabs.v", 3, "vfsgnjx.vv $0,$1,$1,$2"},
    {"vl1r.v", 2, "vl1re8.v $0,$1"}, {"vl2r.v", 2, "vl2re8.v $0,$1"}, {"vl4r.v", 2, "vl4re8.v $0,$1"}, {"vl8r.v", 2, "vl8re8.v $0,$1"},
};

static int xr_statement(xc_context *ctx, const char *mnemonic, xr_operand *ops, size_t count, int depth);

static int xr_expand(xc_context *ctx, const char *expansion, xr_operand *ops, size_t count, int depth)
{
    char text[512];
    const char *p = expansion;
    size_t n = 0;
    while (*p && n + 1 < sizeof(text)) {
        if (*p == '$' && isdigit((unsigned char)p[1])) {
            unsigned k = (unsigned)(p[1] - '0');
            const char *src = k < count ? ops[k].text : "";
            size_t m = strlen(src);
            if (n + m + 1 >= sizeof(text)) return xc_error(ctx, "pseudo-instruction too long");
            memcpy(text + n, src, m);
            n += m;
            p += 2;
            continue;
        }
        text[n++] = *p++;
    }
    text[n] = 0;
    {
        char *statement = text;
        while (statement) {
            char *next = strchr(statement, ';');
            char *space, *parts[8];
            xr_operand eops[8];
            int c, i;
            if (next) *next++ = 0;
            space = strchr(statement, ' ');
            if (space) *space++ = 0;
            c = space ? xc_split(space, parts, 8) : 0;
            if (c < 0) return xc_error(ctx, "invalid pseudo-instruction expansion");
            for (i = 0; i < c; ++i)
                if (!xr_parse(ctx, parts[i], &eops[i])) return 0;
            if (!xr_statement(ctx, statement, eops, (size_t)c, depth + 1)) return 0;
            statement = next;
        }
    }
    return 1;
}

/* li rd,imm: addi / lui+addi(w) / the recursive shift sequence for 64-bit
 * values (a 32-bit prefix, then slli and addi per remaining chunk). */
static int64_t xr_sext(uint64_t value, unsigned bits)
{
    uint64_t sign = UINT64_C(1) << (bits - 1);
    if (bits >= 64) return (int64_t)value;
    value &= (sign << 1) - 1u;
    return (int64_t)((value ^ sign) - sign);
}

static int xr_li(xc_context *ctx, const xr_operand *rd, int64_t value, bool rv64, int depth)
{
    char text[400];
    int64_t lo12 = xr_sext((uint64_t)value, 12);
    if (!rv64 || (value >= INT32_MIN && value <= INT32_MAX)) {
        uint64_t hi20 = (((uint64_t)value + 0x800u) >> 12) & 0xfffffu;
        if (hi20) {
            snprintf(text, sizeof(text), "lui %s,0x%llx", rd->text, (unsigned long long)hi20);
            if (!xr_expand(ctx, text, NULL, 0, depth)) return 0;
            if (!lo12) return 1;
            /* addiw only when lui + addi would leave the 32-bit range (llvm and gas use addi otherwise). */
            int64_t sum = xr_sext(hi20 << 12, 32) + lo12;
            snprintf(text, sizeof(text), "%s %s,%s,%lld", rv64 && sum != value ? "addiw" : "addi", rd->text, rd->text, (long long)lo12);
        } else {
            snprintf(text, sizeof(text), "addi %s,zero,%lld", rd->text, (long long)lo12);
        }
        return xr_expand(ctx, text, NULL, 0, depth);
    }
    {
        uint64_t hi52 = ((uint64_t)value + 0x800u) >> 12; /* the arithmetic shift of value + 0x800 */
        unsigned shift = 12;
        if (value < -0x800) hi52 |= ~(~UINT64_C(0) >> 12); /* value + 0x800 < 0, without the signed overflow near INT64_MAX */
        while (!(hi52 & 1u)) {
            hi52 = (uint64_t)((int64_t)hi52 >> 1);
            ++shift;
        }
        if (!xr_li(ctx, rd, (int64_t)hi52, rv64, depth)) return 0;
        snprintf(text, sizeof(text), "slli %s,%s,%u", rd->text, rd->text, shift);
        if (!xr_expand(ctx, text, NULL, 0, depth)) return 0;
        if (!lo12) return 1;
        snprintf(text, sizeof(text), "addi %s,%s,%lld", rd->text, rd->text, (long long)lo12);
        return xr_expand(ctx, text, NULL, 0, depth);
    }
}

static int xr_statement(xc_context *ctx, const char *mnemonic, xr_operand *ops, size_t count, int depth)
{
    char name[32];
    size_t i;
    cdisasm_riscv_features features;
    xr_best best;
    bool named = false;
    if (depth > 8) return xc_error(ctx, "pseudo-instruction recursion");
    xr_copy(name, sizeof(name), mnemonic);
    xr_lower(name);
    xr_features(ctx, &features);
    memset(&best, 0, sizeof(best));
    /* vtype operands of vsetvli/vsetivli: e32,m2,ta,ma -> one value. */
    if ((!strcmp(name, "vsetvli") || !strcmp(name, "vsetivli")) && count > 3) {
        static const char *const lmuls[8] = {"m1", "m2", "m4", "m8", NULL, "mf8", "mf4", "mf2"};
        uint64_t vtype = 0;
        size_t k;
        int sew = -1, lmul = 0;
        for (k = 2; k < count; ++k) {
            const char *t = ops[k].name;
            unsigned j;
            if (t[0] == 'e' && (!strcmp(t, "e8") || !strcmp(t, "e16") || !strcmp(t, "e32") || !strcmp(t, "e64")))
                sew = t[1] == '8' ? 0 : t[1] == '1' ? 1 : t[1] == '3' ? 2 : 3;
            else if (!strcmp(t, "ta")) vtype |= 0x40u;
            else if (!strcmp(t, "tu")) vtype &= ~UINT64_C(0x40);
            else if (!strcmp(t, "ma")) vtype |= 0x80u;
            else if (!strcmp(t, "mu")) vtype &= ~UINT64_C(0x80);
            else {
                for (j = 0; j < 8; ++j)
                    if (lmuls[j] && !strcmp(t, lmuls[j])) break;
                if (j == 8) return xc_error(ctx, "%s: invalid vtype component '%s'", name, ops[k].text);
                lmul = (int)j;
            }
        }
        if (sew < 0) return xc_error(ctx, "%s: vtype needs an element width (e8/e16/e32/e64)", name);
        vtype |= (uint64_t)sew << 3 | (uint64_t)lmul;
        ops[2].kind = XR_VTYPE;
        ops[2].value = vtype;
        count = 3;
    }
    /* Assembler macros. */
    if (!strcmp(name, "li") && count == 2 && ops[0].kind == XR_X && ops[1].kind == XR_IMM) {
        int64_t value = (int64_t)ops[1].value;
        if (ops[1].unresolved) value = 0x7ffff800; /* reserve the long form until known */
        if (!xr_rv64(&features)) value = (int64_t)(int32_t)(uint32_t)value;
        return xr_li(ctx, &ops[0], value, xr_rv64(&features), depth);
    }
    if ((!strcmp(name, "la") || !strcmp(name, "lla") || !strcmp(name, "call") || !strcmp(name, "tail")) && count >= 1) {
        /* auipc + addi / jalr with a PC-relative split of target - pc. */
        const xr_operand *target = &ops[count - 1];
        if (target->kind != XR_IMM) return xc_error(ctx, "%s: expected a target expression", name);
        uint64_t pc = ctx->pc + ctx->size;
        int64_t offset = target->unresolved ? 0 : (int64_t)(target->value - pc);
        int64_t lo = (int64_t)(((int64_t)((uint64_t)offset << 52)) >> 52);
        uint64_t hi = (((uint64_t)offset - (uint64_t)lo) >> 12) & 0xfffffu;
        const char *rd = !strcmp(name, "call") ? (count == 2 ? ops[0].text : "ra") : !strcmp(name, "tail") ? "t1" : ops[0].text;
        char text[3 * XR_TEXT + 64];
        if (!xr_rv64(&features) || (offset >= INT32_MIN && offset <= INT32_MAX)) {
            if (!strcmp(name, "la") || !strcmp(name, "lla")) {
                if (count != 2 || ops[0].kind != XR_X) return xc_error(ctx, "%s rd,symbol", name);
                snprintf(text, sizeof(text), "auipc %s,0x%llx;addi %s,%s,%lld", rd, (unsigned long long)hi, rd, rd, (long long)lo);
            } else {
                snprintf(text, sizeof(text), "auipc %s,0x%llx;jalr %s,%lld(%s)", rd, (unsigned long long)hi, !strcmp(name, "tail") ? "zero" : rd,
                         (long long)lo, rd);
            }
            {
                /* Fixed 8 bytes: no compression of the pair. */
                bool rvc = ctx->riscv_rvc;
                int ok;
                ctx->riscv_rvc = false;
                ok = xr_expand(ctx, text, NULL, 0, depth);
                ctx->riscv_rvc = rvc;
                return ok;
            }
        }
        return xc_error(ctx, "%s: target out of the +-2 GiB PC-relative range", name);
    }
    /* jr off(rs) / jalr off(rs) / jalr rd,rs. */
    if ((!strcmp(name, "jr") || !strcmp(name, "jalr")) && count == 1 && ops[0].kind == XR_MEM)
        return xr_expand(ctx, !strcmp(name, "jr") ? "jalr zero,$0" : "jalr ra,$0", ops, count, depth);
    if (!strcmp(name, "jalr") && count == 2 && ops[0].kind == XR_X && ops[1].kind == XR_X) return xr_expand(ctx, "jalr $0,0($1)", ops, count, depth);
    for (i = 0; i < sizeof(xr_pseudos) / sizeof(xr_pseudos[0]); ++i)
        if (!strcmp(name, xr_pseudos[i].name) && (size_t)xr_pseudos[i].count == count) {
            /* A real instruction of the same name and arity wins (jal ra,x vs jal x). */
            bool real = false;
            if (!xr_encode_name(ctx, name, ops, count, &features, &best, &real)) return 0;
            if (best.found) break;
            return xr_expand(ctx, xr_pseudos[i].expansion, ops, count, depth);
        }
    if (!best.found && !xr_encode_name(ctx, name, ops, count, &features, &best, &named)) return 0;
    if (!best.found) {
        if (!named) return xc_error(ctx, "unknown RISC-V instruction: %s", mnemonic);
        return xc_error(ctx, "%s: operands are not encodable with the selected extensions", mnemonic);
    }
    if (ctx->size + best.length > sizeof(ctx->bytes)) return xc_error(ctx, "instruction sequence too long");
    for (i = 0; i < best.length; ++i) ctx->bytes[ctx->size++] = (uint8_t)(best.word >> (8 * i));
    return 1;
}

int xc_encode_riscv(xc_context *ctx, const xc_instruction *instruction)
{
    xr_operand ops[8];
    size_t i;
    ctx->size = 0;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "RISC-V instruction at an odd address");
    if (instruction->count > 8) return xc_error(ctx, "too many operands");
    for (i = 0; i < instruction->count; ++i)
        if (!xr_parse(ctx, instruction->operands[i], &ops[i])) return 0;
    ctx->catalog_verified = true;
    return xr_statement(ctx, instruction->mnemonic, ops, instruction->count, 0);
}

int xc_riscv_processor_valid(xc_context *ctx)
{
    cdisasm_riscv_features features;
    if (!cdisasm_riscv_cpu_features(ctx->processor, &features)) return xc_error(ctx, "unknown RISC-V processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

/* .option rvc | norvc | arch, +ext[,-ext...] | arch, rv64gc_... */
int xc_riscv_option(xc_context *ctx, char *text)
{
    char *parts[16];
    int count = xc_split(text, parts, 16), i;
    if (count < 1) return xc_error(ctx, ".option requires an argument");
    if (xc_equal(xc_trim(parts[0]), "rvc") && count == 1) {
        ctx->riscv_rvc = true;
        return 1;
    }
    if (xc_equal(xc_trim(parts[0]), "norvc") && count == 1) {
        ctx->riscv_rvc = false;
        return 1;
    }
    if (xc_equal(xc_trim(parts[0]), "push") || xc_equal(xc_trim(parts[0]), "pop") || xc_equal(xc_trim(parts[0]), "relax") ||
        xc_equal(xc_trim(parts[0]), "norelax") || xc_equal(xc_trim(parts[0]), "pic") || xc_equal(xc_trim(parts[0]), "nopic"))
        return 1; /* flat binaries have no relocations to relax */
    if (xc_equal(xc_trim(parts[0]), "arch")) {
        for (i = 1; i < count; ++i) {
            char *item = xc_trim(parts[i]);
            if (item[0] == '+' || item[0] == '-') {
                int bit = cdisasm_riscv_feature_from_name(item + 1);
                cdisasm_riscv_features group;
                char isa[48];
                unsigned w;
                memset(&group, 0, sizeof(group));
                if (bit < 0 && ((size_t)snprintf(isa, sizeof(isa), "rv64i_%s", item + 1) >= sizeof(isa) || !cdisasm_riscv_features_from_string(isa, &group)))
                    return xc_error(ctx, "unknown RISC-V extension '%s'", item + 1);
                if (bit >= 0) {
                    group.bits[bit / 64] |= UINT64_C(1) << (bit % 64);
                } else {
                    /* Only the umbrella's members: not the rv64, I, Zicsr and privileged
                     * bits of the helper string (`-c` must not remove the base ISA). */
                    cdisasm_riscv_features helper;
                    if (!cdisasm_riscv_features_from_string("rv64i", &helper)) memset(&helper, 0, sizeof(helper));
                    for (w = 0; w < CDISASM_RISCV_FEATURE_WORDS; ++w) group.bits[w] &= ~helper.bits[w];
                }
                for (w = 0; w < CDISASM_RISCV_FEATURE_WORDS; ++w) {
                    if (item[0] == '+') ctx->riscv_features_add[w] |= group.bits[w], ctx->riscv_features_remove[w] &= ~group.bits[w];
                    else ctx->riscv_features_remove[w] |= group.bits[w], ctx->riscv_features_add[w] &= ~group.bits[w];
                }
                if (!strcmp(item + 1, "c") || !strcmp(item + 1, "zca")) ctx->riscv_rvc = item[0] == '+';
            } else {
                cdisasm_riscv_features set, base;
                unsigned w;
                if (!cdisasm_riscv_features_from_string(item, &set)) return xc_error(ctx, "invalid RISC-V ISA string '%s'", item);
                if (!cdisasm_riscv_cpu_features(ctx->processor, &base)) memset(&base, 0, sizeof(base));
                for (w = 0; w < CDISASM_RISCV_FEATURE_WORDS; ++w) {
                    ctx->riscv_features_add[w] = set.bits[w] & ~base.bits[w];
                    ctx->riscv_features_remove[w] = base.bits[w] & ~set.bits[w];
                }
                ctx->riscv_rvc = (set.bits[0] >> cdisasm_riscv_feature_from_name("zca")) & 1u;
            }
        }
        return 1;
    }
    return xc_error(ctx, "unknown .option '%s' (rvc, norvc, arch)", parts[0]);
}

void xc_riscv_reset(xc_context *ctx)
{
    cdisasm_riscv_features features;
    memset(ctx->riscv_features_add, 0, sizeof(ctx->riscv_features_add));
    memset(ctx->riscv_features_remove, 0, sizeof(ctx->riscv_features_remove));
    ctx->riscv_rvc = cdisasm_riscv_cpu_features(ctx->processor, &features) && xr_has(&features, "zca");
}

#else

int xc_encode_riscv(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "RISC-V support is disabled in this xxasm build");
}

int xc_riscv_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "RISC-V support is disabled in this xxasm build");
}

int xc_riscv_option(xc_context *ctx, char *text)
{
    (void)text;
    return xc_error(ctx, "RISC-V support is disabled in this xxasm build");
}

void xc_riscv_reset(xc_context *ctx)
{
    (void)ctx;
}

#endif
