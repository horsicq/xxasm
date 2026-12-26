/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. SpiderMonkey bytecode (JSOp) assembler. Opcode numbers and operand
 * layouts come from xxbyte (xxbyte_spidermonkey_opcode_from_name and the
 * decoder itself: an all-zero instruction of the opcode is decoded to learn
 * its operands), and every instruction is checked by decoding it again.
 *
 * Syntax, one instruction per line, as xxbyte prints it:
 *   Mnemonic [operand, ...]     names are matched without case
 *   integers                    expressions; ranges by field (u8, i8, u16,
 *                               u24, u32, i32); GC-thing, atom, local,
 *                               argument and resume indexes are plain
 *                               numbers
 *   jump targets                absolute addresses (labels or numbers);
 *                               the instruction stores target - its own
 *                               address as an i32
 *   TableSwitch default, low, high, firstResumeIndex
 *   Double                      decimal (shortest round trip), inf, -inf,
 *                               nan (0x7FF8000000000000) or nan(0xBITS)
 * Example: "Int8 -3", "Goto 0x0010", "Double 1.5", "TableSwitch 0x0030, 1,
 * 4, 0", "GetAliasedVar 1, 3", "LoopHead 0, 1".
 */
#include "xxasm_internal.h"
#include "xxasm_float.h"
#if XXASM_USE_SPIDERMONKEY
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_spidermonkey.h>
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define SM_MAX_OPERANDS 8

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static char *trim(char *s)
{
    char *e;
    while (isspace((unsigned char)*s)) ++s;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) --e;
    *e = 0;
    return s;
}

static int hex64(const char *s, uint64_t *v)
{
    uint64_t r = 0;
    int n = 0;
    if (s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) return 0;
    for (s += 2; *s; ++s, ++n) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else return 0;
        if (n >= 16) return 0;
        r = (r << 4) | (uint64_t)d;
    }
    if (!n) return 0;
    *v = r;
    return 1;
}

static int parse_double(xc_context *ctx, char *text, uint64_t *bits)
{
    double d;
    char *end;
    size_t n = strlen(text);
    if (ieq(text, "nan")) {
        *bits = UINT64_C(0x7FF8000000000000);
        return 1;
    }
    if (ieq(text, "inf") || ieq(text, "+inf") || ieq(text, "infinity")) {
        *bits = UINT64_C(0x7FF0000000000000);
        return 1;
    }
    if (ieq(text, "-inf") || ieq(text, "-infinity")) {
        *bits = UINT64_C(0xFFF0000000000000);
        return 1;
    }
    if (n > 5 && !strncmp(text, "nan(", 4) && text[n - 1] == ')') {
        uint64_t v;
        text[n - 1] = 0;
        if (!hex64(text + 4, &v) || ((v >> 52) & 0x7FFu) != 0x7FFu || !(v & ((UINT64_C(1) << 52) - 1u)))
            return xc_error(ctx, "nan(...) needs the 64 bits of a NaN in hexadecimal");
        *bits = v;
        return 1;
    }
    /* decimal only: the C library would also take hexadecimal floats and words */
    for (end = text; *end; ++end)
        if (!isdigit((unsigned char)*end) && !strchr("+-.eE", *end)) return xc_error(ctx, "invalid number '%s'", text);
    errno = 0;
    d = xc_strtod_c(text, &end);
    if (end == text || *end) return xc_error(ctx, "invalid number '%s'", text);
    memcpy(bits, &d, sizeof(d));
    return 1;
}

