/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* PowerPC typed catalog encoder. All opcodes, field slices, constraints and
 * aliases come from cdisasm's public MIT form API; no private or oracle table
 * is included here. Every candidate is decoded under the same profile, mode,
 * endian and origin and compared with the requested canonical operands. */
#include "xxasm_internal.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_PPC
#include <cdisasm/cdisasm_ppc.h>
#if !USE_ARCH_PPC
#error "XXASM_ENABLE_PPC requires cdisasm built with USE_ARCH_PPC"
#endif

#define XP_TEXT 256

typedef struct xp_source {
    char operand[8][XP_TEXT];
    size_t count;
} xp_source;
typedef struct xp_value {
    uint64_t value, target;
    int64_t disp;
    unsigned base, index;
} xp_value;

static void xp_flags(const xc_context *ctx, cdisasm_decode_flags *flags)
{
    cdisasm_decode_flags_reset(flags);
    if (ctx->ppc_vle) flags->bitmap[0] = CDISASM_PPC_DECODE_VLE;
    else if (!ctx->big_endian) flags->bitmap[0] = CDISASM_PPC_DECODE_LITTLE_ENDIAN;
    flags->bitmap[2] = ctx->ppc_features_remove;
}

static int xp_copy(char *out, const char *in)
{
    if (strlen(in) >= XP_TEXT) return 0;
    strcpy(out, in);
    return 1;
}

/* Registers are recognized only where the form requests that class. CR bits
 * use GNU expressions such as 4*cr2+eq; these tokens remain ordinary symbols
 * in immediates and branch addresses. */
static int xp_value_parse(xc_context *ctx, const char *text, unsigned kind, uint64_t *value)
{
    char expanded[XP_TEXT];
    const char *prefix = kind == CDISASM_PPC_OP_GPR       ? "r"
                         : kind == CDISASM_PPC_OP_FPR     ? "f"
                         : kind == CDISASM_PPC_OP_VSR     ? "vs"
                         : kind == CDISASM_PPC_OP_ACC     ? "acc"
                         : kind == CDISASM_PPC_OP_VR      ? "v"
                         : kind == CDISASM_PPC_OP_QPX     ? "q"
                         : kind == CDISASM_PPC_OP_CRFIELD ? "cr"
                         : kind == CDISASM_PPC_OP_SEGMENT ? "sr"
                                                          : NULL;
    const char *p = text;
    size_t used = 0;
    if (*p == '%') ++p;
    if (prefix) {
        size_t n = strlen(prefix), i;
        for (i = 0; i < n && tolower((unsigned char)p[i]) == prefix[i]; ++i) {
        }
        if (i == n && isdigit((unsigned char)p[n])) {
            char *end;
            unsigned long v = strtoul(p + n, &end, 10);
            if (!*end) {
                *value = v;
                return 1;
            }
        }
    }
    if (kind != CDISASM_PPC_OP_CRBIT) return xc_eval(ctx, text, value);
    while (*p) {
        if (isalpha((unsigned char)*p) || *p == '_') {
            char token[64];
            size_t n = 0;
            while (isalnum((unsigned char)*p) || *p == '_') {
                if (n + 1 >= sizeof(token)) return 0;
                token[n++] = (char)tolower((unsigned char)*p++);
            }
            token[n] = 0;
            if (!strcmp(token, "lt")) strcpy(token, "0");
            else if (!strcmp(token, "gt")) strcpy(token, "1");
            else if (!strcmp(token, "eq")) strcpy(token, "2");
            else if (!strcmp(token, "so") || !strcmp(token, "un")) strcpy(token, "3");
            else if (n == 3 && token[0] == 'c' && token[1] == 'r' && token[2] >= '0' && token[2] <= '7') {
                token[0] = token[2];
                token[1] = 0;
            }
            n = strlen(token);
            if (used + n >= sizeof(expanded)) return 0;
            memcpy(expanded + used, token, n);
            used += n;
        } else {
            if (used + 1 >= sizeof(expanded)) return 0;
            expanded[used++] = *p++;
        }
    }
    expanded[used] = 0;
    return xc_eval(ctx, expanded, value);
}

static int xp_memory(xc_context *ctx, const char *source, uint64_t *disp, unsigned *base, bool *fragment)
{
    char text[XP_TEXT], *open, *end;
    uint64_t reg;
    if (!xp_copy(text, source)) return 0;
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) --end;
    if (end == text || end[-1] != ')') return 0;
    end[-1] = 0;
    open = strrchr(text, '(');
    if (!open) return 0;
    *open++ = 0;
    if (!xp_value_parse(ctx, xc_trim(open), CDISASM_PPC_OP_GPR, &reg) || reg > 31) return 0;
    *base = (unsigned)reg;
    if (!*xc_trim(text)) *disp = 0, *fragment = false;
    else {
        if (!xc_eval(ctx, xc_trim(text), disp)) return 0;
        *fragment = ctx->ppc_fragment;
    }
    return 1;
}

/* Distinguish D(RA) from a parenthesized scalar displacement without leaving
 * a failed speculative parse in the real diagnostic or unresolved state. */
static int xp_prefix_memory(xc_context *ctx, const char *source, uint64_t *disp, unsigned *base, bool *fragment)
{
    const char *open = strrchr(source, '(');
    xc_context trial = *ctx;
    xxasm_error error = {0};
    if (!open || open == source) return 0;
    trial.error = &error;
    if (!xp_memory(&trial, source, disp, base, fragment)) return 0;
    ctx->unresolved = trial.unresolved;
    ctx->ppc_fragment = trial.ppc_fragment;
    return 1;
}

static int xp_range(xc_context *ctx, uint64_t *value, unsigned width, bool is_signed, bool fragment)
{
    uint64_t mask;
    if (!width || width >= 64) return 1;
    mask = (UINT64_C(1) << width) - 1;
    if (is_signed && fragment && width == 16 && *value <= 65535u) *value = (uint64_t)(int64_t)(int16_t)(uint16_t)*value;
    if (!ctx->final && ctx->unresolved) {
        *value = 0;
        return 1;
    }
    if (is_signed) return (int64_t)*value >= -(INT64_C(1) << (width - 1)) && (int64_t)*value < (INT64_C(1) << (width - 1));
    return *value <= mask;
}

/* An unresolved TBR cannot use the usual zero placeholder: zero is outside
 * the catalog's ONEOF selector set. Take a provisional literal from that
 * public constraint, then retain the ordinary form and decode-back checks.
 * The resolved final pass still checks the actual source value. */
