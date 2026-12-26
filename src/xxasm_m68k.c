/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* Motorola 68000-family encoder.
 *
 * There is no instruction catalog of its own: the encoder walks cdisasm's
 * generated form table (cdisasm_m68k_forms()), fills the form's fields from
 * the parsed operands, builds the extension words, and accepts a candidate
 * only when cdisasm decodes it back to the same instruction with the same
 * operand values under the selected CPU features. Operand syntax is Motorola
 * (move.l (8,a0),d1, ([bd,a0,d1.l*4],od), d0-d7/a0-a6, d1{5:8}); registers may
 * carry GNU's % prefix. Branch and PC-relative operands are target
 * addresses. Among the encodings that verify, the shortest (or, with
 * `encoding longest`, the longest) that is not shorter than the previous
 * pass is chosen, so layout only grows. ColdFire uses the same table under
 * its own features: MAC/EMAC operands are d1.u / d2.l<< / (a0)& / acc0
 * (GNU's %d1u, separate <<, and %acc spellings are accepted). */
#include "xxasm_internal.h"
#include "xxasm_float.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_M68K

#include <cdisasm/cdisasm_m68k.h>

#define XK_TEXT 160

enum {
    XK_NONE,
    XK_DREG,
    XK_AREG,
    XK_FPREG,
    XK_NAME,   /* ccr, sr, usp, control/FPU/MMU registers, caches, sfc/dfc */
    XK_IMM,    /* #expr */
    XK_EA,     /* memory forms, see ea_shape */
    XK_LIST,   /* register list (D/A or FP) */
    XK_PAIR,   /* dX:dY */
    XK_RPAIR,  /* (Rn):(Rn) */
    XK_FSC,    /* fpC:fpS */
    XK_BF,     /* {offset:width} */
    XK_KFAC,   /* {#k} */
    XK_KDYN,   /* {dN} */
    XK_EXPR,   /* bare expression: absolute address or branch target */
    XK_MACREG, /* MAC register with a .u/.l half and/or a << / >> shift */
    XK_MASK,   /* "&" after a MAC load EA */
};

enum {
    XS_IND,
    XS_POSTINC,
    XS_PREDEC,
    XS_DISP,
    XS_INDEX,
    XS_ABS,
    XS_MEMIND
};

typedef struct xk_operand {
    int kind;
    int reg, reg2;
    char name[16];
    /* EA */
    int shape;
    int base;       /* 0-7 An, 8 PC, -1 none */
    bool zbase;     /* za0-za7 / zpc */
    int index;      /* 0-15 (8+ An), -1 none */
    int index_size; /* 2 or 4 */
    int scale;
    bool has_disp;
    uint64_t disp;
    int disp_size; /* 0 auto, 2 .w, 4 .l */
    bool post;     /* post-indexed memory indirect */
    bool has_outer;
    uint64_t outer;
    int outer_size;
    int abs_size; /* absolute: 0 auto, 2, 4 */
    /* values */
    uint64_t value;
    uint32_t value_high;
    bool unresolved;
    char text[XK_TEXT]; /* immediate text (FPU literals) */
    uint32_t list;
    bool fp_list, ctl_list;
    bool off_reg, width_reg;
    uint32_t offset, width;
    /* MAC: half -1 none, 0 .l, 1 .u; sf 0 none, 1 <<, 3 >>. reg2 = 1 for An. */
    int half, sf;
} xk_operand;

static uint64_t xk_features(const xc_context *ctx);

static bool xk_is(const char *a, const char *b)
{
    return xc_equal(a, b) != 0;
}

static void xk_lower(char *text)
{
    for (; *text; ++text) *text = (char)tolower((unsigned char)*text);
}

static void xk_copy(char *out, size_t capacity, const char *text, size_t length)
{
    if (length >= capacity) length = capacity - 1;
    memcpy(out, text, length);
    out[length] = 0;
}

/* Register token: returns XK_DREG/XK_AREG/XK_FPREG with *reg, or XK_NONE. */
static int xk_register(const char *token, int *reg)
{
    char t[16];
    xk_copy(t, sizeof(t), token[0] == '%' ? token + 1 : token, strlen(token[0] == '%' ? token + 1 : token));
    xk_lower(t);
    if ((t[0] == 'd' || t[0] == 'a') && t[1] >= '0' && t[1] <= '7' && !t[2]) {
        *reg = t[1] - '0';
        return t[0] == 'd' ? XK_DREG : XK_AREG;
    }
    if (!strcmp(t, "sp") || !strcmp(t, "ssp")) {
        *reg = 7;
        return XK_AREG;
    }
    if (t[0] == 'f' && t[1] == 'p' && t[2] >= '0' && t[2] <= '7' && !t[3]) {
        *reg = t[2] - '0';
        return XK_FPREG;
    }
    return XK_NONE;
}

static const char *const xk_names[] = {"ccr", "sr",  "usp", "fpcr", "fpsr", "fpiar", "tc",   "srp",  "crp",   "mmusr", "psr",  "tt0", "tt1", "val", "dc",  "ic", "bc",
                                       "nc",  "sfc", "dfc", "cacr", "itt0", "itt1",  "dtt0", "dtt1", "buscr", "vbr",   "caar", "msp", "isp", "urp", "pcr", "pc"};
/* ColdFire movec registers and MAC/EMAC registers: names only on processors
 * that have them, so they stay usable as symbols elsewhere. */
static const char *const xk_cf_names[] = {"asid",    "acr0",    "acr1",    "acr2", "acr3",     "mmubar",  "rombar0",
                                          "rombar1", "rambar0", "rambar1", "mpcr", "edrambar", "secmbar", "mbar"};
static const char *const xk_mac_names[] = {"acc", "acc0", "acc1", "acc2", "acc3", "macsr", "mask", "accext01", "accext23"};

static bool xk_find_name(const char *t, const char *const *names, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i)
        if (!strcmp(t, names[i])) return true;
    return false;
}

/* ctx NULL: 68000-family names only. */
static bool xk_name(xc_context *ctx, const char *token, char *out)
{
    char t[16];
    uint64_t features = ctx ? xk_features(ctx) : 0;
    const char *p = token[0] == '%' ? token + 1 : token;
    if (strlen(p) >= sizeof(t)) return false;
    xk_copy(t, sizeof(t), p, strlen(p));
    xk_lower(t);
    if (xk_find_name(t, xk_names, sizeof(xk_names) / sizeof(xk_names[0])) ||
        ((features & CDISASM_M68K_FEATURE_CF) && xk_find_name(t, xk_cf_names, sizeof(xk_cf_names) / sizeof(xk_cf_names[0]))) ||
        ((features & (CDISASM_M68K_FEATURE_MAC | CDISASM_M68K_FEATURE_EMAC)) && xk_find_name(t, xk_mac_names, sizeof(xk_mac_names) / sizeof(xk_mac_names[0])))) {
        strcpy(out, !strcmp(t, "psr") ? "mmusr" : t);
        return true;
    }
    return false;
}

static int xk_eval(xc_context *ctx, const char *text, uint64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    int ok;
    ctx->unresolved = false;
    ok = xc_eval(ctx, text, value);
    *unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    return ok;
}

/* "d1.w*4" / "a2.l" / "d0" index register. long_default: an unsized index
 * is .l (ColdFire has only long indexes). */
static bool xk_index(const char *text, xk_operand *op, bool long_default)
{
    char t[24], *dot, *star;
    int kind, reg;
    xk_copy(t, sizeof(t), text, strlen(text));
    op->index_size = long_default ? 4 : 2;
    op->scale = 1;
    star = strchr(t, '*');
    if (star) {
        *star = 0;
        op->scale = atoi(star + 1);
        if (op->scale != 1 && op->scale != 2 && op->scale != 4 && op->scale != 8) return false;
    }
    dot = strrchr(t, '.');
    if (dot) {
        if (xk_is(dot, ".w")) op->index_size = 2;
        else if (xk_is(dot, ".l")) op->index_size = 4;
        else return false;
        *dot = 0;
    }
    kind = xk_register(xc_trim(t), &reg);
    if (kind != XK_DREG && kind != XK_AREG) return false;
    op->index = reg + (kind == XK_AREG ? 8 : 0);
    return true;
}

/* Base register: an, sp, pc, za0-za7, zpc. */
static bool xk_base(const char *text, xk_operand *op)
{
    char t[16];
    int reg;
    const char *p = text[0] == '%' ? text + 1 : text;
    if (strlen(p) >= sizeof(t)) return false;
    xk_copy(t, sizeof(t), p, strlen(p));
    xk_lower(t);
    if (!strcmp(t, "pc")) return op->base = 8, op->zbase = false, true;
    if (!strcmp(t, "zpc")) return op->base = 8, op->zbase = true, true;
    if (t[0] == 'z' && xk_register(t + 1, &reg) == XK_AREG) return op->base = reg, op->zbase = true, true;
    if (xk_register(t, &reg) == XK_AREG) return op->base = reg, op->zbase = false, true;
    return false;
}

/* Displacement with an optional .w/.l size. */
static int xk_displacement(xc_context *ctx, const char *text, uint64_t *value, int *size, bool *unresolved)
{
    char t[XK_TEXT];
    size_t n = strlen(text);
    bool u;
    xk_copy(t, sizeof(t), text, n);
    *size = 0;
    if (n > 2 && t[n - 2] == '.' && (tolower((unsigned char)t[n - 1]) == 'w' || tolower((unsigned char)t[n - 1]) == 'l')) {
        *size = tolower((unsigned char)t[n - 1]) == 'w' ? 2 : 4;
        t[n - 2] = 0;
    }
    if (!xk_eval(ctx, xc_trim(t), value, &u)) return 0;
    *unresolved = *unresolved || u;
    return 1;
}

static int xk_split_parts(char *text, char **parts, int capacity)
{
    return xc_split(text, parts, (size_t)capacity);
}

