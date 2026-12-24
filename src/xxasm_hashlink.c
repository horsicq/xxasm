/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. HashLink bytecode assembler: one opcode per line, in the syntax
 * xxbyte prints (docs/hashlink.md). The operand signature of each opcode
 * comes from xxbyte's decoder (an opcode followed by zero arguments is
 * decoded to learn the operand kinds), and every encoding is checked by
 * decoding it again.
 *
 *   mov r1, r2            int r3, i0           string r0, s5
 *   call2 r0, f5(r1, r2)  calln r0, f5(r1, r2, r3)
 *   callmethod r1, fld0(r3)                    callclosure r1, r2(r0)
 *   jtrue r2, +1          jalways -3           switch r1, [+2, +5, +0], +7
 *   makeenum r7, ctr0(r2, r3)                  enumfield r3, r7, ctr0, 1
 * Prefixes: r register, f function, g global, i int, d float, s string,
 * b bytes (s in mode 4), t type, fld field, ctr enum constructor; constants
 * and jumps (opcodes from the next opcode) are plain signed numbers. A
 * value takes HashLink's shortest encoding unless ":1", ":2" or ":4" gives
 * the width; "-0" is the sign bit with a zero value.
 */
#include "xxasm_internal.h"
#if XXASM_USE_HASHLINK
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_hashlink.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define HL_MAX_BYTES 0x100000u

typedef struct hl_out {
    uint8_t *p;
    size_t n, cap;
    int oom;
} hl_out;

static void out8(hl_out *o, uint32_t v)
{
    if (o->oom) return;
    if (o->n + 1 > HL_MAX_BYTES) {
        o->oom = 2;
        return;
    }
    if (o->n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 64;
        uint8_t *p = (uint8_t *)xx_mem_realloc(o->p, cap);
        if (!p) {
            o->oom = 1;
            return;
        }
        o->p = p;
        o->cap = cap;
    }
    o->p[o->n++] = (uint8_t)v;
}

/* One parsed value: number, width (0 = HashLink's shortest) and "-0". */
typedef struct hl_value {
    int32_t v;
    uint32_t width;
    int negzero;
} hl_value;

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

/* The width HashLink's writer uses. */
static uint32_t canonical_width(int32_t v, int negzero)
{
    if (negzero) return 2;
    if (v >= 0) return v < 0x80 ? 1u : v < 0x2000 ? 2u : 4u;
    return v > -0x2000 ? 2u : 4u;
}

static int out_value(xc_context *ctx, hl_out *o, const hl_value *x)
{
    uint32_t a = x->v < 0 ? (uint32_t)(-(int64_t)x->v) : (uint32_t)x->v;
    int neg = x->v < 0 || x->negzero;
    uint32_t w = x->width ? x->width : canonical_width(x->v, x->negzero);
    if (w == 1) {
        if (neg || a >= 0x80u) return xc_error(ctx, "%s%d does not fit in 1 byte", x->negzero ? "-" : "", (int)x->v);
        out8(o, a);
    } else if (w == 2) {
        if (a >= 0x2000u) return xc_error(ctx, "%d does not fit in 2 bytes", (int)x->v);
        out8(o, 0x80u | (neg ? 0x20u : 0u) | (a >> 8));
        out8(o, a & 0xFFu);
    } else {
        if (a >= 0x20000000u) return xc_error(ctx, "%d does not fit in a HashLink index", (int)x->v);
        out8(o, 0xC0u | (neg ? 0x20u : 0u) | (a >> 24));
        out8(o, (a >> 16) & 0xFFu);
        out8(o, (a >> 8) & 0xFFu);
        out8(o, a & 0xFFu);
    }
    return 1;
}

