/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* LoongArch encoder.
 *
 * No catalog of its own: the encoder looks the mnemonic up in cdisasm's
 * form table (cdisasm_loongarch_forms()), writes each operand into the
 * form's bit segments, and accepts an encoding only when the segments hold
 * the value exactly (immediate ranges, alignment of branch offsets) and
 * cdisasm decodes the word again on the selected processor (LA32 has no
 * LA64-only forms; la464 has no v1.1 instructions; la64-base has no FP or
 * vector instructions).
 *
 * Syntax is what llvm-objdump and GNU objdump print: "add.d $a0, $a1, $a2",
 * "ld.d $a0, $sp, 8", "vadd.b $vr1, $vr2, $vr3", "fsel $fa0, $fa1, $fa2,
 * $fcc7"; registers by ABI name or number ($r4, $f0), with or without '$'.
 * Branch operands: a plain number is the byte offset ("beq $a0, $a1, 16",
 * as disassemblers print it); an expression with a symbol ("bl func",
 * "b $+8") is the target address. The disassembler's aliases
 * (nop, move, ret, jr, blez, bgez, bltz, bgtz, rdcntid.w, rdcntvl.w,
 * rdcntvh.w) and GNU's swapped-operand branches (bgt, ble, bgtu, bleu) are
 * accepted. Immediates must be in the field's range, as LLVM checks it: no
 * hexadecimal bit patterns for signed fields, no negative values for
 * unsigned ones. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_LOONGARCH

#include <cdisasm/cdisasm_loongarch.h>

#define XL_TEXT 160

enum { XL_NONE, XL_REG, XL_NUM };

typedef struct xl_operand {
    int kind;
    uint8_t reg_kind; /* CDISASM_LOONGARCH_OP_* register kind; 0 for a bare number used as a register */
    int64_t value;
    bool unresolved;
    bool symbolic; /* the expression names a symbol or the location counter */
} xl_operand;

