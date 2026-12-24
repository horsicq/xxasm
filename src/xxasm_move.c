/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Move bytecode assembler (binary format versions 1 to 5): the text
 * xxbyte prints for XXBYTE_FAMILY_MOVE, which is the Debug form of the
 * move-binary-format crate's Bytecode. Every instruction is checked by
 * decoding it again with xxbyte.
 *
 * Syntax, one bytecode per line (names are case-insensitive):
 *   Pop  Ret  Add  ...                   no operand
 *   LdU8(n)  LdU64(n)  LdU128(n)         0..255, 0..2^64-1, 0..2^128-1
 *   BrTrue(i)  BrFalse(i)  Branch(i)     i: an instruction number in the
 *                                        code unit (not a byte address)
 *   CopyLoc(n)  StLoc(n) ...             a local 0..255
 *   Call(i)  Pack(i)  LdConst(i)  VecLen(i) ...      an index 0..65535
 *   MutBorrowField(FieldHandleIndex(i))  the wrapped forms xxbyte prints;
 *                                        the bare index is accepted too
 *   VecPack(sig, count)  VecUnpack(sig, count)       count 0..2^64-1
 * An index or count is a number or an xxasm expression; LdU128 takes a
 * decimal or 0x hexadecimal literal. The vector bytecodes (0x40..0x47)
 * need version 4 or 5 ("move" is version 5, "movev1" .. "movev5").
 * A leading "i:" (the instruction number of an xxbyte_disasm_file code
 * listing) is skipped, so the code lines of a listing assemble as they are.
 */
#include "xxasm_internal.h"
#if XXASM_USE_MOVE
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_move.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static int mv_name_eq(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (!b[i] || tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return b[n] == 0;
}

/* A plain decimal or 0x literal into 128 bits; 0 when text is not one. */
static int mv_literal(const char *text, uint64_t *lo, uint64_t *hi, int *overflow)
{
    const char *p = text;
    unsigned base = 10;
    uint64_t l = 0, h = 0;
    int digits = 0;
    *overflow = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }
    for (; *p; ++p) {
        unsigned d;
        uint64_t l_lo, l_hi, carry, h2;
        if (*p == '_') continue;
        if (*p >= '0' && *p <= '9') d = (unsigned)(*p - '0');
        else if (base == 16 && *p >= 'a' && *p <= 'f') d = (unsigned)(*p - 'a' + 10);
        else if (base == 16 && *p >= 'A' && *p <= 'F') d = (unsigned)(*p - 'A' + 10);
        else return 0;
        /* (h:l) * base + d, overflow checked */
        l_lo = (l & 0xFFFFFFFFu) * base;
        l_hi = (l >> 32) * base + (l_lo >> 32);
        carry = l_hi >> 32;
        h2 = h * base + carry;
        if (h > (UINT64_MAX - carry) / base) *overflow = 1;
        l = (l_hi << 32) | (l_lo & 0xFFFFFFFFu);
        h = h2;
        l += d;
        if (l < d) {
            if (++h == 0) *overflow = 1;
        }
        ++digits;
    }
    if (!digits) return 0;
    *lo = l;
    *hi = h;
    return 1;
}

/* A value 0..max: a literal or an expression. */
static int mv_value(xc_context *ctx, char *text, uint64_t max, uint64_t *value, const char *what)
{
    uint64_t lo = 0, hi = 0, v = 0;
    int overflow = 0;
    text = xc_trim(text);
    if (!*text) return xc_error(ctx, "Move: missing %s", what);
    if (mv_literal(text, &lo, &hi, &overflow)) {
        if (overflow || hi != 0 || lo > max) return xc_error(ctx, "Move: %s out of range (0..%llu)", what, (unsigned long long)max);
        *value = lo;
        return 1;
    }
    if (text[0] == '-') return xc_error(ctx, "Move: %s must not be negative", what);
    if (!xc_eval(ctx, text, &v)) return 0;
    if (ctx->unresolved && !ctx->final) v = 0;
    if (v > max) return xc_error(ctx, "Move: %s out of range (0..%llu)", what, (unsigned long long)max);
    *value = v;
    return 1;
}

static size_t mv_uleb(uint8_t *out, uint64_t v)
{
    size_t n = 0;
    do {
        uint8_t b = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        if (v) b |= 0x80u;
        out[n++] = b;
    } while (v);
    return n;
}

static void mv_le(uint8_t *out, uint64_t v, unsigned bytes)
{
    unsigned i;
    for (i = 0; i < bytes; ++i) out[i] = (uint8_t)(v >> (8u * i));
}

int xc_move_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (mode < 1u || mode > XXBYTE_MOVE_VERSION_MAX || ctx->mode != mode) return xc_error(ctx, "invalid Move bytecode version");
    return 1;
}