/* [prefix]number[:width]; jumps accept a sign; prefix "" for constants. */
static int parse_value(xc_context *ctx, const char **ps, const char *prefix, hl_value *x)
{
    const char *s = skip_ws(*ps);
    size_t n = strlen(prefix);
    int neg = 0;
    int64_t v = 0;
    int digits = 0;
    memset(x, 0, sizeof(*x));
    if (n) {
        size_t k;
        for (k = 0; k < n; ++k)
            if (tolower((unsigned char)s[k]) != prefix[k]) return xc_error(ctx, "expected an operand '%sN'", prefix);
        s += n;
    }
    if (*s == '+') ++s;
    else if (*s == '-') {
        neg = 1;
        ++s;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && isxdigit((unsigned char)s[2])) {
        s += 2;
        while (isxdigit((unsigned char)*s)) {
            v = v * 16 + (isdigit((unsigned char)*s) ? *s - '0' : (tolower((unsigned char)*s) - 'a' + 10));
            if (v > 0x1FFFFFFF) return xc_error(ctx, "value out of range");
            ++s;
            ++digits;
        }
    } else {
        while (isdigit((unsigned char)*s)) {
            v = v * 10 + (*s - '0');
            if (v > 0x1FFFFFFF) return xc_error(ctx, "value out of range");
            ++s;
            ++digits;
        }
    }
    if (!digits) return xc_error(ctx, "expected a number after '%s'", prefix);
    if (isalnum((unsigned char)*s) || *s == '_') return xc_error(ctx, "unexpected character in an operand");
    x->v = (int32_t)(neg ? -v : v);
    x->negzero = neg && v == 0;
    if (*s == ':') {
        ++s;
        if ((*s != '1' && *s != '2' && *s != '4') || isdigit((unsigned char)s[1])) return xc_error(ctx, "width must be :1, :2 or :4");
        x->width = (uint32_t)(*s - '0');
        ++s;
    }
    *ps = s;
    return 1;
}

static int expect(xc_context *ctx, const char **ps, char c)
{
    const char *s = skip_ws(*ps);
    if (*s != c) return xc_error(ctx, "expected '%c'", c);
    *ps = s + 1;
    return 1;
}

static const char *prefix_of(const xxbyte_operand *op)
{
    if (op->type == XXBYTE_OPERAND_REGISTER) return "r";
    if (op->type != XXBYTE_OPERAND_INDEX) return "";
    switch (op->kind) {
        case XXBYTE_INDEX_FUNCTION: return "f";
        case XXBYTE_INDEX_GLOBAL: return "g";
        case XXBYTE_HASHLINK_INDEX_INT: return "i";
        case XXBYTE_HASHLINK_INDEX_FLOAT: return "d";
        case XXBYTE_HASHLINK_INDEX_STRING: return "s";
        case XXBYTE_HASHLINK_INDEX_BYTES: return "b";
        case XXBYTE_HASHLINK_INDEX_TYPE: return "t";
        case XXBYTE_HASHLINK_INDEX_FIELD: return "fld";
        case XXBYTE_HASHLINK_INDEX_CONSTRUCT: return "ctr";
        default: return "";
    }
}

/* A parenthesized or bracketed list of values with one prefix; returns the count. */
static int parse_list(xc_context *ctx, const char **ps, char open, char close, const char *prefix, hl_out *o, uint32_t *count, int count_first, uint32_t max)
{
    const char *s;
    hl_value vals[256];
    hl_value *list = vals;
    uint32_t n = 0, cap = 256, i;
    int ok = 0;
    if (!expect(ctx, ps, open)) return 0;
    s = skip_ws(*ps);
    if (*s != close) {
        for (;;) {
            if (n == cap) {
                hl_value *grown;
                if (n >= max) {
                    xc_error(ctx, "too many entries");
                    goto done;
                }
                cap *= 2;
                grown = (hl_value *)xx_mem_alloc(sizeof(hl_value) * cap);
                if (!grown) {
                    xc_error(ctx, "out of memory");
                    goto done;
                }
                memcpy(grown, list, sizeof(hl_value) * n);
                if (list != vals) xx_mem_free(list);
                list = grown;
            }
            if (!parse_value(ctx, &s, prefix, &list[n])) goto done;
            ++n;
            s = skip_ws(s);
            if (*s == ',') {
                ++s;
                continue;
            }
            break;
        }
    }
    if (!expect(ctx, &s, close)) goto done;
    if (n > max) {
        xc_error(ctx, "too many entries (at most %u)", (unsigned)max);
        goto done;
    }
    if (count_first == 1) out8(o, n);
    else if (count_first == 2) {
        hl_value c;
        c.v = (int32_t)n;
        c.width = 0;
        c.negzero = 0;
        if (!out_value(ctx, o, &c)) goto done;
    }
    for (i = 0; i < n; ++i)
        if (!out_value(ctx, o, &list[i])) goto done;
    *count = n;
    *ps = s;
    ok = 1;
done:
    if (list != vals) xx_mem_free(list);
    return ok;
}

