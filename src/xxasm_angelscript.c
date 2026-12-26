/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. AngelScript 2.39 bytecode assembler. Opcode names and argument
 * layouts come from xxbyte (xxbyte_angelscript_opcode_from_name,
 * xxbyte_angelscript_opcode_layout), and every instruction is checked by
 * decoding it again with xxbyte.
 *
 * Processors (the xxbyte mode is the low 12 bits):
 *   angelscript            saved-bytecode stream (asIScriptModule::SaveByteCode):
 *                          the opcode byte, then each argument as an encoded
 *                          integer
 *   angelscript-stripped   the same, for streams saved without debug info
 *   angelscript32/64       in-memory bytecode (asIScriptFunction::GetByteCode)
 *                          with 4- or 8-byte pointers, little-endian dwords
 *
 * Syntax: what xxbyte prints, one instruction per line.
 *   vN              a variable (stack offset), -32768..32767
 *   N, -N           decimal arguments (int, function, type id, property,
 *                   import and object-type indexes)
 *   0xN             hexadecimal constants and pointers
 *   1.5, -0, inf    float arguments (CMPIf, ADDIf, SUBIf, MULIf); 0xNNNNNNNN
 *                   gives the bits (xxbyte prints NaNs that way)
 *   gN, sN          stream only: global property N, string constant N
 *   +N, -N          stream branches: instructions to skip after this one
 *   ADDRESS         in-memory branches: the target address (a label or an
 *                   expression; relative to the start of the code)
 *   [pad 0xWWWWBB]  in-memory only, after the arguments: nonzero padding,
 *                   byte 1 in bits 0-7 and the unused word in bits 8-23
 */
#include "xxasm_internal.h"
#include "xxasm_float.h"
#if XXASM_USE_ANGELSCRIPT
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_angelscript.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define AS_STREAM(mode) (((mode) & 0xFFu) == (XXBYTE_ANGELSCRIPT_MODE_STREAM & 0xFFu) && ((mode) & 0x300u) == 0)

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

static int ieq_prefix(const char *s, const char *prefix)
{
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return 0;
        ++s;
        ++prefix;
    }
    return 1;
}

/* A whole token as a signed or unsigned 64-bit number (decimal, 0x hex). */
static int parse_number(const char *s, int64_t lo, uint64_t hi, int64_t *value)
{
    int negative = 0;
    uint64_t v = 0;
    int digits = 0;

    if (*s == '+') {
        ++s;
    } else if (*s == '-') {
        negative = 1;
        ++s;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        while (isxdigit((unsigned char)*s)) {
            uint32_t d = isdigit((unsigned char)*s) ? (uint32_t)(*s - '0') : (uint32_t)(tolower((unsigned char)*s) - 'a' + 10);
            if (v >> 60) return 0;
            v = v * 16 + d;
            ++s;
            ++digits;
        }
    } else {
        while (isdigit((unsigned char)*s)) {
            uint32_t d = (uint32_t)(*s - '0');
            if (v > (UINT64_MAX - d) / 10) return 0;
            v = v * 10 + d;
            ++s;
            ++digits;
        }
    }
    if (digits == 0 || *skip_ws(s) != '\0') return 0;
    if (negative) {
        if (v > (uint64_t)INT64_MAX + 1u) return 0;
        *value = (int64_t)(0 - v);
        if (*value < lo) return 0;
        return 1;
    }
    if (v > hi) return 0;
    *value = (int64_t)v;
    return 1;
}

static int parse_float(const char *s, uint32_t *bits)
{
    float f;
    char *end;
    int64_t v;

    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        if (!parse_number(s, 0, 0xFFFFFFFFu, &v)) return 0;
        *bits = (uint32_t)v;
        return 1;
    }
    if (strcmp(s, "inf") == 0 || strcmp(s, "+inf") == 0) {
        f = INFINITY;
    } else if (strcmp(s, "-inf") == 0) {
        f = -INFINITY;
    } else {
        if (!(isdigit((unsigned char)s[0]) || ((s[0] == '-' || s[0] == '+') && (isdigit((unsigned char)s[1]) || s[1] == '.')) || s[0] == '.')) return 0;
        errno = 0;
        f = xc_strtof_c(s, &end);
        if (end == s || *skip_ws(end) != '\0' || isinf(f) || isnan(f)) return 0;
    }
    memcpy(bits, &f, sizeof(*bits));
    return 1;
}

