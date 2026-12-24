/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Python pickle opcode assembler, protocols 0-5. The opcode table is
 * xxbyte's (xxbyte_pickle_opcode_from_name, xxbyte_pickle_opcode_info), and
 * every opcode is checked by decoding it again with xxbyte.
 *
 * Syntax, one opcode per line, as xxbyte prints it:
 *   MNEMONIC [operand[, operand]][, raw=b'...']
 * Operands are Python literals: integers (decimal, 0x hex, any size where
 * the opcode takes one: INT, LONG, LONG1, LONG4), True and False (INT, PUT,
 * GET), floats as repr() prints them (1.5, 1e+16, -0.0, nan, inf, -inf),
 * 'str' and "str" with Python escapes (\n \t \r \\ \' \" \xNN \uNNNN
 * \UNNNNNNNN, octal; other characters as UTF-8), b'bytes'. GLOBAL and INST
 * take the module and the name ('os', 'system'), or one 'os system' as
 * pickletools prints it. raw= gives the exact argument bytes (the text line
 * without its newline, the LONG1/LONG4 payload, the 8 BINFLOAT bytes); they
 * must read back as the value given before it.
 * The opcodes of a later protocol than the processor's are rejected.
 */
#include "xxasm_internal.h"
#if XXASM_USE_PICKLE
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_pickle.h>
#include <xxfclib/rt/xx_rt.h>
#include <stdlib.h>
#include <string.h>

typedef struct pk_out {
    uint8_t *p;
    size_t n, cap;
    int oom;
} pk_out;

static void out_bytes(pk_out *o, const void *data, size_t n)
{
    if (o->oom || n == 0) return;
    if (o->n + n > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 64;
        uint8_t *q;
        while (cap < o->n + n) cap *= 2;
        q = (uint8_t *)xx_mem_realloc(o->p, cap);
        if (!q) {
            o->oom = 1;
            return;
        }
        o->p = q;
        o->cap = cap;
    }
    memcpy(o->p + o->n, data, n);
    o->n += n;
}

static void out8(pk_out *o, uint32_t v)
{
    uint8_t b = (uint8_t)v;
    out_bytes(o, &b, 1);
}

static void out_le(pk_out *o, uint64_t v, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; ++i) out8(o, (uint32_t)(v >> (8 * i)));
}

static void out_str(pk_out *o, const char *s)
{
    out_bytes(o, s, strlen(s));
}

static void out_hex(pk_out *o, uint32_t v, int digits)
{
    static const char hex[] = "0123456789abcdef";
    while (digits-- > 0) out8(o, (uint8_t)hex[(v >> (4 * digits)) & 15u]);
}

static void out_utf8(pk_out *o, uint32_t c)
{
    if (c < 0x80) out8(o, c);
    else if (c < 0x800) {
        out8(o, 0xC0 | (c >> 6));
        out8(o, 0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out8(o, 0xE0 | (c >> 12));
        out8(o, 0x80 | ((c >> 6) & 0x3F));
        out8(o, 0x80 | (c & 0x3F));
    } else {
        out8(o, 0xF0 | (c >> 18));
        out8(o, 0x80 | ((c >> 12) & 0x3F));
        out8(o, 0x80 | ((c >> 6) & 0x3F));
        out8(o, 0x80 | (c & 0x3F));
    }
}

/* ---- literals ---- */

enum { V_NONE, V_INT, V_BOOL, V_FLOAT, V_STR, V_BYTES };

typedef struct pk_value {
    int type;
    /* V_INT: sign and the digits (decimal, or hex when hex) */
    int negative, hex;
    const char *digits;
    size_t ndigits;
    int boolean;
    uint64_t bits; /* V_FLOAT */
    uint32_t *cp;  /* V_STR code points, V_BYTES bytes */
    size_t len;
} pk_value;

static void value_free(pk_value *v)
{
    xx_mem_free(v->cp);
    v->cp = NULL;
}

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r') ++s;
    return s;
}

