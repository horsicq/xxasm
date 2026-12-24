/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Renesas/NEC V850 family (V850, V850E/E1, V850E2, V850E2V3, V850E3V5 /
 * RH850) encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_v850_forms()); each operand is parsed by the kind the form gives
 * it and written into the form's fields, and an encoding is accepted only
 * when cdisasm decodes the bytes again, for the selected processor, as the
 * same mnemonic with the same operands. Of the forms that take the
 * operands, the shortest is used (jr/jarl disp22 before disp32, ld/st
 * disp16 before disp23, b<cond> disp9 before disp17, mov imm5 before
 * imm32), else the first in table order.
 *
 * The syntax is what objdump prints, which v850-elf-as also takes:
 *   "ld.w -4[sp], r10", "jarl 0x1000, lp", "prepare {r20 - r21, lp}, 4",
 *   "setf nz, r1", "ldsr r1, psw" (V850E3V5: "ldsr r1, psw, 0").
 * Branch and loop targets are absolute (numbers or labels). Registers r0-r31
 * or zero (r0), hp (r2), sp (r3), gp (r4), tp (r5), ep (r30), lp (r31).
 * objdump's "a/b" condition and system register names are accepted whole
 * or by any part ("c/l", "c", "l"; "psw/vmtid", "psw"), and a system
 * register, cache or prefetch operation also by number. gas's branch
 * spellings bc, bz, bnc, bnz, bt are accepted for bl, be, bnl, bne, br. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_V850

#include <cdisasm/cdisasm_v850.h>

#define XV_TEXT 240

typedef struct xv_want {
    uint8_t set;
    uint8_t reg;
    uint8_t check_reg;
    int64_t value;
} xv_want;

static void xv_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

/* Whole-text name, case-insensitive. */
static int xv_is(const char *text, const char *name)
{
    for (; *text && *name; ++text, ++name)
        if (tolower((unsigned char)*text) != tolower((unsigned char)*name)) return 0;
    return !*text && !*name;
}

