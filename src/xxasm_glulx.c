/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/*
 * Glulx code (xxbyte family GLULX): the assembler side of the xxbyte Glulx
 * text (see docs/glulx.md). Processor glulx (mode 0, Glulx VM
 * specification 3.1.3).
 *
 * Syntax, exactly as xxbyte prints it, operands in the spec's order:
 *   add 5, local4, sp             constant, local (frame offset), stack
 *   copy [0x1A30], [ram+0x10]     memory address / RAM offset
 *   callf 0x1F4, discard          store mode 0
 *   jz sp, label                  branch target (absolute address or label)
 *   jne local0, 3, rtrue          branch offset 1 (rtrue) / 0 (rfalse)
 *   5:2  [0x10]:4  local4:2       an operand with more data bytes than
 *   label:4  rfalse:1             needed (1, 2 or 4; constant 0 also :1)
 *   add.2  nop.4                  a longer opcode form
 * Constants take the smallest mode (0 for the value 0, then 1, 2 or 4
 * signed bytes), addresses and offsets the smallest unsigned width, branch
 * targets the smallest width that reaches them (4 bytes while a label is
 * unresolved). Every instruction is checked by decoding it back with xxbyte.
 */

#include "xxasm_internal.h"

#if XXASM_USE_GLULX
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_glulx.h>
#include <xxfclib/memory/xx_memory.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define GL_MAX_PARTS 9

typedef struct gl_operand {
    uint8_t mode;
    uint32_t value; /* data (constants: the low 32 bits of the signed value) */
    int branch;     /* a constant branch target to resolve */
    int64_t target;
    int width;      /* explicit width marker, 0 for none */
} gl_operand;

/* Strips a ":N" width marker (N = 1, 2, 4); returns N, 0 for none, -1 for
 * a bad one. */
static int gl_marker(char *t)
{
    size_t n = strlen(t);
    if (n >= 3 && t[n - 2] == ':' && (t[n - 1] == '1' || t[n - 1] == '2' || t[n - 1] == '4')) {
        int w = t[n - 1] - '0';
        t[n - 2] = 0;
        xc_trim(t);
        return w;
    }
    return 0;
}

static int width_unsigned(uint64_t v)
{
    return v <= 0xFFu ? 1 : v <= 0xFFFFu ? 2 : 4;
}

static int mode_of_width(int base, int w)
{
    return base + (w == 1 ? 0 : w == 2 ? 1 : 2);
}

static int gl_value(xc_context *ctx, const char *name, const char *t, int64_t *out)
{
    uint64_t v = 0;
    if (!*t) return xc_error(ctx, "%s: missing operand", name);
    if (!xc_eval(ctx, t, &v)) return 0;
    *out = (int64_t)v;
    return 1;
}

/* An unsigned 32-bit address / offset with a width (explicit or the
 * smallest). */
static int gl_unsigned(xc_context *ctx, const char *name, const char *t, int w, int base, gl_operand *op)
{
    int64_t v = 0;
    if (!gl_value(ctx, name, t, &v)) return 0;
    if (ctx->final && !ctx->unresolved && (v < 0 || v > 0xFFFFFFFFll)) return xc_error(ctx, "%s: address out of range", name);
    if (!w) w = ctx->unresolved ? 4 : width_unsigned((uint64_t)v & 0xFFFFFFFFu);
    if (ctx->final && !ctx->unresolved && w < 4 && (uint64_t)v >= (1ull << (8 * w))) return xc_error(ctx, "%s: '%s' does not fit in %d bytes", name, t, w);
    op->mode = (uint8_t)mode_of_width(base, w);
    op->value = (uint32_t)v;
    return 1;
}