static int is_hex(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static uint32_t hexv(int c)
{
    return c <= '9' ? (uint32_t)(c - '0') : (uint32_t)((c | 32) - 'a' + 10);
}

static int ident_char(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static int word_is(const char *s, const char *w)
{
    size_t n = strlen(w);
    return strncmp(s, w, n) == 0 && !ident_char((unsigned char)s[n]);
}

/* One UTF-8 character of the source; invalid bytes are taken as they are. */
static uint32_t src_char(const char **ps)
{
    const uint8_t *s = (const uint8_t *)*ps;
    uint32_t c = s[0];
    int n = 0, i;
    if (c >= 0xC2 && c <= 0xDF) n = 1;
    else if (c >= 0xE0 && c <= 0xEF) n = 2;
    else if (c >= 0xF0 && c <= 0xF4) n = 3;
    for (i = 1; i <= n; ++i)
        if ((s[i] & 0xC0) != 0x80) n = 0;
    if (n == 0) {
        *ps += 1;
        return c;
    }
    c &= (uint32_t)(0x3F >> n);
    for (i = 1; i <= n; ++i) c = (c << 6) | (s[i] & 0x3Fu);
    *ps += n + 1;
    return c;
}

static int parse_string(xc_context *ctx, const char **ps, pk_value *v)
{
    const char *s = *ps;
    int bytes = 0;
    char quote;
    size_t cap = 16;
    if (*s == 'b' || *s == 'B') {
        bytes = 1;
        ++s;
    }
    quote = *s++;
    v->type = bytes ? V_BYTES : V_STR;
    v->len = 0;
    v->cp = (uint32_t *)xx_mem_alloc(cap * sizeof(uint32_t));
    if (!v->cp) return xc_error(ctx, "out of memory");
    for (;;) {
        uint32_t c;
        if (!*s) return xc_error(ctx, "unterminated string");
        if (*s == quote) {
            ++s;
            break;
        }
        if (*s == '\\') {
            int k;
            ++s;
            switch (*s) {
                case 'n': c = '\n'; ++s; break;
                case 't': c = '\t'; ++s; break;
                case 'r': c = '\r'; ++s; break;
                case 'a': c = 7; ++s; break;
                case 'b': c = 8; ++s; break;
                case 'f': c = 12; ++s; break;
                case 'v': c = 11; ++s; break;
                case '\\': case '\'': case '"': c = (uint8_t)*s++; break;
                case 'x':
                case 'u':
                case 'U': {
                    int n = *s == 'x' ? 2 : *s == 'u' ? 4 : 8;
                    if (bytes && *s != 'x') return xc_error(ctx, "\\%c in a bytes literal", *s);
                    ++s;
                    c = 0;
                    for (k = 0; k < n; ++k) {
                        if (!is_hex((unsigned char)s[k])) return xc_error(ctx, "invalid \\x, \\u or \\U escape");
                        c = (c << 4) | hexv((unsigned char)s[k]);
                    }
                    if (c > 0x10FFFFu) return xc_error(ctx, "escape out of range");
                    s += n;
                    break;
                }
                default:
                    if (*s >= '0' && *s <= '7') {
                        c = 0;
                        for (k = 0; k < 3 && *s >= '0' && *s <= '7'; ++k) c = c * 8u + (uint32_t)(*s++ - '0');
                        if (bytes) c &= 0xFFu;
                    } else return xc_error(ctx, "unknown escape \\%c", *s ? *s : ' ');
                    break;
            }
        } else if (bytes) {
            c = (uint8_t)*s++;
        } else {
            c = src_char(&s);
        }
        if (v->len == cap) {
            uint32_t *q = (uint32_t *)xx_mem_realloc(v->cp, cap * 2 * sizeof(uint32_t));
            if (!q) return xc_error(ctx, "out of memory");
            v->cp = q;
            cap *= 2;
        }
        v->cp[v->len++] = c;
    }
    *ps = s;
    return 1;
}

static int parse_value(xc_context *ctx, const char **ps, pk_value *v)
{
    const char *s = skip_ws(*ps);
    memset(v, 0, sizeof(*v));
    if (*s == '\'' || *s == '"' || ((*s == 'b' || *s == 'B') && (s[1] == '\'' || s[1] == '"'))) {
        if (!parse_string(ctx, &s, v)) return 0;
        *ps = s;
        return 1;
    }
    if (word_is(s, "True") || word_is(s, "False")) {
        v->type = V_BOOL;
        v->boolean = s[0] == 'T';
        *ps = s + (v->boolean ? 4 : 5);
        return 1;
    }
    {
        const char *p = s, *start;
        int negative = 0, is_float = 0;
        if (*p == '+' || *p == '-') negative = *p++ == '-';
        if (word_is(p, "nan") || word_is(p, "inf")) {
            v->type = V_FLOAT;
            v->bits = p[0] == 'n' ? UINT64_C(0x7FF8000000000000) : UINT64_C(0x7FF0000000000000);
            if (negative) v->bits |= UINT64_C(0x8000000000000000);
            *ps = p + 3;
            return 1;
        }
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && is_hex((unsigned char)p[2])) {
            p += 2;
            start = p;
            while (is_hex((unsigned char)*p)) ++p;
            v->type = V_INT;
            v->negative = negative;
            v->hex = 1;
            v->digits = start;
            v->ndigits = (size_t)(p - start);
            *ps = p;
            return 1;
        }
        start = p;
        while (*p >= '0' && *p <= '9') ++p;
        if (*p == '.') {
            is_float = 1;
            ++p;
            while (*p >= '0' && *p <= '9') ++p;
        }
        if (p == start || (p == start + 1 && *start == '.')) return xc_error(ctx, "expected a value");
        if ((*p == 'e' || *p == 'E') && (((p[1] == '+' || p[1] == '-') && p[2] >= '0' && p[2] <= '9') || (p[1] >= '0' && p[1] <= '9'))) {
            is_float = 1;
            p += 2;
            while (*p >= '0' && *p <= '9') ++p;
        }
        if (ident_char((unsigned char)*p)) return xc_error(ctx, "invalid number");
        if (is_float) {
            char *text = (char *)xx_mem_alloc((size_t)(p - start) + 1);
            const char *end = NULL;
            double d;
            if (!text) return xc_error(ctx, "out of memory");
            memcpy(text, start, (size_t)(p - start));
            text[p - start] = 0;
            d = xx_rt_strtod(text, &end);
            xx_mem_free(text);
            v->type = V_FLOAT;
            memcpy(&v->bits, &d, sizeof(d));
            if (negative) v->bits |= UINT64_C(0x8000000000000000);
        } else {
            v->type = V_INT;
            v->negative = negative;
            v->digits = start;
            v->ndigits = (size_t)(p - start);
        }
        *ps = p;
        return 1;
    }
}

/* ---- integers ---- */

static int int_is_zero(const pk_value *v)
{
    size_t i;
    for (i = 0; i < v->ndigits; ++i)
        if (v->digits[i] != '0') return 0;
    return 1;
}

/* The value as uint64 magnitude; 0 when it does not fit. */
static int int_u64(const pk_value *v, uint64_t *out)
{
    uint64_t r = 0;
    size_t i;
    for (i = 0; i < v->ndigits; ++i) {
        uint32_t d = v->hex ? hexv((unsigned char)v->digits[i]) : (uint32_t)(v->digits[i] - '0');
        uint32_t base = v->hex ? 16u : 10u;
        if (r > (UINT64_MAX - d) / base) return 0;
        r = r * base + d;
    }
    *out = r;
    return 1;
}

static int int_range(xc_context *ctx, const pk_value *v, int64_t lo, uint64_t hi, uint64_t *out)
{
    uint64_t m;
    if (v->type == V_BOOL) {
        m = (uint64_t)v->boolean;
        if (m > hi) return xc_error(ctx, "value out of range");
        *out = m;
        return 1;
    }
    if (v->type != V_INT) return xc_error(ctx, "expected an integer");
    if (!int_u64(v, &m)) return xc_error(ctx, "value out of range");
    if (v->negative && m != 0) {
        if (lo >= 0 || m > (uint64_t)(-(lo + 1)) + 1u) return xc_error(ctx, "value out of range");
        *out = (uint64_t)0 - m;
        return 1;
    }
    if (m > hi) return xc_error(ctx, "value out of range");
    *out = m;
    return 1;
}

/* Normalized decimal text of a V_INT (hex is converted). */
static int int_decimal(xc_context *ctx, const pk_value *v, pk_out *o)
{
    size_t i, n;
    if (v->hex) {
        /* magnitude in base 1e9 limbs */
        uint32_t *w;
        size_t used = 0;
        char *digits;
        size_t nd = 0;
        /* n hex digits need n * log10(16) / 9 = 0.134 n limbs (n / 8 was too few past ~230 digits) */
        w = (uint32_t *)xx_mem_calloc(v->ndigits / 7 + 2, sizeof(uint32_t));
        if (!w) return xc_error(ctx, "out of memory");
        for (i = 0; i < v->ndigits; ++i) {
            uint64_t carry = hexv((unsigned char)v->digits[i]);
            size_t k;
            for (k = 0; k < used; ++k) {
                uint64_t cur = (uint64_t)w[k] * 16u + carry;
                w[k] = (uint32_t)(cur % 1000000000u);
                carry = cur / 1000000000u;
            }
            if (carry) w[used++] = (uint32_t)carry;
        }
        digits = (char *)xx_mem_alloc(used * 9u + 2u);
        if (!digits) {
            xx_mem_free(w);
            return xc_error(ctx, "out of memory");
        }
        for (i = 0; i < used; ++i) {
            uint32_t x = w[i];
            int k;
            for (k = 0; k < 9; ++k) {
                digits[nd++] = (char)('0' + x % 10u);
                x /= 10u;
            }
        }
        while (nd > 0 && digits[nd - 1] == '0') --nd;
        if (nd == 0) out8(o, '0');
        else {
            if (v->negative) out8(o, '-');
            while (nd > 0) out8(o, (uint8_t)digits[--nd]);
        }
        xx_mem_free(digits);
        xx_mem_free(w);
        return 1;
    }
    for (i = 0; i < v->ndigits && v->digits[i] == '0'; ++i) {
    }
    n = v->ndigits - i;
    if (n == 0) {
        out8(o, '0');
        return 1;
    }
    if (v->negative) out8(o, '-');
    out_bytes(o, v->digits + i, n);
    return 1;
}

/* Minimal little-endian two's complement of a V_INT (LONG1, LONG4). */
static int int_twos(xc_context *ctx, const pk_value *v, pk_out *o)
{
    uint32_t *w;
    size_t cap = v->hex ? v->ndigits / 8 + 2 : v->ndigits / 9 + 2, used = 0, i, nbytes;
    uint8_t *b;
    w = (uint32_t *)xx_mem_calloc(cap, sizeof(uint32_t));
    if (!w) return xc_error(ctx, "out of memory");
    for (i = 0; i < v->ndigits; ++i) {
        uint64_t carry = v->hex ? hexv((unsigned char)v->digits[i]) : (uint32_t)(v->digits[i] - '0');
        uint32_t base = v->hex ? 16u : 10u;
        size_t k;
        for (k = 0; k < used; ++k) {
            uint64_t cur = (uint64_t)w[k] * base + carry;
            w[k] = (uint32_t)cur;
            carry = cur >> 32;
        }
        if (carry) w[used++] = (uint32_t)carry;
    }
    if (used == 0) {
        xx_mem_free(w);
        return 1; /* 0: no bytes */
    }
    nbytes = used * 4u + 1u;
    b = (uint8_t *)xx_mem_alloc(nbytes);
    if (!b) {
        xx_mem_free(w);
        return xc_error(ctx, "out of memory");
    }
    for (i = 0; i < nbytes; ++i) b[i] = i / 4 < used ? (uint8_t)(w[i / 4] >> (8 * (i % 4))) : 0;
    if (v->negative) {
        unsigned carry = 1;
        for (i = 0; i < nbytes; ++i) {
            unsigned x = (unsigned)(uint8_t)~b[i] + carry;
            b[i] = (uint8_t)x;
            carry = x >> 8;
        }
        while (nbytes > 1 && b[nbytes - 1] == 0xFF && (b[nbytes - 2] & 0x80)) --nbytes;
    } else {
        while (nbytes > 1 && b[nbytes - 1] == 0x00 && !(b[nbytes - 2] & 0x80)) --nbytes;
    }
    out_bytes(o, b, nbytes);
    xx_mem_free(b);
    xx_mem_free(w);
    return 1;
}

/* ---- strings ---- */

static int need_str(xc_context *ctx, const pk_value *v, int allow_bytes)
{
    if (v->type == V_STR || (allow_bytes && v->type == V_BYTES)) return 1;
    return xc_error(ctx, allow_bytes ? "expected a string" : "expected a str literal");
}

static int need_bytes(xc_context *ctx, const pk_value *v)
{
    return v->type == V_BYTES ? 1 : xc_error(ctx, "expected a bytes literal (b'...')");
}

static int latin1(xc_context *ctx, const pk_value *v, pk_out *o)
{
    size_t i;
    for (i = 0; i < v->len; ++i) {
        if (v->cp[i] > 0xFF) return xc_error(ctx, "character above U+00FF in a Latin-1 string");
        out8(o, v->cp[i]);
    }
    return 1;
}

static int utf8(xc_context *ctx, const pk_value *v, pk_out *o, int surrogates)
{
    size_t i;
    for (i = 0; i < v->len; ++i) {
        if (!surrogates && v->cp[i] >= 0xD800 && v->cp[i] <= 0xDFFF) return xc_error(ctx, "surrogate in a name");
        out_utf8(o, v->cp[i]);
    }
    return 1;
}

/* GLOBAL / INST / PERSID: UTF-8, then backslash and newline escaped */
static int name_line(xc_context *ctx, const pk_value *v, pk_out *o, size_t from, size_t to)
{
    size_t i;
    for (i = from; i < to; ++i) {
        uint32_t c = v->cp[i];
        if (c >= 0xD800 && c <= 0xDFFF) return xc_error(ctx, "surrogate in a name");
        if (c == '\\') out_str(o, "\\\\");
        else if (c == '\n') out_str(o, "\\n");
        else out_utf8(o, c);
    }
    out8(o, '\n');
    return 1;
}

/* UNICODE: pickle's protocol 0 writer */
static void unicode_line(const pk_value *v, pk_out *o)
{
    size_t i;
    for (i = 0; i < v->len; ++i) {
        uint32_t c = v->cp[i];
        if (c == '\\' || c == 0 || c == '\n' || c == '\r' || c == 0x1A) {
            out_str(o, "\\u");
            out_hex(o, c, 4);
        } else if (c < 0x100) out8(o, c);
        else if (c < 0x10000) {
            out_str(o, "\\u");
            out_hex(o, c, 4);
        } else {
            out_str(o, "\\U");
            out_hex(o, c, 8);
        }
    }
    out8(o, '\n');
}

/* The value text of the first operand of code (as xxbyte prints it). */
static int value_text(uint32_t mode, const uint8_t *code, size_t n, char *text, size_t cap)
{
    xxbyte_instruction insn;
    const char *sp;
    if (xxbyte_decode(XXBYTE_FAMILY_PICKLE, mode, code, n, 0, &insn) != XXBYTE_STATUS_OK) return 0;
    if (xxbyte_format(&insn, 0, text, cap) == 0) return 0;
    sp = strchr(text, ' ');
    if (!sp) return 0;
    memmove(text, sp + 1, strlen(sp + 1) + 1);
    return 1;
}

/* ---- statement ---- */

int xc_pickle_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid pickle mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_PICKLE, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid pickle protocol");
}