/* Contents of a () group: [bd,]base[,index] or an absolute expression. */
static int xk_group(xc_context *ctx, char *inner, xk_operand *op)
{
    char *parts[4];
    int count, i;
    bool cf = (xk_features(ctx) & CDISASM_M68K_FEATURE_CF) != 0;
    op->base = -1;
    op->index = -1;
    if (inner[0] == '[') {
        /* ([bd,base,index],index,od) memory indirect. */
        char *close = strchr(inner, ']');
        char bracket[XK_TEXT], rest[XK_TEXT];
        if (!close) return xc_error(ctx, "missing ']' in memory-indirect operand");
        xk_copy(bracket, sizeof(bracket), inner + 1, (size_t)(close - inner - 1));
        xk_copy(rest, sizeof(rest), close + 1, strlen(close + 1));
        op->shape = XS_MEMIND;
        count = *xc_trim(bracket) ? xk_split_parts(bracket, parts, 4) : 0;
        for (i = 0; i < count; ++i) {
            if (xk_base(parts[i], op)) continue;
            if (op->base >= 0 && op->index < 0 && xk_index(parts[i], op, cf)) continue;
            if (!op->has_disp && op->base < 0 && op->index < 0) {
                if (!xk_displacement(ctx, parts[i], &op->disp, &op->disp_size, &op->unresolved)) return 0;
                op->has_disp = true;
                continue;
            }
            return xc_error(ctx, "invalid memory-indirect component '%s'", parts[i]);
        }
        {
            char *r = xc_trim(rest);
            if (*r == ',') ++r;
            count = *xc_trim(r) ? xk_split_parts(r, parts, 3) : 0;
            for (i = 0; i < count; ++i) {
                if (op->index < 0 && xk_index(parts[i], op, cf)) {
                    op->post = true;
                    continue;
                }
                if (!op->has_outer) {
                    if (!xk_displacement(ctx, parts[i], &op->outer, &op->outer_size, &op->unresolved)) return 0;
                    op->has_outer = true;
                    continue;
                }
                return xc_error(ctx, "invalid memory-indirect component '%s'", parts[i]);
            }
        }
        return 1;
    }
    count = xk_split_parts(inner, parts, 4);
    if (count < 1) return xc_error(ctx, "empty () operand");
    for (i = 0; i < count; ++i) {
        if (op->base < 0 && xk_base(parts[i], op)) continue;
        if (op->index < 0 && (op->base >= 0 || op->has_disp) && xk_index(parts[i], op, cf)) continue;
        if (!op->has_disp && op->base < 0 && op->index < 0) {
            if (!xk_displacement(ctx, parts[i], &op->disp, &op->disp_size, &op->unresolved)) return 0;
            op->has_disp = true;
            continue;
        }
        return xc_error(ctx, "invalid operand component '%s'", parts[i]);
    }
    if (op->base < 0 && op->index < 0) {
        op->shape = XS_ABS;
        op->value = op->disp;
        op->abs_size = op->disp_size;
        op->has_disp = false;
        return 1;
    }
    op->shape = op->index >= 0 || op->zbase || op->disp_size ? XS_INDEX : op->has_disp || op->base == 8 ? XS_DISP : XS_IND;
    if (op->base < 0) return xc_error(ctx, "indexed operand requires a base register (use za0 or zpc to suppress it)");
    return 1;
}

/* Register lists: d0-d3/a0/a5-a6, fp0-fp7, fpcr/fpsr. */
static bool xk_list(const char *text, xk_operand *op)
{
    char t[XK_TEXT], *item, *next;
    bool any = false, fp = false, ctl = false, general = false;
    uint32_t mask = 0;
    if (!strchr(text, '/') && !strchr(text, '-')) return false;
    xk_copy(t, sizeof(t), text, strlen(text));
    for (item = t; item; item = next) {
        char *dash, name[16];
        next = strchr(item, '/');
        if (next) *next++ = 0;
        dash = strchr(item, '-');
        int k1, r1, k2 = XK_NONE, r2 = 0;
        item = xc_trim(item);
        if (!dash && xk_name(NULL, item, name)) {
            if (!strcmp(name, "fpcr")) mask |= 4u;
            else if (!strcmp(name, "fpsr")) mask |= 2u;
            else if (!strcmp(name, "fpiar")) mask |= 1u;
            else return false;
            ctl = true;
            any = true;
            continue;
        }
        if (dash) *dash = 0;
        k1 = xk_register(xc_trim(item), &r1);
        if (dash) k2 = xk_register(xc_trim(dash + 1), &r2);
        else k2 = k1, r2 = r1;
        if (k1 == XK_NONE || k1 != k2 || r2 < r1) return false;
        if (k1 == XK_FPREG) fp = true;
        else general = true;
        for (; r1 <= r2; ++r1) mask |= 1u << (r1 + (k1 == XK_AREG ? 8 : 0));
        any = true;
    }
    if (!any || (fp + ctl + general) != 1) return false;
    op->kind = XK_LIST;
    op->list = mask;
    op->fp_list = fp;
    op->ctl_list = ctl;
    return true;
}

static int xk_parse(xc_context *ctx, const char *source, xk_operand *op)
{
    char text[XK_TEXT];
    size_t n;
    int kind, reg;
    memset(op, 0, sizeof(*op));
    op->base = op->index = -1;
    op->half = -1;
    xk_copy(text, sizeof(text), source, strlen(source));
    n = strlen(text);
    if (!n) return xc_error(ctx, "empty operand");
    if (xk_features(ctx) & (CDISASM_M68K_FEATURE_MAC | CDISASM_M68K_FEATURE_EMAC)) {
        /* MAC registers: d1.u, d2.l<<, a3>>, %d1u (GNU). */
        char t[XK_TEXT];
        size_t m = n;
        int sf = 0, half = -1;
        xk_copy(t, sizeof(t), text, n);
        if (m > 2 && (!strcmp(t + m - 2, "<<") || !strcmp(t + m - 2, ">>"))) {
            sf = t[m - 1] == '<' ? 1 : 3;
            t[m -= 2] = 0;
        }
        if (m > 2 && t[m - 2] == '.' && (tolower((unsigned char)t[m - 1]) == 'u' || tolower((unsigned char)t[m - 1]) == 'l')) {
            half = tolower((unsigned char)t[m - 1]) == 'u';
            t[m -= 2] = 0;
        } else if (t[0] == '%' && m == 4 && (tolower((unsigned char)t[3]) == 'u' || tolower((unsigned char)t[3]) == 'l')) {
            half = tolower((unsigned char)t[3]) == 'u';
            t[m -= 1] = 0;
        }
        if (sf || half >= 0) {
            kind = xk_register(xc_trim(t), &reg);
            if (kind == XK_DREG || kind == XK_AREG) {
                op->kind = XK_MACREG;
                op->reg = reg;
                op->reg2 = kind == XK_AREG;
                op->half = half;
                op->sf = sf;
                return 1;
            }
        }
    }
    if (text[0] == '#') {
        op->kind = XK_IMM;
        xk_copy(op->text, sizeof(op->text), xc_trim(text + 1), strlen(xc_trim(text + 1)));
        return 1;
    }
    if (text[0] == '{' && text[n - 1] == '}') {
        char inner[XK_TEXT], *colon;
        xk_copy(inner, sizeof(inner), text + 1, n - 2);
        colon = strchr(inner, ':');
        if (colon) {
            uint64_t v;
            bool u = false;
            *colon = 0;
            op->kind = XK_BF;
            if (xk_register(xc_trim(inner), &reg) == XK_DREG) op->off_reg = true, op->offset = (uint32_t)reg;
            else if (!xk_eval(ctx, xc_trim(inner), &v, &u)) return 0;
            else op->offset = (uint32_t)v;
            if (xk_register(xc_trim(colon + 1), &reg) == XK_DREG) op->width_reg = true, op->width = (uint32_t)reg;
            else if (!xk_eval(ctx, xc_trim(colon + 1), &v, &u)) return 0;
            else op->width = (uint32_t)v;
            op->unresolved = u;
            return 1;
        }
        if (inner[0] == '#') {
            op->kind = XK_KFAC;
            return xk_eval(ctx, inner + 1, &op->value, &op->unresolved);
        }
        if (xk_register(xc_trim(inner), &reg) == XK_DREG) {
            op->kind = XK_KDYN;
            op->reg = reg;
            return 1;
        }
        return xc_error(ctx, "invalid {} operand '%s'", text);
    }
    kind = xk_register(text, &reg);
    if (kind != XK_NONE) {
        op->kind = kind;
        op->reg = reg;
        return 1;
    }
    if (xk_name(ctx, text, op->name)) {
        op->kind = XK_NAME;
        return 1;
    }
    if (xk_list(text, op)) return 1;
    {
        /* Pairs: dX:dY, fpC:fpS, (Rn):(Rn). */
        char *colon = strchr(text, ':');
        if (colon && !strchr(text, '[')) {
            char left[XK_TEXT], right[XK_TEXT];
            int k1, k2, r1, r2;
            xk_copy(left, sizeof(left), text, (size_t)(colon - text));
            xk_copy(right, sizeof(right), colon + 1, strlen(colon + 1));
            if (left[0] == '(' && right[0] == '(') {
                size_t ln = strlen(left), rn = strlen(right);
                if (left[ln - 1] != ')' || right[rn - 1] != ')') return xc_error(ctx, "invalid register pair '%s'", text);
                left[ln - 1] = right[rn - 1] = 0;
                k1 = xk_register(xc_trim(left + 1), &r1);
                k2 = xk_register(xc_trim(right + 1), &r2);
                if ((k1 != XK_DREG && k1 != XK_AREG) || (k2 != XK_DREG && k2 != XK_AREG)) return xc_error(ctx, "invalid register pair '%s'", text);
                op->kind = XK_RPAIR;
                op->reg = r1 + (k1 == XK_AREG ? 8 : 0);
                op->reg2 = r2 + (k2 == XK_AREG ? 8 : 0);
                return 1;
            }
            k1 = xk_register(xc_trim(left), &r1);
            k2 = xk_register(xc_trim(right), &r2);
            if (k1 == XK_DREG && k2 == XK_DREG) return op->kind = XK_PAIR, op->reg = r1, op->reg2 = r2, 1;
            if (k1 == XK_FPREG && k2 == XK_FPREG) return op->kind = XK_FSC, op->reg = r1, op->reg2 = r2, 1;
        }
    }
    if (text[0] == '-' && text[1] == '(' && text[n - 1] == ')') {
        char inner[XK_TEXT];
        xk_copy(inner, sizeof(inner), text + 2, n - 3);
        if (xk_register(xc_trim(inner), &reg) == XK_AREG) {
            op->kind = XK_EA;
            op->shape = XS_PREDEC;
            op->base = reg;
            return 1;
        }
    }
    if (text[0] == '(' && n > 2 && text[n - 1] == '+' && text[n - 2] == ')') {
        char inner[XK_TEXT];
        xk_copy(inner, sizeof(inner), text + 1, n - 3);
        if (xk_register(xc_trim(inner), &reg) == XK_AREG) {
            op->kind = XK_EA;
            op->shape = XS_POSTINC;
            op->base = reg;
            return 1;
        }
    }
    {
        /* (…), (…).w/.l, or disp(…) with the group at the end. */
        int size = 0;
        size_t end = n;
        if (n > 2 && text[n - 2] == '.' && text[n - 3] == ')' && (tolower((unsigned char)text[n - 1]) == 'w' || tolower((unsigned char)text[n - 1]) == 'l')) {
            size = tolower((unsigned char)text[n - 1]) == 'w' ? 2 : 4;
            end = n - 2;
        }
        if (end && text[end - 1] == ')') {
            int depth = 0;
            size_t i = end;
            while (i-- > 0) {
                if (text[i] == ')') ++depth;
                else if (text[i] == '(' && --depth == 0) break;
            }
            if (depth == 0 && i < end) {
                char inner[XK_TEXT], prefix[XK_TEXT];
                xk_copy(inner, sizeof(inner), text + i + 1, end - i - 2);
                xk_copy(prefix, sizeof(prefix), text, i);
                if (!*xc_trim(prefix) || xc_trim(prefix)[strlen(xc_trim(prefix)) - 1] != ')') {
                    char *pre = xc_trim(prefix);
                    if (*pre) {
                        /* Old syntax d(An) / d(An,Xn): the displacement precedes the group. */
                        char combined[XK_TEXT * 2];
                        snprintf(combined, sizeof(combined), "%s,%s", pre, inner);
                        xk_copy(inner, sizeof(inner), combined, strlen(combined));
                    }
                    op->kind = XK_EA;
                    if (!xk_group(ctx, xc_trim(inner), op)) return 0;
                    if (size) {
                        if (op->shape != XS_ABS) return xc_error(ctx, ".w/.l applies to absolute addresses");
                        op->abs_size = size;
                    }
                    return 1;
                }
            }
        }
    }
    {
        /* Bare expression, optionally expr.w / expr.l (absolute size). */
        int size = 0;
        if (n > 2 && text[n - 2] == '.' && (tolower((unsigned char)text[n - 1]) == 'w' || tolower((unsigned char)text[n - 1]) == 'l') &&
            (isxdigit((unsigned char)text[n - 3]) || isalnum((unsigned char)text[n - 3]) || text[n - 3] == '_' || text[n - 3] == ')')) {
            size = tolower((unsigned char)text[n - 1]) == 'w' ? 2 : 4;
            text[n - 2] = 0;
        }
        op->kind = XK_EXPR;
        op->abs_size = size;
        return xk_eval(ctx, text, &op->value, &op->unresolved);
    }
}