static int at_end(const char *s)
{
    return *skip_ws(s) == 0;
}

static int encode(xc_context *ctx, uint32_t mode, uint32_t opcode, const char *text, hl_out *o)
{
    uint8_t probe[16];
    xxbyte_instruction t;
    const char *s = text;
    uint32_t i, count;
    memset(probe, 0, sizeof(probe));
    probe[0] = (uint8_t)opcode;
    if (xxbyte_decode(XXBYTE_FAMILY_HASHLINK, mode, probe, sizeof(probe), 0, &t) != XXBYTE_STATUS_OK)
        return xc_error(ctx, "internal: HashLink opcode %u does not decode", (unsigned)opcode);
    out8(o, opcode);
    if (t.opcode == 70u) { /* switch reg, [jumps], end */
        hl_value x;
        if (!parse_value(ctx, &s, "r", &x) || !out_value(ctx, o, &x) || !expect(ctx, &s, ',')) return 0;
        if (!parse_list(ctx, &s, '[', ']', "", o, &count, 2, 0x1FFFFFFFu) || !expect(ctx, &s, ',')) return 0;
        if (!parse_value(ctx, &s, "", &x) || !out_value(ctx, o, &x)) return 0;
        return at_end(s) ? 1 : xc_error(ctx, "unexpected text after the operands");
    }
    {
        int call = t.mnemonic && !strncmp(t.mnemonic, "call", 4) && t.mnemonic[4] >= '0' && t.mnemonic[4] <= '4';
        for (i = 0; i < t.operand_count; ++i) {
            const xxbyte_operand *op = &t.operands[i];
            hl_value x;
            if (op->flags & XXBYTE_HASHLINK_OPERAND_FLAG_COUNT) {
                /* call list: the previous operand is the callee, "(r1, r2)" */
                if (!parse_list(ctx, &s, '(', ')', "r", o, &count, 1, 255)) return 0;
                continue;
            }
            if (i > 0 && !expect(ctx, &s, call && i == 2 ? '(' : ',')) return 0;
            if (!parse_value(ctx, &s, prefix_of(op), &x) || !out_value(ctx, o, &x)) return 0;
        }
        if (call) {
            if (t.operand_count == 2 && !expect(ctx, &s, '(')) return 0;
            if (!expect(ctx, &s, ')')) return 0;
        }
    }
    return at_end(s) ? 1 : xc_error(ctx, "unexpected text after the operands");
}

/* ---- entry points ---- */

int xc_hashlink_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid HashLink mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_HASHLINK, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid HashLink mode");
}

int xc_encode_hashlink(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFu;
    int32_t opcode = xxbyte_hashlink_opcode_from_name(name);
    xxbyte_instruction insn;
    hl_out o;
    if (opcode < 0) return xc_error(ctx, "unknown HashLink opcode '%s'", name);
    memset(&o, 0, sizeof(o));
    if (!encode(ctx, mode, (uint32_t)opcode, text, &o)) {
        xx_mem_free(o.p);
        return 0;
    }
    if (o.oom) {
        xx_mem_free(o.p);
        return xc_error(ctx, o.oom == 2 ? "opcode too long" : "out of memory");
    }
    if (xxbyte_decode(XXBYTE_FAMILY_HASHLINK, mode, o.p, o.n, 0, &insn) != XXBYTE_STATUS_OK || insn.size != o.n || insn.opcode != (uint32_t)opcode) {
        xx_mem_free(o.p);
        return xc_error(ctx, "the operands do not form a valid '%s'", name);
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}

#else
int xc_hashlink_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "HashLink support is disabled");
}

int xc_encode_hashlink(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "HashLink support is disabled");
}
#endif
