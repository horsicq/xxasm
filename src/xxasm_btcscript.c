/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Bitcoin Script assembler (legacy, P2SH, witness v0 and BIP 342
 * tapscript): the text xxbyte prints, one opcode per line. Opcode names
 * come from xxbyte (xxbyte_btcscript_opcode_from_name), and every opcode is
 * checked by decoding it again with xxbyte.
 *
 * Syntax:
 *   OP_NAME                 any opcode by name, or an alias (OP_FALSE,
 *                           OP_TRUE, OP_NOP2, OP_NOP3, OP_CLTV, OP_CSV,
 *                           OP_UNKNOWN<n>; in tapscript also the base names
 *                           of the OP_SUCCESSx bytes)
 *   OP_PUSHBYTES_n HEX      a direct push; HEX must hold n bytes
 *   OP_PUSHDATA1 [HEX]      a push with a 1-, 2- or 4-byte length; no HEX
 *   OP_PUSHDATA2 [HEX]      pushes nothing
 *   OP_PUSHDATA4 [HEX]
 *   push [HEX]              the minimal push of HEX (Core CheckMinimalPush:
 *                           OP_0, OP_1..OP_16, OP_1NEGATE, direct, PUSHDATA1,
 *                           PUSHDATA2, PUSHDATA4)
 *   num N                   the minimal push of the script number N
 *                           (-2^63+1 .. 2^63-1; OP_0, OP_1NEGATE, OP_1..OP_16
 *                           or a push of its minimal little-endian bytes)
 * HEX is hexadecimal digits, optionally after "0x". Mnemonics are
 * case-insensitive.
 */
#include "xxasm_internal.h"
#if XXASM_USE_BTCSCRIPT
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_btcscript.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct bs_out {
    uint8_t *p;
    size_t n, cap;
} bs_out;

static int out_bytes(bs_out *o, const void *data, size_t n)
{
    if (o->n + n > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 64;
        uint8_t *q;
        while (cap < o->n + n) cap *= 2;
        q = (uint8_t *)xx_mem_realloc(o->p, cap);
        if (!q) return 0;
        o->p = q;
        o->cap = cap;
    }
    if (n) memcpy(o->p + o->n, data, n);
    o->n += n;
    return 1;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Hex digits of text (optional 0x, no spaces) into a new buffer. */
static int parse_hex(xc_context *ctx, const char *text, uint8_t **data, size_t *size)
{
    const char *p = text;
    size_t len, i;
    uint8_t *d;
    *data = NULL;
    *size = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    len = strlen(p);
    while (len && isspace((unsigned char)p[len - 1])) --len;
    if (len % 2) return xc_error(ctx, "Bitcoin Script: odd number of hex digits");
    for (i = 0; i < len; ++i)
        if (hexval(p[i]) < 0) return xc_error(ctx, "Bitcoin Script: push data must be hex digits");
    if (len / 2 > 0xFFFFFFFFu) return xc_error(ctx, "Bitcoin Script: push too long");
    d = (uint8_t *)xx_mem_alloc(len / 2 ? len / 2 : 1);
    if (!d) return xc_error(ctx, "out of memory");
    for (i = 0; i < len / 2; ++i) d[i] = (uint8_t)(hexval(p[2 * i]) << 4 | hexval(p[2 * i + 1]));
    *data = d;
    *size = len / 2;
    return 1;
}

static int emit_push(bs_out *o, uint8_t op, const uint8_t *data, size_t n)
{
    uint8_t h[5];
    size_t hn = 1;
    h[0] = op;
    if (op == XXBYTE_BTCSCRIPT_OP_PUSHDATA1) {
        h[1] = (uint8_t)n;
        hn = 2;
    } else if (op == XXBYTE_BTCSCRIPT_OP_PUSHDATA2) {
        h[1] = (uint8_t)n;
        h[2] = (uint8_t)(n >> 8);
        hn = 3;
    } else if (op == XXBYTE_BTCSCRIPT_OP_PUSHDATA4) {
        h[1] = (uint8_t)n;
        h[2] = (uint8_t)(n >> 8);
        h[3] = (uint8_t)(n >> 16);
        h[4] = (uint8_t)((uint64_t)n >> 24);
        hn = 5;
    }
    return out_bytes(o, h, hn) && out_bytes(o, data, n);
}

static int minimal_push(bs_out *o, const uint8_t *data, size_t n)
{
    uint8_t op;
    if (n == 0) op = 0;
    else if (n == 1 && data[0] >= 1 && data[0] <= 16) op = (uint8_t)(0x50 + data[0]);
    else if (n == 1 && data[0] == 0x81) op = XXBYTE_BTCSCRIPT_OP_1NEGATE;
    else if (n <= 75) op = (uint8_t)n;
    else if (n <= 255) op = XXBYTE_BTCSCRIPT_OP_PUSHDATA1;
    else if (n <= 65535) op = XXBYTE_BTCSCRIPT_OP_PUSHDATA2;
    else op = XXBYTE_BTCSCRIPT_OP_PUSHDATA4;
    if (op == 0 || op == XXBYTE_BTCSCRIPT_OP_1NEGATE || (op >= 0x51 && op <= 0x60)) return out_bytes(o, &op, 1);
    return emit_push(o, op, data, n);
}

static int parse_num(xc_context *ctx, const char *text, bs_out *o)
{
    const char *p = text;
    int neg = 0;
    uint64_t v = 0;
    uint8_t b[9];
    size_t n = 0;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    if (!isdigit((unsigned char)*p)) return xc_error(ctx, "Bitcoin Script: num needs a decimal number");
    for (; isdigit((unsigned char)*p); ++p) {
        if (v > (UINT64_C(0x7FFFFFFFFFFFFFFF) - (uint64_t)(*p - '0')) / 10u) return xc_error(ctx, "Bitcoin Script: number out of range");
        v = v * 10u + (uint64_t)(*p - '0');
    }
    while (isspace((unsigned char)*p)) ++p;
    if (*p) return xc_error(ctx, "Bitcoin Script: num needs a decimal number");
    if (v == 0) {
        b[0] = 0;
        return out_bytes(o, b, 1);
    }
    if (neg && v == 1) {
        b[0] = XXBYTE_BTCSCRIPT_OP_1NEGATE;
        return out_bytes(o, b, 1);
    }
    if (!neg && v <= 16) {
        b[0] = (uint8_t)(0x50 + v);
        return out_bytes(o, b, 1);
    }
    while (v) {
        b[n++] = (uint8_t)v;
        v >>= 8;
    }
    if (b[n - 1] & 0x80) b[n++] = neg ? 0x80 : 0;
    else if (neg) b[n - 1] |= 0x80;
    return minimal_push(o, b, n);
}

int xc_btcscript_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (mode > XXBYTE_BTCSCRIPT_MODE_TAPSCRIPT || ctx->mode != mode) return xc_error(ctx, "invalid Bitcoin Script mode");
    return 1;
}