/* Splits "ea{bf}" and "ea{#k}" into two operands. */
static int xk_parse_all(xc_context *ctx, const xc_instruction *instruction, xk_operand *ops, size_t *count)
{
    size_t i;
    *count = 0;
    for (i = 0; i < instruction->count; ++i) {
        char text[XK_TEXT];
        const char *src = instruction->operands[i];
        size_t n = strlen(src);
        char *brace;
        xk_copy(text, sizeof(text), src, n);
        brace = n && text[n - 1] == '}' ? strrchr(text, '{') : NULL;
        if (brace && brace != text) {
            if (*count + 2 > CDISASM_M68K_MAX_OPERANDS) return xc_error(ctx, "too many operands");
            if (!xk_parse(ctx, brace, &ops[*count + 1])) return 0;
            *brace = 0;
            if (!xk_parse(ctx, xc_trim(text), &ops[*count])) return 0;
            *count += 2;
            continue;
        }
        if (*count && (!strcmp(xc_trim(text), "<<") || !strcmp(xc_trim(text), ">>"))) {
            /* GNU writes the MAC shift as its own operand after Rx. */
            xk_operand *prev = &ops[*count - 1];
            if (prev->kind == XK_DREG || prev->kind == XK_AREG) {
                prev->reg2 = prev->kind == XK_AREG;
                prev->kind = XK_MACREG;
                prev->half = -1;
            }
            if (prev->kind != XK_MACREG || prev->sf) return xc_error(ctx, "'%s' must follow a MAC register", xc_trim(text));
            prev->sf = xc_trim(text)[0] == '<' ? 1 : 3;
            continue;
        }
        if (n > 1 && text[n - 1] == '&') {
            /* MAC load with the MASK register: (a0)& */
            if (*count + 2 > CDISASM_M68K_MAX_OPERANDS) return xc_error(ctx, "too many operands");
            text[n - 1] = 0;
            if (!xk_parse(ctx, xc_trim(text), &ops[*count])) return 0;
            memset(&ops[*count + 1], 0, sizeof(ops[0]));
            ops[*count + 1].kind = XK_MASK;
            ops[*count + 1].half = -1;
            *count += 2;
            continue;
        }
        if (*count + 1 > CDISASM_M68K_MAX_OPERANDS) return xc_error(ctx, "too many operands");
        if (!xk_parse(ctx, text, &ops[*count])) return 0;
        ++*count;
    }
    return 1;
}

/* ---- immediates ---------------------------------------------------------- */

/* A literal that strtod consumes completely and that is not an integer. */
static bool xk_float_literal(const char *text)
{
    char *end;
    if (text[0] == '$' || (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))) return false;
    (void)xc_strtod_c(text, &end);
    if (end == text || *end) return false;
    return strpbrk(text, ".eEnN") != NULL;
}

/* IEEE extended (96-bit image: sign/exponent word, 16 zero bits, 64-bit mantissa). */
static void xk_extended(double value, uint32_t *high, uint64_t *low)
{
    uint64_t bits, mantissa;
    int exponent, sign;
    memcpy(&bits, &value, sizeof(bits));
    sign = (int)(bits >> 63);
    exponent = (int)((bits >> 52) & 0x7ff);
    mantissa = bits & UINT64_C(0xfffffffffffff);
    if (exponent == 0 && mantissa == 0) {
        *high = (uint32_t)sign << 31;
        *low = 0;
        return;
    }
    if (exponent == 0x7ff) {
        *high = ((uint32_t)sign << 31) | (UINT32_C(0x7fff) << 16);
        *low = mantissa ? (UINT64_C(1) << 63) | (mantissa << 11) : 0;
        return;
    }
    if (exponent == 0) {
        /* Denormal double: normalize. */
        int shift = 0;
        while (!(mantissa & (UINT64_C(1) << 52))) mantissa <<= 1, ++shift;
        exponent = 1 - shift;
        mantissa &= UINT64_C(0xfffffffffffff);
    }
    *high = ((uint32_t)sign << 31) | ((uint32_t)(exponent - 1023 + 16383) << 16);
    *low = (UINT64_C(1) << 63) | (mantissa << 11);
}

/* Immediate of `size` ('b','w','l','s','d','x','p' or 'q') into bytes. */
static int xk_immediate(xc_context *ctx, const xk_operand *op, char size, unsigned bytes, uint8_t *out, uint64_t *value, uint32_t *high)
{
    bool u = false;
    unsigned i;
    *high = 0;
    if ((size == 's' || size == 'd' || size == 'x') && xk_float_literal(op->text)) {
        char *end;
        double d = xc_strtod_c(op->text, &end);
        if (end == op->text || *xc_trim(end)) return xc_error(ctx, "invalid floating-point immediate '%s'", op->text);
        if (size == 's') {
            float f = (float)d;
            uint32_t w;
            memcpy(&w, &f, sizeof(w));
            *value = w;
        } else if (size == 'd') {
            memcpy(value, &d, sizeof(*value));
        } else {
            xk_extended(d, high, value);
        }
    } else if (size == 'x' || size == 'p') {
        /* 96-bit pattern: $ followed by up to 24 hex digits. */
        const char *t = op->text;
        uint64_t lo = 0;
        uint32_t hi = 0;
        if (*t == '$') ++t;
        else if (t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) t += 2;
        else return xc_error(ctx, ".%c immediates are $hex bit patterns (or decimal floats for .x)", size);
        for (; *t; ++t) {
            int d = isdigit((unsigned char)*t) ? *t - '0' : isxdigit((unsigned char)*t) ? tolower((unsigned char)*t) - 'a' + 10 : -1;
            if (d < 0) return xc_error(ctx, "invalid hex digit in '%s'", op->text);
            if (hi >> 28) return xc_error(ctx, "immediate exceeds 96 bits");
            hi = (hi << 4) | (uint32_t)(lo >> 60);
            lo = (lo << 4) | (uint64_t)d;
        }
        *value = lo;
        *high = hi;
    } else {
        if (!xk_eval(ctx, op->text, value, &u)) return 0;
        if (!u && ctx->final) {
            int64_t s = (int64_t)*value;
            if (bytes == 1 && (s < -128 || s > 255)) return xc_error(ctx, "byte immediate out of range");
            if (bytes == 2 && (s < -32768 || s > 65535)) return xc_error(ctx, "word immediate out of range");
            if (bytes == 4 && (s < -(int64_t)0x80000000 || s > (int64_t)UINT32_MAX)) return xc_error(ctx, "long immediate out of range");
        }
    }
    if (bytes == 1) {
        out[0] = 0;
        out[1] = (uint8_t)*value;
        *value &= 0xffu;
        return 2;
    }
    if (bytes == 12) {
        out[0] = (uint8_t)(*high >> 24), out[1] = (uint8_t)(*high >> 16), out[2] = (uint8_t)(*high >> 8), out[3] = (uint8_t)*high;
        for (i = 0; i < 8; ++i) out[4 + i] = (uint8_t)(*value >> (56 - 8 * i));
        return 12;
    }
    for (i = 0; i < bytes; ++i) out[i] = (uint8_t)(*value >> (8 * (bytes - 1 - i)));
    if (bytes < 8) *value &= (UINT64_C(1) << (8 * bytes)) - 1u;
    return (int)bytes;
}

/* ---- encoding ------------------------------------------------------------ */

typedef struct xk_build {
    uint32_t words[3];
    uint8_t ext[CDISASM_M68K_MAX_LENGTH];
    size_t ext_size;
    unsigned word_count;
    uint64_t address;
    uint8_t field_known[3][16];
    bool predec;        /* the instruction's EA operand is -(An) (movem mask order) */
    unsigned ctl_count; /* registers in an fmovem.l control list */
} xk_build;

static void xk_set(xk_build *b, const cdisasm_m68k_field *f, uint32_t value)
{
    uint32_t mask;
    if (!f->width) return;
    mask = ((1u << f->width) - 1u) << f->lsb;
    b->words[f->word] = (b->words[f->word] & ~mask) | ((value << f->lsb) & mask);
    b->field_known[f->word][f->lsb] = 1;
}

static uint32_t xk_get(const xk_build *b, const cdisasm_m68k_field *f)
{
    if (!f->width) return f->literal;
    return (b->words[f->word] >> f->lsb) & ((1u << f->width) - 1u);
}

static bool xk_known(const xk_build *b, const cdisasm_m68k_field *f)
{
    return !f->width || b->field_known[f->word][f->lsb];
}

static int xk_put(xk_build *b, const uint8_t *bytes, size_t size)
{
    if (2u * b->word_count + b->ext_size + size > CDISASM_M68K_MAX_LENGTH) return 0;
    memcpy(b->ext + b->ext_size, bytes, size);
    b->ext_size += size;
    return 1;
}

static int xk_put16(xk_build *b, uint32_t value)
{
    uint8_t bytes[2] = {(uint8_t)(value >> 8), (uint8_t)value};
    return xk_put(b, bytes, 2);
}

