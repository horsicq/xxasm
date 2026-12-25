/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* NXP S12Z encoder.
 *
 * No catalog of its own: the encoder walks cdisasm's S12Z form table
 * (cdisasm_s12z_forms()), builds a candidate for every form the mnemonic can
 * belong to, and keeps a candidate only when cdisasm decodes its bytes again
 * as the same mnemonic, size suffix and operands. The shortest candidate
 * wins; the first form in table order wins a tie.
 *
 * Syntax is what cdisasm prints (GNU objdump's), in any case:
 *   registers d0-d7, x, y, s, p, cch, ccl, ccw;
 *   #n immediates; #width:offset bit fields;
 *   general operands: #n (-1, 1..15), Di, address, [address], (n,x) (n,y)
 *   (n,s) (n,p) (n,Di), [n,x] [n,y] [n,s] [n,p], (Di,x) (Di,y) (Di,s),
 *   [Di,x] [Di,y], (-x) (-y) (-s) (+x) (+y) (x-) (y-) (x+) (y+) (s+);
 *   branch operands: "*+N" / "*-N" from the instruction's address, or the
 *   target address;
 *   PSH/PUL: a register list, "ALL" or "ALL16b";
 *   size suffixes .b .w .p .l (two letters for the two-operand multiply
 *   family: "mulu.bw d2, (1,x), (2,y)").
 * An operand that names a symbol always gets its widest encoding (24-bit
 * address or displacement, 15-bit branch displacement), as in gas, so sizes
 * do not depend on symbol values. Register names are reserved words. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_S12Z

#include <cdisasm/cdisasm_s12z.h>

#define XS_TEXT 160
#define XS_MAX 8 /* PSH/PUL lists have up to 6 registers */
#define XS_KIND_EXPR 100u    /* a bare expression: an address, or a branch target */
#define XS_KIND_STAR 101u    /* "*+N": value = N */
#define XS_KIND_ALL 102u     /* ALL (group 0) / ALL16b (group 1) */

typedef struct xs_operand {
    cdisasm_s12z_operand op; /* kind may be XS_KIND_* */
    bool unresolved;
    bool symbolic;
} xs_operand;

typedef struct xs_statement {
    xc_context *ctx;
    uint32_t name_id;
    uint8_t size[2];
    size_t count;
    xs_operand operand[XS_MAX];
    /* candidate under construction */
    uint8_t bytes[CDISASM_S12Z_MAX_LENGTH + 8];
    uint32_t length;
    uint32_t want_count;
    cdisasm_s12z_operand want[CDISASM_S12Z_MAX_OPERANDS];
    uint8_t want_size[2];
    bool unresolved;
} xs_statement;

static void xs_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static int xs_register(const char *text)
{
    uint32_t r;
    char low[8];
    size_t i, n = strlen(text);
    if (n >= sizeof(low)) return -1;
    for (i = 0; i <= n; ++i) low[i] = (char)tolower((unsigned char)text[i]);
    for (r = 0; r < CDISASM_S12Z_REG_COUNT; ++r)
        if (!strcmp(low, cdisasm_s12z_register_name(r))) return (int)r;
    return -1;
}

/* An identifier outside a number or a character literal: the expression names a symbol. */
static bool xs_symbolic(const char *text)
{
    const char *p = text;
    while (*p) {
        unsigned char c = (unsigned char)*p;
        if (c == '\'' || c == '"') {
            const char *q = strchr(p + 1, (int)c);
            if (!q) return true;
            p = q + 1;
        } else if (isdigit(c)) {
            while (isalnum((unsigned char)*p) || *p == '_') ++p;
        } else if (isalpha(c) || c == '_' || c == '.' || c == '$' || c == '@') return true;
        else ++p;
    }
    return false;
}

static int xs_eval(xc_context *ctx, const char *text, xs_operand *out)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    out->unresolved = out->unresolved || ctx->unresolved;
    out->symbolic = out->symbolic || ctx->unresolved || xs_symbolic(text);
    ctx->unresolved = saved || ctx->unresolved;
    out->op.value = (int64_t)v;
    return 1;
}

/* Splits "a,b" at the top-level comma; 1 or 2 parts, 0 on a syntax error. */
static int xs_pair(char *text, char **first, char **second)
{
    char *parts[3];
    int n = xc_split(text, parts, 3);
    if (n < 1 || n > 2) return 0;
    *first = parts[0];
    *second = n == 2 ? parts[1] : NULL;
    return n;
}