int xc_encode_btcscript(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    bs_out o;
    uint8_t op = 0;
    uint8_t *data = NULL;
    size_t n = 0;
    int ok = 0, checked_name = 0;
    char *rest = xc_trim(text);

    memset(&o, 0, sizeof(o));
    if (!xc_btcscript_processor_valid(ctx)) return 0;
    if (xc_equal(name, "push")) {
        if (!parse_hex(ctx, rest, &data, &n)) return 0;
        ok = minimal_push(&o, data, n);
    } else if (xc_equal(name, "num")) {
        ok = parse_num(ctx, rest, &o);
        if (!ok && !o.p) return 0;
    } else {
        if (!xxbyte_btcscript_opcode_from_name(mode, name, &op)) return xc_error(ctx, "Bitcoin Script: unknown opcode '%s'", name);
        checked_name = 1;
        if (op >= 1 && op <= XXBYTE_BTCSCRIPT_OP_PUSHDATA4) {
            if (!parse_hex(ctx, rest, &data, &n)) return 0;
            if (op <= 0x4B && n != op) {
                xx_mem_free(data);
                return xc_error(ctx, "Bitcoin Script: %s needs %u bytes, not %u", name, (unsigned)op, (unsigned)n);
            }
            if ((op == XXBYTE_BTCSCRIPT_OP_PUSHDATA1 && n > 0xFF) || (op == XXBYTE_BTCSCRIPT_OP_PUSHDATA2 && n > 0xFFFF)) {
                xx_mem_free(data);
                return xc_error(ctx, "Bitcoin Script: %u bytes do not fit %s", (unsigned)n, name);
            }
            ok = emit_push(&o, op, data, n);
        } else {
            if (*rest) return xc_error(ctx, "Bitcoin Script: %s takes no operand", name);
            ok = out_bytes(&o, &op, 1);
        }
    }
    xx_mem_free(data);
    if (!ok) {
        xx_mem_free(o.p);
        return xc_error(ctx, "out of memory");
    }
    {
        xxbyte_instruction insn;
        if (xxbyte_decode(XXBYTE_FAMILY_BTCSCRIPT, mode, o.p, o.n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != o.n ||
            (checked_name && insn.opcode != op)) {
            xx_mem_free(o.p);
            return xc_error(ctx, "internal: Bitcoin Script opcode does not decode as written");
        }
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}

#else
int xc_btcscript_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Bitcoin Script support is disabled");
}

int xc_encode_btcscript(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Bitcoin Script support is disabled");
}
#endif