static int xk_put32(xk_build *b, uint32_t value)
{
    return xk_put16(b, value >> 16) && xk_put16(b, value & 0xffffu);
}

static uint64_t xk_here(const xk_build *b)
{
    return b->address + 2u * b->word_count + b->ext_size;
}

static bool xk_fits(int64_t value, unsigned bits)
{
    int64_t limit = (int64_t)1 << (bits - 1);
    return value >= -limit && value < limit;
}

static int64_t xk_signed32(uint64_t value)
{
    return (int64_t)(int32_t)(uint32_t)value;
}

/* EA variants: 0 shortest encoding, larger = longer alternatives. Returns
 * 0 when `variant` does not exist for this operand, -1 on a hard error. */
static int xk_encode_ea(xc_context *ctx, xk_build *b, const cdisasm_m68k_form *form, const cdisasm_m68k_form_operand *spec, const xk_operand *op, unsigned variant,
                        uint64_t features)
{
    uint32_t modes = cdisasm_m68k_ea_class_modes(spec->ea_class);
    const cdisasm_m68k_field *mode_field = &spec->field[0], *reg_field = &spec->field[1];
    bool full = (features & CDISASM_M68K_FEATURE_FULLEA) != 0;
#define USE(mode, reg) (xk_set(b, mode_field, (mode)), xk_set(b, reg_field, (reg)))
#define ALLOWED(index) ((modes >> (index)) & 1u)
    switch (op->kind) {
        case XK_DREG:
            if (variant || !ALLOWED(0)) return 0;
            USE(0, op->reg);
            return 1;
        case XK_AREG:
            if (variant || !ALLOWED(1)) return 0;
            USE(1, op->reg);
            return 1;
        case XK_IMM: {
            uint8_t bytes[16];
            uint64_t value;
            uint32_t high;
            unsigned n = form->imm_bytes;
            int written;
            if (variant || !ALLOWED(11)) return 0;
            if (!n) {
                /* fmovem.l #imm,<list>: one long per register. */
                n = 4u * b->ctl_count;
                if (n == 8) {
                    xk_operand copy = *op;
                    written = xk_immediate(ctx, &copy, 'd', 8, bytes, &value, &high);
                } else if (n == 12) {
                    written = xk_immediate(ctx, op, 'p', 12, bytes, &value, &high);
                } else {
                    written = xk_immediate(ctx, op, 'l', 4, bytes, &value, &high);
                }
            } else {
                written = xk_immediate(ctx, op, form->size, form->size == 'b' ? 1u : n, bytes, &value, &high);
            }
            if (written <= 0) return -1;
            USE(7, 4);
            return xk_put(b, bytes, (size_t)written);
        }
        case XK_EXPR: {
            /* Absolute address: abs.W when it sign-extends from 16 bits (or
             * while still unresolved; layout grows to abs.L if needed). */
            int choices[2];
            unsigned n = 0;
            bool word_ok = op->unresolved || xk_fits(xk_signed32(op->value), 16);
            if (op->abs_size != 4 && (word_ok || op->abs_size == 2)) choices[n++] = 2;
            if (op->abs_size != 2) choices[n++] = 4;
            if (variant >= n) return 0;
            if (choices[variant] == 2) {
                if (!ALLOWED(7)) return 0;
                USE(7, 0);
                return xk_put16(b, (uint32_t)op->value & 0xffffu);
            }
            if (!ALLOWED(8)) return 0;
            USE(7, 1);
            return xk_put32(b, (uint32_t)op->value);
        }
        case XK_EA: break;
        default: return 0;
    }
    switch (op->shape) {
        case XS_IND:
            if (variant || !ALLOWED(2)) return 0;
            USE(2, op->base);
            return 1;
        case XS_POSTINC:
            if (variant || !ALLOWED(3)) return 0;
            USE(3, op->base);
            return 1;
        case XS_PREDEC:
            if (variant || !ALLOWED(4)) return 0;
            USE(4, op->base);
            return 1;
        case XS_ABS: {
            xk_operand copy = *op;
            copy.kind = XK_EXPR;
            return xk_encode_ea(ctx, b, form, spec, &copy, variant, features);
        }
        default: break;
    }
    {
        /* (d16,An)/(d16,PC), brief and full formats. Variants in length order:
         * d16 | brief d8 | full bd.w | full bd.l. */
        bool pc = op->base == 8;
        uint64_t ext_address = xk_here(b);
        int64_t d = op->has_disp ? xk_signed32(op->disp) : 0;
        /* PC operands are targets; a missing displacement is a null/zero one. */
        int64_t rel = !op->has_disp ? 0 : pc && !op->zbase ? (int64_t)(op->disp - ext_address) : d;
        bool known = !op->unresolved;
        unsigned candidates = 0;
        int choice[4];
        if (op->shape == XS_DISP && !op->zbase && op->index < 0 && !op->disp_size) choice[candidates++] = 0;    /* d16 */
        if (op->shape != XS_MEMIND && !op->zbase && op->index >= 0 && !op->disp_size) choice[candidates++] = 1; /* brief */
        if (full) {
            if (op->disp_size != 4) choice[candidates++] = 2;
            if (op->disp_size != 2) choice[candidates++] = 3;
        }
        if (op->shape == XS_MEMIND && !full) return 0;
        if (variant >= candidates) return 0;
        switch (choice[variant]) {
            case 0:
                if (!ALLOWED(pc ? 9 : 5)) return 0;
                if (known && !xk_fits(rel, 16)) return 0;
                if (pc) USE(7, 2);
                else USE(5, op->base);
                return xk_put16(b, (uint32_t)rel & 0xffffu);
            case 1: {
                uint32_t ext;
                if (!ALLOWED(pc ? 10 : 6)) return 0;
                if (known && !xk_fits(rel, 8)) return 0;
                ext = ((uint32_t)(op->index >= 8) << 15) | ((uint32_t)(op->index & 7) << 12) | ((uint32_t)(op->index_size == 4) << 11) |
                      ((uint32_t)(op->scale == 8   ? 3
                                  : op->scale == 4 ? 2
                                  : op->scale == 2 ? 1
                                                   : 0)
                       << 9) |
                      ((uint32_t)rel & 0xffu);
                if (pc) USE(7, 3);
                else USE(6, op->base);
                return xk_put16(b, ext);
            }
            default: {
                /* Full format: bd null when absent, else word or long. */
                bool long_bd = choice[variant] == 3;
                bool has_bd = op->has_disp;
                uint32_t ext = 0x100u, iis = 0;
                int bd_code = !has_bd ? 1 : long_bd ? 3 : 2;
                if (!ALLOWED(pc ? 10 : 6)) return 0;
                if (has_bd && !long_bd && known && !xk_fits(rel, 16)) return 0;
                if (!has_bd && long_bd) return 0;
                if (op->index >= 0)
                    ext |= ((uint32_t)(op->index >= 8) << 15) | ((uint32_t)(op->index & 7) << 12) | ((uint32_t)(op->index_size == 4) << 11) |
                           ((uint32_t)(op->scale == 8   ? 3
                                       : op->scale == 4 ? 2
                                       : op->scale == 2 ? 1
                                                        : 0)
                            << 9);
                else ext |= 0x40u; /* IS */
                if (op->zbase) ext |= 0x80u;
                ext |= (uint32_t)bd_code << 4;
                if (op->shape == XS_MEMIND) {
                    int od = !op->has_outer ? 1 : op->outer_size == 4 ? 3 : op->outer_size == 2 ? 2 : (op->unresolved || !xk_fits(xk_signed32(op->outer), 16)) ? 3 : 2;
                    iis = (uint32_t)od | (op->post && op->index >= 0 ? 4u : 0u);
                } else if (op->has_outer) {
                    return 0;
                }
                ext |= iis;
                if (pc) USE(7, 3);
                else USE(6, op->base);
                if (!xk_put16(b, ext)) return 0;
                if (bd_code == 2 && !xk_put16(b, (uint32_t)rel & 0xffffu)) return 0;
                if (bd_code == 3 && !xk_put32(b, (uint32_t)rel)) return 0;
                if ((iis & 3u) == 2 && !xk_put16(b, (uint32_t)op->outer & 0xffffu)) return 0;
                if ((iis & 3u) == 3 && !xk_put32(b, (uint32_t)op->outer)) return 0;
                return 1;
            }
        }
    }
#undef USE
#undef ALLOWED
}

static int xk_control_code(const char *name)
{
    static const struct {
        const char *name;
        int code;
    } codes[] = {{"sfc", 0x000}, {"dfc", 0x001}, {"cacr", 0x002}, {"tc", 0x003},  {"itt0", 0x004}, {"itt1", 0x005},  {"dtt0", 0x006}, {"dtt1", 0x007}, {"buscr", 0x008},
                 {"usp", 0x800}, {"vbr", 0x801}, {"caar", 0x802}, {"msp", 0x803}, {"isp", 0x804},  {"mmusr", 0x805}, {"urp", 0x806},  {"srp", 0x807},  {"pcr", 0x808}};
    size_t i;
    for (i = 0; i < sizeof(codes) / sizeof(codes[0]); ++i)
        if (!strcmp(name, codes[i].name)) return codes[i].code;
    return -1;
}

/* Encodes one operand of `form`; 1 ok, 0 does not fit this form, -1 error. */
/* ColdFire movec code of a register name, -1 when unknown. */
static int xk_cf_control_code(const char *name)
{
    uint32_t code;
    for (code = 0; code < 0x1000u; ++code) {
        const char *n = cdisasm_m68k_cf_control_register_name(code);
        if (n && !strcmp(n, name)) return (int)code;
    }
    return -1;
}

/* Accumulator number of acc0-acc3 (or the MAC unit's acc = 0), -1 otherwise. */
static int xk_acc(const xk_operand *op)
{
    if (op->kind != XK_NAME || strncmp(op->name, "acc", 3)) return -1;
    if (!op->name[3]) return 0;
    if (op->name[3] >= '0' && op->name[3] <= '3' && !op->name[4]) return op->name[3] - '0';
    return -1;
}