#define MAX_VALUES 3

/* The canonical argument of op for values[] (no raw). */
static int encode_value(xc_context *ctx, uint32_t mode, uint8_t op, xxbyte_pickle_arg arg, pk_value *values, int count, pk_out *o)
{
    uint64_t u = 0;
    int need = (arg == XXBYTE_PICKLE_ARG_NONE) ? 0 : (arg == XXBYTE_PICKLE_ARG_STRINGNL_NOESCAPE_PAIR ? 2 : 1);
    pk_value *v = &values[0];
    /* GLOBAL 'module name' as pickletools prints it */
    if (need == 2 && count == 1 && v->type == V_STR) {
        size_t i;
        for (i = 0; i < v->len && v->cp[i] != ' '; ++i) {
        }
        if (i == v->len) return xc_error(ctx, "%s needs a module and a name", xxbyte_pickle_opcode_name(op));
        out8(o, op);
        if (!name_line(ctx, v, o, 0, i)) return 0;
        return name_line(ctx, v, o, i + 1, v->len);
    }
    if (count != need) return xc_error(ctx, "%s takes %d operand%s", xxbyte_pickle_opcode_name(op), need, need == 1 ? "" : "s");
    out8(o, op);
    switch (arg) {
        case XXBYTE_PICKLE_ARG_NONE: return 1;
        case XXBYTE_PICKLE_ARG_UINT1:
            if (!int_range(ctx, v, 0, 0xFF, &u)) return 0;
            out_le(o, u, 1);
            return 1;
        case XXBYTE_PICKLE_ARG_UINT2:
            if (!int_range(ctx, v, 0, 0xFFFF, &u)) return 0;
            out_le(o, u, 2);
            return 1;
        case XXBYTE_PICKLE_ARG_UINT4:
            if (!int_range(ctx, v, 0, 0xFFFFFFFFu, &u)) return 0;
            out_le(o, u, 4);
            return 1;
        case XXBYTE_PICKLE_ARG_INT4:
            if (!int_range(ctx, v, INT32_MIN, INT32_MAX, &u)) return 0;
            out_le(o, u, 4);
            return 1;
        case XXBYTE_PICKLE_ARG_UINT8:
            if (!int_range(ctx, v, 0, UINT64_MAX, &u)) return 0;
            out_le(o, u, 8);
            return 1;
        case XXBYTE_PICKLE_ARG_DECIMALNL_SHORT:
        case XXBYTE_PICKLE_ARG_DECIMALNL_LONG:
            if (v->type == V_BOOL && arg == XXBYTE_PICKLE_ARG_DECIMALNL_SHORT) out_str(o, v->boolean ? "01" : "00");
            else if (v->type == V_BOOL) out8(o, v->boolean ? '1' : '0');
            else if (v->type != V_INT) return xc_error(ctx, "expected an integer");
            else if (!int_decimal(ctx, v, o)) return 0;
            if (arg == XXBYTE_PICKLE_ARG_DECIMALNL_LONG) out8(o, 'L');
            out8(o, '\n');
            return 1;
        case XXBYTE_PICKLE_ARG_FLOATNL:
        case XXBYTE_PICKLE_ARG_FLOAT8: {
            uint64_t bits;
            unsigned i;
            if (v->type == V_INT) {
                char text[512];
                if (v->hex || v->ndigits > 400) return xc_error(ctx, "expected a float");
                memcpy(text, v->digits, v->ndigits);
                text[v->ndigits] = 0;
                {
                    double d = xx_rt_strtod(text, NULL);
                    memcpy(&bits, &d, sizeof(d));
                }
                if (v->negative) bits |= UINT64_C(0x8000000000000000);
            } else if (v->type == V_FLOAT) bits = v->bits;
            else return xc_error(ctx, "expected a float");
            if (arg == XXBYTE_PICKLE_ARG_FLOAT8) {
                for (i = 0; i < 8; ++i) out8(o, (uint32_t)(bits >> (56 - 8 * i)));
                return 1;
            }
            {
                /* repr(): what xxbyte prints for the BINFLOAT of the value */
                uint8_t g[9];
                char text[64];
                g[0] = 'G';
                for (i = 0; i < 8; ++i) g[1 + i] = (uint8_t)(bits >> (56 - 8 * i));
                if (!value_text(5, g, 9, text, sizeof(text))) return xc_error(ctx, "internal: BINFLOAT does not decode");
                out_str(o, text);
                out8(o, '\n');
            }
            return 1;
        }
        case XXBYTE_PICKLE_ARG_STRINGNL: {
            /* the ascii() literal: what xxbyte prints for its BINSTRING */
            pk_out b;
            char *text;
            int ok;
            size_t cap;
            memset(&b, 0, sizeof(b));
            if (!need_str(ctx, v, 1)) return 0;
            out8(&b, 'T');
            out_le(&b, v->len, 4);
            if (!latin1(ctx, v, &b) || b.oom) {
                xx_mem_free(b.p);
                return b.oom ? xc_error(ctx, "out of memory") : 0;
            }
            cap = v->len * 4u + 16u;
            text = (char *)xx_mem_alloc(cap);
            ok = text && value_text(mode < 1 ? 1 : mode, b.p, b.n, text, cap);
            xx_mem_free(b.p);
            if (!ok) {
                xx_mem_free(text);
                return xc_error(ctx, "internal: BINSTRING does not decode");
            }
            out_str(o, text);
            out8(o, '\n');
            xx_mem_free(text);
            return 1;
        }
        case XXBYTE_PICKLE_ARG_STRINGNL_NOESCAPE:
            if (!need_str(ctx, v, 0)) return 0;
            return name_line(ctx, v, o, 0, v->len);
        case XXBYTE_PICKLE_ARG_STRINGNL_NOESCAPE_PAIR:
            if (!need_str(ctx, &values[0], 0) || !need_str(ctx, &values[1], 0)) return 0;
            return name_line(ctx, &values[0], o, 0, values[0].len) && name_line(ctx, &values[1], o, 0, values[1].len);
        case XXBYTE_PICKLE_ARG_UNICODESTRINGNL:
            if (!need_str(ctx, v, 0)) return 0;
            unicode_line(v, o);
            return 1;
        case XXBYTE_PICKLE_ARG_STRING1:
        case XXBYTE_PICKLE_ARG_STRING4: {
            pk_out b;
            memset(&b, 0, sizeof(b));
            if (!need_str(ctx, v, 1)) return 0;
            if (!latin1(ctx, v, &b)) {
                xx_mem_free(b.p);
                return 0;
            }
            if (arg == XXBYTE_PICKLE_ARG_STRING1 && b.n > 0xFF) {
                xx_mem_free(b.p);
                return xc_error(ctx, "SHORT_BINSTRING holds at most 255 bytes");
            }
            if (b.n > 0x7FFFFFFFu) {
                xx_mem_free(b.p);
                return xc_error(ctx, "string too long");
            }
            out_le(o, b.n, arg == XXBYTE_PICKLE_ARG_STRING1 ? 1 : 4);
            out_bytes(o, b.p, b.n);
            xx_mem_free(b.p);
            return 1;
        }
        case XXBYTE_PICKLE_ARG_BYTES1:
        case XXBYTE_PICKLE_ARG_BYTES4:
        case XXBYTE_PICKLE_ARG_BYTES8:
        case XXBYTE_PICKLE_ARG_BYTEARRAY8: {
            unsigned w = arg == XXBYTE_PICKLE_ARG_BYTES1 ? 1 : arg == XXBYTE_PICKLE_ARG_BYTES4 ? 4 : 8;
            size_t i;
            if (!need_bytes(ctx, v)) return 0;
            if ((w == 1 && v->len > 0xFF) || (w == 4 && v->len > 0xFFFFFFFFu)) return xc_error(ctx, "too many bytes for %s", xxbyte_pickle_opcode_name(op));
            out_le(o, v->len, w);
            for (i = 0; i < v->len; ++i) out8(o, v->cp[i]);
            return 1;
        }
        case XXBYTE_PICKLE_ARG_UNICODESTRING1:
        case XXBYTE_PICKLE_ARG_UNICODESTRING4:
        case XXBYTE_PICKLE_ARG_UNICODESTRING8: {
            pk_out b;
            unsigned w = arg == XXBYTE_PICKLE_ARG_UNICODESTRING1 ? 1 : arg == XXBYTE_PICKLE_ARG_UNICODESTRING4 ? 4 : 8;
            memset(&b, 0, sizeof(b));
            if (!need_str(ctx, v, 0)) return 0;
            utf8(ctx, v, &b, 1);
            if ((w == 1 && b.n > 0xFF) || (w == 4 && b.n > 0xFFFFFFFFu)) {
                xx_mem_free(b.p);
                return xc_error(ctx, "string too long for %s", xxbyte_pickle_opcode_name(op));
            }
            out_le(o, b.n, w);
            out_bytes(o, b.p, b.n);
            xx_mem_free(b.p);
            return 1;
        }
        case XXBYTE_PICKLE_ARG_LONG1:
        case XXBYTE_PICKLE_ARG_LONG4: {
            pk_out b;
            memset(&b, 0, sizeof(b));
            if (v->type == V_BOOL) {
                if (v->boolean) out8(&b, 1);
            } else if (v->type != V_INT) return xc_error(ctx, "expected an integer");
            else if (!int_is_zero(v) && !int_twos(ctx, v, &b)) return 0;
            if ((arg == XXBYTE_PICKLE_ARG_LONG1 && b.n > 0xFF) || b.n > 0x7FFFFFFFu) {
                xx_mem_free(b.p);
                return xc_error(ctx, "integer too large for %s", xxbyte_pickle_opcode_name(op));
            }
            out_le(o, b.n, arg == XXBYTE_PICKLE_ARG_LONG1 ? 1 : 4);
            out_bytes(o, b.p, b.n);
            xx_mem_free(b.p);
            return 1;
        }
    }
    return xc_error(ctx, "internal: unknown argument kind");
}