static int gl_operand_parse(xc_context *ctx, const char *name, char *t, char role, gl_operand *op)
{
    int w;
    size_t n;
    memset(op, 0, sizeof(*op));
    t = xc_trim(t);
    w = gl_marker(t);
    n = strlen(t);
    if (xc_equal(t, "sp")) {
        if (w) return xc_error(ctx, "%s: sp has no width", name);
        op->mode = 8;
        return 1;
    }
    if (xc_equal(t, "discard")) {
        if (role != 'S') return xc_error(ctx, "%s: discard is a store operand", name);
        if (w) return xc_error(ctx, "%s: discard has no width", name);
        op->mode = 0;
        return 1;
    }
    if ((t[0] == 'l' || t[0] == 'L') && !strncmp(t + 1, "ocal", 4) && isdigit((unsigned char)t[5])) {
        char *end;
        unsigned long long v = strtoull(t + 5, &end, 10);
        if (*end || v > 0xFFFFFFFFull) return xc_error(ctx, "%s: bad local '%s'", name, t);
        if (!w) w = width_unsigned(v);
        if (w < 4 && v >= (1ull << (8 * w))) return xc_error(ctx, "%s: '%s' does not fit in %d bytes", name, t, w);
        op->mode = (uint8_t)mode_of_width(9, w);
        op->value = (uint32_t)v;
        return 1;
    }
    if (n >= 2 && t[0] == '[' && t[n - 1] == ']') {
        char *inner;
        t[n - 1] = 0;
        inner = xc_trim(t + 1);
        if ((inner[0] == 'r' || inner[0] == 'R') && (inner[1] == 'a' || inner[1] == 'A') && (inner[2] == 'm' || inner[2] == 'M')) {
            char *p = xc_trim(inner + 3);
            if (*p == '+') return gl_unsigned(ctx, name, xc_trim(p + 1), w, 13, op);
            /* "[ram]" alone is incomplete; "[ramtop]" etc. is a symbol */
            if (!*p) return xc_error(ctx, "%s: expected [ram+offset]", name);
        }
        return gl_unsigned(ctx, name, inner, w, 5, op);
    }
    if (role == 'S') return xc_error(ctx, "%s: a store operand is sp, discard, a local, [address] or [ram+offset]", name);
    if (role == 'B' && (xc_equal(t, "rtrue") || xc_equal(t, "rfalse"))) {
        int v = xc_equal(t, "rtrue");
        if (!w) w = v ? 1 : 0;
        op->mode = (uint8_t)(w == 0 ? 0 : w == 1 ? 1 : w == 2 ? 2 : 3);
        op->value = (uint32_t)v;
        return 1;
    }
    {
        int64_t v = 0;
        if (!gl_value(ctx, name, t, &v)) return 0;
        if (role == 'B') {
            op->branch = 1;
            op->target = v;
            op->width = w;
            return 1;
        }
        if (ctx->final && !ctx->unresolved && (v < -0x80000000ll || v > 0xFFFFFFFFll)) return xc_error(ctx, "%s: constant out of range", name);
        if (v > 0x7FFFFFFFll) v -= 0x100000000ll; /* 0x80000000 .. 0xFFFFFFFF: the same 32 bits */
        if (!w) w = ctx->unresolved ? 4 : v == 0 ? 0 : (v >= -128 && v <= 127) ? 1 : (v >= -32768 && v <= 32767) ? 2 : 4;
        if (ctx->final && !ctx->unresolved && ((w == 1 && (v < -128 || v > 127)) || (w == 2 && (v < -32768 || v > 32767))))
            return xc_error(ctx, "%s: '%s' does not fit in %d bytes", name, t, w);
        op->mode = (uint8_t)(w == 0 ? 0 : w == 1 ? 1 : w == 2 ? 2 : 3);
        op->value = (uint32_t)v;
        return 1;
    }
}

static const uint32_t gl_mode_size[16] = {0, 1, 2, 4, 0, 1, 2, 4, 0, 1, 2, 4, 0, 1, 2, 4};

int xc_glulx_processor_valid(xc_context *ctx)
{
    uint32_t mode = (uint32_t)(ctx->processor & 0xFFFu);
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid Glulx mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_GLULX, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid Glulx mode");
}