static int xs_parse(xc_context *ctx, const char *source, xs_operand *out)
{
    char t[XS_TEXT], low[XS_TEXT];
    size_t n, i;
    int reg;
    memset(out, 0, sizeof(*out));
    if (strlen(source) >= sizeof(t)) return xc_error(ctx, "S12Z operand too long");
    xs_copy(t, sizeof(t), source);
    xc_trim(t);
    n = strlen(t);
    if (!n) return xc_error(ctx, "empty S12Z operand");
    for (i = 0; i <= n; ++i) low[i] = (char)tolower((unsigned char)t[i]);
    if ((reg = xs_register(t)) >= 0) {
        out->op.kind = CDISASM_S12Z_KIND_REG;
        out->op.reg = (uint8_t)reg;
        return 1;
    }
    if (!strcmp(low, "all") || !strcmp(low, "all16b")) {
        out->op.kind = XS_KIND_ALL;
        out->op.group = low[3] ? 1 : 0;
        return 1;
    }
    if (t[0] == '#') {
        char *colon = NULL, *p;
        int depth = 0;
        for (p = t + 1; *p; ++p) {
            if (*p == '(') ++depth;
            else if (*p == ')') --depth;
            else if (*p == ':' && !depth) colon = p;
        }
        if (colon) {
            xs_operand w, o;
            memset(&w, 0, sizeof(w));
            memset(&o, 0, sizeof(o));
            *colon = 0;
            if (!xs_eval(ctx, t + 1, &w) || !xs_eval(ctx, colon + 1, &o)) return 0;
            if (!w.unresolved && !o.unresolved && (w.op.value < 0 || w.op.value > 31 || o.op.value < 0 || o.op.value > 31))
                return xc_error(ctx, "S12Z bit field '%s': width and offset are 0..31", source);
            out->op.kind = CDISASM_S12Z_KIND_BITFIELD;
            out->op.width = (uint8_t)(w.op.value & 31);
            out->op.offset = (uint8_t)(o.op.value & 31);
            out->unresolved = w.unresolved || o.unresolved;
            return 1;
        }
        out->op.kind = CDISASM_S12Z_KIND_IMM;
        return xs_eval(ctx, t + 1, out);
    }
    if (t[0] == '*' && (!t[1] || t[1] == '+' || t[1] == '-' || isspace((unsigned char)t[1]))) {
        char *rest = xc_trim(t + 1);
        out->op.kind = XS_KIND_STAR;
        if (!*rest) return 1;
        if (*rest != '+' && *rest != '-') return xc_error(ctx, "invalid S12Z branch operand '%s'", source);
        /* "0+N" / "0-N" */
        t[0] = '0';
        return xs_eval(ctx, t, out);
    }
    if ((t[0] == '(' && t[n - 1] == ')') || (t[0] == '[' && t[n - 1] == ']')) {
        int indirect = t[0] == '[', parts, base, index;
        char inner[XS_TEXT], *a, *b;
        xs_copy(inner, sizeof(inner), t + 1);
        inner[n - 2] = 0;
        parts = xs_pair(inner, &a, &b);
        if (parts == 2) {
            if ((base = xs_register(b)) < 0) return xc_error(ctx, "invalid S12Z base register in '%s'", source);
            if ((index = xs_register(a)) >= 0) {
                out->op.kind = indirect ? CDISASM_S12Z_KIND_REGIDX_IND : CDISASM_S12Z_KIND_REGIDX;
                out->op.index = (uint8_t)index;
                out->op.reg = (uint8_t)base;
                return 1;
            }
            out->op.kind = indirect ? CDISASM_S12Z_KIND_IDX_IND : CDISASM_S12Z_KIND_IDX;
            out->op.reg = (uint8_t)base;
            return xs_eval(ctx, a, out);
        }
        if (parts == 1 && indirect) {
            out->op.kind = CDISASM_S12Z_KIND_EXT_IND;
            return xs_eval(ctx, a, out);
        }
        if (parts == 1) {
            size_t m = strlen(a);
            char sign = 0;
            int pre = 0;
            if (a[0] == '-' || a[0] == '+') sign = a[0], pre = 1, ++a;
            else if (m > 1 && (a[m - 1] == '-' || a[m - 1] == '+')) sign = a[m - 1], a[m - 1] = 0;
            if (sign && (reg = xs_register(xc_trim(a))) >= 0) {
                out->op.kind = (uint8_t)(pre ? (sign == '-' ? CDISASM_S12Z_KIND_PREDEC : CDISASM_S12Z_KIND_PREINC)
                                             : (sign == '-' ? CDISASM_S12Z_KIND_POSTDEC : CDISASM_S12Z_KIND_POSTINC));
                out->op.reg = (uint8_t)reg;
                return 1;
            }
        } else return xc_error(ctx, "invalid S12Z operand '%s'", source);
        /* a parenthesized expression */
    }
    out->op.kind = XS_KIND_EXPR;
    return xs_eval(ctx, t, out);
}

/* --- candidate construction --- */

static void xs_byte(xs_statement *s, uint32_t value)
{
    if (s->length < sizeof(s->bytes)) s->bytes[s->length++] = (uint8_t)value;
}

static void xs_bytes(xs_statement *s, uint64_t value, uint32_t count)
{
    while (count--) xs_byte(s, (uint32_t)(value >> (count * 8u)) & 0xFFu);
}

static cdisasm_s12z_operand *xs_want(xs_statement *s, uint8_t kind)
{
    cdisasm_s12z_operand *op = &s->want[s->want_count < CDISASM_S12Z_MAX_OPERANDS ? s->want_count : CDISASM_S12Z_MAX_OPERANDS - 1u];
    if (s->want_count < CDISASM_S12Z_MAX_OPERANDS) ++s->want_count;
    memset(op, 0, sizeof(*op));
    op->kind = kind;
    return op;
}

static int xs_is_reg(const xs_operand *p, uint32_t low, uint32_t high)
{
    return p->op.kind == CDISASM_S12Z_KIND_REG && p->op.reg >= low && p->op.reg <= high;
}

static int xs_want_reg(xs_statement *s, const xs_operand *p, uint32_t low, uint32_t high)
{
    if (!xs_is_reg(p, low, high)) return 0;
    xs_want(s, CDISASM_S12Z_KIND_REG)->reg = p->op.reg;
    return 1;
}

/* An immediate of count bytes; printed signed unless is_unsigned. */
static int xs_imm(xs_statement *s, const xs_operand *p, uint32_t count, int is_unsigned)
{
    int64_t v = p->op.value, low = is_unsigned ? 0 : -((int64_t)1 << (count * 8u - 1u)), high = ((int64_t)1 << (count * 8u)) - 1;
    uint64_t bits;
    if (p->op.kind != CDISASM_S12Z_KIND_IMM) return 0;
    if (p->unresolved) v = 0;
    if (v < low || v > high) return 0;
    bits = (uint64_t)v & (uint64_t)high;
    xs_bytes(s, bits, count);
    if (!is_unsigned && (bits >> (count * 8u - 1u))) v = (int64_t)bits - (high + 1);
    else v = (int64_t)bits;
    xs_want(s, CDISASM_S12Z_KIND_IMM)->value = v;
    s->unresolved = s->unresolved || p->unresolved;
    return 1;
}