/* text equals name or one of name's '/' separated parts */
static int xv_part(const char *text, const char *name)
{
    char part[48];
    const char *p = name;
    if (!name) return 0;
    if (xv_is(text, name)) return 1;
    while (*p) {
        const char *e = strchr(p, '/');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n < sizeof(part)) {
            memcpy(part, p, n);
            part[n] = 0;
            if (xv_is(text, part)) return 1;
        }
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

static int xv_register(const char *text, uint32_t *reg)
{
    static const char *const names[] = {"zero", "hp", "sp", "gp", "tp", "ep", "lp"};
    static const uint8_t numbers[] = {0, 2, 3, 4, 5, 30, 31};
    uint32_t i;
    char *end;
    unsigned long v;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (xv_is(text, names[i])) return *reg = numbers[i], 1;
    if ((text[0] != 'r' && text[0] != 'R') || !isdigit((unsigned char)text[1]) || (text[1] == '0' && text[2])) return 0;
    v = strtoul(text + 1, &end, 10);
    if (*end || v > 31u) return 0;
    *reg = (uint32_t)v;
    return 1;
}

static int xv_vregister(const char *text, uint32_t *reg)
{
    char *end;
    unsigned long v;
    if (tolower((unsigned char)text[0]) != 'v' || tolower((unsigned char)text[1]) != 'r' || !isdigit((unsigned char)text[2]) ||
        (text[2] == '0' && text[3]))
        return 0;
    v = strtoul(text + 2, &end, 10);
    if (*end || v > 31u) return 0;
    *reg = (uint32_t)v;
    return 1;
}

/* Expression: 1 done, 0 not an expression (a register or empty), -1 error reported. */
static int xv_value(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    char t[XV_TEXT];
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    uint32_t r;
    xv_copy(t, sizeof(t), text);
    xc_trim(t);
    if (!t[0] || strchr(t, '[') || strchr(t, '{') || xv_register(t, &r) || xv_vregister(t, &r)) return 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, t, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return -1;
    }
    if (ctx->unresolved) *unresolved = true;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

/* Writes value into expr: raw = (value - bias) / scale, in range of the field. */
static int xv_put(const cdisasm_v850_expr *e, uint64_t *word, int64_t value, bool unresolved)
{
    uint32_t n = cdisasm_v850_expr_width(e);
    int64_t raw;
    if (e->is_const) return unresolved || value == e->bias;
    if (unresolved) value = e->bias; /* placeholder */
    /* unsigned: the operand can be any 64-bit number; a wrapped result is far outside every field */
    value = (int64_t)((uint64_t)value - (uint64_t)(int64_t)e->bias);
    if (e->scale != 1) {
        if (value % e->scale) return 0;
        value /= e->scale;
    }
    raw = value;
    if (n < 63u) {
        if (e->is_signed) {
            if (raw < -((int64_t)1 << (n - 1u)) || raw >= ((int64_t)1 << (n - 1u))) return 0;
        } else if (raw < 0 || raw >= ((int64_t)1 << n)) {
            return 0;
        }
    }
    cdisasm_v850_expr_put(e, word, (uint64_t)raw & (n < 64u ? (UINT64_C(1) << n) - 1u : ~UINT64_C(0)));
    return 1;
}

static int xv_named(const char *text, const char *(CDISASM_CALL *name)(uint32_t), uint32_t limit, uint32_t *value)
{
    uint32_t i;
    for (i = 0; i < limit; ++i)
        if (name(i) && xv_part(text, name(i))) return *value = i, 1;
    return 0;
}

/* "{r20 - r23, r27, lp}" -> list field value */
static int xv_list(const char *text, uint32_t *value)
{
    char t[XV_TEXT], *p, *parts[32];
    int count, k;
    uint32_t present = 0, b;
    xv_copy(t, sizeof(t), text);
    p = xc_trim(t);
    if (*p != '{' || p[strlen(p) - 1] != '}') return 0;
    p[strlen(p) - 1] = 0;
    ++p;
    if (!*xc_trim(p)) {
        *value = 0;
        return 1;
    }
    count = xc_split(p, parts, 32);
    if (count <= 0) return 0;
    for (k = 0; k < count; ++k) {
        char *item = xc_trim(parts[k]), *dash = strchr(item, '-');
        uint32_t a, z, r;
        if (dash) {
            *dash = 0;
            if (!xv_register(xc_trim(item), &a) || !xv_register(xc_trim(dash + 1), &z) || z < a) return 0;
        } else if (!xv_register(item, &a)) {
            return 0;
        } else {
            z = a;
        }
        for (r = a; r <= z; ++r) present |= UINT32_C(1) << r;
    }
    *value = 0;
    for (b = 0; b < 12u; ++b) {
        uint32_t r = cdisasm_v850_list_register(b);
        if (present & (UINT32_C(1) << r)) {
            *value |= UINT32_C(1) << b;
            present &= ~(UINT32_C(1) << r);
        }
    }
    return present == 0;
}

/* "disp[reg]" / "[reg]": base register, displacement text (may be empty) */
static int xv_memory(char *text, char **disp, uint32_t *reg)
{
    char *open = strrchr(text, '['), *close;
    if (!open) return 0;
    close = strchr(open, ']');
    if (!close || *xc_trim(close + 1)) return 0;
    *close = 0;
    *open = 0;
    if (!xv_register(xc_trim(open + 1), reg)) return 0;
    *disp = xc_trim(text);
    return 1;
}

/* Parses operand i of the form into word; 1 ok, 0 does not fit, -1 error reported. */
static int xv_operand(xc_context *ctx, const cdisasm_v850_form *form, uint32_t i, const char *source, uint64_t *word, xv_want *want, bool *unresolved)
{
    const cdisasm_v850_expr *exprs = cdisasm_v850_exprs();
    const cdisasm_v850_expr *a = &exprs[form->expr_a[i]], *b = &exprs[form->expr_b[i]];
    char t[XV_TEXT], *disp = NULL;
    uint32_t r = 0, s = 0;
    int64_t v = 0;
    bool u = false;
    int k;
    xv_copy(t, sizeof(t), source);
    xc_trim(t);
    want->set = 1;
    switch (form->kind[i]) {
        case CDISASM_V850_OPK_REG:
            if (!xv_register(t, &r) || !xv_put(a, word, r, false)) return 0;
            want->value = r;
            return 1;
        case CDISASM_V850_OPK_VREG:
            if (!xv_vregister(t, &r) || !xv_put(a, word, r, false)) return 0;
            want->value = r;
            return 1;
        case CDISASM_V850_OPK_MEMI:
            if (!xv_memory(t, &disp, &r) || *disp || !xv_put(a, word, r, false)) return 0;
            want->value = r;
            want->reg = (uint8_t)r, want->check_reg = 1;
            return 1;
        case CDISASM_V850_OPK_MEM:
            if (!xv_memory(t, &disp, &r) || !xv_put(b, word, r, false)) return 0;
            if (*disp) {
                k = xv_value(ctx, disp, &v, &u);
                if (k <= 0) return k;
            }
            if (!xv_put(a, word, v, u)) return 0;
            want->value = v, want->reg = (uint8_t)r, want->check_reg = 1;
            if (u) *unresolved = true, want->set = 0;
            return 1;
        case CDISASM_V850_OPK_IMM:
        case CDISASM_V850_OPK_HEX:
            k = xv_value(ctx, t, &v, &u);
            if (k <= 0) return k;
            if (form->kind[i] == CDISASM_V850_OPK_HEX) {
                v = (int64_t)(uint32_t)v;
                if (!xv_put(a, word, v, u) && !(a->is_signed && xv_put(a, word, (int32_t)(uint32_t)v, u))) return 0;
            } else if (!xv_put(a, word, v, u)) {
                return 0;
            }
            want->value = v;
            if (u) *unresolved = true, want->set = 0;
            return 1;
        case CDISASM_V850_OPK_PCREL:
        case CDISASM_V850_OPK_PCNEG:
            k = xv_value(ctx, t, &v, &u);
            if (k <= 0) return k;
            v &= 0xFFFFFFFF;
            {
                uint32_t d = form->kind[i] == CDISASM_V850_OPK_PCREL ? (uint32_t)((uint64_t)v - ctx->pc) : (uint32_t)(ctx->pc - (uint64_t)v);
                int64_t dv = a->is_signed ? (int64_t)(int32_t)d : (int64_t)d;
                if (!xv_put(a, word, dv, u)) return 0;
            }
            want->value = v;
            if (u) *unresolved = true, want->set = 0;
            return 1;
        case CDISASM_V850_OPK_LIST:
            if (!xv_list(t, &r) || !xv_put(a, word, r, false)) return 0;
            want->value = r;
            return 1;
        case CDISASM_V850_OPK_COND:
        case CDISASM_V850_OPK_FCOND:
            if (!xv_named(t, form->kind[i] == CDISASM_V850_OPK_COND ? cdisasm_v850_cond_name : cdisasm_v850_fcond_name, 16, &r) || !xv_put(a, word, r, false))
                return 0;
            want->value = r;
            return 1;
        case CDISASM_V850_OPK_SREG:
        case CDISASM_V850_OPK_CACHE:
        case CDISASM_V850_OPK_PREF: {
            const char *(CDISASM_CALL *name)(uint32_t) = form->kind[i] == CDISASM_V850_OPK_SREG     ? cdisasm_v850_sreg_name
                                                         : form->kind[i] == CDISASM_V850_OPK_CACHE ? cdisasm_v850_cache_name
                                                                                                    : cdisasm_v850_pref_name;
            if (!xv_named(t, name, 128, &r)) {
                k = xv_value(ctx, t, &v, &u);
                if (k <= 0) return k;
                if (u) return xc_error(ctx, "system register / operation numbers must be known");
                r = (uint32_t)v;
                if (v < 0 || v > 127) return 0;
            }
            if (!xv_put(a, word, r, false)) return 0;
            want->value = r;
            return 1;
        }
        case CDISASM_V850_OPK_RANGE: {
            char *dash = strchr(t, '-');
            if (!dash) return 0;
            *dash = 0;
            if (!xv_register(xc_trim(t), &r) || !xv_register(xc_trim(dash + 1), &s) || !xv_put(a, word, r, false) || !xv_put(b, word, s, false)) return 0;
            want->value = r, want->reg = (uint8_t)s, want->check_reg = 1;
            return 1;
        }
        case CDISASM_V850_OPK_WIDTH: {
            /* bins: msb = width + lsb - 1, lsb from the position operand (already written) */
            int64_t lsb = cdisasm_v850_expr_value(b, *word);
            k = xv_value(ctx, t, &v, &u);
            if (k <= 0) return k;
            if (u) return xc_error(ctx, "bins width must be known");
            if (!xv_put(a, word, (int64_t)((uint64_t)v + (uint64_t)lsb - 1u), false)) return 0;
            want->value = v;
            return 1;
        }
        default: return 0;
    }
}

/* 1 when cdisasm decodes word as the form's mnemonic with the wanted operands */
static int xv_check(cdisasm_v850_cpu_id cpu, const cdisasm_v850_form *form, uint64_t word, uint64_t pc, const xv_want *want)
{
    uint8_t bytes[CDISASM_V850_MAX_LENGTH];
    cdisasm_v850_instruction in;
    uint32_t i;
    for (i = 0; i < CDISASM_V850_MAX_LENGTH; ++i) bytes[i] = (uint8_t)(word >> (8u * i));
    if (cdisasm_v850_decode(cpu, 0, bytes, form->length, pc, NULL, &in) != form->length || in.name_id != form->name_id ||
        in.operand_count != form->operand_count)
        return 0;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_v850_operand *op = &in.operand[i];
        if (!want[i].set) continue;
        if (op->type == CDISASM_V850_OPK_HEX || op->type == CDISASM_V850_OPK_PCREL || op->type == CDISASM_V850_OPK_PCNEG) {
            if ((uint32_t)op->value != (uint32_t)want[i].value) return 0;
        } else if (op->type == CDISASM_V850_OPK_WIDTH) {
            if ((uint64_t)op->value != (uint64_t)want[i].value) return 0;
        } else if (op->value != want[i].value) {
            return 0;
        }
        if (want[i].check_reg && op->reg != want[i].reg) return 0;
    }
    return 1;
}

