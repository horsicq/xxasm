/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. CFF Type 2 / CFF2 charstring assembler. The operator table and the
 * 16.16 number text are xxbyte's (xxbyte_cff_opcode_from_name,
 * xxbyte_cff_parse_fixed), and every assembled token is checked by
 * decoding it again with xxbyte.
 *
 * Processors: "cff" (mode 1, CFF 1.0 charstrings) and "cff2" (mode 2).
 * Syntax, as xxbyte prints it, and as fontTools' ttx writes charstrings:
 *   int 100  int -1131        a 1- or 2-byte integer (-1131..1131; the
 *                             form follows from the value)
 *   shortint 5                operator 28 and a 16-bit integer
 *   fixed 0.5  fixed -12.0    operator 255 and a 16.16 number, rounded as
 *                             fontTools rounds it
 *   100  -20  0.5             a bare number: an integer is "int" when it
 *                             fits (-1131..1131), else "shortint"; a
 *                             number with '.' or an exponent is "fixed"
 *   rmoveto  callgsubr  hflex1  dotsection   operators by name
 *   hintmask 1011000011110000 the mask bits, 8 per byte, most significant
 *                             first; "hintmask" alone has no mask bytes
 * Several tokens may share a line ("100 -20 rmoveto"). Operators are
 * case-insensitive; CFF 1.0 has no vsindex and blend, CFF2 no return,
 * endchar, dotsection and arithmetic/storage operators. A mask is the
 * token after hintmask / cntrmask when it has only 0 and 1 and a multiple
 * of 8 of them. ";" and "//" start a comment.
 */
#include "xxasm_internal.h"
#if XXASM_USE_CFF
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_cff.h>
#include <ctype.h>
#include <string.h>

typedef struct cff_out {
    xc_context *ctx;
    uint8_t *data;
    size_t size, capacity;
} cff_out;

static int out_byte(cff_out *o, uint32_t b)
{
    if (o->size == o->capacity) {
        size_t cap = o->capacity ? o->capacity * 2 : 64;
        uint8_t *grown = (uint8_t *)xx_mem_alloc(cap);
        if (!grown) return xc_error(o->ctx, "out of memory");
        if (o->size) memcpy(grown, o->data, o->size);
        xx_mem_free(o->data);
        o->data = grown;
        o->capacity = cap;
    }
    o->data[o->size++] = (uint8_t)b;
    return 1;
}

static int ieq(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (!b[i] || tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return b[n] == 0;
}

/* A decimal integer (optional sign) of n characters, or 0. */
static int integer(const char *s, size_t n, int64_t *value)
{
    size_t i = 0;
    int neg = 0;
    int64_t v = 0;
    if (n && (s[0] == '+' || s[0] == '-')) neg = s[i++] == '-';
    if (i == n) return 0;
    for (; i < n; ++i) {
        if (!isdigit((unsigned char)s[i])) return 0;
        v = v * 10 + (s[i] - '0');
        if (v > INT64_C(0xFFFFFFFF)) return 0;
    }
    *value = neg ? -v : v;
    return 1;
}

static int is_number(const char *s, size_t n)
{
    size_t i = (n && (s[0] == '+' || s[0] == '-')) ? 1 : 0;
    return i < n && (isdigit((unsigned char)s[i]) || (s[i] == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1])));
}

static int emit_int(cff_out *o, int64_t v)
{
    if (v >= -107 && v <= 107) return out_byte(o, (uint32_t)(v + 139));
    if (v >= 108 && v <= 1131) {
        v -= 108;
        return out_byte(o, (uint32_t)(247 + v / 256)) && out_byte(o, (uint32_t)(v % 256));
    }
    if (v >= -1131 && v <= -108) {
        v = -v - 108;
        return out_byte(o, (uint32_t)(251 + v / 256)) && out_byte(o, (uint32_t)(v % 256));
    }
    return xc_error(o->ctx, "int %lld out of range (-1131..1131; use shortint)", (long long)v);
}

static int emit_shortint(cff_out *o, int64_t v)
{
    if (v < -32768 || v > 32767) return xc_error(o->ctx, "shortint %lld out of range (-32768..32767)", (long long)v);
    return out_byte(o, 28) && out_byte(o, (uint32_t)(((uint64_t)v >> 8) & 0xFF)) && out_byte(o, (uint32_t)(v & 0xFF));
}

static int emit_fixed(cff_out *o, const char *s, size_t n)
{
    char text[128];
    int32_t fixed = 0;
    uint32_t u;
    if (n >= sizeof(text)) return xc_error(o->ctx, "fixed number too long");
    memcpy(text, s, n);
    text[n] = 0;
    if (xxbyte_cff_parse_fixed(text, &fixed) != XXBYTE_STATUS_OK)
        return xc_error(o->ctx, "invalid 16.16 number '%s' (-32768.0 .. 32767.99998)", text);
    u = (uint32_t)fixed;
    return out_byte(o, 255) && out_byte(o, u >> 24) && out_byte(o, (u >> 16) & 0xFF) && out_byte(o, (u >> 8) & 0xFF) && out_byte(o, u & 0xFF);
}