static int xs_base_code(uint32_t reg)
{
    return reg >= CDISASM_S12Z_REG_X && reg <= CDISASM_S12Z_REG_P ? (int)(reg - CDISASM_S12Z_REG_X) : -1;
}

/* The general operand: the shortest encoding (the widest for a symbol). */
static int xs_opr(xs_statement *s, const xs_operand *p)
{
    cdisasm_s12z_operand *w;
    int64_t v = p->unresolved ? 0 : p->op.value;
    int wide = p->symbolic, rr = xs_base_code(p->op.reg);
    uint32_t start = s->length, kind = p->op.kind;
    if (kind == XS_KIND_EXPR) kind = CDISASM_S12Z_KIND_EXT;
    switch (kind) {
        case CDISASM_S12Z_KIND_IMM:
            if (wide || !(v == -1 || (v >= 1 && v <= 15))) return 0;
            xs_byte(s, 0x70u | (v < 0 ? 0u : (uint32_t)v));
            break;
        case CDISASM_S12Z_KIND_REG:
            if (p->op.reg > CDISASM_S12Z_REG_D7) return 0;
            xs_byte(s, 0xB8u | p->op.reg);
            break;
        case CDISASM_S12Z_KIND_IDX:
            if (p->op.reg <= CDISASM_S12Z_REG_D7) {
                if (!wide && v >= 0 && v <= 0x3FFFF) {
                    xs_byte(s, 0x80u | (uint32_t)(v >> 16) << 4 | p->op.reg);
                    xs_bytes(s, (uint64_t)v & 0xFFFFu, 2);
                } else if (v >= -0x800000 && v <= 0x7FFFFF) {
                    xs_byte(s, 0xE8u | p->op.reg);
                    xs_bytes(s, (uint64_t)v & 0xFFFFFFu, 3);
                } else return 0;
                break;
            }
            if (rr < 0) return 0;
            if (!wide && v >= 0 && v <= 15 && rr < 3) xs_byte(s, 0x40u | (uint32_t)rr << 4 | (uint32_t)v);
            else if (!wide && v >= -256 && v <= 255) {
                xs_byte(s, 0xC0u | (uint32_t)rr << 4 | (v < 0 ? 1u : 0u));
                xs_byte(s, (uint32_t)v & 0xFFu);
            } else if (v >= -0x800000 && v <= 0x7FFFFF) {
                xs_byte(s, 0xC2u | (uint32_t)rr << 4);
                xs_bytes(s, (uint64_t)v & 0xFFFFFFu, 3);
            } else return 0;
            break;
        case CDISASM_S12Z_KIND_IDX_IND:
            if (rr < 0) return 0;
            if (!wide && v >= -256 && v <= 255) {
                xs_byte(s, 0xC4u | (uint32_t)rr << 4 | (v < 0 ? 1u : 0u));
                xs_byte(s, (uint32_t)v & 0xFFu);
            } else if (v >= -0x800000 && v <= 0x7FFFFF) {
                xs_byte(s, 0xC6u | (uint32_t)rr << 4);
                xs_bytes(s, (uint64_t)v & 0xFFFFFFu, 3);
            } else return 0;
            break;
        case CDISASM_S12Z_KIND_REGIDX:
            if (p->op.index > CDISASM_S12Z_REG_D7 || rr < 0 || rr > 2) return 0;
            xs_byte(s, 0x88u | (uint32_t)rr << 4 | p->op.index);
            break;
        case CDISASM_S12Z_KIND_REGIDX_IND:
            if (p->op.index > CDISASM_S12Z_REG_D7 || rr < 0 || rr > 1) return 0;
            xs_byte(s, 0xC8u | (uint32_t)rr << 4 | p->op.index);
            break;
        case CDISASM_S12Z_KIND_PREDEC:
            if (p->op.reg == CDISASM_S12Z_REG_S) xs_byte(s, 0xFB);
            else if (rr == 0 || rr == 1) xs_byte(s, 0xC3u | (uint32_t)rr << 4);
            else return 0;
            break;
        case CDISASM_S12Z_KIND_PREINC:
            if (rr != 0 && rr != 1) return 0;
            xs_byte(s, 0xE3u | (uint32_t)rr << 4);
            break;
        case CDISASM_S12Z_KIND_POSTDEC:
            if (rr != 0 && rr != 1) return 0;
            xs_byte(s, 0xC7u | (uint32_t)rr << 4);
            break;
        case CDISASM_S12Z_KIND_POSTINC:
            if (p->op.reg == CDISASM_S12Z_REG_S) xs_byte(s, 0xFF);
            else if (rr == 0 || rr == 1) xs_byte(s, 0xE7u | (uint32_t)rr << 4);
            else return 0;
            break;
        case CDISASM_S12Z_KIND_EXT:
            if (v < 0 || v > 0xFFFFFF) return 0;
            if (!wide && v < 0x4000) xs_bytes(s, (uint64_t)v, 2);
            else if (!wide && v < 0x40000) {
                xs_byte(s, 0xF8u | (uint32_t)((v >> 16) & 1) | (uint32_t)((v >> 17) & 1) << 2);
                xs_bytes(s, (uint64_t)v & 0xFFFFu, 2);
            } else {
                xs_byte(s, 0xFA);
                xs_bytes(s, (uint64_t)v, 3);
            }
            break;
        case CDISASM_S12Z_KIND_EXT_IND:
            if (v < 0 || v > 0xFFFFFF) return 0;
            xs_byte(s, 0xFE);
            xs_bytes(s, (uint64_t)v, 3);
            break;
        default: return 0;
    }
    w = xs_want(s, (uint8_t)kind);
    w->reg = p->op.reg;
    w->index = p->op.index;
    w->value = v;
    w->xb = (uint8_t)(s->length - start);
    s->unresolved = s->unresolved || p->unresolved;
    return 1;
}

