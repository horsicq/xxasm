/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Neko VM bytecode assembler: one opcode per line, in the syntax
 * xxbyte prints (docs/neko.md). Opcode names and parameter presence come
 * from xxbyte (xxbyte_neko_opcode_from_name, xxbyte_neko_opcode_has_param),
 * and every encoding is checked by decoding it again.
 *
 *   AccNull            AccInt 5          AccStack 2:4      AccField 1215
 *   Jump +4            JumpIfNot -10     JumpTable 2 [+4, +4]
 * A parameter takes nekoc's form (in the opcode byte for 0 or 1 when the
 * opcode is below 32, else a byte for 0-255, else 4 bytes) unless ":1"
 * (the byte form) or ":4" (the 4-byte form) follows it.
 */
#include "xxasm_internal.h"
#if XXASM_USE_NEKO
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_neko.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define NEKO_JUMP 23u
#define NEKO_JUMPTABLE 56u

typedef struct neko_out {
    uint8_t *p;
    size_t n, cap;
    int oom;
} neko_out;

static void out8(neko_out *o, uint32_t v)
{
    if (o->oom) return;
    if (o->n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 64;
        uint8_t *p;
        if (cap > (size_t)64 * 1024 * 1024) {
            o->oom = 2;
            return;
        }
        p = (uint8_t *)xx_mem_realloc(o->p, cap);
        if (!p) {
            o->oom = 1;
            return;
        }
        o->p = p;
        o->cap = cap;
    }
    o->p[o->n++] = (uint8_t)v;
}

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

/* signed decimal or 0x hex (32 bits, two's complement) with an optional width */
static int parse_param(xc_context *ctx, const char **ps, int32_t *value, int *width)
{
    const char *s = skip_ws(*ps);
    int neg = 0, digits = 0;
    uint64_t v = 0;
    if (*s == '+') ++s;
    else if (*s == '-') {
        neg = 1;
        ++s;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && isxdigit((unsigned char)s[2])) {
        s += 2;
        while (isxdigit((unsigned char)*s)) {
            v = v * 16 + (uint64_t)(isdigit((unsigned char)*s) ? *s - '0' : tolower((unsigned char)*s) - 'a' + 10);
            if (v > 0xFFFFFFFFu) return xc_error(ctx, "parameter out of range");
            ++s;
            ++digits;
        }
        if (neg && v > 0x80000000u) return xc_error(ctx, "parameter out of range");
        if (neg) v = (uint64_t)(-(int64_t)v);
        *value = (int32_t)(uint32_t)v;
    } else {
        while (isdigit((unsigned char)*s)) {
            v = v * 10 + (uint64_t)(*s - '0');
            if (v > 0x80000000u) return xc_error(ctx, "parameter out of range");
            ++s;
            ++digits;
        }
        if ((!neg && v > 0x7FFFFFFFu)) return xc_error(ctx, "parameter out of range");
        *value = neg ? (int32_t)(-(int64_t)v) : (int32_t)v;
    }
    if (!digits) return xc_error(ctx, "expected a number");
    if (isalnum((unsigned char)*s) || *s == '_') return xc_error(ctx, "unexpected character in the parameter");
    *width = -1;
    if (*s == ':') {
        ++s;
        if ((*s != '1' && *s != '4') || isdigit((unsigned char)s[1])) return xc_error(ctx, "width must be :1 or :4");
        *width = *s - '0';
        ++s;
    }
    *ps = s;
    return 1;
}

static int out_op(xc_context *ctx, neko_out *o, uint32_t opcode, int has, int32_t param, int width)
{
    if (!has) {
        out8(o, opcode << 2);
        return 1;
    }
    if (width < 0) width = opcode < 32u && (param == 0 || param == 1) ? 0 : param >= 0 && param <= 255 ? 1 : 4;
    if (width == 0) {
        out8(o, opcode << 3 | (uint32_t)param << 2 | 1u);
    } else if (width == 1) {
        if (param < 0 || param > 255) return xc_error(ctx, "%d does not fit the byte form", (int)param);
        out8(o, opcode << 2 | 2u);
        out8(o, (uint32_t)param);
    } else {
        uint32_t u = (uint32_t)param;
        out8(o, opcode << 2 | 3u);
        out8(o, u & 0xFFu);
        out8(o, (u >> 8) & 0xFFu);
        out8(o, (u >> 16) & 0xFFu);
        out8(o, u >> 24);
    }
    return 1;
}

static int encode(xc_context *ctx, uint32_t opcode, const char *text, neko_out *o)
{
    const char *s = skip_ws(text);
    int has = xxbyte_neko_opcode_has_param(opcode), width;
    int32_t param = 0;
    if (!has) return *s ? xc_error(ctx, "%s takes no parameter", xxbyte_neko_opcode_name(opcode)) : out_op(ctx, o, opcode, 0, 0, -1);
    if (!parse_param(ctx, &s, &param, &width) || !out_op(ctx, o, opcode, 1, param, width)) return 0;
    s = skip_ws(s);
    if (opcode == NEKO_JUMPTABLE && *s == '[') {
        int32_t n = 0;
        ++s;
        s = skip_ws(s);
        if (*s != ']') {
            for (;;) {
                int32_t off;
                int w;
                if (!parse_param(ctx, &s, &off, &w) || !out_op(ctx, o, NEKO_JUMP, 1, off, w)) return 0;
                ++n;
                s = skip_ws(s);
                if (*s == ',') {
                    ++s;
                    continue;
                }
                break;
            }
        }
        if (*s != ']') return xc_error(ctx, "expected ']'");
        ++s;
        if (n != param) return xc_error(ctx, "JumpTable %d has %d entries", (int)param, (int)n);
        if (n == 0) return xc_error(ctx, "an empty table is written without brackets");
    }
    return *skip_ws(s) ? xc_error(ctx, "unexpected text after the parameter") : 1;
}

int xc_neko_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid Neko mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_NEKO, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid Neko mode");
}

int xc_encode_neko(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFu;
    int32_t opcode = xxbyte_neko_opcode_from_name(name);
    xxbyte_instruction insn;
    neko_out o;
    if (opcode < 0) return xc_error(ctx, "unknown Neko opcode '%s'", name);
    memset(&o, 0, sizeof(o));
    if (!encode(ctx, (uint32_t)opcode, text, &o)) {
        xx_mem_free(o.p);
        return 0;
    }
    if (o.oom) {
        xx_mem_free(o.p);
        return xc_error(ctx, o.oom == 2 ? "table too long" : "out of memory");
    }
    if (xxbyte_decode(XXBYTE_FAMILY_NEKO, mode, o.p, o.n, 0, &insn) != XXBYTE_STATUS_OK || insn.opcode != (uint32_t)opcode ||
        (insn.size != o.n && !(insn.opcode == NEKO_JUMPTABLE && insn.table_count == 0)))
    {
        xx_mem_free(o.p);
        return xc_error(ctx, "internal: '%s' does not decode back", name);
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}

#else
int xc_neko_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Neko support is disabled");
}

int xc_encode_neko(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Neko support is disabled");
}
#endif