static uint64_t xp_provisional_tbr(const cdisasm_ppc_form *form, const cdisasm_ppc_field *field, uint64_t value)
{
    unsigned i, j;
    for (i = 0; i < form->constraint_count; ++i) {
        const cdisasm_ppc_constraint *c = &form->constraint[i];
        if (c->kind != CDISASM_PPC_CONSTRAINT_ONEOF || c->b.slice_count || c->a.width != field->width ||
            c->a.slice_count != field->slice_count)
            continue;
        for (j = 0; j < field->slice_count; ++j)
            if (c->a.slice[j].word != field->slice[j].word || c->a.slice[j].lsb != field->slice[j].lsb ||
                c->a.slice[j].width != field->slice[j].width || c->a.slice[j].dst_lsb != field->slice[j].dst_lsb)
                break;
        if (j == field->slice_count) return c->b.literal;
    }
    return value;
}

/* Most catalog forms have unrelated names. Avoid formatting all control-bit
 * spellings before a mnemonic can possibly match; exact spelling remains the
 * deciding test below. This keeps large server catalogs inexpensive to walk. */
static bool xp_name_prefix(const char *text, const char *base)
{
    while (*base)
        if (tolower((unsigned char)*text++) != tolower((unsigned char)*base++)) return false;
    return true;
}

/* Branch-hint suffixes follow the control suffixes in the final spelling. */
static bool xp_alias_prefix(const char *text, const char *base)
{
    while (*base && !((base[0] == '+' || base[0] == '-') && !base[1]))
        if (tolower((unsigned char)*text++) != tolower((unsigned char)*base++)) return false;
    return true;
}

static void xp_spelling(const cdisasm_ppc_form *form, const char *base, unsigned rc, unsigned oe, unsigned aa, unsigned lk, char *out, size_t size)
{
    size_t n = strlen(base);
    char hint = n && (base[n - 1] == '+' || base[n - 1] == '-') ? base[--n] : 0;
    (void)form;
    /* Controls are independent: original POWER svc/rfi expose LK without
     * the ordinary branch flag. Match the public formatter exactly. */
    snprintf(out, size, "%.*s%s%s%s%s%s", (int)n, base, lk ? "l" : "", aa ? "a" : "", oe ? "o" : "", rc && (!n || base[n - 1] != '.') ? "." : "",
             hint == '+'   ? "+"
             : hint == '-' ? "-"
                           : "");
}