/* Branch displacement from the instruction's address: 7 bits, or 15 bits. */
static int xs_rel(xs_statement *s, const xs_operand *p)
{
    int64_t d;
    cdisasm_s12z_operand *w;
    if (p->op.kind == XS_KIND_STAR) d = p->op.value;
    else if (p->op.kind == XS_KIND_EXPR) {
        uint64_t delta = ((uint64_t)p->op.value - s->ctx->pc) & UINT64_C(0xFFFFFF);
        if (!p->unresolved && (p->op.value < 0 || p->op.value > 0xFFFFFF)) return 0;
        d = delta & UINT64_C(0x800000) ? (int64_t)delta - 0x1000000 : (int64_t)delta;
    } else return 0;
    if (p->unresolved) d = 0;
    if (!p->symbolic && d >= -64 && d <= 63) xs_byte(s, (uint32_t)d & 0x7Fu);
    else if (d >= -16384 && d <= 16383) xs_bytes(s, 0x8000u | ((uint64_t)d & 0x7FFFu), 2);
    else return 0;
    w = xs_want(s, CDISASM_S12Z_KIND_REL);
    w->value = (int64_t)((s->ctx->pc + (uint64_t)d) & UINT64_C(0xFFFFFF));
    s->unresolved = s->unresolved || p->unresolved;
    return 1;
}

/* A shift count: #n as a 0x7N postbyte (the low bit goes into sb) or a general operand. */
static int xs_shift_count(xs_statement *s, const xs_operand *p, uint32_t *low_bit)
{
    *low_bit = 0;
    if (p->op.kind == CDISASM_S12Z_KIND_IMM) {
        int64_t v = p->unresolved ? 0 : p->op.value;
        if (v < 0 || v > 31) return 0;
        *low_bit = (uint32_t)v & 1u;
        xs_byte(s, 0x70u | (uint32_t)v >> 1);
        xs_want(s, CDISASM_S12Z_KIND_IMM)->value = v;
        s->unresolved = s->unresolved || p->unresolved;
        return 1;
    }
    return xs_opr(s, p);
}

static int xs_small_count(const xs_operand *p)
{
    return p->op.kind == CDISASM_S12Z_KIND_IMM && !p->symbolic && (p->op.value == 1 || p->op.value == 2);
}

static int xs_shift(xs_statement *s, uint32_t sub)
{
    const xs_operand *p = s->operand;
    uint32_t ad = (sub & 3u) << 6, size = s->size[0], sb_at, low = 0;
    if (s->size[1]) return 0;
    if (sub >= 4u) {
        /* ror, rol: one operand; a register needs no suffix (.b is printed) */
        if (s->count != 1) return 0;
        if (!size && p[0].op.kind == CDISASM_S12Z_KIND_REG) size = CDISASM_S12Z_SIZE_B;
        if (!size) return 0;
        xs_byte(s, 0x10);
        xs_byte(s, (sub == 5u ? 0x40u : 0u) | 0x24u | (size - 1u));
        s->want_size[0] = (uint8_t)size;
        return xs_opr(s, &p[0]);
    }
    if (s->count == 2) {
        /* opr, #1 / #2; a register operand has no suffix */
        int is_reg = p[0].op.kind == CDISASM_S12Z_KIND_REG;
        if (!xs_small_count(&p[1]) || (is_reg ? size != 0 : size == 0)) return 0;
        xs_byte(s, 0x10);
        xs_byte(s, ad | 0x34u | (uint32_t)(p[1].op.value - 1) << 3 | (size ? size - 1u : 0u));
        s->want_size[0] = (uint8_t)size;
        if (!xs_opr(s, &p[0])) return 0;
        xs_want(s, CDISASM_S12Z_KIND_IMM)->value = p[1].op.value;
        return 1;
    }
    if (s->count != 3 || !xs_is_reg(&p[0], 0, 7)) return 0;
    xs_byte(s, 0x10u | p[0].op.reg);
    xs_want(s, CDISASM_S12Z_KIND_REG)->reg = p[0].op.reg;
    sb_at = s->length;
    if (!size) {
        if (!xs_want_reg(s, &p[1], 0, 7)) return 0;
        if (xs_small_count(&p[2])) {
            xs_byte(s, ad | (uint32_t)(p[2].op.value - 1) << 3 | p[1].op.reg);
            xs_want(s, CDISASM_S12Z_KIND_IMM)->value = p[2].op.value;
            return 1;
        }
        xs_byte(s, ad | 0x10u | p[1].op.reg);
        if (!xs_shift_count(s, &p[2], &low)) return 0;
        s->bytes[sb_at] |= (uint8_t)(low << 3);
        return 1;
    }
    s->want_size[0] = (uint8_t)size;
    if (xs_small_count(&p[2])) {
        xs_byte(s, ad | 0x20u | (uint32_t)(p[2].op.value - 1) << 3 | (size - 1u));
        if (!xs_opr(s, &p[1])) return 0;
        xs_want(s, CDISASM_S12Z_KIND_IMM)->value = p[2].op.value;
        return 1;
    }
    xs_byte(s, ad | 0x30u | (size - 1u));
    if (!xs_opr(s, &p[1]) || !xs_shift_count(s, &p[2], &low)) return 0;
    s->bytes[sb_at] |= (uint8_t)(low << 3);
    return 1;
}