static int xv_try(xc_context *ctx, uint32_t f, char **operands, size_t count, uint64_t *word, bool *unresolved)
{
    const cdisasm_v850_form *form = &cdisasm_v850_forms()[f];
    xv_want want[CDISASM_V850_MAX_OPERANDS];
    uint32_t i;
    char *operand[CDISASM_V850_MAX_OPERANDS + 1];
    static char zero[] = "0", r0[] = "r0";
    for (i = 0; i < count && i < CDISASM_V850_MAX_OPERANDS; ++i) operand[i] = operands[i];
    if (count + 1u == form->operand_count) {
        /* omitted trailing operands: dispose's jump register (r0: none), the V850E3V5 selID (0) */
        uint32_t last = form->operand_count - 1u;
        if (form->kind[last] == CDISASM_V850_OPK_REG && !strcmp(cdisasm_v850_name(form->name_id), "dispose")) operand[last] = r0, ++count;
        else if (form->kind[last] == CDISASM_V850_OPK_IMM && last > 0u &&
                 (form->kind[0] == CDISASM_V850_OPK_SREG || form->kind[1] == CDISASM_V850_OPK_SREG))
            operand[last] = zero, ++count;
    }
    operands = operand;
    if (count != form->operand_count) return 0;
    memset(want, 0, sizeof(want));
    *word = form->match;
    *unresolved = false;
    for (i = 0; i < form->operand_count; ++i) {
        int r = xv_operand(ctx, form, i, operands[i], word, &want[i], unresolved);
        if (r <= 0) return r;
    }
    *word = (*word & ~form->mask) | form->match;
    if (*unresolved) return 1;
    return xv_check(ctx->processor, form, *word, ctx->pc, want);
}

