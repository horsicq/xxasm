/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. AutoLISP FAS bytecode assembler: one instruction per line, in the
 * syntax xxbyte prints (docs/fas.md). Spec-only, like the xxbyte decoder:
 * mnemonics and operand shapes come from xxbyte (xxbyte_fas_opcode_from_name,
 * xxbyte_fas_opcode_shape), and every encoding is checked by decoding it
 * again.
 *
 *   push_nil        getval v12        call_builtin 2, v15, 0
 *   brf +5          jmp32 -30         entry 3, 1, 1, 0
 *   clear [l0, l4]  defun v7, @120    push_real 1.5   push_real nan:0x7FF8000000000001
 *   push_str "acad.lsp\r\n"           push_symname "COMMAND"
 *
 * The streams of a FAS4 file are encrypted: assemble the plain stream and
 * encrypt it with xxbyte_fas_crypt and the stream's key (the cipher is its
 * own inverse); tests/test_fas.c rebuilds whole files that way.
 */
#include "xxasm_internal.h"
#include "xxasm_float.h"
#if XXASM_USE_FAS
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_fas.h>
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef struct fas_out {
    uint8_t *p;
    size_t n, cap;
    int oom;
} fas_out;

static void out8(fas_out *o, uint32_t v)
{
    if (o->oom) return;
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

static void out_le(fas_out *o, uint64_t v, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; ++i) out8(o, (uint32_t)(v >> (8 * i)) & 0xFFu);
}

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* An integer: optional sign, decimal or 0x hex, in [lo, hi]. */
static int parse_int(xc_context *ctx, const char **ps, int64_t lo, int64_t hi, int64_t *value)
{
    const char *s = *ps;
    int neg = 0, digits = 0;
    uint64_t v = 0;
    if (*s == '+') ++s;
    else if (*s == '-') {
        neg = 1;
        ++s;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && hexval((unsigned char)s[2]) >= 0) {
        s += 2;
        while (hexval((unsigned char)*s) >= 0) {
            v = v * 16u + (uint64_t)hexval((unsigned char)*s++);
            if (v > UINT64_C(0x100000000)) return xc_error(ctx, "number out of range");
            ++digits;
        }
    } else {
        while (isdigit((unsigned char)*s)) {
            v = v * 10u + (uint64_t)(*s++ - '0');
            if (v > UINT64_C(0x100000000)) return xc_error(ctx, "number out of range");
            ++digits;
        }
    }
    if (!digits) return xc_error(ctx, "expected a number");
    if (isalnum((unsigned char)*s) || *s == '_' || *s == '.') return xc_error(ctx, "unexpected character in a number");
    if ((neg ? -(int64_t)v : (int64_t)v) < lo || (neg ? -(int64_t)v : (int64_t)v) > hi) return xc_error(ctx, "number out of range");
    *value = neg ? -(int64_t)v : (int64_t)v;
    *ps = s;
    return 1;
}

static int parse_quoted(xc_context *ctx, const char **ps, fas_out *o)
{
    const char *s = *ps;
    size_t len_at = o->n, n = 0;
    if (*s != '"') return xc_error(ctx, "expected a quoted string");
    ++s;
    out_le(o, 0, 2);
    for (;;) {
        int c = (unsigned char)*s++;
        if (!c) return xc_error(ctx, "unterminated string");
        if (c == '"') break;
        if (c == '\\') {
            int e = (unsigned char)*s++;
            switch (e) {
                case '"':
                case '\\': c = e; break;
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case 'x': {
                    int h = hexval((unsigned char)s[0]), l = h >= 0 ? hexval((unsigned char)s[1]) : -1;
                    if (l < 0) return xc_error(ctx, "\\x needs two hex digits");
                    c = h * 16 + l;
                    s += 2;
                    break;
                }
                default: return xc_error(ctx, "unknown escape in a string");
            }
        }
        if (++n > 0xFFFFu) return xc_error(ctx, "string longer than 65535 bytes");
        out8(o, (uint32_t)c);
    }
    if (!o->oom) {
        o->p[len_at] = (uint8_t)(n & 0xFFu);
        o->p[len_at + 1] = (uint8_t)(n >> 8);
    }
    *ps = s;
    return 1;
}

static int parse_real(xc_context *ctx, const char **ps, fas_out *o)
{
    const char *s = *ps;
    char tok[128];
    size_t n = 0;
    uint64_t bits;
    if (!strncmp(s, "nan:0x", 6) || !strncmp(s, "NAN:0X", 6)) {
        int i;
        s += 6;
        bits = 0;
        for (i = 0; i < 16; ++i) {
            int h = hexval((unsigned char)s[i]);
            if (h < 0) return xc_error(ctx, "nan:0x needs 16 hex digits");
            bits = bits << 4 | (uint64_t)h;
        }
        s += 16;
        if (isalnum((unsigned char)*s)) return xc_error(ctx, "nan:0x needs 16 hex digits");
    } else {
        double d;
        char *end;
        while (s[n] && s[n] != ',' && s[n] != ' ' && s[n] != '\t') {
            if (n + 1 >= sizeof(tok)) return xc_error(ctx, "real number too long");
            tok[n] = s[n];
            ++n;
        }
        tok[n] = 0;
        if (!n) return xc_error(ctx, "expected a real number");
        errno = 0;
        d = xc_strtod_c(tok, &end);
        if (*end) return xc_error(ctx, "invalid real number '%s'", tok);
        memcpy(&bits, &d, sizeof(bits));
        s += n;
    }
    out_le(o, bits, 8);
    *ps = s;
    return 1;
}

