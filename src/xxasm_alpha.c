/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* DEC Alpha encoder.
 *
 * No catalog of its own: the encoder looks the mnemonic up in cdisasm's
 * form table (cdisasm_alpha_forms()), writes each operand into the form's
 * field, copies a register into the fields a constraint ties to it
 * ("mov t0,t1" with ra = rb, "fmov"), and accepts an encoding only when the
 * fields hold the values exactly (displacement and literal ranges, branch
 * alignment) and cdisasm decodes the word again on the selected processor
 * to the same form (or to an alias of it, for the general forms objdump
 * never prints: "or zero,t0,t1" assembles and decodes as "mov t0,t1").
 * Forms of a mnemonic are tried in cdisasm's table order, so "mov t0,t1"
 * is "bis zero,t0,t1", as GNU as assembles it.
 *
 * Syntax is what GNU objdump prints and GNU as accepts: "ldq t0,8(sp)",
 * "addq t0,0x10,t1", "cpys $f1,$f2,$f3", "call_pal 0x83", "callsys",
 * "hw_mfpr t0,0x10"; registers by software name (v0 t0-t12 s0-s5 fp a0-a5
 * ra pv at gp sp zero), by number ($0-$31, $f0-$f31), with or without '$'.
 * Branch and jump-hint operands are target addresses, as objdump prints
 * them ("br 0x1004", "jsr ra,(t12),0x2000"); a label works the same way.
 * GNU as's names bis, bic, xornot and jsr_coroutine are taken for or,
 * andnot, eqv and jcr; "unop" is ldq_u zero,0(sp), as GNU as writes it. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_ALPHA

#include <cdisasm/cdisasm_alpha.h>

#define XA_TEXT 160
#define XA_MAX_TOKENS 8

enum { XA_NONE, XA_GPR, XA_FPR, XA_BASE, XA_NUM };

typedef struct xa_operand {
    int kind;
    uint8_t reg;
    int64_t value;
    bool unresolved;
} xa_operand;

static const char *const xa_gpr_names[32] = {"v0", "t0", "t1", "t2", "t3", "t4", "t5", "t6",  "t7",  "s0", "s1", "s2", "s3", "s4", "s5", "fp",
                                             "a0", "a1", "a2", "a3", "a4", "a5", "t8", "t9", "t10", "t11", "ra", "t12", "at", "gp", "sp", "zero"};