static int xv_find_name(const char *name)
{
    uint32_t lo = 0, hi = cdisasm_v850_name_count();
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_v850_name(mid), name);
        if (!c) return (int)mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

int xc_encode_v850(xc_context *ctx, const char *word, const char *text)
{
    static const char *const aliases[][2] = {{"bc", "bl"}, {"bz", "be"}, {"bnc", "bnl"}, {"bnz", "bne"}, {"bt", "br"}};
    char name[24], line[XV_TEXT], *operands[8];
    int name_id, split;
    size_t count, i;
    uint32_t f, best_length = 0xFFu, cpu_bit;
    uint64_t best = 0;
    bool cpu_rejected = false, best_unresolved = false;
    const cdisasm_v850_form *forms = cdisasm_v850_forms();
    ctx->size = 0;
    ctx->catalog_verified = true;
    if (strlen(word) >= sizeof(name) || strlen(text) >= sizeof(line)) return xc_error(ctx, "V850 statement too long");
    xv_copy(name, sizeof(name), word);
    for (i = 0; name[i]; ++i) name[i] = (char)tolower((unsigned char)name[i]);
    for (i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i)
        if (!strcmp(name, aliases[i][0])) xv_copy(name, sizeof(name), aliases[i][1]);
    xv_copy(line, sizeof(line), text);
    split = xc_split(line, operands, 8);
    if (split < 0) return xc_error(ctx, "invalid V850 operands (unbalanced syntax or too many operands)");
    count = (size_t)split;
    name_id = xv_find_name(name);
    if (name_id < 0) return xc_error(ctx, "unknown V850 mnemonic '%s'", name);
    cpu_bit = 1u << (ctx->processor & 0xFFFFu);
    for (f = 0; f < cdisasm_v850_form_count(); ++f) {
        bool unresolved = false;
        uint64_t w = 0;
        int r;
        if (forms[f].name_id != (uint16_t)name_id || forms[f].length >= best_length) continue;
        if (!(forms[f].cpus & cpu_bit)) {
            /* would it fit on another CPU? (for the message) */
            cdisasm_v850_cpu_id saved = ctx->processor;
            uint32_t c;
            for (c = 0; c < CDISASM_V850_CPU_COUNT && !cpu_rejected; ++c) {
                if (!(forms[f].cpus & (1u << c))) continue;
                ctx->processor = CDISASM_CPU_GROUP_V850 | c;
                r = xv_try(ctx, f, operands, count, &w, &unresolved);
                ctx->processor = saved;
                if (r < 0) return 0;
                if (r) cpu_rejected = true;
            }
            continue;
        }
        r = xv_try(ctx, f, operands, count, &w, &unresolved);
        if (r < 0) return 0;
        if (!r) continue;
        best_length = forms[f].length;
        best_unresolved = unresolved;
        best = w;
    }
    if (best_length == 0xFFu) {
        if (cpu_rejected) return xc_error(ctx, "%s: not available on %s", name, cdisasm_v850_cpu_name(ctx->processor));
        return xc_error(ctx, "%s: invalid operands", name);
    }
    if (best_unresolved && ctx->final) return xc_error(ctx, "undefined symbol in V850 operand");
    for (i = 0; i < best_length; ++i) ctx->bytes[i] = (uint8_t)(best >> (8u * i));
    ctx->size = best_length;
    return 1;
}

int xc_v850_processor_valid(xc_context *ctx)
{
    if (!cdisasm_v850_cpu_name(ctx->processor)) return xc_error(ctx, "unknown V850 processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode != 0u) return xc_error(ctx, "V850 mode must be 0");
    return 1;
}

#else

int xc_encode_v850(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "V850 support is disabled in this xxasm build");
}

int xc_v850_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "V850 support is disabled in this xxasm build");
}

#endif