/* Splits "a, b, c" in place; returns the count (at most max). */
static int split_operands(char *text, char **items, int max)
{
    int n = 0;
    char *p = (char *)skip_ws(text);

    if (*p == '\0') return 0;
    for (;;) {
        char *comma = strchr(p, ',');
        char *end;
        if (n == max) return -1;
        if (comma) *comma = '\0';
        end = p + strlen(p);
        while (end > p && (end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
        items[n++] = p;
        if (!comma) break;
        p = (char *)skip_ws(comma + 1);
    }
    return n;
}

static uint32_t mode_of(const xc_context *ctx)
{
    return ctx->processor & 0xFFFu;
}

/* Parses one argument into its raw value (what the decoder reads). */
static int parse_argument(xc_context *ctx, const xxbyte_angelscript_layout *lay, uint32_t i, const char *tok, uint32_t mode, int64_t *raw)
{
    int stream = AS_STREAM(mode);
    uint32_t width = lay->width[i];
    uint32_t role = lay->role[i];
    int64_t lo, v;
    uint64_t hi;

    if (width == 2) {
        lo = -32768;
        hi = 32767;
    } else if (width == 4) {
        lo = INT32_MIN;
        hi = INT32_MAX;
    } else if (width == 8 || stream) {
        lo = INT64_MIN;
        hi = INT64_MAX;
    } else {
        lo = 0;
        hi = mode == XXBYTE_ANGELSCRIPT_MODE_MEM32 ? 0xFFFFFFFFu : UINT64_MAX; /* pointer */
    }
    switch (role) {
        case XXBYTE_ANGELSCRIPT_ROLE_VAR:
            if (tok[0] != 'v' && tok[0] != 'V') return xc_error(ctx, "argument %u: expected a variable vN", i + 1);
            if (!parse_number(tok + 1, lo, hi, raw)) return xc_error(ctx, "argument %u: variable out of range", i + 1);
            return 1;
        case XXBYTE_ANGELSCRIPT_ROLE_FLOAT: {
            uint32_t bits;
            if (!parse_float(tok, &bits)) return xc_error(ctx, "argument %u: expected a float", i + 1);
            *raw = stream ? (int64_t)(int32_t)bits : (int64_t)bits;
            return 1;
        }
        case XXBYTE_ANGELSCRIPT_ROLE_BRANCH:
            if (stream) {
                if (!parse_number(tok, INT32_MIN, INT32_MAX, raw)) return xc_error(ctx, "argument %u: expected an instruction count +N or -N", i + 1);
                return 1;
            } else {
                uint64_t target = 0;
                int64_t off;
                if (!xc_eval(ctx, tok, &target)) return 0;
                if (ctx->unresolved) {
                    *raw = 0;
                    return 1;
                }
                off = (int64_t)(target - (ctx->pc + 8u));
                if (off % 4 != 0) return xc_error(ctx, "branch target is not on a dword");
                off /= 4;
                if (off < INT32_MIN || off > INT32_MAX) return xc_error(ctx, "branch target out of range");
                *raw = off;
                return 1;
            }
        case XXBYTE_ANGELSCRIPT_ROLE_GLOBAL:
            if (stream) {
                if (tok[0] == 'g' || tok[0] == 'G' || tok[0] == 's' || tok[0] == 'S') {
                    int global = tok[0] == 'g' || tok[0] == 'G';
                    if (!parse_number(tok + 1, 0, (uint64_t)INT64_MAX, &v)) {
                        return xc_error(ctx, "argument %u: index out of range", i + 1);
                    }
                    *raw = (int64_t)(((uint64_t)v << 1) | (uint64_t)global);
                    return 1;
                }
                return xc_error(ctx, "argument %u: expected gN (global) or sN (string constant)", i + 1);
            }
            break;
        case XXBYTE_ANGELSCRIPT_ROLE_UINT:
        case XXBYTE_ANGELSCRIPT_ROLE_HEX:
            if (width == 4) {
                if (!parse_number(tok, INT32_MIN, 0xFFFFFFFFu, &v)) return xc_error(ctx, "argument %u: expected a 32-bit value", i + 1);
                *raw = (int64_t)(int32_t)(uint32_t)v;
                return 1;
            }
            if (width == 8) {
                if (!parse_number(tok, INT64_MIN, UINT64_MAX, &v)) return xc_error(ctx, "argument %u: expected a 64-bit value", i + 1);
                *raw = v;
                return 1;
            }
            break;
        default: break;
    }
    if (role == XXBYTE_ANGELSCRIPT_ROLE_POINTER && stream) {
        lo = INT64_MIN;
        hi = UINT64_MAX;
    }
    if (!parse_number(tok, lo, hi, raw)) return xc_error(ctx, "argument %u: expected a number in range", i + 1);
    return 1;
}

static void put_le(uint8_t *p, uint64_t v, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

int xc_angelscript_processor_valid(xc_context *ctx)
{
    uint32_t mode = mode_of(ctx);
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid AngelScript mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_ANGELSCRIPT, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid AngelScript mode");
}

int xc_encode_angelscript(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = mode_of(ctx);
    int stream = AS_STREAM(mode);
    int opcode = xxbyte_angelscript_opcode_from_name(name);
    xxbyte_angelscript_layout lay;
    char *items[4];
    char *pad_text;
    int count;
    uint32_t i, words = 0, pad = 0, at;
    int64_t raw[3] = {0, 0, 0};
    uint8_t buf[48];
    size_t n = 0;
    xxbyte_instruction insn;

    if (opcode < 0 || xxbyte_angelscript_opcode_layout((uint32_t)opcode, &lay) != XXBYTE_STATUS_OK) {
        return xc_error(ctx, "unknown AngelScript instruction '%s'", name);
    }
    /* trailing [pad 0xN] */
    pad_text = strchr(text, '[');
    if (pad_text) {
        int64_t v;
        char *close = strchr(pad_text, ']');
        char *p;
        if (stream) return xc_error(ctx, "padding exists only in in-memory bytecode");
        if (!close || *skip_ws(close + 1) != '\0' || !ieq_prefix(skip_ws(pad_text + 1), "pad")) return xc_error(ctx, "expected [pad 0xN] at the end");
        *close = '\0';
        p = (char *)skip_ws(skip_ws(pad_text + 1) + 3);
        if (!parse_number(p, 0, 0xFFFFFFu, &v) || v == 0) return xc_error(ctx, "padding must be 0x1..0xFFFFFF");
        pad = (uint32_t)v;
        *pad_text = '\0';
    }
    count = split_operands(text, items, 4);
    if (count < 0 || (uint32_t)count != lay.count) {
        return xc_error(ctx, "%s takes %u argument%s", lay.name, (unsigned)lay.count, lay.count == 1 ? "" : "s");
    }
    for (i = 0; i < lay.count; ++i) {
        if (!parse_argument(ctx, &lay, i, items[i], mode, &raw[i])) return 0;
        words += lay.width[i] == 2;
    }
    if (stream) {
        buf[n++] = (uint8_t)opcode;
        for (i = 0; i < lay.count; ++i) n += xxbyte_angelscript_write_encoded(raw[i], buf + n);
    } else {
        uint32_t ptr = mode == XXBYTE_ANGELSCRIPT_MODE_MEM64 ? 8u : 4u;
        uint32_t total = lay.mem_size[mode == XXBYTE_ANGELSCRIPT_MODE_MEM64 ? 1 : 0];
        if ((pad >> 8) != 0 && words != 0 && words != 2) return xc_error(ctx, "%s has no unused word: padding above 0xFF", lay.name);
        memset(buf, 0, sizeof(buf));
        buf[0] = (uint8_t)opcode;
        buf[1] = (uint8_t)pad;
        if (words == 0) put_le(buf + 2, pad >> 8, 2);
        if (words == 2) put_le(buf + 6, pad >> 8, 2);
        at = words <= 1 ? 4u : 8u;
        for (i = 0; i < lay.count; ++i) {
            uint32_t width = lay.width[i] ? lay.width[i] : ptr;
            if (width == 2) {
                put_le(buf + 2 + 2 * i, (uint64_t)raw[i], 2);
            } else {
                put_le(buf + at, (uint64_t)raw[i], width);
                at += width;
            }
        }
        n = total;
    }
    if (xxbyte_decode(XXBYTE_FAMILY_ANGELSCRIPT, mode, buf, n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != n || insn.opcode != (uint32_t)opcode) {
        return xc_error(ctx, "internal: %s does not decode", lay.name);
    }
    *bytes = (uint8_t *)xx_mem_alloc(n);
    if (*bytes == NULL) return xc_error(ctx, "out of memory");
    memcpy(*bytes, buf, n);
    *size = n;
    return 1;
}

#else
int xc_angelscript_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "AngelScript support is disabled");
}

int xc_encode_angelscript(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "AngelScript support is disabled");
}
#endif