static int xk_encode_operand(xc_context *ctx, xk_build *b, const cdisasm_m68k_form *form, unsigned index, const xk_operand *op, unsigned variant, uint64_t features)
{
    const cdisasm_m68k_form_operand *spec = &form->operand[index];
    const cdisasm_m68k_field *f0 = &spec->field[0], *f1 = &spec->field[1];
    uint64_t value;
    bool unresolved;
    if (spec->kind != CDISASM_M68K_OP_EA && variant) return 0;
    switch (spec->kind) {
        case CDISASM_M68K_OP_EA: return xk_encode_ea(ctx, b, form, spec, op, variant, features);
        case CDISASM_M68K_OP_DREG:
        case CDISASM_M68K_OP_FPDYN:
            if (op->kind != XK_DREG && !(spec->kind == CDISASM_M68K_OP_FPDYN && op->kind == XK_DREG)) return 0;
            xk_set(b, f0, (uint32_t)op->reg);
            return 1;
        case CDISASM_M68K_OP_KDYN:
            if (op->kind != XK_KDYN) return 0;
            xk_set(b, f0, (uint32_t)op->reg);
            return 1;
        case CDISASM_M68K_OP_AREG:
            if (op->kind != XK_AREG) return 0;
            xk_set(b, f0, (uint32_t)op->reg);
            return 1;
        case CDISASM_M68K_OP_RREG:
            if (op->kind != XK_DREG && op->kind != XK_AREG) return 0;
            xk_set(b, f0, (uint32_t)op->reg + (op->kind == XK_AREG ? 8u : 0u));
            return 1;
        case CDISASM_M68K_OP_PREDEC:
            if (op->kind != XK_EA || op->shape != XS_PREDEC) return 0;
            xk_set(b, f0, (uint32_t)op->base);
            return 1;
        case CDISASM_M68K_OP_POSTINC:
            if (op->kind != XK_EA || op->shape != XS_POSTINC) return 0;
            xk_set(b, f0, (uint32_t)op->base);
            return 1;
        case CDISASM_M68K_OP_IND:
            if (op->kind != XK_EA || op->shape != XS_IND) return 0;
            xk_set(b, f0, (uint32_t)op->base);
            return 1;
        case CDISASM_M68K_OP_DISP:
            if (op->kind != XK_EA || (op->shape != XS_DISP && op->shape != XS_IND) || op->base > 7) return 0;
            if (!op->unresolved && op->shape == XS_DISP && !xk_fits(xk_signed32(op->disp), 16)) return 0;
            xk_set(b, f0, (uint32_t)op->base);
            return xk_put16(b, op->shape == XS_DISP ? (uint32_t)op->disp & 0xffffu : 0u);
        case CDISASM_M68K_OP_IMM:
        case CDISASM_M68K_OP_IMM_B:
        case CDISASM_M68K_OP_IMM_W:
        case CDISASM_M68K_OP_IMM_L: {
            uint8_t bytes[16];
            uint32_t high;
            char size = spec->kind == CDISASM_M68K_OP_IMM_B ? 'b' : spec->kind == CDISASM_M68K_OP_IMM_W ? 'w' : spec->kind == CDISASM_M68K_OP_IMM_L ? 'l' : form->size;
            unsigned n = size == 'b' ? 1u : size == 'w' ? 2u : 4u;
            int written;
            if (op->kind != XK_IMM) return 0;
            if (spec->kind == CDISASM_M68K_OP_IMM && form->imm_bytes) n = size == 'b' ? 1u : form->imm_bytes;
            written = xk_immediate(ctx, op, size, n, bytes, &value, &high);
            if (written <= 0) return -1;
            return xk_put(b, bytes, (size_t)written);
        }
        default: break;
    }
    /* Small immediates and immediate words. */
    if (spec->kind == CDISASM_M68K_OP_QUICK || spec->kind == CDISASM_M68K_OP_SQ8 || spec->kind == CDISASM_M68K_OP_U4 || spec->kind == CDISASM_M68K_OP_U3 ||
        spec->kind == CDISASM_M68K_OP_S16 || spec->kind == CDISASM_M68K_OP_S32 || spec->kind == CDISASM_M68K_OP_U16 || spec->kind == CDISASM_M68K_OP_U32 ||
        spec->kind == CDISASM_M68K_OP_BITIMM || spec->kind == CDISASM_M68K_OP_ROM || spec->kind == CDISASM_M68K_OP_MASK || spec->kind == CDISASM_M68K_OP_LEVEL ||
        spec->kind == CDISASM_M68K_OP_KFAC) {
        int64_t v;
        if (spec->kind == CDISASM_M68K_OP_KFAC) {
            if (op->kind != XK_KFAC) return 0;
            value = op->value;
            unresolved = op->unresolved;
        } else {
            if (op->kind != XK_IMM) return 0;
            if (!xk_eval(ctx, op->text, &value, &unresolved)) return -1;
        }
        v = (int64_t)value;
        if (unresolved) v = spec->kind == CDISASM_M68K_OP_QUICK ? 1 : 0;
        switch (spec->kind) {
            case CDISASM_M68K_OP_QUICK:
                if (v < 1 || v > 8) return 0;
                xk_set(b, f0, (uint32_t)(v & 7));
                return 1;
            case CDISASM_M68K_OP_SQ8:
                if (v < -128 || v > 255) return 0;
                xk_set(b, f0, (uint32_t)v & 0xffu);
                return 1;
            case CDISASM_M68K_OP_U4:
                if (v < 0 || v > 15) return 0;
                xk_set(b, f0, (uint32_t)v);
                return 1;
            case CDISASM_M68K_OP_U3:
            case CDISASM_M68K_OP_MASK:
            case CDISASM_M68K_OP_LEVEL:
                if (v < 0 || v > 7) return 0;
                xk_set(b, f0, (uint32_t)v);
                return 1;
            case CDISASM_M68K_OP_ROM:
                if (v < 0 || v > 127) return 0;
                xk_set(b, f0, (uint32_t)v);
                return 1;
            case CDISASM_M68K_OP_KFAC:
                if (v < -64 || v > 63) return 0;
                xk_set(b, f0, (uint32_t)v & 0x7fu);
                return 1;
            case CDISASM_M68K_OP_S16:
                if (v < -32768 || v > 32767) return 0;
                return xk_put16(b, (uint32_t)v & 0xffffu);
            case CDISASM_M68K_OP_U16:
                if (v < -32768 || v > 65535) return 0;
                return xk_put16(b, (uint32_t)v & 0xffffu);
            case CDISASM_M68K_OP_BITIMM:
                if (v < 0 || v > 255) return 0;
                return xk_put16(b, (uint32_t)v);
            default: /* S32, U32 */
                if (v < -(int64_t)0x80000000 || v > (int64_t)UINT32_MAX) return 0;
                return xk_put32(b, (uint32_t)v);
        }
    }
    switch (spec->kind) {
        case CDISASM_M68K_OP_CCR: return op->kind == XK_NAME && !strcmp(op->name, "ccr");
        case CDISASM_M68K_OP_SR: return op->kind == XK_NAME && !strcmp(op->name, "sr");
        case CDISASM_M68K_OP_USP: return op->kind == XK_NAME && !strcmp(op->name, "usp");
        case CDISASM_M68K_OP_BR8:
        case CDISASM_M68K_OP_BR16:
        case CDISASM_M68K_OP_BR32: {
            uint64_t base = spec->kind == CDISASM_M68K_OP_BR8 ? b->address + 2u : xk_here(b);
            int64_t disp;
            if (op->kind != XK_EXPR || op->abs_size) return 0;
            disp = xk_signed32(op->value - base);
            if (op->unresolved) disp = spec->kind == CDISASM_M68K_OP_BR8 ? 2 : 0;
            if (spec->kind == CDISASM_M68K_OP_BR8) {
                /* $00 selects .w and, on 68020+, $FF selects .l. */
                if (!xk_fits(disp, 8) || disp == 0 || (disp == -1 && (features & CDISASM_M68K_FEATURE_BCCL))) return 0;
                b->words[0] = (b->words[0] & 0xff00u) | ((uint32_t)disp & 0xffu);
                return 1;
            }
            if (spec->kind == CDISASM_M68K_OP_BR16) {
                if (!xk_fits(disp, 16)) return 0;
                return xk_put16(b, (uint32_t)disp & 0xffffu);
            }
            return xk_put32(b, (uint32_t)disp);
        }
        case CDISASM_M68K_OP_RLIST: {
            /* A single register is a one-element list. */
            uint32_t mask, out = 0;
            unsigned k;
            int reversed = 0;
            if (op->kind == XK_DREG) mask = 1u << op->reg;
            else if (op->kind == XK_AREG) mask = 1u << (op->reg + 8);
            else if (op->kind == XK_LIST && !op->fp_list && !op->ctl_list) mask = op->list;
            else if (op->kind == XK_IMM) {
                if (!xk_eval(ctx, op->text, &value, &unresolved)) return -1;
                mask = (uint32_t)value & 0xffffu;
            } else return 0;
            reversed = b->predec;
            if (reversed) {
                for (k = 0; k < 16; ++k)
                    if (mask & (1u << k)) out |= 1u << (15 - k);
                mask = out;
            }
            xk_set(b, f0, mask);
            return 1;
        }
        case CDISASM_M68K_OP_CTL: {
            int code;
            if (op->kind != XK_NAME) return 0;
            code = xk_control_code(op->name);
            if (code < 0) return 0;
            xk_set(b, f0, (uint32_t)code);
            return 1;
        }
        case CDISASM_M68K_OP_BITFIELD: {
            const cdisasm_m68k_field *f2 = &spec->field[2], *f3 = &spec->field[3];
            if (op->kind != XK_BF) return 0;
            if (!op->unresolved && ((!op->off_reg && op->offset > 31) || (!op->width_reg && (op->width < 1 || op->width > 32)))) return 0;
            xk_set(b, f0, op->off_reg ? 1u : 0u);
            xk_set(b, f1, op->offset & 31u);
            xk_set(b, f2, op->width_reg ? 1u : 0u);
            xk_set(b, f3, op->width & 31u);
            return 1;
        }
        case CDISASM_M68K_OP_PAIR:
        case CDISASM_M68K_OP_DPAIR:
            if (op->kind != XK_PAIR) return 0;
            xk_set(b, f0, (uint32_t)op->reg);
            xk_set(b, f1, (uint32_t)op->reg2);
            return 1;
        case CDISASM_M68K_OP_RPAIR:
            if (op->kind != XK_RPAIR) return 0;
            xk_set(b, f0, (uint32_t)op->reg);
            xk_set(b, f1, (uint32_t)op->reg2);
            return 1;
        case CDISASM_M68K_OP_FPREG:
            if (op->kind != XK_FPREG) return 0;
            xk_set(b, f0, (uint32_t)op->reg);
            return 1;
        case CDISASM_M68K_OP_FSC:
            if (op->kind != XK_FSC) return 0;
            xk_set(b, f0, (uint32_t)op->reg);
            xk_set(b, f1, (uint32_t)op->reg2);
            return 1;
        case CDISASM_M68K_OP_FPCTL: {
            uint32_t mask;
            if (op->kind == XK_NAME) mask = !strcmp(op->name, "fpcr") ? 4u : !strcmp(op->name, "fpsr") ? 2u : !strcmp(op->name, "fpiar") ? 1u : 0u;
            else if (op->kind == XK_LIST && op->ctl_list) mask = op->list;
            else return 0;
            if (!mask) return 0;
            if (!f0->width) return mask == f0->literal;
            xk_set(b, f0, mask);
            return 1;
        }
        case CDISASM_M68K_OP_FPLIST:
        case CDISASM_M68K_OP_FPLISTR: {
            uint32_t mask, out = 0;
            unsigned k;
            if (op->kind == XK_FPREG) mask = 1u << op->reg;
            else if (op->kind == XK_LIST && op->fp_list) mask = op->list;
            else if (op->kind == XK_IMM) {
                if (!xk_eval(ctx, op->text, &value, &unresolved)) return -1;
                if (value > 0xffu) return 0;
                mask = (uint32_t)value;
            } else return 0;
            if (spec->kind == CDISASM_M68K_OP_FPLIST) {
                for (k = 0; k < 8; ++k)
                    if (mask & (1u << k)) out |= 0x80u >> k;
                mask = out;
            }
            xk_set(b, f0, mask);
            return 1;
        }
        case CDISASM_M68K_OP_CACHE: {
            static const char *const caches[4] = {"nc", "dc", "ic", "bc"};
            unsigned k;
            if (op->kind != XK_NAME) return 0;
            for (k = 0; k < 4; ++k)
                if (!strcmp(op->name, caches[k])) {
                    xk_set(b, f0, k);
                    return 1;
                }
            return 0;
        }
        case CDISASM_M68K_OP_ABSL:
            if (op->kind == XK_EXPR || (op->kind == XK_EA && op->shape == XS_ABS)) return xk_put32(b, (uint32_t)op->value);
            return 0;
        case CDISASM_M68K_OP_MMU: {
            static const char *const regs[7] = {"tc", "srp", "crp", "mmusr", "tt0", "tt1", "val"};
            return op->kind == XK_NAME && f0->literal < 7 && !strcmp(op->name, regs[f0->literal]);
        }
        case CDISASM_M68K_OP_CFCTL: {
            int code;
            if (op->kind != XK_NAME || (code = xk_cf_control_code(op->name)) < 0) return 0;
            xk_set(b, f0, (uint32_t)code);
            return 1;
        }
        case CDISASM_M68K_OP_MACREG: {
            /* Fields: D/A, register, U/L (literal 2: none), shift factor. */
            const cdisasm_m68k_field *f2 = &spec->field[2], *f3 = &spec->field[3];
            bool has_half = spec->field_count > 2 && f2->width, has_sf = spec->field_count > 3;
            int half = op->kind == XK_MACREG ? op->half : -1, sf = op->kind == XK_MACREG ? op->sf : 0;
            unsigned da = op->kind == XK_AREG || (op->kind == XK_MACREG && op->reg2);
            if (op->kind != XK_DREG && op->kind != XK_AREG && op->kind != XK_MACREG) return 0;
            if (has_half ? half < 0 : half >= 0) return 0;
            if (sf && !has_sf) return 0;
            xk_set(b, f0, da);
            xk_set(b, f1, (uint32_t)op->reg);
            if (has_half) xk_set(b, f2, (uint32_t)half);
            if (has_sf) xk_set(b, f3, (uint32_t)sf);
            return 1;
        }
        case CDISASM_M68K_OP_MACMASK: return op->kind == XK_MASK;
        case CDISASM_M68K_OP_ACC: {
            int n = xk_acc(op);
            if (n < 0) return 0;
            if (spec->field_count > 1) {
                xk_set(b, f0, ((uint32_t)n ^ spec->ea_class) & 1u);
                xk_set(b, f1, (uint32_t)n >> 1);
            } else {
                xk_set(b, f0, (uint32_t)n);
            }
            return 1;
        }
        case CDISASM_M68K_OP_MACCTL: {
            static const char *const regs[5] = {"acc", "macsr", "mask", "accext01", "accext23"};
            /* The MAC unit's accumulator may be written acc or acc0. */
            if (f0->literal == 0 && xk_acc(op) == 0) return 1;
            return op->kind == XK_NAME && f0->literal < 5 && !strcmp(op->name, regs[f0->literal]);
        }
        case CDISASM_M68K_OP_Q3: {
            int64_t v;
            if (op->kind != XK_IMM) return 0;
            if (!xk_eval(ctx, op->text, &value, &unresolved)) return -1;
            v = unresolved ? 1 : (int64_t)value;
            if (v != -1 && (v < 1 || v > 7)) return 0;
            xk_set(b, f0, v == -1 ? 0u : (uint32_t)v);
            return 1;
        }
        case CDISASM_M68K_OP_FC:
            if (op->kind == XK_NAME && !strcmp(op->name, "sfc")) return xk_set(b, f0, 0), 1;
            if (op->kind == XK_NAME && !strcmp(op->name, "dfc")) return xk_set(b, f0, 1), 1;
            if (op->kind == XK_DREG) return xk_set(b, f0, 8u | (uint32_t)op->reg), 1;
            if (op->kind == XK_IMM) {
                if (!xk_eval(ctx, op->text, &value, &unresolved)) return -1;
                if (value > 15) return 0;
                xk_set(b, f0, 16u | (uint32_t)value);
                return 1;
            }
            return 0;
        default: return 0;
    }
}

