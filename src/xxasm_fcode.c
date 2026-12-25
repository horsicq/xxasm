/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Open Firmware FCode assembler (IEEE Std 1275-1994 tokens): the text
 * xxbyte prints, one token per line. Token names come from xxbyte
 * (xxbyte_fcode_token_from_name), and every token is checked by decoding it
 * again with xxbyte.
 *
 * Syntax (numbers are xxasm expressions; labels may be used):
 *   NAME                      a token without operands, by its standard name
 *   token N                   the token with FCode number N (0, 0x10 ..
 *                             0xFFF): one byte below 0x100, else two
 *   b(lit) N                  a 32-bit literal
 *   b(') T      b(to) T       T: an FCode number or a standard token name
 *   b(") "text"               a string of up to 255 bytes; \" \\ and \xNN
 *   bbranch TARGET            also b?branch, b(loop), b(+loop), b(do),
 *                             b(?do), b(of), b(endof): TARGET is an
 *                             address; the offset is TARGET minus the
 *                             address of the offset field, 16 bits (fcode,
 *                             fcode16) or 8 bits (fcode8)
 *   new-token N               N: an FCode number
 *   named-token "name", N     also external-token
 *   start1 FORMAT, CHECKSUM, LENGTH
 *                             also start0, start2, start4, version1; all
 *                             three may be left out (0x08, 0, 0)
 * start0, start1, start2, start4 and offset16 switch the following lines to
 * 16-bit offsets and version1 to 8-bit offsets, as the FCode evaluator does.
 * A comment starts at a ';' that begins a word.
 */
#include "xxasm_internal.h"
#if XXASM_USE_FCODE
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_fcode.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define FC_MAX_PARTS 3

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Splits text at the commas outside strings, in place. Returns the number
 * of parts (0 for blank text), or -1 for more than FC_MAX_PARTS parts. */
static int split(char *text, char **parts)
{
    int count = 0;
    char *p = xc_trim(text);
    if (!*p) return 0;
    parts[count++] = p;
    for (; *p; ++p) {
        if (*p == '"') {
            for (++p; *p && *p != '"'; ++p)
                if (*p == '\\' && p[1]) ++p;
            if (!*p) break;
        } else if (*p == ',') {
            if (count == FC_MAX_PARTS) return -1;
            *p = 0;
            parts[count++] = p + 1;
        }
    }
    for (int i = 0; i < count; ++i) parts[i] = xc_trim(parts[i]);
    return count;
}

/* "text" with \" \\ \xNN into out[0 .. 255]; returns the length or -1. */
static int parse_string(xc_context *ctx, const char *text, uint8_t *out)
{
    const char *p = text;
    int n = 0;
    if (*p != '"') {
        xc_error(ctx, "FCode: a string in double quotes is required");
        return -1;
    }
    for (++p; *p && *p != '"'; ++p) {
        int c = (unsigned char)*p;
        if (c == '\\') {
            ++p;
            if (*p == '"' || *p == '\\') c = (unsigned char)*p;
            else if (*p == 'x' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
                c = hexval(p[1]) << 4 | hexval(p[2]);
                p += 2;
            } else {
                xc_error(ctx, "FCode: string escapes are \\\", \\\\ and \\xNN");
                return -1;
            }
        }
        if (n == 255) {
            xc_error(ctx, "FCode: a string holds at most 255 bytes");
            return -1;
        }
        out[n++] = (uint8_t)c;
    }
    if (*p != '"' || p[1]) {
        xc_error(ctx, "FCode: malformed string");
        return -1;
    }
    return n;
}

/* The whole text as one C-style number (no symbols). */
static int plain_number(const char *text, uint64_t *value)
{
    char *end = NULL;
    if (!isdigit((unsigned char)*text)) return 0;
    *value = strtoull(text, &end, 0);
    return end != text && *end == 0;
}

/* An FCode number operand: 0 .. limit. */
static int parse_fcode_number(xc_context *ctx, const char *text, uint64_t limit, int allow_name, uint32_t *fcode)
{
    uint64_t v = 0;
    uint32_t named = 0;
    if (!*text) return xc_error(ctx, "FCode: an FCode number is required");
    if (allow_name && !plain_number(text, &v) && xxbyte_fcode_token_from_name(text, &named)) {
        *fcode = named;
        return 1;
    }
    if (!xc_eval(ctx, text, &v)) return 0;
    if (ctx->unresolved) return xc_error(ctx, "FCode: an FCode number must be a known constant");
    if (v > limit) return xc_error(ctx, "FCode: FCode number 0x%llx is out of range", (unsigned long long)v);
    *fcode = (uint32_t)v;
    return 1;
}

/* fcode in token encoding. */
static int put_token(xc_context *ctx, uint32_t fcode, uint8_t *out, size_t *n)
{
    if (fcode >= 1 && fcode <= 0x0F) return xc_error(ctx, "FCode: the numbers 0x001 .. 0x00f have no encoding");
    if (fcode >= 0x100) out[(*n)++] = (uint8_t)(fcode >> 8);
    out[(*n)++] = (uint8_t)fcode;
    return 1;
}

int xc_fcode_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (mode > XXBYTE_FCODE_MODE_OFFSET8 || ctx->mode != mode) return xc_error(ctx, "invalid FCode mode");
    return 1;
}

int xc_encode_fcode(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    uint8_t buf[2 + 1 + 255 + 2 + 8];
    uint8_t *copy;
    size_t n = 0;
    uint32_t fcode = 0, other = 0;
    char *parts[FC_MAX_PARTS] = {NULL, NULL, NULL};
    int count, length;
    uint64_t v = 0;
    int deferred = 0;
    xxbyte_instruction insn;

    if (!xc_fcode_processor_valid(ctx)) return 0;
    count = split(text, parts);
    if (count < 0) return xc_error(ctx, "FCode: too many operands");
    if (xc_equal(name, "token") || xc_equal(name, "fcode")) {
        if (count != 1) return xc_error(ctx, "FCode: token needs one FCode number");
        if (!parse_fcode_number(ctx, parts[0], XXBYTE_FCODE_LAST, 0, &fcode) || !put_token(ctx, fcode, buf, &n)) return 0;
        if (xxbyte_fcode_token_operands(fcode) != XXBYTE_FCODE_OPERANDS_NONE)
            return xc_error(ctx, "FCode: token 0x%03x (%s) has operands: write it by name", (unsigned)fcode, xxbyte_fcode_token_name(fcode));
    } else {
        if (!xxbyte_fcode_token_from_name(name, &fcode)) return xc_error(ctx, "FCode: unknown token '%s'", name);
        if (!put_token(ctx, fcode, buf, &n)) return 0;
        switch (xxbyte_fcode_token_operands(fcode)) {
            case XXBYTE_FCODE_OPERANDS_NONE:
                if (count != 0) return xc_error(ctx, "FCode: %s takes no operand", name);
                break;
            case XXBYTE_FCODE_OPERANDS_LITERAL:
                if (count != 1) return xc_error(ctx, "FCode: %s needs one number", name);
                if (!xc_eval(ctx, parts[0], &v)) return 0;
                if (ctx->unresolved) {
                    deferred = 1;
                    v = 0;
                } else if (v > UINT64_C(0xFFFFFFFF) && v < UINT64_C(0xFFFFFFFF80000000))
                    return xc_error(ctx, "FCode: the literal does not fit 32 bits");
                buf[n++] = (uint8_t)(v >> 24);
                buf[n++] = (uint8_t)(v >> 16);
                buf[n++] = (uint8_t)(v >> 8);
                buf[n++] = (uint8_t)v;
                break;
            case XXBYTE_FCODE_OPERANDS_TOKEN:
                if (count != 1) return xc_error(ctx, "FCode: %s needs one FCode number or token name", name);
                if (!parse_fcode_number(ctx, parts[0], XXBYTE_FCODE_LAST, 1, &other) || !put_token(ctx, other, buf, &n)) return 0;
                break;
            case XXBYTE_FCODE_OPERANDS_STRING:
                if (count != 1) return xc_error(ctx, "FCode: %s needs one string", name);
                length = parse_string(ctx, parts[0], buf + n + 1);
                if (length < 0) return 0;
                buf[n] = (uint8_t)length;
                n += 1u + (size_t)length;
                break;
            case XXBYTE_FCODE_OPERANDS_NAMED_TOKEN:
                if (count != 2) return xc_error(ctx, "FCode: %s needs a name string and an FCode number", name);
                length = parse_string(ctx, parts[0], buf + n + 1);
                if (length < 0) return 0;
                buf[n] = (uint8_t)length;
                n += 1u + (size_t)length;
                if (!parse_fcode_number(ctx, parts[1], XXBYTE_FCODE_LAST, 0, &other) || !put_token(ctx, other, buf, &n)) return 0;
                break;
            case XXBYTE_FCODE_OPERANDS_NEW_TOKEN:
                if (count != 1) return xc_error(ctx, "FCode: %s needs one FCode number", name);
                if (!parse_fcode_number(ctx, parts[0], XXBYTE_FCODE_LAST, 0, &other) || !put_token(ctx, other, buf, &n)) return 0;
                break;
            case XXBYTE_FCODE_OPERANDS_OFFSET: {
                int64_t offset = 0;
                if (count != 1) return xc_error(ctx, "FCode: %s needs one target address", name);
                if (!xc_eval(ctx, parts[0], &v)) return 0;
                if (ctx->unresolved) deferred = 1;
                else offset = (int64_t)(v - (ctx->pc + n));
                if (mode == XXBYTE_FCODE_MODE_OFFSET8) {
                    if (offset < -128 || offset > 127) return xc_error(ctx, "FCode: %s target is out of the 8-bit offset range", name);
                    buf[n++] = (uint8_t)offset;
                } else {
                    if (offset < -32768 || offset > 32767) return xc_error(ctx, "FCode: %s target is out of the 16-bit offset range", name);
                    buf[n++] = (uint8_t)((uint64_t)offset >> 8);
                    buf[n++] = (uint8_t)offset;
                }
                break;
            }
            case XXBYTE_FCODE_OPERANDS_HEADER: {
                uint64_t field[3] = {0x08, 0, 0};
                static const uint64_t limit[3] = {0xFF, 0xFFFF, UINT64_C(0xFFFFFFFF)};
                for (int i = 0; i < count; ++i) {
                    if (!xc_eval(ctx, parts[i], &field[i])) return 0;
                    if (ctx->unresolved) {
                        deferred = 1;
                        field[i] = 0;
                    } else if (field[i] > limit[i])
                        return xc_error(ctx, "FCode: %s operand %d is out of range", name, i + 1);
                }
                buf[n++] = (uint8_t)field[0];
                buf[n++] = (uint8_t)(field[1] >> 8);
                buf[n++] = (uint8_t)field[1];
                buf[n++] = (uint8_t)(field[2] >> 24);
                buf[n++] = (uint8_t)(field[2] >> 16);
                buf[n++] = (uint8_t)(field[2] >> 8);
                buf[n++] = (uint8_t)field[2];
                break;
            }
        }
    }
    if (deferred && ctx->final) return xc_error(ctx, "FCode: unresolved symbol in '%s'", name);
    if (xxbyte_decode(XXBYTE_FAMILY_FCODE, mode, buf, n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != n || XXBYTE_FCODE_NUMBER(&insn) != fcode)
        return xc_error(ctx, "internal: FCode token does not decode as written");
    copy = (uint8_t *)xx_mem_alloc(n);
    if (!copy) return xc_error(ctx, "out of memory");
    memcpy(copy, buf, n);
    /* the offset width follows the token, as in the FCode evaluator */
    mode = xxbyte_fcode_next_mode(mode, fcode);
    ctx->processor = XXASM_PROCESSOR_FCODE(mode);
    ctx->mode = mode;
    *bytes = copy;
    *size = n;
    return 1;
}

#else
int xc_fcode_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "FCode support is disabled");
}

int xc_encode_fcode(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "FCode support is disabled");
}
#endif