static int xp_alias(xc_context *ctx, const cdisasm_ppc_alias *a, const xp_source *in, xp_source *out)
{
    uint64_t v, b;
    unsigned base;
    bool fragment;
    *out = *in;
#define COPY(d, s)                                               \
    do {                                                         \
        if (!xp_copy(out->operand[d], in->operand[s])) return 0; \
    } while (0)
#define CONST(d, n) snprintf(out->operand[d], XP_TEXT, "%u", (unsigned)(n))
    switch (a->kind) {
        case CDISASM_PPC_ALIAS_IDENTITY:
            /* Operand validation and typed decode-back use the base form. */
            break;
        case CDISASM_PPC_ALIAS_WCLR:
            /* Original A2 UM v1.3 section12.4.3 p512. The canonical
             * form/profile check and typed decode-back remain mandatory. */
            if (a->param == 2) {
                if (in->count != 2) return 0;
                COPY(2, 1);
                COPY(1, 0);
                CONST(0, 2);
            } else {
                if (a->param || in->count != 1 || !xc_eval(ctx, in->operand[0], &v)) return 0;
                if ((ctx->final || !ctx->unresolved) && v > 1) return 0;
                CONST(1, 0);
                CONST(2, 0);
            }
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_ESYNC:
            /* EREF Rev.1 TableB-36: x=~E2, including esync 0=lwsync.
             * Two disjoint alias rows retain the old E=0 semantic IDs. */
            if (ctx->processor != CDISASM_PPC_CPU_E6500 || in->count != 1 || !xc_eval(ctx, in->operand[0], &v)) return 0;
            if ((ctx->final || !ctx->unresolved) && (v > 15 || (!v) != (!a->param))) return 0;
            if (!a->param) out->count = 0;
            else {
                CONST(0, (~(v >> 1)) & 1u);
                COPY(1, 0);
                out->count = 2;
            }
            break;
        case CDISASM_PPC_ALIAS_VSXPERM:
            /* ISA3.1C BookI p922: xxspltd's selector is one bit. */
            if (a->param == 4) {
                if (in->count != 3 || !xc_eval(ctx, in->operand[2], &v)) return 0;
                if ((ctx->final || !ctx->unresolved) && v > 1) return 0;
                COPY(2, 1);
                CONST(3, (v & 1u) * 3u);
            } else if (a->param == 2) {
                if (in->count != 2) return 0;
                COPY(2, 1);
                CONST(3, 2);
            } else {
                if (in->count != 3 || (a->param != 0 && a->param != 3)) return 0;
                CONST(3, a->param);
            }
            out->count = 4;
            break;
        case CDISASM_PPC_ALIAS_TLBWORD:
            if (ctx->processor != CDISASM_PPC_CPU_403GCX || in->count != 2) return 0;
            CONST(2, a->param);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_TLBILX:
            if (a->param == 3) {
                if (in->count != 2) return 0;
                COPY(2, 1);
                COPY(1, 0);
            } else {
                if (in->count) return 0;
                CONST(1, 0);
                CONST(2, 0);
            }
            CONST(0, a->param);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_QPXLOGICAL:
            if (a->param == 0 || a->param == 15) {
                if (in->count != 1) return 0;
                COPY(1, 0);
                COPY(2, 0);
            } else if (a->param == 5 || a->param == 10) {
                if (in->count != 2) return 0;
                COPY(2, 1);
            } else if (in->count != 3) return 0;
            CONST(3, a->param);
            out->count = 4;
            break;
        case CDISASM_PPC_ALIAS_MEMIMM:
            if (in->count != 2) return 0;
            CONST(2, a->param);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_MEMHINT:
            if (in->count != 3 || !xc_eval(ctx, in->operand[2], &v)) return 0;
            if ((ctx->final || !ctx->unresolved) && (a->param ? (v != 0 && (v < 8 || v > 15)) : v > 7)) return 0;
            break;
        case CDISASM_PPC_ALIAS_CONSTPAIR:
            if (in->count) return 0;
            CONST(0, a->param & 7u);
            CONST(1, a->param >> 3);
            out->count = 2;
            break;
        case CDISASM_PPC_ALIAS_CONST:
            if (in->count) return 0;
            CONST(0, a->param);
            out->count = 1;
            break;
        case CDISASM_PPC_ALIAS_PREPEND:
            if (in->count != 1 && in->count != 2) return 0;
            if (in->count == 2) COPY(2, 1);
            COPY(1, 0);
            CONST(0, a->param);
            out->count = in->count + 1;
            break;
        case CDISASM_PPC_ALIAS_TRAP:
            if (in->count) return 0;
            CONST(0, a->param);
            CONST(1, 0);
            CONST(2, 0);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_ROTATE32EXPR:
            /* AIX5.2 Ch6 Table22 pp106-107. Insert preserves unmasked bits
             * (rlimi); rotlw uses a register rotation (rlnm). The printed
             * table's rlwinm names for those rows are transcription errors. */
            if (a->param <= 3 || a->param == 7) {
                if (in->count != 4 || !xc_eval(ctx, in->operand[2], &v) || !xc_eval(ctx, in->operand[3], &b)) return 0;
                if (ctx->final || !ctx->unresolved) {
                    if (a->param == 7) {
                        if (v > 31 || b > v) return 0;
                    } else if (!v || v > 31 || b > 31 || (a->param != 0 && v + b > 32)) return 0;
                }
                if (a->param == 0) {
                    CONST(2, b);
                    CONST(3, 0);
                    CONST(4, v - 1);
                } else if (a->param == 1) {
                    CONST(2, (b + v) & 31u);
                    CONST(3, 32 - v);
                    CONST(4, 31);
                } else if (a->param == 2) {
                    CONST(2, (32 - b) & 31u);
                    CONST(3, b);
                    CONST(4, b + v - 1);
                } else if (a->param == 3) {
                    CONST(2, (32 - b - v) & 31u);
                    CONST(3, b);
                    CONST(4, b + v - 1);
                } else {
                    CONST(2, b);
                    CONST(3, v - b);
                    CONST(4, 31 - b);
                }
            } else {
                if (in->count != 3) return 0;
                if (a->param == 5) {
                    CONST(3, 0);
                    CONST(4, 31);
                } else {
                    if (!xc_eval(ctx, in->operand[2], &v)) return 0;
                    if ((ctx->final || !ctx->unresolved) && v > 31) return 0;
                    if (a->param == 4) {
                        CONST(2, (32 - v) & 31u);
                        CONST(3, 0);
                        CONST(4, 31);
                    } else if (a->param == 6) {
                        CONST(2, 0);
                        CONST(3, 0);
                        CONST(4, 31 - v);
                    } else return 0;
                }
            }
            out->count = 5;
            break;
        case CDISASM_PPC_ALIAS_SUBIMM:
            if (in->count != 3 || !xc_eval(ctx, in->operand[2], &v)) return 0;
            snprintf(out->operand[2], XP_TEXT, "%lld", (long long)(uint64_t)(0 - v));
            break;
        case CDISASM_PPC_ALIAS_LIL:
            if (in->count != 2) return 0;
            if (snprintf(out->operand[1], XP_TEXT, "(%s)(0)", in->operand[1]) >= XP_TEXT) return 0;
            break;
        case CDISASM_PPC_ALIAS_LI:
            if (in->count != 2) return 0;
            COPY(2, 1);
            CONST(1, 0);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_DUP:
        case CDISASM_PPC_ALIAS_CRDUP:
            if (in->count != 2) return 0;
            COPY(2, 1);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_CRSET:
            if (in->count != 1) return 0;
            COPY(1, 0);
            COPY(2, 0);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_SPR_FROM:
        case CDISASM_PPC_ALIAS_TBR_FROM:
            if (in->count != 1) return 0;
            CONST(1, a->param);
            out->count = 2;
            break;
        case CDISASM_PPC_ALIAS_SPR_TO:
            if (in->count != 1) return 0;
            COPY(1, 0);
            CONST(0, a->param);
            out->count = 2;
            break;
        case CDISASM_PPC_ALIAS_ROTATE:
            if (in->count != 3 || !xc_eval(ctx, in->operand[2], &v)) return 0;
            if ((ctx->final || !ctx->unresolved) && v > 31) return 0;
            if (a->param == 0) {
                CONST(2, v);
                CONST(3, 0);
                CONST(4, 31 - v);
            } else if (a->param == 1) {
                CONST(2, (32 - v) & 31u);
                CONST(3, v);
                CONST(4, 31);
            } else if (a->param == 2) {
                CONST(2, 0);
                CONST(3, v);
                CONST(4, 31);
            } else {
                CONST(2, v);
                CONST(3, 0);
                CONST(4, 31);
            }
            out->count = 5;
            break;
        case CDISASM_PPC_ALIAS_PREFIXSUB:
            /* ISA3.1C BookI p73: negate without signed-overflow UB. */
            if (in->count != 3 || !xc_eval(ctx, in->operand[2], &v)) return 0;
            snprintf(out->operand[2], XP_TEXT, "%lld", (long long)(uint64_t)(0 - v));
            CONST(3, 0);
            out->count = 4;
            break;
        case CDISASM_PPC_ALIAS_PREFIXLI:
            if (in->count != 2) return 0;
            /* pla RT,SI(RA) selects R=0; pla RT,SI selects R=1.
             * Require an explicit displacement before the final parenthesis,
             * so a parenthesized scalar expression stays PC-relative. */
            if (a->param == 1 && xp_prefix_memory(ctx, in->operand[1], &v, &base, &fragment)) {
                snprintf(out->operand[2], XP_TEXT, "%lld", (long long)v);
                CONST(1, base);
                CONST(3, 0);
            } else {
                COPY(2, 1);
                CONST(1, 0);
                CONST(3, a->param);
            }
            out->count = 4;
            break;
        case CDISASM_PPC_ALIAS_ROTATE64:
            if (a->param >= 7) {
                if (in->count != 4 || !xc_eval(ctx, in->operand[2], &v) || !xc_eval(ctx, in->operand[3], &b)) return 0;
                if (ctx->final || !ctx->unresolved) {
                    if (a->param == 10) {
                        if (v > 63 || b > v) return 0;
                    } else if (v < 1 || v > 64 || b > 63 || (a->param != 7 && v + b > 64)) return 0;
                }
                if (a->param == 7) {
                    CONST(2, b);
                    CONST(3, v - 1);
                } else if (a->param == 8) {
                    CONST(2, (b + v) & 63u);
                    CONST(3, 64 - v);
                } else if (a->param == 9) {
                    CONST(2, (64 - b - v) & 63u);
                    CONST(3, b);
                } else {
                    CONST(2, b);
                    CONST(3, v - b);
                }
                out->count = 4;
                break;
            }
            if (in->count != 3) return 0;
            if (a->param == 6) {
                CONST(3, 0);
                out->count = 4;
                break;
            }
            if (!xc_eval(ctx, in->operand[2], &v)) return 0;
            if ((ctx->final || !ctx->unresolved) && v > 63) return 0;
            if (a->param == 0) {
                CONST(2, v);
                CONST(3, 63 - v);
            } else if (a->param == 1) {
                CONST(2, (64 - v) & 63u);
                CONST(3, v);
            } else if (a->param == 2) {
                CONST(2, 0);
                CONST(3, v);
            } else if (a->param == 3) {
                CONST(2, 0);
                CONST(3, 63 - v);
            } else if (a->param == 4) {
                CONST(2, v);
                CONST(3, 0);
            } else {
                CONST(2, (64 - v) & 63u);
                CONST(3, 0);
            }
            out->count = 4;
            break;
        case CDISASM_PPC_ALIAS_BCOND:
            if (in->count != 1 && in->count != 2) return 0;
            v = 0;
            if (in->count == 2 && (!xp_value_parse(ctx, in->operand[0], CDISASM_PPC_OP_CRFIELD, &v) || v > 7)) return 0;
            COPY(2, in->count - 1);
            CONST(0, a->param / 32u);
            CONST(1, 4 * v + (a->param % 32u));
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_BCOUNT:
            if (in->count != 1) return 0;
            COPY(2, 0);
            CONST(0, a->param);
            CONST(1, 0);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_BREG:
            if (in->count > 1) return 0;
            if (in->count) COPY(2, 0);
            else CONST(2, 0);
            CONST(0, 20);
            CONST(1, 0);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_BREGCOND:
            if (in->count > 2) return 0;
            v = 0;
            if (in->count && (!xp_value_parse(ctx, in->operand[0], CDISASM_PPC_OP_CRFIELD, &v) || v > 7)) return 0;
            if (in->count == 2) COPY(2, 1);
            else CONST(2, 0);
            CONST(0, a->param / 32u);
            CONST(1, 4 * v + (a->param % 32u));
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_BREGTEST:
            if (in->count > 2) return 0;
            if (in->count == 2) COPY(2, 1);
            else CONST(2, 0);
            if (in->count) COPY(1, 0);
            else CONST(1, 0);
            CONST(0, a->param);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_BREGCOUNT:
            if (in->count > 1) return 0;
            if (in->count) COPY(2, 0);
            else CONST(2, 0);
            CONST(0, a->param);
            CONST(1, 0);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_BTEST:
            if (in->count != 1 && in->count != 2) return 0;
            COPY(2, in->count - 1);
            if (in->count == 2) COPY(1, 0);
            else CONST(1, 0);
            CONST(0, a->param);
            out->count = 3;
            break;
        case CDISASM_PPC_ALIAS_NOP:
            if (in->count != 0) return 0;
            CONST(0, 0);
            CONST(1, 0);
            CONST(2, 0);
            out->count = a->param == 2 ? 2 : 3;
            break;
        case CDISASM_PPC_ALIAS_LA:
            if (in->count != 2 || !xp_memory(ctx, in->operand[1], &v, &base, &fragment)) return 0;
            if (fragment && v <= 65535u) v = (uint64_t)(int64_t)(int16_t)(uint16_t)v;
            CONST(1, base);
            snprintf(out->operand[2], XP_TEXT, "%lld", (long long)v);
            out->count = 3;
            break;
        default: return 0;
    }
#undef COPY
#undef CONST
    return 1;
}

