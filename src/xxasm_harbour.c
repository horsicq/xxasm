/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Harbour p-code assembler (processor "harbour", XXASM_PROCESSOR_HARBOUR).
 * Opcodes and operand shapes come from xxbyte (xxbyte_harbour_opcode_from_name,
 * xxbyte_harbour_opcode_operands), and every instruction is checked by
 * decoding it again with xxbyte.
 *
 * Syntax: what xxbyte prints, one p-code per line (docs/harbour.md):
 *   frame 3, 0              pushlocalnear -1        pushfuncsym 12
 *   jumpfalsenear L1        jump 0x0120             seqbegin recover
 *   pushbyte -5             pushdouble 1.5, 10, 1   pushlonglong 5000000000
 *   pushdate 0d20240101     pushtimestamp t"2024-01-02 10:20:30.400"
 *   pushstrshort "a\"b\x01" pushstr "text", 0x41    pushstrhidden 1, "plain"
 *   pushstrhidden 2, x"9B9A" pushblock blockend, 2, [4, 5]
 *   threadstatics [1, 3]    localname 1, "X"        modulename "t.prg:MAIN"
 *   switch 2 [pushlong 1: jumpnear case1] [pushnil: jump other]
 * Jump targets and block ends are absolute addresses (expressions and
 * labels allowed); offsets are taken from the opcode byte. Strings are
 * bytes: \\, \", \xNN (and \n \r \t \0); pushstr* add the terminating NUL
 * unless a second operand gives the last byte.
 */
#include "xxasm_internal.h"
#include "xxasm_float.h"
#if XXASM_USE_HARBOUR
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_harbour.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define HB_MAX_BYTES (64u * 1024u * 1024u)

typedef struct hb_out {
    uint8_t *p;
    size_t n, cap;
    int oom;
} hb_out;