static int xs_mul(xs_statement *s, const cdisasm_s12z_form *form, uint32_t page_prefix, uint32_t sub)
{
    const xs_operand *p = s->operand;
    uint32_t sign = sub << 7, size = s->size[0];
    if (s->count != 3 || !xs_is_reg(&p[0], 0, 7)) return 0;
    if (page_prefix) xs_byte(s, 0x1B);
    xs_byte(s, (uint32_t)form->first | p[0].op.reg);
    xs_want(s, CDISASM_S12Z_KIND_REG)->reg = p[0].op.reg;
    s->want_size[0] = s->size[0];
    s->want_size[1] = s->size[1];
    if (!size) {
        if (!xs_is_reg(&p[1], 0, 7) || !xs_is_reg(&p[2], 0, 7)) return 0;
        xs_byte(s, sign | (uint32_t)p[1].op.reg << 3 | p[2].op.reg);
        return xs_want_reg(s, &p[1], 0, 7) && xs_want_reg(s, &p[2], 0, 7);
    }
    if (s->size[1]) {
        xs_byte(s, sign | 0x42u | (size - 1u) << 4 | (uint32_t)(s->size[1] - 1u) << 2);
        return xs_opr(s, &p[1]) && xs_opr(s, &p[2]);
    }
    if (size == CDISASM_S12Z_SIZE_P || !xs_is_reg(&p[1], 0, 7)) return 0;
    size = size == CDISASM_S12Z_SIZE_L ? 3u : size - 1u;
    if (p[2].op.kind == CDISASM_S12Z_KIND_IMM && (p[2].symbolic || !(p[2].op.value == -1 || (p[2].op.value >= 1 && p[2].op.value <= 15)))) {
        xs_byte(s, sign | 0x44u | (uint32_t)p[1].op.reg << 3 | size);
        return xs_want_reg(s, &p[1], 0, 7) && xs_imm(s, &p[2], size == 3u ? 4u : size + 1u, 0);
    }
    xs_byte(s, sign | 0x40u | (uint32_t)p[1].op.reg << 3 | size);
    return xs_want_reg(s, &p[1], 0, 7) && xs_opr(s, &p[2]);
}

/* bm and the operand of BCLR/BSET/BTGL/BRCLR/BRSET (operands 0 and 1) */
static int xs_bit(xs_statement *s)
{
    const xs_operand *p = s->operand;
    uint32_t size = s->size[0];
    int64_t n = p[1].unresolved ? 0 : p[1].op.value;
    if (s->size[1]) return 0;
    if (!size && xs_is_reg(&p[0], 0, 7) && p[1].op.kind == CDISASM_S12Z_KIND_IMM) {
        if (n < 0 || n > (p[0].op.reg >= 6u ? 31 : 15)) return 0;
        xs_byte(s, (uint32_t)n << 3 | p[0].op.reg);
        xs_want(s, CDISASM_S12Z_KIND_REG)->reg = p[0].op.reg;
        xs_want(s, CDISASM_S12Z_KIND_IMM)->value = n;
        s->unresolved = s->unresolved || p[1].unresolved;
        return 1;
    }
    if (xs_is_reg(&p[1], 0, 7)) {
        /* the bit number is in a D register; a register operand sets the size itself */
        if (xs_is_reg(&p[0], 0, 7)) {
            if (size) return 0;
            size = cdisasm_s12z_register_size(p[0].op.reg) == 1u ? CDISASM_S12Z_SIZE_B
                 : cdisasm_s12z_register_size(p[0].op.reg) == 2u ? CDISASM_S12Z_SIZE_W : CDISASM_S12Z_SIZE_L;
        } else s->want_size[0] = (uint8_t)size;
        if (size != CDISASM_S12Z_SIZE_B && size != CDISASM_S12Z_SIZE_W && size != CDISASM_S12Z_SIZE_L) return 0;
        xs_byte(s, 0x80u | (uint32_t)p[1].op.reg << 4 | (size == CDISASM_S12Z_SIZE_B ? 1u : size == CDISASM_S12Z_SIZE_W ? 5u : 0xDu));
        return xs_opr(s, &p[0]) && xs_want_reg(s, &p[1], 0, 7);
    }
    if (p[1].op.kind != CDISASM_S12Z_KIND_IMM || n < 0) return 0;
    s->want_size[0] = (uint8_t)size;
    if (size == CDISASM_S12Z_SIZE_B && n < 8) xs_byte(s, 0x80u | (uint32_t)n << 4);
    else if (size == CDISASM_S12Z_SIZE_W && n < 16) xs_byte(s, 0x82u | ((uint32_t)n & 7u) << 4 | (uint32_t)n >> 3);
    else if (size == CDISASM_S12Z_SIZE_L && n < 32) xs_byte(s, 0x88u | ((uint32_t)n & 7u) << 4 | (uint32_t)n >> 3);
    else return 0;
    if (!xs_opr(s, &p[0])) return 0;
    xs_want(s, CDISASM_S12Z_KIND_IMM)->value = n;
    s->unresolved = s->unresolved || p[1].unresolved;
    return 1;
}