/* VLEPEM Rev.0 Table 3-2: fill all bytes from F except the UI8 byte
 * selected by SCL. Lowest SCL is GNU's default for duplicate constants. */
static int xp_sci8(uint32_t value, unsigned first, unsigned last, uint64_t *raw)
{
    unsigned scl, fill;
    for (scl = first; scl <= last; ++scl)
        for (fill = 0; fill <= 1; ++fill) {
            unsigned shift = scl * 8u;
            uint32_t mask = ~(UINT32_C(255) << shift);
            if ((value & mask) == (fill ? mask : 0u)) {
                *raw = ((uint64_t)fill << 10) | ((uint64_t)scl << 8) | ((value >> shift) & 255u);
                return 1;
            }
        }
    return 0;
}

static int xp_candidate(xc_context *ctx, const cdisasm_ppc_form *form, uint32_t id, const xp_source *source, unsigned rc, unsigned oe, unsigned aa, unsigned lk,
                        const cdisasm_decode_flags *flags)
{
    uint32_t words[2] = {form->match[0], form->match[1]};
    xp_value requested[CDISASM_PPC_MAX_OPERANDS];
    cdisasm_ppc_instruction decoded;
    uint8_t bytes[8];
    unsigned i, slot = 0, length = form->encoding == CDISASM_PPC_ENCODING_VLE16 ? 2u : 4u * form->word_count;
    if (length == 8 && (ctx->pc & 63u) == 60u) return xc_error(ctx, "prefixed PPC instruction crosses a 64-byte boundary; align explicitly");
    memset(requested, 0, sizeof(requested));
    if (!cdisasm_ppc_field_set(words, &form->rc, rc) || !cdisasm_ppc_field_set(words, &form->oe, oe) || !cdisasm_ppc_field_set(words, &form->aa, aa) ||
        !cdisasm_ppc_field_set(words, &form->lk, lk))
        return 0;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_ppc_form_operand *spec = &form->operand[i];
        xp_value *want = &requested[i];
        uint64_t value = 0;
        bool fragment = false;
        if (slot >= source->count) return 0;
        if (spec->kind == CDISASM_PPC_OP_MEM) {
            if (!xp_memory(ctx, source->operand[slot++], &value, &want->base, &fragment)) return 0;
            if (spec->recipe == CDISASM_PPC_RECIPE_HASH_DISP) {
                /* The implicit high ones make all 64 displacements negative;
                 * this is not an ordinary signed six-bit displacement. */
                if (!ctx->final && ctx->unresolved) value = (uint64_t)(int64_t)-512;
                if ((int64_t)value < -512 || (int64_t)value > -8 || (value & 7u)) return 0;
            } else if (!xp_range(ctx, &value, spec->width + spec->scale, (spec->flags & CDISASM_PPC_OPERAND_SIGNED) != 0, fragment)) return 0;
            want->disp = (int64_t)value;
            if (spec->flags & CDISASM_PPC_OPERAND_REDUCED_GPR) {
                if (want->base > 7 && want->base < 24) return 0;
                if (!cdisasm_ppc_field_set(words, &spec->field[1], want->base < 8 ? want->base : want->base - 16)) return 0;
            } else if (!cdisasm_ppc_field_set(words, &spec->field[1], want->base)) return 0;
        } else if (spec->kind == CDISASM_PPC_OP_MEMX) {
            if (slot + 1 >= source->count || !xp_value_parse(ctx, source->operand[slot++], CDISASM_PPC_OP_GPR, &value) || value > 31) return 0;
            want->base = (unsigned)value;
            if (!cdisasm_ppc_field_set(words, &spec->field[0], value) || !xp_value_parse(ctx, source->operand[slot++], CDISASM_PPC_OP_GPR, &value) || value > 31)
                return 0;
            want->index = (unsigned)value;
            if (!cdisasm_ppc_field_set(words, &spec->field[1], value)) return 0;
            continue;
        } else {
            int32_t spr = -1;
            if (spec->kind == CDISASM_PPC_OP_SPR || spec->kind == CDISASM_PPC_OP_TBR)
                spr = cdisasm_ppc_spr_from_name(ctx->processor, source->operand[slot] + (source->operand[slot][0] == '%'),
                                                !strcmp(cdisasm_ppc_name(form->name_id), "mtspr"));
            if (spr >= 0) {
                value = (uint64_t)spr;
                ++slot;
            } else if (!xp_value_parse(ctx, source->operand[slot++], spec->kind, &value)) return 0;
            fragment = ctx->ppc_fragment;
            if (spec->recipe == CDISASM_PPC_RECIPE_SCI8) {
                uint64_t raw, scl = 0;
                unsigned first = 0, last = 3;
                /* Accept signed values and their equivalent 32-bit spelling;
                 * unresolved expressions receive the normal final-pass check. */
                if ((ctx->final || !ctx->unresolved) && value > UINT32_MAX && value < UINT64_C(0xffffffff80000000)) return 0;
                if (!ctx->final && ctx->unresolved) value = 0;
                if (i + 1 == form->operand_count && slot < source->count) {
                    if (!xp_value_parse(ctx, source->operand[slot++], CDISASM_PPC_OP_IMM, &scl) || scl > 3) return 0;
                    first = last = (unsigned)scl;
                }
                if (!xp_sci8((uint32_t)value, first, last, &raw)) return 0;
                want->value = (spec->flags & CDISASM_PPC_OPERAND_SIGNED) ? (uint64_t)(int64_t)(int32_t)(uint32_t)value : (uint32_t)value;
                want->disp = (int64_t)raw;
                if (!cdisasm_ppc_field_set(words, &spec->field[0], raw)) return 0;
                continue;
            } else if (spec->kind == CDISASM_PPC_OP_BRANCH) {
                int64_t displacement;
                if (ctx->mode != 64) {
                    if ((ctx->final || !ctx->unresolved) && value > UINT32_MAX && value < UINT64_C(0xffffffff80000000)) return 0;
                    want->target = (uint32_t)value;
                    displacement = (int32_t)(uint32_t)(aa ? value : value - (uint32_t)ctx->pc);
                } else {
                    want->target = value;
                    displacement = (int64_t)(aa ? value : value - ctx->pc);
                }
                if (!ctx->final && ctx->unresolved) displacement = 0;
                if ((displacement & ((INT64_C(1) << spec->scale) - 1)) != 0) return 0;
                want->disp = displacement;
                value = (uint64_t)(displacement / (INT64_C(1) << spec->scale));
                if (!xp_range(ctx, &value, spec->width, true, false)) return 0;
            } else if (spec->flags & CDISASM_PPC_OPERAND_REDUCED_GPR) {
                if (value > 31 || (value > 7 && value < 24)) return 0;
            } else if (spec->flags & CDISASM_PPC_OPERAND_ALT_GPR) {
                if (value < 8 || value > 23) return 0;
            } else if (spec->flags & CDISASM_PPC_OPERAND_OFFSET_ONE) {
                if (value < 1 || value > 32) return 0;
            } else if (!xp_range(ctx, &value, spec->width + (spec->kind == CDISASM_PPC_OP_VSR ? spec->scale : 0), (spec->flags & CDISASM_PPC_OPERAND_SIGNED) != 0,
                                 fragment))
                return 0;
        }
        if (spec->kind == CDISASM_PPC_OP_TBR && !ctx->final && ctx->unresolved)
            value = xp_provisional_tbr(form, &spec->field[0], value);
        want->value = value;
        if (spec->kind == CDISASM_PPC_OP_GPR && (spec->flags & CDISASM_PPC_OPERAND_REDUCED_GPR) && value >= 24) value -= 16;
        if (spec->flags & CDISASM_PPC_OPERAND_ALT_GPR) value -= 8;
        if (spec->flags & CDISASM_PPC_OPERAND_OFFSET_ONE) --value;
        if (spec->scale && (spec->kind == CDISASM_PPC_OP_MEM || spec->kind == CDISASM_PPC_OP_VSR)) {
            if (value & ((UINT64_C(1) << spec->scale) - 1)) return 0;
            value = (uint64_t)((int64_t)value / (INT64_C(1) << spec->scale));
        }
        if (spec->field[0].width < 64 && spec->field[0].width) value &= (UINT64_C(1) << spec->field[0].width) - 1;
        if (!cdisasm_ppc_field_set(words, &spec->field[0], value)) return 0;
    }
    if (slot != source->count || !cdisasm_ppc_form_valid(form, ctx->processor, ctx->mode, flags, words)) return 0;
    for (i = 0; i < length; ++i) bytes[i] = (uint8_t)(words[i / 4] >> (8u * (length == 2 ? 1u - i : (ctx->big_endian || ctx->ppc_vle) ? 3u - i % 4u : i % 4u)));
    if (cdisasm_ppc_decode(ctx->processor, ctx->mode, bytes, length, ctx->pc, flags, &decoded) != length || decoded.form_id != id || decoded.name_id != form->name_id ||
        decoded.operand_count != form->operand_count || decoded.rc != rc || decoded.oe != oe || decoded.aa != aa || decoded.lk != lk)
        return 0;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_ppc_operand *got = &decoded.operand[i];
        const cdisasm_ppc_form_operand *spec = &form->operand[i];
        const xp_value *want = &requested[i];
        unsigned expected_flags = spec->flags | (spec->kind == CDISASM_PPC_OP_BRANCH && aa ? CDISASM_PPC_OPERAND_ABSOLUTE : 0u);
        bool pc_relative = decoded.pcrel && (spec->kind == CDISASM_PPC_OP_MEM || (!strcmp(cdisasm_ppc_name(form->name_id), "paddi") && i == 2));
        if (pc_relative) expected_flags = (expected_flags & ~CDISASM_PPC_OPERAND_ZERO_BASE) | CDISASM_PPC_OPERAND_PC_RELATIVE;
        if (pc_relative && (ctx->final || !ctx->unresolved)) {
            uint64_t target = ctx->pc + (spec->kind == CDISASM_PPC_OP_MEM ? (uint64_t)want->disp : want->value);
            if (ctx->mode != 64 && spec->kind == CDISASM_PPC_OP_MEM) target = (uint32_t)target;
            if (got->target != target) return 0;
        }
        if (got->type != spec->kind || got->width != spec->width || got->scale != spec->scale || got->size != spec->size || got->access != spec->access ||
            got->flags != expected_flags || got->recipe != spec->recipe)
            return 0;
        if (spec->recipe == CDISASM_PPC_RECIPE_SCI8 && got->disp != want->disp) return 0;
        if ((spec->kind == CDISASM_PPC_OP_GPR || spec->kind == CDISASM_PPC_OP_FPR || spec->kind == CDISASM_PPC_OP_VR || spec->kind == CDISASM_PPC_OP_VSR ||
             spec->kind == CDISASM_PPC_OP_ACC || spec->kind == CDISASM_PPC_OP_QPX || spec->kind == CDISASM_PPC_OP_CRFIELD || spec->kind == CDISASM_PPC_OP_CRBIT ||
             spec->kind == CDISASM_PPC_OP_SEGMENT) &&
            (got->reg != want->value || got->zero_base != (want->value == 0 && (spec->flags & CDISASM_PPC_OPERAND_ZERO_BASE) != 0)))
            return 0;
        if (spec->kind == CDISASM_PPC_OP_MEM || spec->kind == CDISASM_PPC_OP_MEMX) {
            if (got->base != want->base || got->zero_base != (want->base == 0 && (expected_flags & CDISASM_PPC_OPERAND_ZERO_BASE) != 0)) return 0;
            if (spec->kind == CDISASM_PPC_OP_MEMX) {
                if (!got->has_index || got->index != want->index) return 0;
            } else if ((ctx->final || !ctx->unresolved) && got->disp != want->disp) return 0;
        } else if (spec->kind == CDISASM_PPC_OP_BRANCH) {
            if ((ctx->final || !ctx->unresolved) && (got->target != want->target || got->disp != want->disp)) return 0;
        } else if ((ctx->final || !ctx->unresolved) && (uint64_t)got->value != want->value) return 0;
    }
    memcpy(ctx->bytes, bytes, length);
    ctx->size = length;
    ctx->catalog_verified = true;
    return 1;
}