static void put(uint8_t *p, uint32_t size, uint64_t v)
{
    uint32_t i;
    for (i = 0; i < size; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

int xc_spidermonkey_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid SpiderMonkey mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_SPIDERMONKEY, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid SpiderMonkey mode");
}

int xc_encode_spidermonkey(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    int32_t op = xxbyte_spidermonkey_opcode_from_name(mode, name);
    uint32_t length, i, at = 1;
    uint8_t code[32];
    xxbyte_instruction shape, back;
    char *parts[SM_MAX_OPERANDS + 1];
    int count = 0;
    uint8_t *out;
    if (op < 0) return xc_error(ctx, "unknown SpiderMonkey instruction '%s'", name);
    length = xxbyte_spidermonkey_oplength(mode, (uint32_t)op);
    if (!length || length > sizeof(code)) return xc_error(ctx, "internal: SpiderMonkey opcode %d has no layout", (int)op);
    memset(code, 0, sizeof(code));
    code[0] = (uint8_t)op;
    if (xxbyte_decode(XXBYTE_FAMILY_SPIDERMONKEY, mode, code, length, 0, &shape) != XXBYTE_STATUS_OK || shape.size != length)
        return xc_error(ctx, "internal: SpiderMonkey opcode %d does not decode", (int)op);
    text = trim(text);
    if (*text) {
        count = xc_split(text, parts, SM_MAX_OPERANDS + 1);
        if (count < 0) return xc_error(ctx, "invalid operands");
    }
    if ((uint32_t)count != shape.operand_count)
        return xc_error(ctx, "%s takes %u operand%s", shape.mnemonic, (unsigned)shape.operand_count, shape.operand_count == 1 ? "" : "s");
    for (i = 0; i < shape.operand_count; ++i) {
        const xxbyte_operand *o = &shape.operands[i];
        char *t = trim(parts[i]);
        uint64_t v = 0;
        if (at + o->size > length) return xc_error(ctx, "internal: SpiderMonkey operand layout");
        if (o->type == XXBYTE_OPERAND_FLOAT) {
            if (!parse_double(ctx, t, &v)) return 0;
        } else {
            bool before = ctx->unresolved, unknown;
            ctx->unresolved = false;
            if (!xc_eval(ctx, t, &v)) return 0;
            unknown = ctx->unresolved;
            ctx->unresolved = before || unknown;
            /* a label not defined yet (first pass): any value in range */
            if (unknown) v = o->type == XXBYTE_OPERAND_BRANCH ? ctx->pc : 0;
            if (o->type == XXBYTE_OPERAND_BRANCH) {
                int64_t off = (int64_t)(v - ctx->pc);
                if (off < INT32_MIN || off > INT32_MAX) return xc_error(ctx, "jump target out of range");
                v = (uint64_t)off;
            } else if (o->flags & XXBYTE_OPERAND_FLAG_SIGNED) {
                int64_t s = (int64_t)v, lo = -((int64_t)1 << (8 * o->size - 1)), hi = ((int64_t)1 << (8 * o->size - 1)) - 1;
                if (s < lo || s > hi) return xc_error(ctx, "operand %u out of range %lld..%lld", (unsigned)i + 1, (long long)lo, (long long)hi);
            } else {
                uint64_t hi = o->size >= 8 ? UINT64_MAX : ((uint64_t)1 << (8 * o->size)) - 1;
                if (v > hi) return xc_error(ctx, "operand %u out of range 0..%llu", (unsigned)i + 1, (unsigned long long)hi);
            }
        }
        put(code + at, o->size, v);
        at += o->size;
    }
    if (at != length) return xc_error(ctx, "internal: SpiderMonkey operand sizes");
    /* the instruction must decode back to the same opcode and length */
    if (xxbyte_decode(XXBYTE_FAMILY_SPIDERMONKEY, mode, code, length, ctx->pc, &back) != XXBYTE_STATUS_OK || back.size != length ||
        back.opcode != (uint32_t)op || back.operand_count != shape.operand_count)
        return xc_error(ctx, "internal: %s does not decode again", shape.mnemonic);
    out = (uint8_t *)xx_mem_calloc(1, length);
    if (!out) return xc_error(ctx, "out of memory");
    memcpy(out, code, length);
    *bytes = out;
    *size = length;
    return 1;
}

#else
int xc_spidermonkey_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "SpiderMonkey support is disabled");
}

int xc_encode_spidermonkey(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "SpiderMonkey support is disabled");
}
#endif