/* Whether decoded operand `d` carries the source operand's values. */
static bool xk_same(const xk_operand *op, const cdisasm_m68k_operand *d, bool check_values)
{
    switch (d->type) {
        case CDISASM_M68K_OP_EA:
            switch (d->ea_mode) {
                case CDISASM_M68K_EA_DN: return op->kind == XK_DREG && op->reg == d->reg;
                case CDISASM_M68K_EA_AN: return op->kind == XK_AREG && op->reg == d->reg;
                case CDISASM_M68K_EA_IND: return op->kind == XK_EA && op->shape == XS_IND && op->base == d->reg;
                case CDISASM_M68K_EA_POSTINC: return op->kind == XK_EA && op->shape == XS_POSTINC && op->base == d->reg;
                case CDISASM_M68K_EA_PREDEC: return op->kind == XK_EA && op->shape == XS_PREDEC && op->base == d->reg;
                case CDISASM_M68K_EA_ABS_W:
                case CDISASM_M68K_EA_ABS_L: {
                    uint64_t v = d->ea_mode == CDISASM_M68K_EA_ABS_W ? (uint64_t)(int64_t)(int16_t)(uint16_t)d->imm : d->imm;
                    if (op->kind != XK_EXPR && !(op->kind == XK_EA && op->shape == XS_ABS)) return false;
                    /* An explicit (addr).w is the raw 16-bit field. */
                    if (d->ea_mode == CDISASM_M68K_EA_ABS_W && op->abs_size == 2) return !check_values || (d->imm & 0xffffu) == (op->value & 0xffffu);
                    return !check_values || (v & 0xffffffffu) == (op->value & 0xffffffffu);
                }
                case CDISASM_M68K_EA_IMM: return op->kind == XK_IMM;
                default: {
                    bool pc = d->ea_mode == CDISASM_M68K_EA_PC_DISP || d->ea_mode == CDISASM_M68K_EA_PC_INDEX;
                    bool zbase = (d->ext_flags & CDISASM_M68K_EXT_BASE_SUPPRESS) != 0;
                    int index =
                        d->ea_mode == CDISASM_M68K_EA_DISP || d->ea_mode == CDISASM_M68K_EA_PC_DISP || (d->ext_flags & CDISASM_M68K_EXT_INDEX_SUPPRESS) ? -1 : d->reg2;
                    if (op->kind != XK_EA || (op->shape != XS_DISP && op->shape != XS_INDEX && op->shape != XS_MEMIND)) return false;
                    if ((op->base == 8) != pc || op->zbase != zbase || (!pc && op->base != d->reg)) return false;
                    if (op->index != index) return false;
                    if (index >= 0 && (op->index_size != d->index_size || op->scale != d->scale)) return false;
                    if (((d->ext_flags & CDISASM_M68K_EXT_MEM_INDIRECT) != 0) != (op->shape == XS_MEMIND)) return false;
                    if (op->shape == XS_MEMIND && index >= 0 && op->post != ((d->ext_flags & CDISASM_M68K_EXT_POST_INDEXED) != 0)) return false;
                    if (!check_values) return true;
                    if (pc && !zbase && op->has_disp) {
                        if ((d->imm & 0xffffffffu) != (op->disp & 0xffffffffu)) return false;
                    } else if (xk_signed32((uint64_t)d->disp) != (op->has_disp ? xk_signed32(op->disp) : 0)) {
                        return false;
                    }
                    if (op->shape == XS_MEMIND && xk_signed32((uint64_t)d->outer) != (op->has_outer ? xk_signed32(op->outer) : 0)) return false;
                    return true;
                }
            }
        case CDISASM_M68K_OP_DREG:
        case CDISASM_M68K_OP_FPDYN: return op->kind == XK_DREG && op->reg == d->reg;
        case CDISASM_M68K_OP_KDYN: return op->kind == XK_KDYN && op->reg == d->reg;
        case CDISASM_M68K_OP_AREG: return op->kind == XK_AREG && op->reg == d->reg;
        case CDISASM_M68K_OP_RREG: return (op->kind == XK_DREG || op->kind == XK_AREG) && op->reg + (op->kind == XK_AREG ? 8 : 0) == d->reg;
        case CDISASM_M68K_OP_PREDEC: return op->kind == XK_EA && op->shape == XS_PREDEC && op->base == d->reg;
        case CDISASM_M68K_OP_POSTINC: return op->kind == XK_EA && op->shape == XS_POSTINC && op->base == d->reg;
        case CDISASM_M68K_OP_IND: return op->kind == XK_EA && op->shape == XS_IND && op->base == d->reg;
        case CDISASM_M68K_OP_DISP:
            return op->kind == XK_EA && op->base == d->reg && (!check_values || xk_signed32((uint64_t)d->disp) == (op->shape == XS_DISP ? xk_signed32(op->disp) : 0));
        case CDISASM_M68K_OP_BR8:
        case CDISASM_M68K_OP_BR16:
        case CDISASM_M68K_OP_BR32: return op->kind == XK_EXPR && (!check_values || (d->imm & 0xffffffffu) == (op->value & 0xffffffffu));
        case CDISASM_M68K_OP_CCR: return op->kind == XK_NAME && !strcmp(op->name, "ccr");
        case CDISASM_M68K_OP_SR: return op->kind == XK_NAME && !strcmp(op->name, "sr");
        case CDISASM_M68K_OP_USP: return op->kind == XK_NAME && !strcmp(op->name, "usp");
        case CDISASM_M68K_OP_RLIST: {
            uint32_t mask = op->kind == XK_DREG ? 1u << op->reg : op->kind == XK_AREG ? 1u << (op->reg + 8) : op->kind == XK_LIST ? op->list : d->value;
            return mask == d->value;
        }
        case CDISASM_M68K_OP_CTL: return op->kind == XK_NAME && xk_control_code(op->name) == (int)d->value;
        case CDISASM_M68K_OP_BITFIELD:
            return op->kind == XK_BF && (!check_values || ((d->value & 31u) == (op->offset & 31u) && ((d->value >> 8) & 31u) == (op->width & 31u))) &&
                   (((d->value >> 16) & 1u) != 0) == op->off_reg && (((d->value >> 17) & 1u) != 0) == op->width_reg;
        case CDISASM_M68K_OP_PAIR:
        case CDISASM_M68K_OP_DPAIR: return op->kind == XK_PAIR && op->reg == d->reg && op->reg2 == d->reg2;
        case CDISASM_M68K_OP_RPAIR: return op->kind == XK_RPAIR && op->reg == d->reg && op->reg2 == d->reg2;
        case CDISASM_M68K_OP_FSC: return op->kind == XK_FSC && op->reg == d->reg && op->reg2 == d->reg2;
        case CDISASM_M68K_OP_FPREG: return op->kind == XK_FPREG && op->reg == d->reg;
        case CDISASM_M68K_OP_FPCTL: {
            uint32_t mask = op->kind == XK_LIST ? op->list : !strcmp(op->name, "fpcr") ? 4u : !strcmp(op->name, "fpsr") ? 2u : !strcmp(op->name, "fpiar") ? 1u : 0u;
            return (op->kind == XK_LIST || op->kind == XK_NAME) && mask == d->value;
        }
        case CDISASM_M68K_OP_FPLIST:
        case CDISASM_M68K_OP_FPLISTR:
            return (op->kind == XK_FPREG && d->value == 1u << op->reg) || (op->kind == XK_LIST && op->fp_list && d->value == op->list) || op->kind == XK_IMM;
        case CDISASM_M68K_OP_KFAC: return op->kind == XK_KFAC && (!check_values || (int64_t)d->imm == (int64_t)op->value);
        case CDISASM_M68K_OP_CACHE: {
            static const char *const caches[4] = {"nc", "dc", "ic", "bc"};
            return op->kind == XK_NAME && d->value < 4 && !strcmp(op->name, caches[d->value]);
        }
        case CDISASM_M68K_OP_ABSL: return (op->kind == XK_EXPR || op->kind == XK_EA) && (!check_values || (d->imm & 0xffffffffu) == (op->value & 0xffffffffu));
        case CDISASM_M68K_OP_MMU: {
            static const char *const regs[7] = {"tc", "srp", "crp", "mmusr", "tt0", "tt1", "val"};
            return op->kind == XK_NAME && d->reg < 7 && !strcmp(op->name, regs[d->reg]);
        }
        case CDISASM_M68K_OP_CFCTL: return op->kind == XK_NAME && xk_cf_control_code(op->name) == (int)d->value;
        case CDISASM_M68K_OP_MACREG: {
            int half = op->kind == XK_MACREG ? op->half : -1, sf = op->kind == XK_MACREG ? op->sf : 0;
            unsigned da = op->kind == XK_AREG || (op->kind == XK_MACREG && op->reg2);
            if (op->kind != XK_DREG && op->kind != XK_AREG && op->kind != XK_MACREG) return false;
            return d->reg == (uint8_t)(da * 8u + (unsigned)op->reg) && (half < 0 ? 2u : (unsigned)half) == (d->value & 3u) && (unsigned)sf == ((d->value >> 4) & 3u);
        }
        case CDISASM_M68K_OP_MACMASK: return op->kind == XK_MASK;
        case CDISASM_M68K_OP_ACC: return xk_acc(op) == (int)d->reg;
        case CDISASM_M68K_OP_MACCTL: {
            static const char *const regs[5] = {"acc", "macsr", "mask", "accext01", "accext23"};
            if (d->reg == 0 && xk_acc(op) == 0) return true;
            return op->kind == XK_NAME && d->reg < 5 && !strcmp(op->name, regs[d->reg]);
        }
        case CDISASM_M68K_OP_FC:
            if (d->reg == 0) return op->kind == XK_NAME && !strcmp(op->name, "sfc");
            if (d->reg == 1) return op->kind == XK_NAME && !strcmp(op->name, "dfc");
            if (d->reg == 2) return op->kind == XK_DREG && op->reg == d->reg2;
            return op->kind == XK_IMM;
        default:
            /* Immediate kinds: values are compared by xk_same_immediate. */
            return op->kind == XK_IMM;
    }
}