int xc_encode_ppc(xc_context *ctx, const xc_instruction *instruction)
{
    const cdisasm_ppc_form *forms = cdisasm_ppc_forms();
    const cdisasm_ppc_alias *aliases = cdisasm_ppc_aliases();
    uint32_t f, a, alias_bases[32], alias_base_count = 0;
    bool alias_base_overflow = false;
    const char *input_name = instruction->mnemonic;
    char normalized[64];
    xp_source source;
    cdisasm_decode_flags flags;
    xxasm_error best_error = {0};
    bool named = false;
    uint64_t sync_l = 0, sync_sc = 0;
    bool sync_route = false;
    size_t i;
    ctx->size = 0;
    if (ctx->final && (ctx->pc & (ctx->ppc_vle ? 1u : 3u))) return xc_error(ctx, "PPC instruction address is misaligned");
    if (instruction->count > 8) return xc_error(ctx, "too many PPC operands");
    source.count = instruction->count;
    for (i = 0; i < source.count; ++i)
        if (!xp_copy(source.operand[i], instruction->operands[i])) return xc_error(ctx, "PPC operand exceeds 255 characters");
    if (!strcmp(instruction->mnemonic, "sync") && source.count && source.count <= 2) {
        if (!xc_eval(ctx, source.operand[0], &sync_l) || (source.count == 2 && !xc_eval(ctx, source.operand[1], &sync_sc))) return 0;
        sync_route = !sync_sc && (sync_l == 1 || sync_l == 2);
    }
    /* Normalize once, then collect the base semantic IDs of matching aliases.
     * A large profile-specific SPR inventory must not make every unrelated
     * form scan every alias. Keep catalog order and use the original full
     * search if a future catalog exceeds this small optional cache. */
    if (sync_route) input_name = sync_l == 1 ? "lwsync" : "ptesync";
    if (!strcmp(input_name, "cp_abort")) input_name = "cpabort";
    if (!strncmp(input_name, "pmdmxv", 6)) {
        snprintf(normalized, sizeof(normalized), "pmxv%s", input_name + 6);
        input_name = normalized;
    } else if (!strncmp(input_name, "dmxv", 4)) {
        snprintf(normalized, sizeof(normalized), "xv%s", input_name + 4);
        input_name = normalized;
    }
    for (a = 0; a < cdisasm_ppc_alias_count(); ++a) {
        uint32_t j;
        if (!xp_alias_prefix(input_name, aliases[a].name)) continue;
        for (j = 0; j < alias_base_count && alias_bases[j] != aliases[a].base_name_id; ++j) {
        }
        if (j < alias_base_count) continue;
        if (alias_base_count == sizeof(alias_bases) / sizeof(alias_bases[0])) {
            alias_base_overflow = true;
            break;
        }
        alias_bases[alias_base_count++] = aliases[a].base_name_id;
    }
    xp_flags(ctx, &flags);
    for (f = 0; f < cdisasm_ppc_form_count(); ++f) {
        const cdisasm_ppc_form *form = &forms[f];
        unsigned rc, oe, aa, lk;
        if (!alias_base_overflow && !xp_name_prefix(input_name, cdisasm_ppc_name(form->name_id))) {
            uint32_t j;
            for (j = 0; j < alias_base_count && alias_bases[j] != form->name_id; ++j) {
            }
            if (j == alias_base_count) continue;
        }
        for (a = 0; a <= cdisasm_ppc_alias_count(); ++a) {
            const cdisasm_ppc_alias *alias = a ? &aliases[a - 1] : NULL;
            const char *base = alias ? alias->name : cdisasm_ppc_name(form->name_id);
            if (alias && alias->base_name_id != form->name_id) continue;
            if (alias ? !xp_alias_prefix(input_name, base) : !xp_name_prefix(input_name, base)) continue;
            for (rc = 0; rc <= 1; ++rc)
                for (oe = 0; oe <= 1; ++oe)
                    for (aa = 0; aa <= 1; ++aa)
                        for (lk = 0; lk <= 1; ++lk) {
                            char spelling[64];
                            xc_context trial = *ctx;
                            xxasm_error error = {0};
                            xp_source canonical = source;
                            if (!strcmp(instruction->mnemonic, "sync") && (!strcmp(input_name, "lwsync") || !strcmp(input_name, "ptesync"))) canonical.count = 0;
                            if ((!form->rc.slice_count && rc != form->rc.literal) || (!form->oe.slice_count && oe != form->oe.literal) ||
                                (!form->aa.slice_count && aa != form->aa.literal) || (!form->lk.slice_count && lk != form->lk.literal))
                                continue;
                            xp_spelling(form, base, rc, oe, aa, lk, spelling, sizeof(spelling));
                            if (!xc_equal(input_name, spelling)) continue;
                            named = true;
                            if (!cdisasm_ppc_form_available(form, ctx->processor, ctx->mode, &flags)) continue;
                            trial.error = &error;
                            if (alias && (alias->kind == CDISASM_PPC_ALIAS_SPR_FROM || alias->kind == CDISASM_PPC_ALIAS_SPR_TO) &&
                                cdisasm_ppc_spr_from_name(ctx->processor, alias->name + 2, alias->kind == CDISASM_PPC_ALIAS_SPR_TO) != (int32_t)alias->param)
                                continue;
                            if (alias && !xp_alias(&trial, alias, &source, &canonical)) {
                                if (error.message[0]) best_error = error;
                                continue;
                            }
                            if (alias && alias->kind == CDISASM_PPC_ALIAS_CONSTPAIR && (form->operand_count != 2 || form->operand[1].width != 2)) continue;
                            if (alias && form->operand_count == 2 && (form->features & CDISASM_PPC_FEATURE_POWER) &&
                                (alias->kind == CDISASM_PPC_ALIAS_BREG || alias->kind == CDISASM_PPC_ALIAS_BREGCOND || alias->kind == CDISASM_PPC_ALIAS_BREGTEST ||
                                 alias->kind == CDISASM_PPC_ALIAS_BREGCOUNT)) {
                                uint64_t hint;
                                if (canonical.count != 3 || !xc_eval(&trial, canonical.operand[2], &hint) || hint) continue;
                                canonical.count = 2;
                            }
                            /* AIX5.2 Ch6 pp105-106: the fourth operand may be a
                             * complete, nonzero 32-bit circular contiguous mask. This
                             * is source syntax only; canonical MB/ME remain lossless. */
                            if (!alias && canonical.count == 4 && (!strcmp(base, "rlimi") || !strcmp(base, "rlinm") || !strcmp(base, "rlmi") || !strcmp(base, "rlnm"))) {
                                uint64_t bm;
                                unsigned bit, transitions = 0, mb = 0, me = 31;
                                if (!xc_eval(&trial, canonical.operand[3], &bm)) continue;
                                if (!trial.final && trial.unresolved) bm = UINT32_MAX;
                                if (!bm || bm > UINT32_MAX) continue;
                                if (bm != UINT32_MAX)
                                    for (bit = 0; bit < 32; ++bit) {
                                        unsigned here = (unsigned)(bm >> (31u - bit)) & 1u;
                                        unsigned before = (unsigned)(bm >> ((32u - bit) & 31u)) & 1u;
                                        if (here && !before) {
                                            mb = bit;
                                            ++transitions;
                                        }
                                        if (!here && before) me = (bit + 31u) & 31u;
                                    }
                                if (bm != UINT32_MAX && transitions != 1) continue;
                                snprintf(canonical.operand[3], XP_TEXT, "%u", mb);
                                snprintf(canonical.operand[4], XP_TEXT, "%u", me);
                                canonical.count = 5;
                            }
                            /* GNU permits an omitted CR0 on compare instructions, and an
                             * omitted zero hint operand on classic register branches. */
                            if (!alias && strcmp(base, "mtfsfi") && form->operand_count && form->operand[0].kind == CDISASM_PPC_OP_CRFIELD &&
                                source.count + 1 == form->operand_count) {
                                for (i = source.count; i > 0; --i) xp_copy(canonical.operand[i], source.operand[i - 1]);
                                strcpy(canonical.operand[0], "0");
                                ++canonical.count;
                            }
                            if (!alias && (!strcmp(base, "bclr") || !strcmp(base, "bcctr") || !strcmp(base, "bctar")) && canonical.count == 2 &&
                                form->operand_count == 3) {
                                strcpy(canonical.operand[2], "0");
                                ++canonical.count;
                            }
                            /* dssall ignores STRM architecturally. The explicit operand
                             * preserves those bits on a round trip; ordinary bare syntax
                             * selects zero, as external assemblers do. */
                            if (!alias && !strcmp(base, "dssall") && canonical.count == 0 && form->operand_count == 1) {
                                strcpy(canonical.operand[0], "0");
                                ++canonical.count;
                            }
                            if (alias && alias->kind == CDISASM_PPC_ALIAS_CONST && canonical.count < form->operand_count)
                                strcpy(canonical.operand[canonical.count++], "0");
                            if (alias && (alias->kind == CDISASM_PPC_ALIAS_MEMHINT || alias->kind == CDISASM_PPC_ALIAS_MEMIMM) &&
                                form->operand[0].kind != CDISASM_PPC_OP_MEMX)
                                continue;
                            /* ISA2.05+ basic spellings may explicitly specify zero L/W;
                             * the released two-operand forms retain those fixed bits. */
                            if (!alias && ((!strcmp(base, "mtfsfi") && canonical.count == 3) || (!strcmp(base, "mtfsf") && canonical.count == 4)) &&
                                form->operand_count == 2) {
                                uint64_t control;
                                unsigned k;
                                int zero = 1;
                                for (k = 2; k < canonical.count; ++k)
                                    if (!xc_eval(&trial, canonical.operand[k], &control) || ((trial.final || !trial.unresolved) && control != 0)) zero = 0;
                                if (!zero) continue;
                                canonical.count = 2;
                            }
                            /* EH=0 is the explicit spelling of the retained classic
                             * reservation form; its memory operand expands to RA,RB. */
                            if (!alias && (!strcmp(base, "lwarx") || !strcmp(base, "ldarx")) && form->operand_count == 2 && canonical.count == 4) {
                                uint64_t eh;
                                if (!xc_eval(&trial, canonical.operand[3], &eh) || ((trial.final || !trial.unresolved) && eh != 0)) continue;
                                canonical.count = 3;
                            }
                            if (!alias && !strcmp(base, "sc") && !form->operand_count && canonical.count == 1) {
                                uint64_t level;
                                if (!xc_eval(&trial, canonical.operand[0], &level) || ((trial.final || !trial.unresolved) && level != 0)) continue;
                                canonical.count = 0;
                            }
                            if (!alias) {
                                /* Optional operands use the ISA extended-mnemonic defaults. */
                                size_t required = form->operand_count;
                                /* ISA3.1C BookI pp48-60,73,150-156 and Chapter7:
                                 * omitted R is zero for D(RA), one for bare D. */
                                if (form->word_count == 2 && required == 3 && canonical.count == 2 && form->operand[1].kind == CDISASM_PPC_OP_MEM &&
                                    form->operand[2].kind == CDISASM_PPC_OP_IMM && form->operand[2].width == 1) {
                                    uint64_t disp_value;
                                    unsigned mem_base;
                                    bool mem_fragment;
                                    if (xp_prefix_memory(&trial, canonical.operand[1], &disp_value, &mem_base, &mem_fragment)) strcpy(canonical.operand[2], "0");
                                    else {
                                        char disp[XP_TEXT];
                                        size_t n = strlen(canonical.operand[1]);
                                        if (n + 3 >= XP_TEXT) continue;
                                        memcpy(disp, canonical.operand[1], n);
                                        memcpy(disp + n, "(0)", 4);
                                        strcpy(canonical.operand[1], disp);
                                        strcpy(canonical.operand[2], "1");
                                    }
                                    canonical.count = 3;
                                }
                                if (!strcmp(base, "paddi") && canonical.count == 3 && required == 4) strcpy(canonical.operand[canonical.count++], "0");
                                /* EREF Rev.1 pp6-142/6-173: the three-register
                                 * lbarx/lharx spelling selects EH=0. MEMX consumes
                                 * two source operands; e200's fixed-zero forms have
                                 * no hint operand and keep their exact arity. */
                                if ((!strcmp(base, "lbarx") || !strcmp(base, "lharx")) && required == 3 && form->operand[2].kind == CDISASM_PPC_OP_IMM &&
                                    form->operand[2].width == 1 && canonical.count == 3)
                                    strcpy(canonical.operand[canonical.count++], "0");
                                if ((!strcmp(base, "dcbf") || !strcmp(base, "dcbt") || !strcmp(base, "dcbtst")) && form->operand[0].kind == CDISASM_PPC_OP_MEMX &&
                                    canonical.count == 2)
                                    strcpy(canonical.operand[canonical.count++], "0");
                                if (!strcmp(base, "paste.") && canonical.count == 2) strcpy(canonical.operand[canonical.count++], "1");
                                if ((!strcmp(base, "ehpriv") || !strcmp(base, "pnop") || !strcmp(base, "e_sc") || !strcmp(base, "slbia") || !strcmp(base, "wait") ||
                                     !strcmp(base, "rfebb") || !strcmp(base, "sync")) &&
                                    canonical.count < required) {
                                    while (canonical.count < required) strcpy(canonical.operand[canonical.count++], !strcmp(base, "rfebb") ? "1" : "0");
                                }
                                if ((!strcmp(base, "mtmsr") || !strcmp(base, "mtmsrd") || !strcmp(base, "slbiag") || !strcmp(base, "slbmfee") ||
                                     !strcmp(base, "slbmfev") || !strcmp(base, "tlbie") || !strcmp(base, "tlbiel")) &&
                                    canonical.count && canonical.count < required) {
                                    while (canonical.count < required) strcpy(canonical.operand[canonical.count++], "0");
                                }
                            }
                            if (xp_candidate(&trial, form, f, &canonical, rc, oe, aa, lk, &flags)) {
                                memcpy(ctx->bytes, trial.bytes, trial.size);
                                ctx->size = trial.size;
                                ctx->unresolved = trial.unresolved;
                                ctx->catalog_verified = true;
                                return 1;
                            }
                            if (error.message[0]) best_error = error;
                        }
        }
    }
    if (best_error.message[0]) return xc_error(ctx, "%s", best_error.message);
    return xc_error(ctx, named ? "%s: operands, branch range or profile are not encodable" : "unknown PPC instruction: %s", instruction->mnemonic);
}

int xc_ppc_processor_valid(xc_context *ctx)
{
    if (ctx->revision || ctx->variant) return xc_error(ctx, "PPC revision and encoding variant must be zero");
    if (!cdisasm_ppc_cpu_features(ctx->processor)) return xc_error(ctx, "unknown PPC processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode != 0 && ctx->mode != CDISASM_PPC_MODE_32 && ctx->mode != CDISASM_PPC_MODE_64) return xc_error(ctx, "PPC mode must be 32 or 64");
    if (!(cdisasm_ppc_cpu_mode_mask(ctx->processor) & (ctx->mode == 64 ? CDISASM_PPC_MODE_MASK_64 : CDISASM_PPC_MODE_MASK_32)))
        return xc_error(ctx, "selected PPC profile does not support this execution mode");
    if (ctx->ppc_vle && !(cdisasm_ppc_cpu_features(ctx->processor) & CDISASM_PPC_FEATURE_VLE)) return xc_error(ctx, "selected PPC profile has no VLE facility");
    return 1;
}
#else
int xc_encode_ppc(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "PPC support is disabled in this xxasm build");
}
int xc_ppc_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "PPC support is disabled in this xxasm build");
}
#endif