/* Next blank-separated token of *p, or 0 at the end. */
static int next_token(const char **p, const char **tok, size_t *len)
{
    const char *s = *p;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == ',') ++s;
    if (!*s) {
        *p = s;
        return 0;
    }
    *tok = s;
    while (*s && *s != ' ' && *s != '\t' && *s != '\r' && *s != ',') ++s;
    *len = (size_t)(s - *tok);
    *p = s;
    return 1;
}

static int is_mask(const char *s, size_t n)
{
    size_t i;
    if (n == 0 || n % 8 != 0) return 0;
    for (i = 0; i < n; ++i)
        if (s[i] != '0' && s[i] != '1') return 0;
    return 1;
}

/* The token written from start must decode again to exactly its bytes. */
static int verify(cff_out *o, uint32_t mode, size_t start)
{
    xxbyte_instruction insn;
    xxbyte_cff_context cc;
    size_t n = o->size - start;
    cc.mask_bytes = (o->data[start] == 19 || o->data[start] == 20) ? (uint32_t)(n - 1) : 0;
    if (xxbyte_decode_ex(XXBYTE_FAMILY_CFF, mode, &cc, o->data + start, n, start, &insn) != XXBYTE_STATUS_OK || insn.size != n)
        return xc_error(o->ctx, "internal: the assembled bytes do not decode");
    return 1;
}

static int assemble_line(xc_context *ctx, uint32_t mode, const char *s, cff_out *o)
{
    const char *tok;
    size_t len;
    while (next_token(&s, &tok, &len)) {
        int64_t v;
        size_t start = o->size;
        if (ieq(tok, len, "int") || ieq(tok, len, "shortint") || ieq(tok, len, "fixed")) {
            const char *num;
            size_t nlen;
            char kind = (char)tolower((unsigned char)tok[0]);
            if (!next_token(&s, &num, &nlen) || !is_number(num, nlen)) return xc_error(ctx, "%.*s needs a number", (int)len, tok);
            if (kind == 'f') {
                if (!emit_fixed(o, num, nlen) || !verify(o, mode, start)) return 0;
                continue;
            }
            if (!integer(num, nlen, &v)) return xc_error(ctx, "invalid integer '%.*s'", (int)nlen, num);
            if (!(kind == 'i' ? emit_int(o, v) : emit_shortint(o, v)) || !verify(o, mode, start)) return 0;
            continue;
        }
        if (is_number(tok, len)) {
            if (integer(tok, len, &v)) {
                if (!(v >= -1131 && v <= 1131 ? emit_int(o, v) : emit_shortint(o, v))) return 0;
            } else if (!emit_fixed(o, tok, len)) {
                return 0;
            }
            if (!verify(o, mode, start)) return 0;
            continue;
        }
        {
            char name[32];
            int32_t op;
            if (len >= sizeof(name)) return xc_error(ctx, "unknown charstring operator '%.*s'", (int)len, tok);
            memcpy(name, tok, len);
            name[len] = 0;
            op = xxbyte_cff_opcode_from_name(mode, name);
            if (op < 0) {
                if (xxbyte_cff_opcode_from_name(mode == XXBYTE_CFF_MODE_CFF ? XXBYTE_CFF_MODE_CFF2 : XXBYTE_CFF_MODE_CFF, name) >= 0)
                    return xc_error(ctx, "%s is not a %s charstring operator", name, mode == XXBYTE_CFF_MODE_CFF ? "CFF 1.0" : "CFF2");
                return xc_error(ctx, "unknown charstring operator '%s'", name);
            }
            if (op >= 0x0C00) {
                if (!out_byte(o, 12) || !out_byte(o, (uint32_t)op & 0xFF)) return 0;
            } else if (!out_byte(o, (uint32_t)op)) {
                return 0;
            }
            if (op == 19 || op == 20) {
                const char *save = s, *bits;
                size_t blen, i;
                if (next_token(&s, &bits, &blen) && is_mask(bits, blen)) {
                    for (i = 0; i < blen; i += 8) {
                        uint32_t b = 0, k;
                        for (k = 0; k < 8; ++k) b = b * 2 + (uint32_t)(bits[i + k] - '0');
                        if (!out_byte(o, b)) return 0;
                    }
                } else {
                    s = save;
                }
            }
            if (!verify(o, mode, start)) return 0;
        }
    }
    return 1;
}

int xc_cff_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid CFF mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_CFF, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid CFF mode");
}

int xc_encode_cff(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    size_t nl = strlen(name), tl = strlen(text);
    char *line = (char *)xx_mem_alloc(nl + tl + 2);
    char *c;
    cff_out o;
    int ok;

    if (!line) return xc_error(ctx, "out of memory");
    memcpy(line, name, nl);
    line[nl] = ' ';
    memcpy(line + nl + 1, text, tl + 1);
    if ((c = strstr(line, "//")) != NULL) *c = 0;
    if ((c = strchr(line, ';')) != NULL) *c = 0;
    memset(&o, 0, sizeof(o));
    o.ctx = ctx;
    ok = assemble_line(ctx, mode, line, &o);
    xx_mem_free(line);
    if (!ok) {
        xx_mem_free(o.data);
        return 0;
    }
    if (!o.size) {
        o.data = (uint8_t *)xx_mem_alloc(1);
        if (!o.data) return xc_error(ctx, "out of memory");
    }
    *bytes = o.data;
    *size = o.size;
    return 1;
}

#else
int xc_cff_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "CFF support is disabled");
}

int xc_encode_cff(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "CFF support is disabled");
}
#endif