static const char *const xl_gpr_abi[32] = {"zero", "ra", "tp", "sp", "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7", "t0", "t1", "t2", "t3",
                                           "t4",   "t5", "t6", "t7", "t8", "r21", "fp", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8"};
static const char *const xl_fpr_abi[32] = {"fa0", "fa1", "fa2",  "fa3",  "fa4",  "fa5",  "fa6",  "fa7",  "ft0", "ft1", "ft2",
                                           "ft3", "ft4", "ft5",  "ft6",  "ft7",  "ft8",  "ft9",  "ft10", "ft11", "ft12", "ft13",
                                           "ft14", "ft15", "fs0", "fs1", "fs2", "fs3", "fs4", "fs5", "fs6", "fs7"};

static void xl_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static int xl_number_suffix(const char *s, const char *prefix, uint32_t limit, int64_t *value)
{
    size_t n = strlen(prefix);
    char *end;
    long v;
    if (strncmp(s, prefix, n) || !isdigit((unsigned char)s[n])) return 0;
    v = strtol(s + n, &end, 10);
    if (*end || v < 0 || (uint32_t)v >= limit || (s[n] == '0' && s[n + 1])) return 0;
    *value = v;
    return 1;
}

/* Register token (lower case, '$' optional). */
static int xl_register(const char *token, xl_operand *op)
{
    char t[16];
    const char *s;
    uint32_t i;
    if (strlen(token) >= sizeof(t)) return 0;
    xl_copy(t, sizeof(t), token);
    for (i = 0; t[i]; ++i) t[i] = (char)tolower((unsigned char)t[i]);
    s = t[0] == '$' ? t + 1 : t;
    op->kind = XL_REG;
    if (xl_number_suffix(s, "fcsr", 32, &op->value)) return op->reg_kind = CDISASM_LOONGARCH_OP_FCSR, 1;
    if (xl_number_suffix(s, "fcc", 8, &op->value)) return op->reg_kind = CDISASM_LOONGARCH_OP_FCC, 1;
    if (xl_number_suffix(s, "scr", 4, &op->value)) return op->reg_kind = CDISASM_LOONGARCH_OP_SCR, 1;
    if (xl_number_suffix(s, "vr", 32, &op->value)) return op->reg_kind = CDISASM_LOONGARCH_OP_VR, 1;
    if (xl_number_suffix(s, "xr", 32, &op->value)) return op->reg_kind = CDISASM_LOONGARCH_OP_XR, 1;
    if (xl_number_suffix(s, "r", 32, &op->value)) return op->reg_kind = CDISASM_LOONGARCH_OP_GPR, 1;
    if (xl_number_suffix(s, "f", 32, &op->value)) return op->reg_kind = CDISASM_LOONGARCH_OP_FPR, 1;
    if (!strcmp(s, "v0") || !strcmp(s, "v1")) return op->reg_kind = CDISASM_LOONGARCH_OP_GPR, op->value = 4 + (s[1] - '0'), 1; /* old ABI names */
    if (!strcmp(s, "x") ) return 0;
    for (i = 0; i < 32; ++i) {
        if (!strcmp(s, xl_gpr_abi[i])) return op->reg_kind = CDISASM_LOONGARCH_OP_GPR, op->value = i, 1;
        if (!strcmp(s, xl_fpr_abi[i])) return op->reg_kind = CDISASM_LOONGARCH_OP_FPR, op->value = i, 1;
    }
    if (!strcmp(s, "s9")) return op->reg_kind = CDISASM_LOONGARCH_OP_GPR, op->value = 22, 1;
    if (t[0] == '$' && !strcmp(s, "")) return 0;
    return 0;
}

/* A symbol or the location counter in the expression (not a number such as 0x1f or 12h). */
static bool xl_symbolic(const char *t)
{
    const char *p = t;
    while (*p) {
        if (isdigit((unsigned char)*p)) {
            while (isalnum((unsigned char)*p) || *p == '_') ++p;
            continue;
        }
        if (isalpha((unsigned char)*p) || *p == '_' || *p == '.' || *p == '$' || *p == '@') return true;
        ++p;
    }
    return false;
}

static int xl_parse(xc_context *ctx, const char *source, xl_operand *op)
{
    char t[XL_TEXT];
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    memset(op, 0, sizeof(*op));
    if (strlen(source) >= sizeof(t)) return xc_error(ctx, "LoongArch operand too long");
    xl_copy(t, sizeof(t), source);
    xc_trim(t);
    if (!t[0]) return xc_error(ctx, "empty LoongArch operand");
    if (xl_register(t, op)) return 1;
    if (t[0] == '$' && isalpha((unsigned char)t[1]) && !xl_symbolic(t + 2) && strlen(t) < 8) return xc_error(ctx, "invalid LoongArch register '%s'", t);
    op->kind = XL_NUM;
    op->symbolic = xl_symbolic(t);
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

/* Writes value into a field; 0 when the field cannot hold it exactly. */
static int xl_put(uint32_t *word, const cdisasm_loongarch_field *f, int64_t value)
{
    uint64_t v = (uint64_t)value - (uint64_t)(int64_t)f->bias, rebuilt = 0; /* wrapping: no signed overflow */
    unsigned i;
    if (!f->segment_count) return value == f->bias;
    for (i = 0; i < f->segment_count; ++i) {
        const cdisasm_loongarch_segment *s = &f->segment[i];
        uint64_t part = (v >> s->shift) & ((UINT64_C(1) << s->width) - 1u);
        *word |= (uint32_t)(part << s->pos);
        rebuilt |= part << s->shift;
    }
    if (f->is_signed) {
        unsigned top = f->segment[0].shift + f->segment[0].width;
        if (top < 64 && (rebuilt >> (top - 1)) & 1u) rebuilt |= ~UINT64_C(0) << top;
    }
    return rebuilt == v;
}

static int xl_operand_put(xc_context *ctx, uint32_t *word, const cdisasm_loongarch_form_operand *spec, const xl_operand *op, uint64_t address, bool *unresolved)
{
    int64_t v;
    (void)ctx;
    if (spec->kind >= CDISASM_LOONGARCH_OP_GPR && spec->kind <= CDISASM_LOONGARCH_OP_SCR) {
        if (op->kind == XL_REG) {
            if (op->reg_kind != spec->kind) return 0;
            v = op->value;
        } else if (op->kind == XL_NUM && !op->unresolved && !op->symbolic) {
            v = op->value; /* a register written as a plain number */
        } else {
            return 0;
        }
        return xl_put(word, &spec->field, v);
    }
    if (op->kind != XL_NUM) return 0;
    if (op->unresolved) {
        *unresolved = true;
        return 1;
    }
    v = op->value;
    if (spec->kind == CDISASM_LOONGARCH_OP_REL) {
        if (op->symbolic) v = (int64_t)((uint64_t)op->value - address);
        if (ctx->processor == CDISASM_LOONGARCH_CPU_LA32) v = (int64_t)(int32_t)(uint32_t)v;
        return xl_put(word, &spec->field, v);
    }
    return xl_put(word, &spec->field, v);
}

static int xl_find_name(const char *name, uint32_t *id)
{
    uint32_t lo = 0, hi = cdisasm_loongarch_form_count(); /* forms are sorted by name; name_id == form index */
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_loongarch_name(cdisasm_loongarch_forms()[mid].name_id), name);
        if (!c) {
            *id = mid;
            return 1;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

/* Encodes form id with the operands in form order (NULL = fixed by an alias condition). */
static int xl_try(xc_context *ctx, uint32_t id, const xl_operand *const *ops, const char **why)
{
    const cdisasm_loongarch_form *form = &cdisasm_loongarch_forms()[id];
    const cdisasm_loongarch_form_operand *specs = cdisasm_loongarch_form_operands();
    uint32_t word = 0, i;
    uint64_t address = ctx->pc + ctx->size;
    bool unresolved = false;
    cdisasm_loongarch_instruction decoded;
    uint8_t code[4];
    for (i = 0; i < form->operand_count; ++i) {
        if (!xl_operand_put(ctx, &word, &specs[form->operand_id[i]], ops[i], address, &unresolved)) {
            *why = "operand out of range or of the wrong kind";
            return 0;
        }
    }
    word = (word & ~form->mask) | form->match;
    code[0] = (uint8_t)word, code[1] = (uint8_t)(word >> 8), code[2] = (uint8_t)(word >> 16), code[3] = (uint8_t)(word >> 24);
    if (unresolved && !ctx->final) {
        memset(ctx->bytes, 0, 4);
        ctx->size = 4;
        return 1;
    }
    if (cdisasm_loongarch_decode(ctx->processor, 0, code, 4, address, NULL, &decoded) != 4) {
        *why = "not available on the selected processor";
        return 0;
    }
    memcpy(ctx->bytes, code, 4);
    ctx->size = 4;
    return 1;
}

static int xl_form(xc_context *ctx, const char *name, uint32_t id, const xl_operand *ops, size_t count)
{
    const cdisasm_loongarch_form *form = &cdisasm_loongarch_forms()[id];
    const xl_operand *order[CDISASM_LOONGARCH_MAX_OPERANDS];
    const char *why = "no form";
    size_t i;
    if (count != form->operand_count) return xc_error(ctx, "%s: %u operands expected", name, (unsigned)form->operand_count);
    for (i = 0; i < count; ++i) order[i] = &ops[i];
    if (!xl_try(ctx, id, order, &why)) return xc_error(ctx, "%s: %s", name, why);
    return 1;
}

int xc_encode_loongarch(xc_context *ctx, const xc_instruction *instruction)
{
    static const struct {
        const char *name, *base;
    } swapped[] = {{"bgt", "blt"}, {"ble", "bge"}, {"bgtu", "bltu"}, {"bleu", "bgeu"}};
    xl_operand ops[8];
    char name[32];
    size_t i, n;
    uint32_t id, a;
    const char *why = "no form";
    ctx->size = 0;
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "LoongArch instruction at an address that is not a multiple of 4");
    if (instruction->count > 8) return xc_error(ctx, "too many operands");
    n = strlen(instruction->mnemonic);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown LoongArch mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    for (i = 0; i < instruction->count; ++i)
        if (!xl_parse(ctx, instruction->operands[i], &ops[i])) return 0;
    ctx->catalog_verified = true;
    if (xl_find_name(name, &id)) return xl_form(ctx, name, id, ops, instruction->count);
    for (i = 0; i < sizeof(swapped) / sizeof(swapped[0]); ++i) {
        if (strcmp(name, swapped[i].name)) continue;
        if (instruction->count != 3) return xc_error(ctx, "%s: 3 operands expected", name);
        {
            xl_operand t[3] = {ops[1], ops[0], ops[2]};
            if (!xl_find_name(swapped[i].base, &id)) return xc_error(ctx, "%s: no base form", name);
            return xl_form(ctx, name, id, t, 3);
        }
    }
    /* aliases: the alias's operands in their form positions, the conditions as constants */
    for (a = 0; a < cdisasm_loongarch_alias_count(); ++a) {
        const cdisasm_loongarch_alias *al = &cdisasm_loongarch_aliases()[a];
        const cdisasm_loongarch_form *form;
        const xl_operand *order[CDISASM_LOONGARCH_MAX_OPERANDS];
        xl_operand fixed[3];
        uint32_t k;
        if (strcmp(cdisasm_loongarch_name(al->name_id), name)) continue;
        if (instruction->count != al->operand_count) {
            why = "wrong number of operands";
            continue;
        }
        form = &cdisasm_loongarch_forms()[al->form_id];
        memset(order, 0, sizeof(order));
        for (k = 0; k < al->operand_count; ++k) order[al->operand[k]] = &ops[k];
        for (k = 0; k < al->condition_count && k < sizeof(fixed) / sizeof(fixed[0]); ++k) {
            const cdisasm_loongarch_form_operand *spec = &cdisasm_loongarch_form_operands()[form->operand_id[al->condition_operand[k]]];
            memset(&fixed[k], 0, sizeof(fixed[k]));
            if (spec->kind <= CDISASM_LOONGARCH_OP_SCR) {
                fixed[k].kind = XL_REG;
                fixed[k].reg_kind = spec->kind;
            } else {
                fixed[k].kind = XL_NUM;
            }
            fixed[k].value = al->condition_value[k];
            order[al->condition_operand[k]] = &fixed[k];
        }
        for (k = 0; k < form->operand_count; ++k)
            if (!order[k]) break;
        if (k != form->operand_count) continue;
        if (xl_try(ctx, al->form_id, order, &why)) return 1;
    }
    if (strcmp(why, "no form")) return xc_error(ctx, "%s: %s", name, why);
    return xc_error(ctx, "unknown LoongArch mnemonic '%s'", instruction->mnemonic);
}

int xc_loongarch_processor_valid(xc_context *ctx)
{
    if (!cdisasm_loongarch_cpu_features(ctx->processor)) return xc_error(ctx, "unknown LoongArch processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_loongarch(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "LoongArch support is disabled in this xxasm build");
}

int xc_loongarch_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "LoongArch support is disabled in this xxasm build");
}

#endif