static void out_bytes(hb_out *o, const void *data, size_t n)
{
    if (o->oom || n == 0) return;
    if (o->n + n > HB_MAX_BYTES) {
        o->oom = 2;
        return;
    }
    if (o->n + n > o->cap) {
        size_t cap = o->cap ? o->cap : 64;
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

static void out_le(hb_out *o, uint64_t v, unsigned n)
{
    uint8_t b[8];
    unsigned i;
    for (i = 0; i < n; ++i) b[i] = (uint8_t)(v >> (8 * i));
    out_bytes(o, b, n);
}

static void patch_le(hb_out *o, size_t at, uint64_t v, unsigned n)
{
    unsigned i;
    if (o->oom || at + n > o->n) return;
    for (i = 0; i < n; ++i) o->p[at + i] = (uint8_t)(v >> (8 * i));
}

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

/* ---- operands ---- */

/* Integer expression in [lo, hi]; with labels not yet known (first pass) the value is 0. */
static int num(xc_context *ctx, const char *s, int64_t lo, int64_t hi, int64_t *v, const char *what)
{
    uint64_t u;
    if (!s || !*s) return xc_error(ctx, "missing %s", what);
    if (!xc_eval(ctx, s, &u)) return 0;
    if (!ctx->final && ctx->unresolved) {
        *v = 0;
        return 1;
    }
    *v = (int64_t)u;
    if (*v < lo || *v > hi) return xc_error(ctx, "%s out of range: %s", what, s);
    return 1;
}

static int hexdigit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* "..." at s: the bytes into o. Returns the text after the closing quote, NULL on error. */
static const char *string_lit(xc_context *ctx, const char *s, hb_out *o)
{
    if (*s != '"') {
        xc_error(ctx, "expected a string");
        return NULL;
    }
    for (++s; *s && *s != '"'; ++s) {
        uint8_t c = (uint8_t)*s;
        if (c == '\\') {
            char e = *++s;
            int h1, h2;
            switch (e) {
                case '\\': c = '\\'; break;
                case '"': c = '"'; break;
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case '0': c = 0; break;
                case 'x':
                    h1 = hexdigit(s[1]);
                    h2 = h1 < 0 ? -1 : hexdigit(s[2]);
                    if (h2 < 0) {
                        xc_error(ctx, "bad \\x escape");
                        return NULL;
                    }
                    c = (uint8_t)(h1 * 16 + h2);
                    s += 2;
                    break;
                default: xc_error(ctx, "bad escape \\%c", e ? e : '0'); return NULL;
            }
        }
        out_bytes(o, &c, 1);
    }
    if (*s != '"') {
        xc_error(ctx, "unterminated string");
        return NULL;
    }
    return s + 1;
}

static int at_end(const char *s)
{
    while (isspace((unsigned char)*s)) ++s;
    return *s == 0;
}

/* Splits text at top-level commas into parts (at most cap). */
static int split(xc_context *ctx, char *text, char **parts, size_t cap, size_t *count)
{
    int n;
    text = xc_trim(text);
    if (!*text) {
        *count = 0;
        return 1;
    }
    n = xc_split(text, parts, cap);
    if (n < 0) return xc_error(ctx, "malformed operands");
    *count = (size_t)n;
    return 1;
}

/* [a, b, c]: u16 values into o; *n their count. */
static int list16(xc_context *ctx, char *s, hb_out *o, uint32_t *n)
{
    char *end, *p = s;
    *n = 0;
    p = xc_trim(p);
    if (*p != '[') return xc_error(ctx, "expected [list]");
    end = p + strlen(p) - 1;
    if (*end != ']') return xc_error(ctx, "expected [list]");
    *end = 0;
    ++p;
    /* long lists: walk the commas */
    while (p && *xc_trim(p)) {
        char *comma = strchr(p, ',');
        int64_t v = 0;
        if (comma) *comma = 0;
        if (!num(ctx, xc_trim(p), 0, 65535, &v, "index")) return 0;
        out_le(o, (uint64_t)v, 2);
        ++*n;
        if (*n > 65535) return xc_error(ctx, "list too long");
        p = comma ? comma + 1 : NULL;
    }
    return 1;
}

/* Gregorian date -> Julian day number. */
static int jdn_from_civil(uint32_t y, uint32_t m, uint32_t d, uint32_t *jdn)
{
    static const uint8_t mdays[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int64_t a, yy, mm;
    if (y < 1 || y > 9999 || m < 1 || m > 12 || d < 1 || d > mdays[m - 1]) return 0;
    if (m == 2 && d == 29 && !((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 0;
    a = (14 - (int64_t)m) / 12;
    yy = (int64_t)y + 4800 - a;
    mm = (int64_t)m + 12 * a - 3;
    *jdn = (uint32_t)((int64_t)d + (153 * mm + 2) / 5 + 365 * yy + yy / 4 - yy / 100 + yy / 400 - 32045);
    return 1;
}

static int digits(const char *s, int n, uint32_t *v)
{
    int i;
    *v = 0;
    for (i = 0; i < n; ++i) {
        if (!isdigit((unsigned char)s[i])) return 0;
        *v = *v * 10u + (uint32_t)(s[i] - '0');
    }
    return 1;
}

static int date_lit(xc_context *ctx, const char *s, uint32_t *jdn)
{
    uint32_t y, m, d;
    int64_t v = 0;
    if (s[0] == '0' && (s[1] == 'd' || s[1] == 'D')) {
        if (strlen(s) != 10 || !digits(s + 2, 4, &y) || !digits(s + 6, 2, &m) || !digits(s + 8, 2, &d) || !jdn_from_civil(y, m, d, jdn))
            return xc_error(ctx, "bad date literal %s", s);
        return 1;
    }
    if (!num(ctx, s, 0, UINT32_MAX, &v, "Julian day")) return 0;
    *jdn = (uint32_t)v;
    return 1;
}

static int double_lit(xc_context *ctx, const char *s, uint64_t *bits)
{
    double d;
    char *end;
    if (!strncmp(s, "nan:", 4)) {
        int64_t v = 0;
        if (!num(ctx, s + 4, INT64_MIN, INT64_MAX, &v, "NaN bits")) return 0;
        *bits = (uint64_t)v;
        return 1;
    }
    if (ieq(s, "inf") || ieq(s, "+inf")) d = HUGE_VAL;
    else if (ieq(s, "-inf")) d = -HUGE_VAL;
    else {
        d = xc_strtod_c(s, &end);
        if (end == s || !at_end(end)) return xc_error(ctx, "bad number %s", s);
    }
    memcpy(bits, &d, sizeof(d));
    return 1;
}

/* ---- one instruction ---- */

static int encode(xc_context *ctx, const char *name, char *text, uint64_t pc, hb_out *o, int nested);

static int jump(xc_context *ctx, const char *s, uint64_t pc, unsigned width, hb_out *o)
{
    uint64_t t;
    int64_t rel, lim = (int64_t)1 << (8 * width - 1);
    if (!s || !*s) return xc_error(ctx, "missing jump target");
    if (!xc_eval(ctx, s, &t)) return 0;
    if (!ctx->final && ctx->unresolved) {
        out_le(o, 0, width);
        return 1;
    }
    rel = (int64_t)(t - pc);
    if (rel < -lim || rel >= lim) return xc_error(ctx, "jump target out of range for a %u-byte offset", width);
    out_le(o, (uint64_t)rel, width);
    return 1;
}

/* pushstr*: "text"[, 0xNN] */
static int str_operand(xc_context *ctx, char **parts, size_t count, unsigned width, hb_out *o)
{
    hb_out s;
    const char *rest;
    uint64_t limit = width == 1 ? 0xFFu : width == 2 ? 0xFFFFu : 0xFFFFFFu;
    int64_t last = 0;
    memset(&s, 0, sizeof(s));
    if (count < 1 || count > 2) return xc_error(ctx, "expected \"text\"[, last byte]");
    rest = string_lit(ctx, parts[0], &s);
    if (!rest || !at_end(rest)) {
        xx_mem_free(s.p);
        return rest ? xc_error(ctx, "junk after string") : 0;
    }
    if (count == 2 && (!num(ctx, parts[1], 1, 255, &last, "last byte"))) {
        xx_mem_free(s.p);
        return 0;
    }
    if (s.oom || s.n + 1u > limit) {
        xx_mem_free(s.p);
        return xc_error(ctx, s.oom == 1 ? "out of memory" : "string too long for this opcode");
    }
    out_le(o, s.n + 1u, width);
    out_bytes(o, s.p, s.n);
    out_le(o, (uint64_t)last, 1);
    xx_mem_free(s.p);
    return 1;
}

/* NUL-terminated name operand. */
static int name_operand(xc_context *ctx, const char *text, hb_out *o)
{
    hb_out s;
    const char *rest;
    memset(&s, 0, sizeof(s));
    rest = string_lit(ctx, text, &s);
    if (!rest || !at_end(rest) || memchr(s.p ? (const void *)s.p : (const void *)"", 0, s.n)) {
        xx_mem_free(s.p);
        return rest ? xc_error(ctx, "a name is one NUL-free string") : 0;
    }
    out_bytes(o, s.p, s.n);
    out_le(o, 0, 1);
    xx_mem_free(s.p);
    return 1;
}

/* switch N [push: jump] ... */
static int switch_operand(xc_context *ctx, char *text, uint64_t pc, hb_out *o)
{
    char *p = xc_trim(text), *q;
    int64_t n = 0;
    uint32_t cases = 0;
    q = p;
    while (*q && !isspace((unsigned char)*q) && *q != '[') ++q;
    {
        char save = *q;
        *q = 0;
        if (!num(ctx, p, 0, 65535, &n, "case count")) return 0;
        *q = save;
    }
    out_le(o, (uint64_t)n, 2);
    p = q;
    for (;;) {
        char *close, *colon, *m, *ops, quote = 0;
        while (isspace((unsigned char)*p)) ++p;
        if (!*p) break;
        if (*p != '[') return xc_error(ctx, "expected [push: jump] after the switch count");
        /* the matching ']' outside strings, and the ':' that ends the push */
        colon = NULL;
        for (close = p + 1; *close; ++close) {
            if (quote) {
                if (*close == '\\' && close[1]) ++close;
                else if (*close == '"') quote = 0;
            } else if (*close == '"') quote = '"';
            else if (*close == ':' && !colon) colon = close;
            else if (*close == ']') break;
        }
        if (*close != ']' || !colon) return xc_error(ctx, "malformed switch case");
        *close = 0;
        *colon = 0;
        /* push */
        m = xc_trim(p + 1);
        for (ops = m; *ops && !isspace((unsigned char)*ops); ++ops) {}
        if (*ops) *ops++ = 0;
        if (!encode(ctx, m, ops, pc + o->n, o, 1)) return 0;
        /* jump */
        m = xc_trim(colon + 1);
        for (ops = m; *ops && !isspace((unsigned char)*ops); ++ops) {}
        if (*ops) *ops++ = 0;
        if (!encode(ctx, m, ops, pc + o->n, o, 2)) return 0;
        ++cases;
        p = close + 1;
    }
    if (cases && cases != (uint64_t)n) return xc_error(ctx, "switch %lld lists %u cases", (long long)n, (unsigned)cases);
    return 1;
}

/* Appends one instruction to o; pc is the address of its opcode byte.
 * nested: 1 a switch case push, 2 a switch case jump. */
static int encode(xc_context *ctx, const char *name, char *text, uint64_t pc, hb_out *o, int nested)
{
    int32_t opcode = xxbyte_harbour_opcode_from_name(name);
    const char *shape;
    char *parts[8];
    size_t count = 0;
    int64_t a = 0, b = 0;

    if (opcode < 0) return xc_error(ctx, "unknown Harbour p-code '%s'", name);
    shape = xxbyte_harbour_opcode_operands((uint32_t)opcode);
    if (nested == 1 && !ieq(name, "pushlong") && !ieq(name, "pushlonglong") && !ieq(name, "pushstrshort") && !ieq(name, "pushstr") &&
        !ieq(name, "pushstrlarge") && !ieq(name, "pushnil"))
        return xc_error(ctx, "a switch case pushes a constant (pushlong, pushlonglong, pushstr*, pushnil)");
    if (nested == 2 && !ieq(name, "jumpnear") && !ieq(name, "jump") && !ieq(name, "jumpfar"))
        return xc_error(ctx, "a switch case ends with jumpnear, jump or jumpfar");
    out_le(o, (uint64_t)opcode, 1);
    if (!strcmp(shape, "switch")) return switch_operand(ctx, text, pc, o);
    if (!strcmp(shape, "threadstatics")) {
        uint32_t n;
        size_t at = o->n;
        out_le(o, 0, 2);
        if (!list16(ctx, text, o, &n)) return 0;
        patch_le(o, at, n, 2);
        return 1;
    }
    if (!strcmp(shape, "modulename")) return name_operand(ctx, xc_trim(text), o);
    if (!split(ctx, text, parts, 8, &count)) return 0;

#define NEED(k)                                                                                    \
    do {                                                                                           \
        if (count != (k)) return xc_error(ctx, "%s takes %u operand(s)", name, (unsigned)(k));     \
    } while (0)
    if (!*shape) {
        NEED(0);
        return 1;
    }
    if (!strcmp(shape, "u8")) {
        NEED(1);
        if (!num(ctx, parts[0], 0, 255, &a, "operand")) return 0;
        out_le(o, (uint64_t)a, 1);
    } else if (!strcmp(shape, "u16")) {
        NEED(1);
        if (!num(ctx, parts[0], 0, 65535, &a, "operand")) return 0;
        out_le(o, (uint64_t)a, 2);
    } else if (!strcmp(shape, "s8") || !strcmp(shape, "local8")) {
        NEED(1);
        if (!num(ctx, parts[0], -128, 127, &a, "operand")) return 0;
        out_le(o, (uint64_t)a, 1);
    } else if (!strcmp(shape, "s16") || !strcmp(shape, "local16")) {
        NEED(1);
        if (!num(ctx, parts[0], -32768, 32767, &a, "operand")) return 0;
        out_le(o, (uint64_t)a, 2);
    } else if (!strcmp(shape, "s32")) {
        NEED(1);
        if (!num(ctx, parts[0], INT32_MIN, INT32_MAX, &a, "operand")) return 0;
        out_le(o, (uint64_t)a, 4);
    } else if (!strcmp(shape, "s64")) {
        NEED(1);
        if (!num(ctx, parts[0], INT64_MIN, INT64_MAX, &a, "operand")) return 0;
        out_le(o, (uint64_t)a, 8);
    } else if (!strcmp(shape, "sym8")) {
        NEED(1);
        if (!num(ctx, parts[0], 0, 255, &a, "symbol")) return 0;
        out_le(o, (uint64_t)a, 1);
    } else if (!strcmp(shape, "sym16") || !strcmp(shape, "static16")) {
        NEED(1);
        if (!num(ctx, parts[0], 0, 65535, &a, "index")) return 0;
        out_le(o, (uint64_t)a, 2);
    } else if (!strncmp(shape, "jump", 4)) {
        NEED(1);
        return jump(ctx, parts[0], pc, shape[4] == '8' ? 1u : shape[5] == '6' ? 2u : 3u, o);
    } else if (!strcmp(shape, "frame") || !strcmp(shape, "enumstart")) {
        NEED(2);
        if (!num(ctx, parts[0], 0, 255, &a, "operand") || !num(ctx, parts[1], 0, 255, &b, "operand")) return 0;
        out_le(o, (uint64_t)a, 1);
        out_le(o, (uint64_t)b, 1);
    } else if (!strcmp(shape, "largeframe")) {
        NEED(2);
        if (!num(ctx, parts[0], 0, 65535, &a, "locals") || !num(ctx, parts[1], 0, 255, &b, "parameters")) return 0;
        out_le(o, (uint64_t)a, 2);
        out_le(o, (uint64_t)b, 1);
    } else if (!strcmp(shape, "parameter")) {
        NEED(2);
        if (!num(ctx, parts[0], 0, 65535, &a, "symbol") || !num(ctx, parts[1], 0, 255, &b, "parameter")) return 0;
        out_le(o, (uint64_t)a, 2);
        out_le(o, (uint64_t)b, 1);
    } else if (!strcmp(shape, "statics")) {
        NEED(2);
        if (!num(ctx, parts[0], 0, 65535, &a, "symbol") || !num(ctx, parts[1], 0, 65535, &b, "count")) return 0;
        out_le(o, (uint64_t)a, 2);
        out_le(o, (uint64_t)b, 2);
    } else if (!strcmp(shape, "localnearaddint") || !strcmp(shape, "localaddint")) {
        unsigned w = shape[5] == 'n' ? 1u : 2u;
        NEED(2);
        if (!num(ctx, parts[0], w == 1 ? -128 : -32768, w == 1 ? 127 : 32767, &a, "local") || !num(ctx, parts[1], -32768, 32767, &b, "addend")) return 0;
        out_le(o, (uint64_t)a, w);
        out_le(o, (uint64_t)b, 2);
    } else if (!strcmp(shape, "double")) {
        uint64_t bits = 0;
        NEED(3);
        if (!double_lit(ctx, parts[0], &bits) || !num(ctx, parts[1], 0, 255, &a, "width") || !num(ctx, parts[2], 0, 255, &b, "decimals")) return 0;
        out_le(o, bits, 8);
        out_le(o, (uint64_t)a, 1);
        out_le(o, (uint64_t)b, 1);
    } else if (!strcmp(shape, "date")) {
        uint32_t j;
        NEED(1);
        if (!date_lit(ctx, parts[0], &j)) return 0;
        out_le(o, j, 4);
    } else if (!strcmp(shape, "timestamp")) {
        uint32_t j = 0, ms = 0;
        if (count == 1 && parts[0][0] == 't' && parts[0][1] == '"') {
            const char *s = parts[0] + 2;
            uint32_t y, mo, d, h, mi, se, f;
            if (strlen(s) != 24 || s[23] != '"' || !digits(s, 4, &y) || s[4] != '-' || !digits(s + 5, 2, &mo) || s[7] != '-' || !digits(s + 8, 2, &d) ||
                s[10] != ' ' || !digits(s + 11, 2, &h) || s[13] != ':' || !digits(s + 14, 2, &mi) || s[16] != ':' || !digits(s + 17, 2, &se) ||
                s[19] != '.' || !digits(s + 20, 3, &f) || h > 23 || mi > 59 || se > 59 || !jdn_from_civil(y, mo, d, &j))
                return xc_error(ctx, "bad timestamp literal %s", parts[0]);
            ms = ((h * 60u + mi) * 60u + se) * 1000u + f;
        } else {
            NEED(2);
            if (!num(ctx, parts[0], 0, UINT32_MAX, &a, "Julian day") || !num(ctx, parts[1], 0, UINT32_MAX, &b, "milliseconds")) return 0;
            j = (uint32_t)a;
            ms = (uint32_t)b;
        }
        out_le(o, j, 4);
        out_le(o, ms, 4);
    } else if (!strcmp(shape, "str8") || !strcmp(shape, "str16") || !strcmp(shape, "str24")) {
        return str_operand(ctx, parts, count, shape[3] == '8' ? 1u : shape[3] == '1' ? 2u : 3u, o);
    } else if (!strcmp(shape, "strhidden")) {
        hb_out s;
        const char *rest;
        size_t i;
        NEED(2);
        if (!num(ctx, parts[0], 0, 255, &a, "type")) return 0;
        memset(&s, 0, sizeof(s));
        if (parts[1][0] == 'x' && parts[1][1] == '"') {
            const char *h = parts[1] + 2;
            while (hexdigit(h[0]) >= 0 && hexdigit(h[1]) >= 0) {
                uint8_t c = (uint8_t)(hexdigit(h[0]) * 16 + hexdigit(h[1]));
                out_bytes(&s, &c, 1);
                h += 2;
            }
            if (*h != '"' || !at_end(h + 1)) {
                xx_mem_free(s.p);
                return xc_error(ctx, "bad x\"HEX\" bytes");
            }
        } else {
            if (a != 1) return xc_error(ctx, "pushstrhidden type %lld takes x\"HEX\" bytes", (long long)a);
            rest = string_lit(ctx, parts[1], &s);
            if (!rest || !at_end(rest)) {
                xx_mem_free(s.p);
                return rest ? xc_error(ctx, "junk after string") : 0;
            }
            for (i = 0; i < s.n; ++i) s.p[i] ^= 0xF3u;
        }
        if (s.oom || s.n > 65535u) {
            xx_mem_free(s.p);
            return xc_error(ctx, "hidden string too long");
        }
        out_le(o, (uint64_t)a, 1);
        out_le(o, s.n, 2);
        out_bytes(o, s.p, s.n);
        xx_mem_free(s.p);
    } else if (!strcmp(shape, "block8")) {
        uint64_t end;
        NEED(1);
        if (!xc_eval(ctx, parts[0], &end)) return 0;
        if (!ctx->final && ctx->unresolved) end = pc + 3;
        if (end < pc + 3 || end - pc > 255) return xc_error(ctx, "pushblockshort end out of range");
        out_le(o, end - pc, 1);
    } else if (!strcmp(shape, "block16") || !strcmp(shape, "block24")) {
        unsigned w = shape[5] == '1' ? 2u : 3u;
        uint64_t end, header;
        uint32_t n;
        size_t at;
        NEED(3);
        if (!xc_eval(ctx, parts[0], &end)) return 0;
        if (!ctx->final && ctx->unresolved) end = 0;
        at = o->n;
        out_le(o, 0, w);
        if (!num(ctx, parts[1], 0, 65535, &a, "parameters")) return 0;
        out_le(o, (uint64_t)a, 2);
        out_le(o, 0, 2);
        if (!list16(ctx, parts[2], o, &n)) return 0;
        patch_le(o, at + w + 2u, n, 2);
        header = 1u + w + 4u + 2u * (uint64_t)n;
        if (!ctx->final && ctx->unresolved) end = pc + header + 1u;
        if (end < pc + header + 1u || end - pc > (w == 2 ? 0xFFFFu : 0xFFFFFFu)) return xc_error(ctx, "%s end out of range", name);
        patch_le(o, at, end - pc, w);
    } else if (!strcmp(shape, "localname")) {
        NEED(2);
        if (!num(ctx, parts[0], 0, 65535, &a, "local")) return 0;
        out_le(o, (uint64_t)a, 2);
        return name_operand(ctx, parts[1], o);
    } else if (!strcmp(shape, "staticname")) {
        NEED(3);
        if (!num(ctx, parts[0], 0, 255, &a, "scope") || !num(ctx, parts[1], 0, 65535, &b, "static")) return 0;
        out_le(o, (uint64_t)a, 1);
        out_le(o, (uint64_t)b, 2);
        return name_operand(ctx, parts[2], o);
    } else
        return xc_error(ctx, "internal: operand shape %s", shape);
    return 1;
#undef NEED
}

int xc_harbour_processor_valid(xc_context *ctx)
{
    if (ctx->mode != (ctx->processor & 0xFFFu) || xxbyte_check_mode(XXBYTE_FAMILY_HARBOUR, ctx->mode) != XXBYTE_STATUS_OK)
        return xc_error(ctx, "unsupported Harbour p-code mode");
    return 1;
}

int xc_encode_harbour(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    hb_out o;
    xxbyte_instruction insn;
    memset(&o, 0, sizeof(o));
    if (!encode(ctx, name, text, ctx->pc, &o, 0)) {
        xx_mem_free(o.p);
        return 0;
    }
    if (o.oom) {
        xx_mem_free(o.p);
        return xc_error(ctx, o.oom == 2 ? "instruction too long" : "out of memory");
    }
    /* the bytes must decode as one instruction of this mnemonic */
    if (xxbyte_decode(XXBYTE_FAMILY_HARBOUR, ctx->mode, o.p, o.n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != o.n || !insn.mnemonic ||
        !ieq(insn.mnemonic, name)) {
        if (ctx->final || !ctx->unresolved) {
            xx_mem_free(o.p);
            return xc_error(ctx, "internal: %s does not decode back as one instruction", name);
        }
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}

#else
int xc_harbour_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Harbour p-code support is disabled");
}

int xc_encode_harbour(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Harbour p-code support is disabled");
}
#endif