static int xs_bf(xs_statement *s, const cdisasm_s12z_form *form, uint32_t sub)
{
    const xs_operand *p = s->operand;
    uint32_t ins = sub << 7, size = s->size[0], field, low, dd;
    cdisasm_s12z_operand *w;
    if (s->count != 3 || s->size[1]) return 0;
    field = p[2].op.kind == CDISASM_S12Z_KIND_BITFIELD;
    if (!field && !xs_is_reg(&p[2], 0, 3)) return 0;
    low = field ? (uint32_t)p[2].op.width >> 3 : p[2].op.reg;
    xs_byte(s, 0x1B);
    if (!size) {
        if (!xs_is_reg(&p[0], 0, 7) || !xs_is_reg(&p[1], 0, 7)) return 0;
        xs_byte(s, (uint32_t)form->first | p[0].op.reg);
        xs_byte(s, ins | (field ? 0x20u : 0u) | (uint32_t)p[1].op.reg << 2 | low);
        if (field) xs_byte(s, ((uint32_t)p[2].op.width & 7u) << 5 | p[2].op.offset);
        xs_want_reg(s, &p[0], 0, 7);
        xs_want_reg(s, &p[1], 0, 7);
    } else {
        /* Dd, opr or opr, Dd; with two registers the first is Dd */
        int opr_first = !xs_is_reg(&p[0], 0, 7);
        if (!xs_is_reg(&p[opr_first ? 1 : 0], 0, 7)) return 0;
        dd = p[opr_first ? 1 : 0].op.reg;
        s->want_size[0] = (uint8_t)size;
        xs_byte(s, (uint32_t)form->first | dd);
        xs_byte(s, ins | 0x40u | (field ? 0x20u : 0u) | (opr_first ? 0x10u : 0u) | (size - 1u) << 2 | low);
        if (field) xs_byte(s, ((uint32_t)p[2].op.width & 7u) << 5 | p[2].op.offset);
        if (opr_first) {
            if (!xs_opr(s, &p[0])) return 0;
            xs_want(s, CDISASM_S12Z_KIND_REG)->reg = (uint8_t)dd;
        } else {
            xs_want(s, CDISASM_S12Z_KIND_REG)->reg = (uint8_t)dd;
            if (!xs_opr(s, &p[1])) return 0;
        }
    }
    if (field) {
        w = xs_want(s, CDISASM_S12Z_KIND_BITFIELD);
        w->width = p[2].op.width;
        w->offset = p[2].op.offset;
        s->unresolved = s->unresolved || p[2].unresolved;
        return 1;
    }
    return xs_want_reg(s, &p[2], 0, 3);
}

static int xs_loop(xs_statement *s, uint32_t sub)
{
    const xs_operand *p = s->operand;
    uint32_t lb = (sub / 6u) << 7 | (sub % 6u) << 4;
    if (s->count != 2 || s->size[1]) return 0;
    xs_byte(s, 0x0B);
    if (s->size[0]) {
        xs_byte(s, lb | 0xCu | (uint32_t)(s->size[0] - 1u));
        s->want_size[0] = s->size[0];
        if (!xs_opr(s, &p[0])) return 0;
    } else if (xs_is_reg(&p[0], 0, 7)) {
        xs_byte(s, lb | p[0].op.reg);
        xs_want_reg(s, &p[0], 0, 7);
    } else if (xs_is_reg(&p[0], CDISASM_S12Z_REG_X, CDISASM_S12Z_REG_Y)) {
        xs_byte(s, lb | 8u | (p[0].op.reg == CDISASM_S12Z_REG_Y ? 1u : 0u));
        xs_want_reg(s, &p[0], CDISASM_S12Z_REG_X, CDISASM_S12Z_REG_Y);
    } else return 0;
    return xs_rel(s, &p[1]);
}

static int xs_pshpul(xs_statement *s, uint32_t sub)
{
    /* bit of each register in its group's postbyte: cch ccl d0 d1 d2 d3 / d4 d5 d6 d7 x y */
    static const int8_t group[CDISASM_S12Z_REG_COUNT] = {0, 0, 1, 1, 0, 0, 1, 1, 1, 1, -1, -1, 0, 0, -1};
    static const uint8_t bit[CDISASM_S12Z_REG_COUNT] = {0x02, 0x01, 0x20, 0x10, 0x08, 0x04, 0x08, 0x04, 0x02, 0x01, 0, 0, 0x20, 0x10, 0};
    cdisasm_s12z_operand *w;
    uint32_t mask = 0;
    int g = -1;
    size_t i;
    if (!s->count || s->size[0]) return 0;
    if (s->operand[0].op.kind == XS_KIND_ALL) {
        if (s->count != 1) return 0;
        g = s->operand[0].op.group;
    } else
        for (i = 0; i < s->count; ++i) {
            const xs_operand *p = &s->operand[i];
            if (p->op.kind != CDISASM_S12Z_KIND_REG || group[p->op.reg] < 0 || (g >= 0 && g != group[p->op.reg]) || (mask & bit[p->op.reg])) return 0;
            g = group[p->op.reg];
            mask |= bit[p->op.reg];
        }
    xs_byte(s, 0x04);
    xs_byte(s, sub << 7 | (uint32_t)g << 6 | mask);
    w = xs_want(s, CDISASM_S12Z_KIND_REGLIST);
    w->group = (uint8_t)g;
    w->value = (int64_t)mask;
    return 1;
}