/* Immediate operand values: decoded `d` against the source expression. */
static bool xk_same_immediate(xc_context *ctx, const xk_operand *op, const cdisasm_m68k_operand *d, char size)
{
    uint64_t value;
    bool unresolved;
    unsigned bits;
    if (op->kind != XK_IMM) return true;
    if (d->type == CDISASM_M68K_OP_EA && d->ea_mode != CDISASM_M68K_EA_IMM) return true;
    if (d->type == CDISASM_M68K_OP_EA && (size == 's' || size == 'd' || size == 'x' || size == 'p' || d->size > 4)) return true;
    if (d->type == CDISASM_M68K_OP_FC || d->type == CDISASM_M68K_OP_RLIST) return true;
    if (!xk_eval(ctx, op->text, &value, &unresolved) || unresolved) return true;
    switch (d->type) {
        case CDISASM_M68K_OP_SQ8: bits = 8; break;
        case CDISASM_M68K_OP_Q3: bits = 32; break;
        case CDISASM_M68K_OP_S16:
        case CDISASM_M68K_OP_U16:
        case CDISASM_M68K_OP_IMM_W: bits = 16; break;
        case CDISASM_M68K_OP_IMM_B:
        case CDISASM_M68K_OP_BITIMM: bits = 8; break;
        case CDISASM_M68K_OP_EA:
        case CDISASM_M68K_OP_IMM: bits = d->size == 1 ? 8 : d->size == 2 ? 16 : 32; break;
        default: bits = 32; break;
    }
    return ((d->imm - value) & ((UINT64_C(1) << bits) - 1u)) == 0;
}

static int xk_try(xc_context *ctx, const cdisasm_m68k_form *form, uint32_t form_index, const xk_operand *ops, size_t count, const unsigned *variants, uint64_t features,
                  uint8_t *out, size_t *size)
{
    xk_build b;
    unsigned i;
    cdisasm_m68k_instruction decoded;
    uint8_t bytes[CDISASM_M68K_MAX_LENGTH];
    size_t total;
    (void)form_index;
    if (count != form->operand_count) return 0;
    memset(&b, 0, sizeof(b));
    b.word_count = form->word_count;
    b.address = ctx->pc + ctx->size;
    for (i = 0; i < 3; ++i) b.words[i] = form->match[i];
    for (i = 0; i < form->operand_count; ++i)
        if (form->operand[i].kind == CDISASM_M68K_OP_EA && ops[i].kind == XK_EA && ops[i].shape == XS_PREDEC) b.predec = true;
        else if (form->operand[i].kind == CDISASM_M68K_OP_FPCTL)
            b.ctl_count = ops[i].kind == XK_LIST ? (unsigned)((ops[i].list & 1u) + ((ops[i].list >> 1) & 1u) + ((ops[i].list >> 2) & 1u)) : 1u;
    for (i = 0; i < form->operand_count; ++i) {
        int r = xk_encode_operand(ctx, &b, form, i, &ops[i], variants[i], features);
        if (r <= 0) return r;
    }
    /* Constraints X=Y with one side unset copy the other (divu.l <ea>,Dq). */
    for (i = 0; i < form->constraint_count; ++i) {
        const cdisasm_m68k_constraint *c = &form->constraint[i];
        if (!c->not_equal && c->b.width) {
            if (!xk_known(&b, &c->a) && xk_known(&b, &c->b)) xk_set(&b, &c->a, xk_get(&b, &c->b));
            else if (!xk_known(&b, &c->b) && xk_known(&b, &c->a)) xk_set(&b, &c->b, xk_get(&b, &c->a));
        }
    }
    total = 2u * b.word_count + b.ext_size;
    if (total > CDISASM_M68K_MAX_LENGTH) return 0;
    for (i = 0; i < b.word_count; ++i) {
        bytes[2 * i] = (uint8_t)(b.words[i] >> 8);
        bytes[2 * i + 1] = (uint8_t)b.words[i];
    }
    memcpy(bytes + 2u * b.word_count, b.ext, b.ext_size);
    if (cdisasm_m68k_decode_features(features, bytes, total, b.address, &decoded) != total) return 0;
    if (decoded.name_id != form->name_id || decoded.size != form->size || decoded.operand_count != form->operand_count) return 0;
    for (i = 0; i < count; ++i)
        if (!xk_same(&ops[i], &decoded.operand[i], ctx->final) || (ctx->final && !xk_same_immediate(ctx, &ops[i], &decoded.operand[i], form->size))) return 0;
    memcpy(out, bytes, total);
    *size = total;
    return 1;
}

static uint64_t xk_features(const xc_context *ctx)
{
    uint64_t features = cdisasm_m68k_cpu_features(ctx->processor);
    features = (features | (ctx->mode & CDISASM_M68K_FEATURE_ALL)) & ~(uint64_t)ctx->m68k_features_remove;
    if (features & CDISASM_M68K_FEATURE_EMAC) features |= CDISASM_M68K_FEATURE_MAC;
    return features;
}

/* Base name and size letter of "move.l". */
static void xk_split_mnemonic(const char *mnemonic, char *base, size_t capacity, char *size)
{
    const char *dot = strrchr(mnemonic, '.');
    *size = 0;
    if (dot && dot[1] && !dot[2] && strchr("bwlsdxpq", tolower((unsigned char)dot[1]))) {
        xk_copy(base, capacity, mnemonic, (size_t)(dot - mnemonic));
        *size = (char)tolower((unsigned char)dot[1]);
    } else {
        xk_copy(base, capacity, mnemonic, strlen(mnemonic));
    }
    xk_lower(base);
}

typedef struct xk_best {
    uint8_t bytes[CDISASM_M68K_MAX_LENGTH];
    size_t size;
    bool found;
} xk_best;

/* Tries every form named `name` with every EA variant. size: a size
 * letter, 0 for forms without a spelled size, '*' for any size. */