/* The argument with the exact bytes of raw. */
static int encode_raw(xc_context *ctx, uint8_t op, xxbyte_pickle_arg arg, const pk_value *raw, pk_out *o)
{
    size_t i;
    out8(o, op);
    switch (arg) {
        case XXBYTE_PICKLE_ARG_DECIMALNL_SHORT:
        case XXBYTE_PICKLE_ARG_DECIMALNL_LONG:
        case XXBYTE_PICKLE_ARG_FLOATNL:
        case XXBYTE_PICKLE_ARG_STRINGNL:
        case XXBYTE_PICKLE_ARG_STRINGNL_NOESCAPE:
        case XXBYTE_PICKLE_ARG_STRINGNL_NOESCAPE_PAIR:
        case XXBYTE_PICKLE_ARG_UNICODESTRINGNL: {
            size_t lines = 0;
            for (i = 0; i < raw->len; ++i)
                if (raw->cp[i] == '\n') ++lines;
            if (lines != (arg == XXBYTE_PICKLE_ARG_STRINGNL_NOESCAPE_PAIR ? 1u : 0u))
                return xc_error(ctx, arg == XXBYTE_PICKLE_ARG_STRINGNL_NOESCAPE_PAIR ? "raw= of GLOBAL/INST holds two lines" : "raw= is one line");
            for (i = 0; i < raw->len; ++i) out8(o, raw->cp[i]);
            out8(o, '\n');
            return 1;
        }
        case XXBYTE_PICKLE_ARG_FLOAT8:
            if (raw->len != 8) return xc_error(ctx, "raw= of BINFLOAT is 8 bytes");
            for (i = 0; i < 8; ++i) out8(o, raw->cp[i]);
            return 1;
        case XXBYTE_PICKLE_ARG_LONG1:
        case XXBYTE_PICKLE_ARG_LONG4:
            if ((arg == XXBYTE_PICKLE_ARG_LONG1 && raw->len > 0xFF) || raw->len > 0x7FFFFFFFu) return xc_error(ctx, "raw= too long");
            out_le(o, raw->len, arg == XXBYTE_PICKLE_ARG_LONG1 ? 1 : 4);
            for (i = 0; i < raw->len; ++i) out8(o, raw->cp[i]);
            return 1;
        default: return xc_error(ctx, "%s takes no raw=", xxbyte_pickle_opcode_name(op));
    }
}