static void xa_copy(char *out, size_t capacity, const char *text, size_t n)
{
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static int xa_number_suffix(const char *s, uint32_t *value)
{
    char *end;
    long v;
    if (!isdigit((unsigned char)*s)) return 0;
    v = strtol(s, &end, 10);
    if (*end || v < 0 || v > 31 || (s[0] == '0' && s[1])) return 0;
    *value = (uint32_t)v;
    return 1;
}

/* Register token (any case, '$' optional): kind XA_GPR or XA_FPR, 0 when not a register. */
static int xa_register(const char *token, uint8_t *reg)
{
    char t[16];
    const char *s;
    uint32_t i, v;
    size_t n = strlen(token);
    if (n >= sizeof(t) || !n) return 0;
    for (i = 0; i <= n; ++i) t[i] = (char)tolower((unsigned char)token[i]);
    s = t[0] == '$' ? t + 1 : t;
    if (t[0] == '$' && xa_number_suffix(s, &v)) return *reg = (uint8_t)v, XA_GPR;
    if (t[0] == '$' && s[0] == 'f' && xa_number_suffix(s + 1, &v)) return *reg = (uint8_t)v, XA_FPR;
    for (i = 0; i < 32; ++i)
        if (!strcmp(s, xa_gpr_names[i])) return *reg = (uint8_t)i, XA_GPR;
    if (!strcmp(s, "pv")) return *reg = 27, XA_GPR;
    return 0;
}

static int xa_number(xc_context *ctx, const char *text, xa_operand *op)
{
    char t[XA_TEXT];
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    xa_copy(t, sizeof(t), text, strlen(text));
    xc_trim(t);
    if (!t[0]) return xc_error(ctx, "empty Alpha operand");
    if (t[0] == '$' && isalpha((unsigned char)t[1])) return xc_error(ctx, "invalid Alpha register '%s'", t);
    op->kind = XA_NUM;
    ctx->unresolved = false;
    if (!xc_eval(ctx, t, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    op->unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    op->value = (int64_t)v;
    return 1;
}

/* One operand of the source: a register, a number, "(reg)" or "number(reg)" (two tokens). */
static int xa_parse(xc_context *ctx, const char *source, xa_operand *ops, size_t *count)
{
    char t[XA_TEXT];
    size_t n;
    xa_copy(t, sizeof(t), source, strlen(source));
    xc_trim(t);
    n = strlen(t);
    if (*count + 2 > XA_MAX_TOKENS) return xc_error(ctx, "too many Alpha operands");
    if (n > 2 && t[n - 1] == ')') {
        char *open = strrchr(t, '(');
        if (open) {
            char inner[16];
            uint8_t reg;
            xa_copy(inner, sizeof(inner), open + 1, (size_t)(t + n - 1 - (open + 1)));
            xc_trim(inner);
            if (xa_register(inner, &reg) == XA_GPR) {
                *open = 0;
                xc_trim(t);
                if (t[0]) {
                    memset(&ops[*count], 0, sizeof(ops[*count]));
                    if (!xa_number(ctx, t, &ops[*count])) return 0;
                    ++*count;
                }
                memset(&ops[*count], 0, sizeof(ops[*count]));
                ops[*count].kind = XA_BASE;
                ops[*count].reg = reg;
                ++*count;
                return 1;
            }
        }
    }
    memset(&ops[*count], 0, sizeof(ops[*count]));
    {
        uint8_t reg;
        int kind = xa_register(t, &reg);
        if (kind) {
            ops[*count].kind = kind;
            ops[*count].reg = reg;
            ++*count;
            return 1;
        }
    }
    if (!xa_number(ctx, t, &ops[*count])) return 0;
    ++*count;
    return 1;
}

static uint32_t xa_field_shift(uint32_t field)
{
    return field == CDISASM_ALPHA_FIELD_RA ? 21u : field == CDISASM_ALPHA_FIELD_RB ? 16u : 0u;
}

/* Encodes form id; 1 with ctx->bytes set, 0 with *why set. */
static int xa_try(xc_context *ctx, uint32_t id, const xa_operand *ops, size_t count, const char **why)
{
    const cdisasm_alpha_form *form = &cdisasm_alpha_forms()[id];
    const cdisasm_alpha_form_operand *specs = cdisasm_alpha_form_operands();
    uint32_t word = form->match, set = 0, i;
    uint64_t address = ctx->pc + ctx->size;
    bool unresolved = false;
    cdisasm_alpha_instruction decoded;
    if (count != form->operand_count) {
        *why = "wrong number of operands";
        return 0;
    }
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_alpha_form_operand *spec = &specs[form->operand_id[i]];
        const xa_operand *op = &ops[i];
        uint32_t field_mask = (uint32_t)(((UINT64_C(1) << spec->width) - 1u) << spec->pos);
        int64_t v;
        switch (spec->kind) {
            case CDISASM_ALPHA_OP_GPR:
                if (op->kind != XA_GPR) return *why = "operand of the wrong kind", 0;
                v = op->reg;
                break;
            case CDISASM_ALPHA_OP_FPR:
                if (op->kind != XA_FPR) return *why = "operand of the wrong kind", 0;
                v = op->reg;
                break;
            case CDISASM_ALPHA_OP_BASE:
                if (op->kind != XA_BASE) return *why = "operand of the wrong kind", 0;
                v = op->reg;
                break;
            default:
                if (op->kind != XA_NUM) return *why = "operand of the wrong kind", 0;
                if (op->unresolved) {
                    unresolved = true;
                    continue;
                }
                v = op->value;
                if (spec->kind == CDISASM_ALPHA_OP_REL) {
                    int64_t delta = (int64_t)((uint64_t)v - (address + 4u));
                    if (delta & 3) return *why = "branch target is not a multiple of 4 from the next instruction", 0;
                    v = delta / 4;
                }
                if (spec->kind == CDISASM_ALPHA_OP_DISP || spec->kind == CDISASM_ALPHA_OP_REL) {
                    int64_t lo = -((int64_t)1 << (spec->width - 1)), hi = ((int64_t)1 << (spec->width - 1)) - 1;
                    if (v < lo || v > hi) return *why = (spec->kind == CDISASM_ALPHA_OP_REL ? "branch target out of range" : "displacement out of range"), 0;
                } else if (v < 0 || (uint64_t)v > ((UINT64_C(1) << spec->width) - 1u)) {
                    return *why = "number out of range", 0;
                }
                break;
        }
        word |= ((uint32_t)v << spec->pos) & field_mask;
        if (spec->width == 5 && (spec->pos == 21 || spec->pos == 16 || spec->pos == 0) && spec->kind <= CDISASM_ALPHA_OP_BASE)
            set |= 1u << (spec->pos == 21 ? CDISASM_ALPHA_FIELD_RA : spec->pos == 16 ? CDISASM_ALPHA_FIELD_RB : CDISASM_ALPHA_FIELD_RC);
    }
    /* "unop" leaves rb and the displacement free; GNU as writes ldq_u zero,0(sp) */
    if (!form->operand_count && !strcmp(cdisasm_alpha_name(form->name_id), "unop")) word |= UINT32_C(30) << 16;
    /* constraints: a field tied to a written field gets its register */
    for (i = 0; i < form->constraint_count; ++i) {
        uint32_t a = form->constraint[i] >> 4, b = form->constraint[i] & 15u, from, to, value;
        if ((set >> a) & 1u) from = a, to = b;
        else if ((set >> b) & 1u) from = b, to = a;
        else continue;
        value = (word >> xa_field_shift(from)) & 31u;
        if ((set >> to) & 1u) {
            if (((word >> xa_field_shift(to)) & 31u) != value) return *why = "registers must be equal", 0;
            continue;
        }
        word |= value << xa_field_shift(to);
        set |= 1u << to;
    }
    if (unresolved && !ctx->final) {
        memset(ctx->bytes, 0, 4);
        ctx->size = 4;
        return 1;
    }
    if (cdisasm_alpha_decode_word(ctx->processor, word, address, &decoded) != 4) return *why = "not available on the selected processor", 0;
    if (decoded.form_id != id && decoded.base_form_id != id) return *why = "the encoding decodes as another instruction", 0;
    ctx->bytes[0] = (uint8_t)word, ctx->bytes[1] = (uint8_t)(word >> 8), ctx->bytes[2] = (uint8_t)(word >> 16), ctx->bytes[3] = (uint8_t)(word >> 24);
    ctx->size = 4;
    return 1;
}

static int xa_find_name(const char *name, uint32_t *id)
{
    uint32_t lo = 0, hi = cdisasm_alpha_name_count();
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_alpha_name(mid), name);
        if (!c) {
            *id = mid;
            return 1;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

int xc_encode_alpha(xc_context *ctx, const xc_instruction *instruction)
{
    xa_operand ops[XA_MAX_TOKENS];
    char name[32];
    size_t i, n, count = 0;
    uint32_t name_id, f, total = cdisasm_alpha_form_count(), cpu_bit;
    const char *why = NULL;
    int tried = 0;
    ctx->size = 0;
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "Alpha instruction at an address that is not a multiple of 4");
    n = strlen(instruction->mnemonic);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown Alpha mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    for (i = 0; i < instruction->count; ++i)
        if (!xa_parse(ctx, instruction->operands[i], ops, &count)) return 0;
    ctx->catalog_verified = true;
    if (!xa_find_name(name, &name_id)) {
        /* GNU as names that objdump prints differently */
        static const char *const synonyms[][2] = {{"bis", "or"}, {"bic", "andnot"}, {"xornot", "eqv"}, {"jsr_coroutine", "jcr"}};
        for (i = 0; i < sizeof(synonyms) / sizeof(synonyms[0]); ++i)
            if (!strcmp(name, synonyms[i][0])) break;
        if (i == sizeof(synonyms) / sizeof(synonyms[0]) || !xa_find_name(synonyms[i][1], &name_id))
            return xc_error(ctx, "unknown Alpha mnemonic '%s'", instruction->mnemonic);
    }
    cpu_bit = UINT32_C(1) << (ctx->processor & 0xFFFFu);
    for (f = 0; f < total; ++f) {
        const cdisasm_alpha_form *form = &cdisasm_alpha_forms()[f];
        if (form->name_id != name_id) continue;
        if (!(form->cpus & cpu_bit)) {
            if (!why) why = "not available on the selected processor";
            continue;
        }
        ++tried;
        if (xa_try(ctx, f, ops, count, &why)) return 1;
    }
    if (!tried && why) return xc_error(ctx, "%s: %s", name, why);
    return xc_error(ctx, "%s: %s", name, why ? why : "no form");
}

int xc_alpha_processor_valid(xc_context *ctx)
{
    if (!cdisasm_alpha_cpu_name(ctx->processor)) return xc_error(ctx, "unknown Alpha processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_alpha(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "Alpha support is disabled in this xxasm build");
}

int xc_alpha_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Alpha support is disabled in this xxasm build");
}

#endif