/* A candidate for one form; 1 when built. */
static int xs_build(xs_statement *s, uint32_t id, uint32_t sub)
{
    const cdisasm_s12z_form *form = &cdisasm_s12z_forms()[id];
    const xs_operand *p = s->operand;
    uint32_t opcode = form->first, i, token = form->token_count ? form->token[0] : 0, opcode_at;
    cdisasm_s12z_operand *w;
    s->length = 0;
    s->want_count = 0;
    s->want_size[0] = s->want_size[1] = 0;
    s->unresolved = false;
    switch (token) {
        case CDISASM_S12Z_TOKEN_SHIFT: return xs_shift(s, sub);
        case CDISASM_S12Z_TOKEN_MUL: return xs_mul(s, form, form->page == 2u, sub);
        case CDISASM_S12Z_TOKEN_BF: return xs_bf(s, form, sub);
        case CDISASM_S12Z_TOKEN_LOOP: return xs_loop(s, sub);
        case CDISASM_S12Z_TOKEN_PSHPUL: return xs_pshpul(s, sub);
        case CDISASM_S12Z_TOKEN_BIT:
        case CDISASM_S12Z_TOKEN_BRBIT:
            if (s->count != (token == CDISASM_S12Z_TOKEN_BIT ? 2u : 3u)) return 0;
            xs_byte(s, opcode);
            return xs_bit(s) && (token == CDISASM_S12Z_TOKEN_BIT || xs_rel(s, &p[2]));
        case CDISASM_S12Z_TOKEN_TFR:
        case CDISASM_S12Z_TOKEN_EXG:
        case CDISASM_S12Z_TOKEN_CLB:
            if (s->count != 2 || s->size[0] || !xs_is_reg(&p[0], 0, CDISASM_S12Z_REG_CCW) || !xs_is_reg(&p[1], 0, CDISASM_S12Z_REG_CCW)) return 0;
            if (form->page == 2u) xs_byte(s, 0x1B);
            xs_byte(s, opcode);
            xs_byte(s, (uint32_t)p[0].op.reg << 4 | p[1].op.reg);
            return xs_want_reg(s, &p[0], 0, CDISASM_S12Z_REG_CCW) && xs_want_reg(s, &p[1], 0, CDISASM_S12Z_REG_CCW);
        default: break;
    }
    if (s->count != form->token_count || s->size[0] != form->size || s->size[1]) return 0;
    s->want_size[0] = form->size;
    if (form->page == 2u) xs_byte(s, 0x1B);
    opcode_at = s->length;
    xs_byte(s, opcode);
    for (i = 0; i < form->token_count; ++i) {
        switch (form->token[i]) {
            case CDISASM_S12Z_TOKEN_DI:
                if (!xs_want_reg(s, &p[i], 0, 7)) return 0;
                opcode = (opcode & ~7u) | p[i].op.reg;
                break;
            case CDISASM_S12Z_TOKEN_XY:
                if (!xs_want_reg(s, &p[i], CDISASM_S12Z_REG_X, CDISASM_S12Z_REG_Y)) return 0;
                opcode = (opcode & ~1u) | (p[i].op.reg == CDISASM_S12Z_REG_Y ? 1u : 0u);
                break;
            case CDISASM_S12Z_TOKEN_X:
                if (!xs_want_reg(s, &p[i], CDISASM_S12Z_REG_X, CDISASM_S12Z_REG_X)) return 0;
                break;
            case CDISASM_S12Z_TOKEN_Y:
                if (!xs_want_reg(s, &p[i], CDISASM_S12Z_REG_Y, CDISASM_S12Z_REG_Y)) return 0;
                break;
            case CDISASM_S12Z_TOKEN_S:
                if (!xs_want_reg(s, &p[i], CDISASM_S12Z_REG_S, CDISASM_S12Z_REG_S)) return 0;
                break;
            case CDISASM_S12Z_TOKEN_D6:
                if (!xs_want_reg(s, &p[i], CDISASM_S12Z_REG_D6, CDISASM_S12Z_REG_D6)) return 0;
                break;
            case CDISASM_S12Z_TOKEN_IMMR:
                if (!xs_imm(s, &p[i], cdisasm_s12z_register_size(opcode & 7u), 0)) return 0;
                break;
            case CDISASM_S12Z_TOKEN_IMM8:
                if (!xs_imm(s, &p[i], 1, 0)) return 0;
                break;
            case CDISASM_S12Z_TOKEN_IMM16:
                if (!xs_imm(s, &p[i], 2, 0)) return 0;
                break;
            case CDISASM_S12Z_TOKEN_IMM24:
                if (!xs_imm(s, &p[i], 3, 0)) return 0;
                break;
            case CDISASM_S12Z_TOKEN_IMM32:
                if (!xs_imm(s, &p[i], 4, 0)) return 0;
                break;
            case CDISASM_S12Z_TOKEN_IMM8U:
                if (p[i].op.kind != CDISASM_S12Z_KIND_IMM || (!p[i].unresolved && (p[i].op.value < -128 || p[i].op.value > 255))) return 0;
                xs_byte(s, (uint32_t)p[i].op.value & 0xFFu);
                xs_want(s, CDISASM_S12Z_KIND_IMM)->value = p[i].unresolved ? 0 : (p[i].op.value & 0xFF);
                s->unresolved = s->unresolved || p[i].unresolved;
                break;
            case CDISASM_S12Z_TOKEN_IMM18:
                if (p[i].op.kind != CDISASM_S12Z_KIND_IMM || p[i].symbolic || p[i].op.value < 0 || p[i].op.value > 0x3FFFF) return 0;
                opcode += (uint32_t)(p[i].op.value >> 16) << 4;
                xs_bytes(s, (uint64_t)p[i].op.value & 0xFFFFu, 2);
                xs_want(s, CDISASM_S12Z_KIND_IMM)->value = p[i].op.value;
                break;
            case CDISASM_S12Z_TOKEN_OPR:
                if (!xs_opr(s, &p[i])) return 0;
                break;
            case CDISASM_S12Z_TOKEN_EXT24:
                if (p[i].op.kind != XS_KIND_EXPR || (!p[i].unresolved && (p[i].op.value < 0 || p[i].op.value > 0xFFFFFF))) return 0;
                xs_bytes(s, p[i].unresolved ? 0u : (uint64_t)p[i].op.value, 3);
                xs_want(s, CDISASM_S12Z_KIND_EXT)->value = p[i].unresolved ? 0 : p[i].op.value;
                s->unresolved = s->unresolved || p[i].unresolved;
                break;
            case CDISASM_S12Z_TOKEN_REL:
                if (!xs_rel(s, &p[i])) return 0;
                break;
            case CDISASM_S12Z_TOKEN_IDX8:
                if (p[i].op.kind != CDISASM_S12Z_KIND_IDX || p[i].symbolic || p[i].op.reg != CDISASM_S12Z_REG_X + (opcode & 3u) ||
                    p[i].op.value < -128 || p[i].op.value > 127)
                    return 0;
                xs_byte(s, (uint32_t)p[i].op.value & 0xFFu);
                w = xs_want(s, CDISASM_S12Z_KIND_IDX);
                w->reg = p[i].op.reg;
                w->value = p[i].op.value;
                break;
            case CDISASM_S12Z_TOKEN_TRAP:
                if (p[i].op.kind != CDISASM_S12Z_KIND_IMM || p[i].unresolved || p[i].op.value < 0 || p[i].op.value > 255) return 0;
                opcode = (uint32_t)p[i].op.value;
                xs_want(s, CDISASM_S12Z_KIND_IMM)->value = p[i].op.value;
                break;
            default: return 0;
        }
    }
    s->bytes[opcode_at] = (uint8_t)opcode;
    return cdisasm_s12z_find_form(form->page, opcode) == id;
}