/* text of the decoded instruction without its raw= operand */
static char *plain_text(uint32_t mode, const uint8_t *p, size_t n, int *had_raw)
{
    xxbyte_instruction insn;
    size_t len;
    char *text;
    if (xxbyte_decode(XXBYTE_FAMILY_PICKLE, mode, p, n, 0, &insn) != XXBYTE_STATUS_OK || insn.size != n) return NULL;
    *had_raw = insn.operand_count > 0 && insn.operands[insn.operand_count - 1].type == XXBYTE_OPERAND_BYTES &&
               insn.operands[insn.operand_count - 1].kind == XXBYTE_PICKLE_TEXT_RAW;
    if (*had_raw) --insn.operand_count;
    len = xxbyte_format(&insn, 0, NULL, 0);
    if (len == 0) return NULL;
    text = (char *)xx_mem_alloc(len + 1);
    if (text && xxbyte_format(&insn, 0, text, len + 1) == 0) {
        xx_mem_free(text);
        return NULL;
    }
    return text;
}

int xc_encode_pickle(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu, proto = 0;
    int32_t op = xxbyte_pickle_opcode_from_name(name);
    xxbyte_pickle_arg arg = XXBYTE_PICKLE_ARG_NONE;
    pk_value values[MAX_VALUES], raw;
    int count = 0, have_raw = 0, ok = 0, i;
    const char *s = text;
    pk_out o;
    memset(&o, 0, sizeof(o));
    memset(values, 0, sizeof(values));
    memset(&raw, 0, sizeof(raw));
    if (op < 0) return xc_error(ctx, "unknown pickle opcode '%s'", name);
    xxbyte_pickle_opcode_info((uint32_t)op, &arg, &proto);
    if (proto > mode) return xc_error(ctx, "%s needs protocol %u", xxbyte_pickle_opcode_name((uint32_t)op), (unsigned)proto);
    s = skip_ws(s);
    while (*s) {
        if (strncmp(s, "raw", 3) == 0 && skip_ws(s + 3)[0] == '=') {
            s = skip_ws(skip_ws(s + 3) + 1);
            if (have_raw || !parse_value(ctx, &s, &raw)) goto done;
            if (raw.type != V_BYTES) {
                xc_error(ctx, "raw= takes a bytes literal");
                goto done;
            }
            have_raw = 1;
        } else {
            if (have_raw) {
                xc_error(ctx, "raw= is the last operand");
                goto done;
            }
            if (count == MAX_VALUES) {
                xc_error(ctx, "too many operands");
                goto done;
            }
            if (!parse_value(ctx, &s, &values[count])) goto done;
            ++count;
        }
        s = skip_ws(s);
        if (*s == ',') {
            s = skip_ws(s + 1);
            if (!*s) {
                xc_error(ctx, "operand expected after ','");
                goto done;
            }
        } else if (*s) {
            xc_error(ctx, "unexpected '%c'", *s);
            goto done;
        }
    }
    if (!encode_value(ctx, mode, (uint8_t)op, arg, values, count, &o)) goto done;
    if (o.oom) {
        xc_error(ctx, "out of memory");
        goto done;
    }
    if (have_raw) {
        pk_out r;
        char *want, *got;
        int raw_flag = 0, canonical_raw = 0;
        memset(&r, 0, sizeof(r));
        if (!encode_raw(ctx, (uint8_t)op, arg, &raw, &r) || r.oom) {
            if (r.oom) xc_error(ctx, "out of memory");
            xx_mem_free(r.p);
            goto done;
        }
        want = plain_text(mode, o.p, o.n, &canonical_raw);
        got = plain_text(mode, r.p, r.n, &raw_flag);
        if (!want || canonical_raw) {
            xc_error(ctx, "internal: canonical %s does not decode", name);
        } else if (!got) {
            xc_error(ctx, "raw= does not decode as %s", name);
        } else if (strcmp(want, got) != 0) {
            xc_error(ctx, "raw= reads as '%s', not '%s'", got, want);
        } else {
            xx_mem_free(o.p);
            o = r;
            r.p = NULL;
            ok = 1;
        }
        xx_mem_free(want);
        xx_mem_free(got);
        xx_mem_free(r.p);
        if (!ok) goto done;
        ok = 0;
    } else {
        int raw_flag = 0;
        char *t = plain_text(mode, o.p, o.n, &raw_flag);
        if (!t || raw_flag) {
            xx_mem_free(t);
            if (!t) xc_error(ctx, "%s: the value does not encode (it does not decode again)", name);
            else xc_error(ctx, "internal: %s does not encode canonically", name);
            goto done;
        }
        xx_mem_free(t);
    }
    *bytes = o.p;
    *size = o.n;
    o.p = NULL;
    ok = 1;
done:
    for (i = 0; i < MAX_VALUES; ++i) value_free(&values[i]);
    value_free(&raw);
    xx_mem_free(o.p);
    return ok;
}

#else
int xc_pickle_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "pickle support is disabled");
}

int xc_encode_pickle(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "pickle support is disabled");
}
#endif