static int xk_search(xc_context *ctx, const char *name, char size, const xk_operand *ops, size_t count, uint64_t features, xk_best *best, bool *named)
{
    const cdisasm_m68k_form *forms = cdisasm_m68k_forms();
    uint32_t total = cdisasm_m68k_form_count(), index;
    size_t minimum = ctx->previous_size;
    bool longest = ctx->encoding == XXASM_ENCODING_LONGEST;
    for (index = 0; index < total; ++index) {
        const cdisasm_m68k_form *form = &forms[index];
        unsigned v0, v1, ea_slots[2], ea_count = 0, k;
        if (strcmp(cdisasm_m68k_name(form->name_id), name)) continue;
        if (size == 0) {
            if (form->suffix) continue;
        } else if (size != '*') {
            /* bra.b is a common spelling of bra.s. */
            bool branch = form->operand_count && form->operand[0].kind == CDISASM_M68K_OP_BR8;
            char want = size == 'b' && branch ? 's' : size;
            if (form->size != want) continue;
        }
        *named = true;
        if ((form->features & features) != form->features || (form->excluded & features)) continue;
        if (form->operand_count != count) continue;
        for (k = 0; k < form->operand_count && ea_count < 2; ++k)
            if (form->operand[k].kind == CDISASM_M68K_OP_EA) ea_slots[ea_count++] = k;
        for (v0 = 0; v0 < (ea_count > 0 ? 4u : 1u); ++v0)
            for (v1 = 0; v1 < (ea_count > 1 ? 4u : 1u); ++v1) {
                unsigned variants[CDISASM_M68K_MAX_OPERANDS] = {0, 0, 0, 0};
                uint8_t bytes[CDISASM_M68K_MAX_LENGTH];
                size_t n;
                int r;
                if (ea_count > 0) variants[ea_slots[0]] = v0;
                if (ea_count > 1) variants[ea_slots[1]] = v1;
                r = xk_try(ctx, form, index, ops, count, variants, features, bytes, &n);
                if (r < 0) return -1;
                if (r == 0) continue;
                if (!best->found || (longest ? n > best->size : (best->size < minimum ? n > best->size : (n >= minimum && n < best->size)))) {
                    memcpy(best->bytes, bytes, n);
                    best->size = n;
                    best->found = true;
                }
            }
    }
    return 1;
}

/* Whether forms of `name` take a branch displacement. */
static bool xk_branch_name(const char *name)
{
    const cdisasm_m68k_form *forms = cdisasm_m68k_forms();
    uint32_t total = cdisasm_m68k_form_count(), index;
    unsigned k;
    for (index = 0; index < total; ++index)
        if (!strcmp(cdisasm_m68k_name(forms[index].name_id), name))
            for (k = 0; k < forms[index].operand_count; ++k)
                if (forms[index].operand[k].kind >= CDISASM_M68K_OP_BR8 && forms[index].operand[k].kind <= CDISASM_M68K_OP_BR32) return true;
    return false;
}

static int xk_encode(xc_context *ctx, const xc_instruction *instruction, xk_operand *ops, size_t count)
{
    static const struct {
        const char *alias;
        const char *name;
    } aliases[] = {{"dbra", "dbf"}, {"dbhs", "dbcc"}, {"dblo", "dbcs"}, {"bhs", "bcc"}, {"blo", "bcs"}, {"shs", "scc"}, {"slo", "scs"}, {"jbra", "bra"}, {"jbsr", "bsr"}};
    char base[32], size, name[32];
    const char *names[6];
    size_t name_count = 0, i;
    uint64_t features = xk_features(ctx);
    xk_best best;
    bool named = false;
    memset(&best, 0, sizeof(best));
    xk_split_mnemonic(instruction->mnemonic, base, sizeof(base), &size);
    snprintf(name, sizeof(name), "%s", base);
    for (i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i)
        if (!strcmp(base, aliases[i].alias)) snprintf(name, sizeof(name), "%s", aliases[i].name);
    if (name[0] == 'j' && name[1] == 'b' && strlen(name) > 2 && strcmp(name, "jbra") && strcmp(name, "jbsr")) memmove(name, name + 1, strlen(name));
    names[name_count++] = name;
    /* GNU/Motorola generic spellings: add #imm -> addq/addi, add <ea>,An -> adda, ... */
    {
        static const char *const quick[][3] = {{"add", "addq", "addi"}, {"sub", "subq", "subi"}};
        static const char *const immediate[][2] = {{"cmp", "cmpi"}, {"and", "andi"}, {"or", "ori"}, {"eor", "eori"}};
        static const char *const address[][2] = {{"add", "adda"}, {"sub", "suba"}, {"cmp", "cmpa"}, {"move", "movea"}};
        bool imm = count >= 1 && ops[0].kind == XK_IMM;
        bool to_an = count == 2 && ops[1].kind == XK_AREG;
        for (i = 0; i < 2; ++i)
            if (!strcmp(name, quick[i][0]) && imm) names[name_count++] = quick[i][1], names[name_count++] = quick[i][2];
        for (i = 0; i < 4; ++i)
            if (!strcmp(name, immediate[i][0]) && imm) names[name_count++] = immediate[i][1];
        for (i = 0; i < 4; ++i)
            if (!strcmp(name, address[i][0]) && to_an) names[name_count++] = address[i][1];
        if (!strcmp(name, "fmovem") && size == 'l') names[name_count++] = "fmove";
        if (!strcmp(name, "trapf")) names[name_count++] = "tpf"; /* ColdFire spelling */
    }
    {
        size_t n, first_count = name_count;
        /* The exact mnemonic first; generic shortcuts only when it has no encoding. */
        name_count = 1;
    retry:
        if (size) {
            for (n = 0; n < name_count; ++n)
                if (xk_search(ctx, names[n], size, ops, count, features, &best, &named) < 0) return 0;
        } else {
            /* No suffix: an unsized form; else branches take the shortest of
             * .s/.w/.l; else the first size that fits in Motorola order
             * (.w, .l, .b; .x first for the FPU). */
            static const char general[] = "wlbq", fpu[] = "xlswdbp", cffpu[] = "dlswb";
            const char *order = name[0] == 'f' ? ((features & CDISASM_M68K_FEATURE_CF) ? cffpu : fpu) : general;
            for (n = 0; n < name_count; ++n)
                if (xk_search(ctx, names[n], 0, ops, count, features, &best, &named) < 0) return 0;
            if (!best.found && xk_branch_name(name)) {
                for (n = 0; n < name_count; ++n)
                    if (xk_search(ctx, names[n], '*', ops, count, features, &best, &named) < 0) return 0;
            }
            for (; !best.found && *order; ++order)
                for (n = 0; n < name_count; ++n)
                    if (xk_search(ctx, names[n], *order, ops, count, features, &best, &named) < 0) return 0;
        }
        if (!best.found && name_count < first_count) {
            name_count = first_count;
            goto retry;
        }
    }
    if (!best.found) {
        if (!named) return xc_error(ctx, "unknown M68K instruction: %s", instruction->mnemonic);
        return xc_error(ctx, "%s: operands are not encodable on this processor", instruction->mnemonic);
    }
    if (ctx->size + best.size > sizeof(ctx->bytes)) return xc_error(ctx, "instruction too long");
    memcpy(ctx->bytes + ctx->size, best.bytes, best.size);
    ctx->size += best.size;
    return 1;
}

/* Two-operand FPU monadic shorthand: fabs.x fp0 = fabs.x fp0,fp0. */
static bool xk_monadic(const char *name)
{
    static const char *const ops[] = {"fint", "fsinh",   "fintrz",  "fsqrt",   "flognp1", "fetoxm1", "ftanh", "fatan", "fasin", "fatanh", "fsin",
                                      "ftan", "fetox",   "ftwotox", "ftentox", "flogn",   "flog10",  "flog2", "fabs",  "fcosh", "fneg",   "facos",
                                      "fcos", "fgetexp", "fgetman", "fssqrt",  "fdsqrt",  "fsabs",   "fsneg", "fdabs", "fdneg"};
    size_t i;
    for (i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i)
        if (!strcmp(name, ops[i])) return true;
    return false;
}

int xc_encode_m68k(xc_context *ctx, const xc_instruction *instruction)
{
    xk_operand ops[CDISASM_M68K_MAX_OPERANDS + 1];
    size_t count;
    char base[32], size;
    ctx->size = 0;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "M68K instruction at an odd address");
    if (!xk_parse_all(ctx, instruction, ops, &count)) return 0;
    xk_split_mnemonic(instruction->mnemonic, base, sizeof(base), &size);
    if (count == 1 && ops[0].kind == XK_FPREG && xk_monadic(base)) {
        ops[1] = ops[0];
        count = 2;
    }
    /* EMAC: mac/msac without an accumulator use acc0 (as GNU does). */
    if ((!strcmp(base, "mac") || !strcmp(base, "msac")) && (xk_features(ctx) & CDISASM_M68K_FEATURE_EMAC) && count >= 2 && count < CDISASM_M68K_MAX_OPERANDS &&
        xk_acc(&ops[count - 1]) < 0) {
        memset(&ops[count], 0, sizeof(ops[count]));
        ops[count].kind = XK_NAME;
        ops[count].half = -1;
        strcpy(ops[count].name, "acc0");
        ++count;
    }
    return xk_encode(ctx, instruction, ops, count);
}

int xc_m68k_processor_valid(xc_context *ctx)
{
    if (!cdisasm_m68k_cpu_features(ctx->processor)) return xc_error(ctx, "unknown M68K processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

int xc_m68k_option(xc_context *ctx, const char *option, bool enable)
{
    uint32_t bit;
    bool cf;
    if (CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_M68K) return xc_error(ctx, "fpu/pmmu/mac/emac apply to M68K processors");
    cf = (cdisasm_m68k_cpu_features(ctx->processor) & CDISASM_M68K_FEATURE_CF) != 0;
    if (xc_equal(option, "fpu") || xc_equal(option, "68881") || xc_equal(option, "68882")) bit = cf ? CDISASM_M68K_FEATURE_CFFPU : CDISASM_M68K_FEATURE_FPU;
    else if ((xc_equal(option, "pmmu") || xc_equal(option, "68851")) && !cf) bit = CDISASM_M68K_FEATURE_MMU851 | CDISASM_M68K_FEATURE_MMU030;
    else if (xc_equal(option, "mac") && cf) bit = enable ? CDISASM_M68K_FEATURE_MAC : CDISASM_M68K_FEATURE_MAC | CDISASM_M68K_FEATURE_EMAC;
    else if (xc_equal(option, "emac") && cf) bit = CDISASM_M68K_FEATURE_MAC | CDISASM_M68K_FEATURE_EMAC;
    else return xc_error(ctx, cf ? "unknown ColdFire option '%s' (fpu, mac, emac)" : "unknown M68K option '%s' (fpu, 68881, 68882, pmmu, 68851)", option);
    if (enable) {
        ctx->mode |= bit;
        ctx->m68k_features_remove &= ~bit;
    } else {
        ctx->mode &= ~bit;
        ctx->m68k_features_remove |= bit;
    }
    return 1;
}

#else

int xc_encode_m68k(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "M68K support is disabled in this xxasm build");
}

int xc_m68k_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "M68K support is disabled in this xxasm build");
}

int xc_m68k_option(xc_context *ctx, const char *option, bool enable)
{
    (void)option;
    (void)enable;
    return xc_error(ctx, "M68K support is disabled in this xxasm build");
}

#endif