int xc_encode_move(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t version = ctx->processor & 0xFFFu;
    char line[512];
    char *p, *open, *args = NULL;
    size_t n, len = 0;
    uint32_t opcode, shape = 0, found = 0;
    const char *wrapper;
    uint8_t buf[32];
    uint64_t a = 0, b = 0;

    if (!xc_move_processor_valid(ctx)) return 0;
    /* the statement splitter cut at the first blank: glue it back */
    if (strlen(name) + 1u + strlen(text) >= sizeof(line)) return xc_error(ctx, "Move: line too long");
    strcpy(line, name);
    if (*text) {
        strcat(line, " ");
        strcat(line, text);
    }
    p = xc_trim(line);
    /* the "i: " instruction number of an xxbyte_disasm_file code listing */
    if (isdigit((unsigned char)*p)) {
        char *q = p;
        while (isdigit((unsigned char)*q)) ++q;
        if (*q == ':') p = xc_trim(q + 1);
    }
    open = strchr(p, '(');
    n = open ? (size_t)(open - p) : strlen(p);
    while (n && (p[n - 1] == ' ' || p[n - 1] == '\t')) --n;
    if (open) {
        char *close = p + strlen(p);
        while (close > open && (close[-1] == ' ' || close[-1] == '\t')) --close;
        if (close == open + 1 || close[-1] != ')') return xc_error(ctx, "Move: expected ')'");
        close[-1] = 0;
        args = open + 1;
    }
    for (opcode = XXBYTE_MOVE_OPCODE_FIRST; opcode <= XXBYTE_MOVE_OPCODE_LAST; ++opcode)
        if (mv_name_eq(p, n, xxbyte_move_opcode_name(opcode))) {
            found = 1;
            break;
        }
    if (!found) {
        char word[64];
        size_t k = n < sizeof(word) - 1u ? n : sizeof(word) - 1u;
        memcpy(word, p, k);
        word[k] = 0;
        return xc_error(ctx, "Move: unknown bytecode '%s'", word);
    }
    if (version < xxbyte_move_opcode_version(opcode))
        return xc_error(ctx, "Move: %s needs binary version %u", xxbyte_move_opcode_name(opcode), (unsigned)xxbyte_move_opcode_version(opcode));
    shape = xxbyte_move_opcode_shape(opcode);
    wrapper = xxbyte_move_opcode_wrapper(opcode);
    buf[len++] = (uint8_t)opcode;
    if (shape == XXBYTE_MOVE_SHAPE_NONE) {
        if (args && *xc_trim(args)) return xc_error(ctx, "Move: %s takes no operand", xxbyte_move_opcode_name(opcode));
    } else {
        if (!args) return xc_error(ctx, "Move: %s needs an operand", xxbyte_move_opcode_name(opcode));
        args = xc_trim(args);
        if (wrapper) {
            /* "FieldHandleIndex(3)" or "3" */
            size_t w = strlen(wrapper);
            if (!strncmp(args, wrapper, w)) {
                char *q = xc_trim(args + w), *e;
                if (*q != '(') return xc_error(ctx, "Move: expected %s(...)", wrapper);
                e = q + strlen(q);
                if (e[-1] != ')') return xc_error(ctx, "Move: expected ')' after %s", wrapper);
                e[-1] = 0;
                args = q + 1;
            }
        }
        switch (shape) {
            case XXBYTE_MOVE_SHAPE_U8:
                if (!mv_value(ctx, args, 255u, &a, "LdU8 value")) return 0;
                buf[len++] = (uint8_t)a;
                break;
            case XXBYTE_MOVE_SHAPE_U64:
                if (!mv_value(ctx, args, UINT64_MAX, &a, "LdU64 value")) return 0;
                mv_le(buf + len, a, 8);
                len += 8;
                break;
            case XXBYTE_MOVE_SHAPE_U128: {
                int overflow = 0;
                char *t = xc_trim(args);
                if (!mv_literal(t, &a, &b, &overflow)) {
                    /* an expression gives at most 64 bits */
                    if (!mv_value(ctx, t, UINT64_MAX, &a, "LdU128 value")) return 0;
                    b = 0;
                } else if (overflow) {
                    return xc_error(ctx, "Move: LdU128 value out of range");
                }
                mv_le(buf + len, a, 8);
                mv_le(buf + len + 8, b, 8);
                len += 16;
                break;
            }
            case XXBYTE_MOVE_SHAPE_LOCAL:
                if (!mv_value(ctx, args, 255u, &a, "local")) return 0;
                len += mv_uleb(buf + len, a);
                break;
            case XXBYTE_MOVE_SHAPE_INDEX:
                if (!mv_value(ctx, args, 65535u, &a, "index")) return 0;
                len += mv_uleb(buf + len, a);
                break;
            case XXBYTE_MOVE_SHAPE_SIG_COUNT: {
                char *parts[3];
                int count = xc_split(args, parts, 3);
                if (count != 2) return xc_error(ctx, "Move: %s needs (signature, count)", xxbyte_move_opcode_name(opcode));
                if (!mv_value(ctx, parts[0], 65535u, &a, "signature index") || !mv_value(ctx, parts[1], UINT64_MAX, &b, "count")) return 0;
                len += mv_uleb(buf + len, a);
                mv_le(buf + len, b, 8);
                len += 8;
                break;
            }
            default:
                return xc_error(ctx, "internal: Move operand shape");
        }
    }
    /* decode it again */
    {
        xxbyte_instruction check;
        if (xxbyte_decode(XXBYTE_FAMILY_MOVE, version, buf, len, ctx->pc, &check) != XXBYTE_STATUS_OK || check.size != len || check.opcode != opcode)
            return xc_error(ctx, "internal: Move bytecode does not decode");
        if (shape != XXBYTE_MOVE_SHAPE_NONE && (check.operand_count == 0 || (uint64_t)check.operands[0].value != a))
            return xc_error(ctx, "internal: Move bytecode decodes differently");
        if (shape == XXBYTE_MOVE_SHAPE_U128 && check.operands[0].extra != b) return xc_error(ctx, "internal: Move bytecode decodes differently");
        if (shape == XXBYTE_MOVE_SHAPE_SIG_COUNT && (check.operand_count < 2 || (uint64_t)check.operands[1].value != b))
            return xc_error(ctx, "internal: Move bytecode decodes differently");
    }
    *bytes = (uint8_t *)xx_mem_alloc(len);
    if (!*bytes) return xc_error(ctx, "out of memory");
    memcpy(*bytes, buf, len);
    *size = len;
    return 1;
}

#else
int xc_move_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Move bytecode support is disabled");
}

int xc_encode_move(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Move bytecode support is disabled");
}
#endif