static int xs_same(const cdisasm_s12z_operand *a, const cdisasm_s12z_operand *b)
{
    if (a->kind != b->kind) return 0;
    switch (a->kind) {
        case CDISASM_S12Z_KIND_REG: return a->reg == b->reg;
        case CDISASM_S12Z_KIND_IMM:
        case CDISASM_S12Z_KIND_EXT:
        case CDISASM_S12Z_KIND_EXT_IND:
        case CDISASM_S12Z_KIND_REL: return a->value == b->value;
        case CDISASM_S12Z_KIND_IDX:
        case CDISASM_S12Z_KIND_IDX_IND: return a->reg == b->reg && a->value == b->value;
        case CDISASM_S12Z_KIND_REGIDX:
        case CDISASM_S12Z_KIND_REGIDX_IND: return a->reg == b->reg && a->index == b->index;
        case CDISASM_S12Z_KIND_BITFIELD: return a->width == b->width && a->offset == b->offset;
        case CDISASM_S12Z_KIND_REGLIST: return a->group == b->group && a->value == b->value;
        default: return a->reg == b->reg;
    }
}

/* cdisasm must decode the candidate as the statement. */
static int xs_verify(xs_statement *s, uint32_t name_id)
{
    cdisasm_s12z_instruction in;
    uint32_t i;
    if (s->length > CDISASM_S12Z_MAX_LENGTH) return 0;
    if (cdisasm_s12z_decode(s->ctx->processor, 0, s->bytes, s->length, s->ctx->pc, NULL, &in) != s->length) return 0;
    if (in.name_id != name_id || in.size[0] != s->want_size[0] || in.size[1] != s->want_size[1] || in.operand_count != s->want_count) return 0;
    if (s->unresolved) return 1;
    for (i = 0; i < in.operand_count; ++i)
        if (!xs_same(&in.operand[i], &s->want[i])) return 0;
    return 1;
}

/* Sub-index of the mnemonic in a form's family (0 for plain forms); -1 when the form has another name. */
static int xs_form_sub(const cdisasm_s12z_form *form, uint32_t name_id)
{
    uint32_t token = form->token_count ? form->token[0] : 0, names = 1;
    switch (token) {
        case CDISASM_S12Z_TOKEN_SHIFT: names = 6; break;
        case CDISASM_S12Z_TOKEN_LOOP: names = 12; break;
        case CDISASM_S12Z_TOKEN_MUL:
        case CDISASM_S12Z_TOKEN_BF:
        case CDISASM_S12Z_TOKEN_PSHPUL:
        case CDISASM_S12Z_TOKEN_EXG: names = 2; break;
        default: break;
    }
    return name_id >= form->name_id && name_id < form->name_id + names ? (int)(name_id - form->name_id) : -1;
}

int xc_encode_s12z(xc_context *ctx, const xc_instruction *instruction)
{
    xs_statement s;
    char name[24], *dot;
    uint8_t best[CDISASM_S12Z_MAX_LENGTH];
    uint32_t best_length = 0, id;
    size_t i, n = strlen(instruction->mnemonic);
    bool named = false;
    ctx->size = 0;
    memset(&s, 0, sizeof(s));
    s.ctx = ctx;
    if (n >= sizeof(name)) return xc_error(ctx, "unknown S12Z mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    dot = strchr(name, '.');
    if (dot) {
        *dot++ = 0;
        for (i = 0; dot[i]; ++i) {
            const char *at = strchr("bwpl", dot[i]);
            if (!at || i >= 2) return xc_error(ctx, "invalid S12Z size suffix in '%s' (.b .w .p .l)", instruction->mnemonic);
            s.size[i] = (uint8_t)(at - "bwpl" + 1);
        }
        if (!i) return xc_error(ctx, "empty S12Z size suffix in '%s'", instruction->mnemonic);
    }
    s.name_id = cdisasm_s12z_name_id(name);
    if (s.name_id == 0xFFFFFFFFu) return xc_error(ctx, "unknown S12Z mnemonic '%s'", instruction->mnemonic);
    if (instruction->count > XS_MAX) return xc_error(ctx, "too many S12Z operands");
    s.count = instruction->count;
    for (i = 0; i < s.count; ++i)
        if (!xs_parse(ctx, instruction->operands[i], &s.operand[i])) return 0;
    ctx->catalog_verified = true;
    for (id = 0; id < cdisasm_s12z_form_count(); ++id) {
        int sub = xs_form_sub(&cdisasm_s12z_forms()[id], s.name_id);
        if (sub < 0) continue;
        named = true;
        if (!xs_build(&s, id, (uint32_t)sub) || !xs_verify(&s, s.name_id)) continue;
        if (!best_length || s.length < best_length) {
            best_length = s.length;
            memcpy(best, s.bytes, s.length);
        }
    }
    if (!named) return xc_error(ctx, "unknown S12Z mnemonic '%s'", instruction->mnemonic);
    if (!best_length) return xc_error(ctx, "%s: invalid operands, size suffix or value out of range", instruction->mnemonic);
    for (i = 0; i < s.count; ++i)
        if (s.operand[i].unresolved && ctx->final) return xc_error(ctx, "unresolved S12Z operand");
    memcpy(ctx->bytes, best, best_length);
    ctx->size = best_length;
    return 1;
}

int xc_s12z_processor_valid(xc_context *ctx)
{
    if (!cdisasm_s12z_cpu_name(ctx->processor)) return xc_error(ctx, "unknown S12Z processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_s12z(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "S12Z support is disabled in this xxasm build");
}

int xc_s12z_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "S12Z support is disabled in this xxasm build");
}

#endif