int xc_encode_glulx(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    xxbyte_glulx_opcode_info info;
    char mn[64], *parts[GL_MAX_PARTS];
    gl_operand ops[8];
    int np = 0, i, oplen = 0;
    uint32_t n, base, pos = 0, k;
    size_t len = strlen(name);
    uint8_t b[64], *buf;
    xxbyte_instruction insn;
    memset(ops, 0, sizeof(ops));
    if (len >= sizeof(mn)) return xc_error(ctx, "unknown Glulx instruction '%s'", name);
    memcpy(mn, name, len + 1);
    if (len > 2 && mn[len - 2] == '.' && (mn[len - 1] == '1' || mn[len - 1] == '2' || mn[len - 1] == '4')) {
        oplen = mn[len - 1] - '0';
        mn[len - 2] = 0;
    }
    if (xxbyte_glulx_find_opcode(mn, &info) != XXBYTE_STATUS_OK) return xc_error(ctx, "unknown Glulx instruction '%s'", name);
    if (!oplen) oplen = info.number < 0x80 ? 1 : info.number < 0x4000 ? 2 : 4;
    if ((oplen == 1 && info.number >= 0x80) || (oplen == 2 && info.number >= 0x4000)) return xc_error(ctx, "%s: the opcode does not fit in %d bytes", name, oplen);
    n = info.operand_count;
    text = xc_trim(text);
    if (*text) {
        np = xc_split(text, parts, GL_MAX_PARTS);
        if (np < 0) return xc_error(ctx, "%s: bad operand list", name);
    }
    if ((uint32_t)np != n) return xc_error(ctx, "%s takes %u operand%s", name, (unsigned)n, n == 1 ? "" : "s");
    for (i = 0; i < np; ++i)
        if (!gl_operand_parse(ctx, name, parts[i], info.signature[i], &ops[i])) return 0;
    /* the opcode, the mode bytes, the data before the branch */
    if (oplen == 1) b[pos++] = (uint8_t)info.number;
    else if (oplen == 2) {
        uint32_t v = info.number + 0x8000u;
        b[pos++] = (uint8_t)(v >> 8);
        b[pos++] = (uint8_t)v;
    } else {
        uint32_t v = info.number + 0xC0000000u;
        b[pos++] = (uint8_t)(v >> 24);
        b[pos++] = (uint8_t)(v >> 16);
        b[pos++] = (uint8_t)(v >> 8);
        b[pos++] = (uint8_t)v;
    }
    base = pos + (n + 1u) / 2u;
    for (k = 0; k < n; ++k)
        if (!ops[k].branch) base += gl_mode_size[ops[k].mode];
    /* the branch (always the last operand): offset from the end */
    for (k = 0; k < n; ++k) {
        static const int widths[3] = {1, 2, 4};
        int j, w = ops[k].width;
        int64_t off = 0;
        if (!ops[k].branch) continue;
        if (!w) {
            w = 4;
            if (!ctx->unresolved) {
                for (j = 0; j < 3; ++j) {
                    off = ops[k].target - (int64_t)(ctx->pc + base + (uint32_t)widths[j]) + 2;
                    off = (int64_t)(int32_t)(uint32_t)off;
                    if (off == 0 || off == 1) continue;
                    if ((widths[j] == 1 && off >= -128 && off <= 127) || (widths[j] == 2 && off >= -32768 && off <= 32767) || widths[j] == 4) {
                        w = widths[j];
                        break;
                    }
                }
            }
        }
        off = (int64_t)(int32_t)(uint32_t)(ops[k].target - (int64_t)(ctx->pc + base + (uint32_t)w) + 2);
        if (ctx->final && !ctx->unresolved) {
            if (off == 0 || off == 1) return xc_error(ctx, "%s: the target gives offset %d (a return); use rfalse/rtrue", name, (int)off);
            if ((w == 1 && (off < -128 || off > 127)) || (w == 2 && (off < -32768 || off > 32767))) return xc_error(ctx, "%s: branch target out of range", name);
        }
        ops[k].mode = (uint8_t)(w == 1 ? 1 : w == 2 ? 2 : 3);
        ops[k].value = (uint32_t)off;
    }
    memset(b + pos, 0, (n + 1u) / 2u);
    for (k = 0; k < n; ++k) b[pos + k / 2u] |= (uint8_t)((k & 1u) ? ops[k].mode << 4 : ops[k].mode);
    pos += (n + 1u) / 2u;
    for (k = 0; k < n; ++k) {
        uint32_t w = gl_mode_size[ops[k].mode], j;
        for (j = 0; j < w; ++j) b[pos++] = (uint8_t)(ops[k].value >> (8u * (w - 1u - j)));
    }
    buf = (uint8_t *)xx_mem_alloc(pos);
    if (!buf) return xc_error(ctx, "out of memory");
    memcpy(buf, b, pos);
    *size = pos;
    /* the bytes must decode back as this instruction, exactly */
    if (xxbyte_decode(XXBYTE_FAMILY_GLULX, 0, buf, pos, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != pos || insn.id != info.id) {
        xx_mem_free(buf);
        return xc_error(ctx, "%s: operands do not form a valid instruction", name);
    }
    *bytes = buf;
    return 1;
}

#else
int xc_glulx_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Glulx support is disabled");
}

int xc_encode_glulx(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Glulx support is disabled");
}
#endif