static int encode(xc_context *ctx, uint32_t opcode, const char *shape, const char *text, fas_out *o)
{
    const char *s = skip_ws(text);
    const char *k;
    out8(o, opcode);
    for (k = shape; *k; ++k) {
        int64_t v = 0;
        if (k != shape) {
            s = skip_ws(s);
            if (*s != ',') return xc_error(ctx, "expected ',' before operand %d", (int)(k - shape) + 1);
            s = skip_ws(s + 1);
        }
        if (!*s) return xc_error(ctx, "missing operand %d", (int)(k - shape) + 1);
        switch (*k) {
            case 'b':
                if (!parse_int(ctx, &s, 0, 0xFF, &v)) return 0;
                out_le(o, (uint64_t)v, 1);
                break;
            case 'c':
                if (!parse_int(ctx, &s, -128, 127, &v)) return 0;
                out_le(o, (uint64_t)v, 1);
                break;
            case 'w':
                if (!parse_int(ctx, &s, 0, 0xFFFF, &v)) return 0;
                out_le(o, (uint64_t)v, 2);
                break;
            case 'd':
                if (!parse_int(ctx, &s, INT32_MIN, INT32_MAX, &v)) return 0;
                out_le(o, (uint64_t)v, 4);
                break;
            case 'v':
            case 'l':
                if (tolower((unsigned char)*s) != *k) return xc_error(ctx, "expected %c<n>", *k);
                ++s;
                if (*s == '+' || *s == '-') return xc_error(ctx, "expected %c<n>", *k);
                if (!parse_int(ctx, &s, 0, 0xFFFF, &v)) return 0;
                out_le(o, (uint64_t)v, 2);
                break;
            case 'j':
            case 'J':
                if (*s != '+' && *s != '-') return xc_error(ctx, "a branch offset is written +n or -n");
                if (!parse_int(ctx, &s, *k == 'j' ? INT16_MIN : INT32_MIN, *k == 'j' ? INT16_MAX : INT32_MAX, &v)) return 0;
                out_le(o, (uint64_t)v, *k == 'j' ? 2u : 4u);
                break;
            case 'E':
                if (*s != '@') return xc_error(ctx, "a function entry is written @n");
                ++s;
                if (*s == '+' || *s == '-') return xc_error(ctx, "a function entry is written @n");
                if (!parse_int(ctx, &s, 0, 0xFFFFFFFF, &v)) return 0;
                out_le(o, (uint64_t)v, 4);
                break;
            case 'r':
                if (!parse_real(ctx, &s, o)) return 0;
                break;
            case 's':
            case 'y':
                if (!parse_quoted(ctx, &s, o)) return 0;
                break;
            default: { /* 'L': [l0, l1, ...] */
                size_t count_at = o->n;
                uint32_t n = 0;
                if (*s != '[') return xc_error(ctx, "expected '[' before the local list");
                s = skip_ws(s + 1);
                out_le(o, 0, 2);
                if (*s != ']') {
                    for (;;) {
                        if (tolower((unsigned char)*s) != 'l') return xc_error(ctx, "expected l<n> in the local list");
                        ++s;
                        if (*s == '+' || *s == '-') return xc_error(ctx, "expected l<n> in the local list");
                        if (!parse_int(ctx, &s, 0, 0xFFFF, &v)) return 0;
                        if (++n > 0xFFFFu) return xc_error(ctx, "more than 65535 locals");
                        out_le(o, (uint64_t)v, 2);
                        s = skip_ws(s);
                        if (*s != ',') break;
                        s = skip_ws(s + 1);
                    }
                }
                if (*s != ']') return xc_error(ctx, "expected ']'");
                ++s;
                if (!o->oom) {
                    o->p[count_at] = (uint8_t)(n & 0xFFu);
                    o->p[count_at + 1] = (uint8_t)(n >> 8);
                }
                break;
            }
        }
    }
    return *skip_ws(s) ? xc_error(ctx, "unexpected text after the operands") : 1;
}

int xc_fas_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid FAS mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_FAS, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid FAS mode");
}

int xc_encode_fas(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    int32_t opcode = xxbyte_fas_opcode_from_name(name);
    xxbyte_instruction insn;
    fas_out o;
    if (opcode < 0) return xc_error(ctx, "unknown FAS opcode '%s'", name);
    memset(&o, 0, sizeof(o));
    if (!encode(ctx, (uint32_t)opcode, xxbyte_fas_opcode_shape((uint32_t)opcode), text, &o)) {
        xx_mem_free(o.p);
        return 0;
    }
    if (o.oom) {
        xx_mem_free(o.p);
        return xc_error(ctx, "out of memory");
    }
    if (xxbyte_decode(XXBYTE_FAMILY_FAS, mode, o.p, o.n, 0, &insn) != XXBYTE_STATUS_OK || insn.opcode != (uint32_t)opcode || insn.size != o.n) {
        xx_mem_free(o.p);
        return xc_error(ctx, "internal: '%s' does not decode back", name);
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}

#else
int xc_fas_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "FAS support is disabled");
}

int xc_encode_fas(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "FAS support is disabled");
}
#endif
