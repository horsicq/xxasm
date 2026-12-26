/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. SPIR-V instruction assembler. The grammar is xxbyte's
 * (xxbyte_spirv_opcode_operands and friends), types and extended sets are
 * tracked with an xxbyte_spirv_context, and every assembled instruction is
 * checked by decoding it again with xxbyte.
 *
 * Syntax: spirv-dis / spirv-as text, one instruction per line.
 *   %5 = OpTypeInt 32 0               result ids before "=", operands after
 *   %uint = OpTypeInt 32 0            names: any %identifier
 *   OpStore %7 %8 Volatile|Aligned 4  enum and mask names, mask parameters
 *   %9 = OpConstant %uint 42          literals typed by the result type
 *   %10 = OpConstant %float 0x1.8p+0  floats: decimal or hexadecimal
 *   %11 = OpConstant %3 0x0000002a    an unknown type: raw hex words
 *   %12 = OpExtInst %v4 %1 FAbs %6    extended instructions by name
 *   %13 = OpSpecConstantOp %uint IAdd %7 %8
 *   OpName %main "a\"b"               strings; \x stands for x
 * Ids: "%<digits>" keeps its number; other names get ids in order of first
 * appearance, filling the gaps between the numbers the source uses
 * (spirv-as --preserve-numeric-ids). Numbers are decimal or 0x hex, with
 * an optional '-'. No module header is emitted: the output is the
 * instruction stream. Processor "spirv" writes little-endian words,
 * "spirv-be" big-endian ones. Strings are packed as spirv-dis prints them:
 * the first character in the low-order byte of the word. The exception is
 * an OpExtInstImport name in a big-endian module: spirv-dis matches it in
 * file byte order, so "spirv-be" writes it that way, and the name written
 * is the real one (spirv-dis prints such a name garbled, "LSLGdts.054.").
 */
#include "xxasm_internal.h"
#include "xxasm_float.h"
#if XXASM_USE_SPIRV
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_spirv.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct spv_name_entry {
    char *name; /* NULL = empty */
    uint32_t id;
} spv_name_entry;

typedef struct xc_spirv_state {
    xxbyte_spirv_context *types;
    spv_name_entry *names;
    uint32_t name_cap, name_count;
    uint32_t *prev; /* numeric ids of the previous pass, sorted */
    size_t prev_count;
    uint32_t *cur; /* numeric ids of this pass: hash set, 0 = free */
    size_t cur_count, cur_cap;
    uint32_t next; /* allocation cursor */
    int conflict;  /* this pass met a number it had given a name: not final */
} xc_spirv_state;

static void names_clear(xc_spirv_state *s)
{
    uint32_t i;
    for (i = 0; i < s->name_cap; ++i) xx_mem_free(s->names[i].name);
    xx_mem_free(s->names);
    s->names = NULL;
    s->name_cap = s->name_count = 0;
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

void xc_spirv_release(xc_context *ctx)
{
    xc_spirv_state *s = (xc_spirv_state *)ctx->spirv_state;
    if (!s) return;
    names_clear(s);
    xxbyte_spirv_context_destroy(s->types);
    xx_mem_free(s->prev);
    xx_mem_free(s->cur);
    xx_mem_free(s);
    ctx->spirv_state = NULL;
}

void xc_spirv_reset(xc_context *ctx)
{
    xc_spirv_state *s = (xc_spirv_state *)ctx->spirv_state;
    size_t i, n = 0;
    if (!s) return;
    /* the numbers this pass saw become the set the next pass fills around */
    xx_mem_free(s->prev);
    s->prev = NULL;
    s->prev_count = 0;
    if (s->cur_count) {
        s->prev = (uint32_t *)xx_mem_alloc(s->cur_count * sizeof(uint32_t));
        if (s->prev) {
            for (i = 0; i < s->cur_cap; ++i)
                if (s->cur[i]) s->prev[n++] = s->cur[i];
            qsort(s->prev, n, sizeof(uint32_t), cmp_u32);
            s->prev_count = n;
        }
    }
    xx_mem_free(s->cur);
    s->cur = NULL;
    s->cur_count = s->cur_cap = 0;
    names_clear(s);
    xxbyte_spirv_context_reset(s->types);
    s->next = 1;
    s->conflict = 0;
}

static xc_spirv_state *state_get(xc_context *ctx)
{
    xc_spirv_state *s = (xc_spirv_state *)ctx->spirv_state;
    if (s) return s;
    s = (xc_spirv_state *)xx_mem_alloc(sizeof(*s));
    if (!s) return NULL;
    memset(s, 0, sizeof(*s));
    s->types = xxbyte_spirv_context_create();
    if (!s->types) {
        xx_mem_free(s);
        return NULL;
    }
    s->next = 1;
    ctx->spirv_state = s;
    return s;
}

static uint32_t hash_name(const char *p, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; ++i) h = (h ^ (uint8_t)p[i]) * 16777619u;
    return h;
}

static int is_numeric(const char *p, size_t n)
{
    size_t i;
    if (!n || n > 10) return 0;
    for (i = 0; i < n; ++i)
        if (!isdigit((unsigned char)p[i])) return 0;
    return strtoull(p, NULL, 10) <= 0xFFFFFFFFull;
}

static int in_prev(const xc_spirv_state *s, uint32_t id)
{
    size_t lo = 0, hi = s->prev_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (s->prev[mid] == id) return 1;
        if (s->prev[mid] < id) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

static size_t cur_slot(const uint32_t *set, size_t cap, uint32_t id)
{
    size_t i = (size_t)((id * 2654435761u) & (uint32_t)(cap - 1));
    while (set[i] && set[i] != id) i = (i + 1) & (cap - 1);
    return i;
}

static int in_cur(const xc_spirv_state *s, uint32_t id)
{
    return s->cur_cap && s->cur[cur_slot(s->cur, s->cur_cap, id)] == id;
}

static int numeric_used(const xc_spirv_state *s, uint32_t id)
{
    return in_prev(s, id) || in_cur(s, id);
}

static int cur_add(xc_context *ctx, xc_spirv_state *s, uint32_t id)
{
    size_t i;
    if (!id || in_cur(s, id)) return 1;
    if ((s->cur_count + 1) * 2 > s->cur_cap) {
        size_t cap = s->cur_cap ? s->cur_cap * 2 : 256;
        uint32_t *g = (uint32_t *)xx_mem_alloc(cap * sizeof(uint32_t));
        if (!g) return xc_error(ctx, "out of memory");
        memset(g, 0, cap * sizeof(uint32_t));
        for (i = 0; i < s->cur_cap; ++i)
            if (s->cur[i]) g[cur_slot(g, cap, s->cur[i])] = s->cur[i];
        xx_mem_free(s->cur);
        s->cur = g;
        s->cur_cap = cap;
    }
    s->cur[cur_slot(s->cur, s->cur_cap, id)] = id;
    ++s->cur_count;
    return 1;
}

/* The id of "%name" (name without '%', n bytes). */
static int resolve_id(xc_context *ctx, xc_spirv_state *s, const char *p, size_t n, uint32_t *id)
{
    uint32_t h, i;
    if (!n) return xc_error(ctx, "empty id name");
    if (is_numeric(p, n)) {
        uint32_t v = (uint32_t)strtoull(p, NULL, 10);
        /* a name may already hold this number: this pass is not final
         * (the next one knows every number of the source) */
        if (!numeric_used(s, v) && v < s->next) s->conflict = 1;
        if (!cur_add(ctx, s, v)) return 0;
        *id = v;
        return 1;
    }
    h = hash_name(p, n);
    if (s->names) {
        for (i = h & (s->name_cap - 1);; i = (i + 1) & (s->name_cap - 1)) {
            if (!s->names[i].name) break;
            if (strlen(s->names[i].name) == n && !memcmp(s->names[i].name, p, n)) {
                *id = s->names[i].id;
                return 1;
            }
        }
    }
    if (!s->names || (s->name_count + 1) * 2 > s->name_cap) {
        uint32_t cap = s->name_cap ? s->name_cap * 2 : 256, k;
        spv_name_entry *g = (spv_name_entry *)xx_mem_alloc(cap * sizeof(*g));
        if (!g) return xc_error(ctx, "out of memory");
        memset(g, 0, cap * sizeof(*g));
        for (k = 0; k < s->name_cap; ++k) {
            if (!s->names[k].name) continue;
            for (i = hash_name(s->names[k].name, strlen(s->names[k].name)) & (cap - 1); g[i].name; i = (i + 1) & (cap - 1)) {
            }
            g[i] = s->names[k];
        }
        xx_mem_free(s->names);
        s->names = g;
        s->name_cap = cap;
    }
    while (numeric_used(s, s->next)) ++s->next;
    if (s->next == 0) return xc_error(ctx, "out of ids");
    for (i = h & (s->name_cap - 1); s->names[i].name; i = (i + 1) & (s->name_cap - 1)) {
    }
    s->names[i].name = (char *)xx_mem_alloc(n + 1);
    if (!s->names[i].name) return xc_error(ctx, "out of memory");
    memcpy(s->names[i].name, p, n);
    s->names[i].name[n] = 0;
    s->names[i].id = s->next++;
    ++s->name_count;
    *id = s->names[i].id;
    return 1;
}

/* ------------------------------------------------------------------ tokens */

typedef struct spv_tok {
    const char *p;
    size_t n;
    int quoted;
} spv_tok;

typedef struct spv_asm {
    xc_context *ctx;
    xc_spirv_state *s;
    spv_tok *toks;
    size_t count, at;
    uint32_t *w;
    size_t nw, capw;
    uint8_t *strword; /* 1 where w[i] holds string bytes */
    int big;
    uint32_t opcode;
    uint32_t result; /* 0 = none */
    int result_used;
    uint32_t rtype;
} spv_asm;

static int put(spv_asm *a, uint32_t v, int str)
{
    if (a->nw == a->capw) {
        size_t cap = a->capw ? a->capw * 2 : 32;
        uint32_t *g = (uint32_t *)xx_mem_alloc(cap * sizeof(uint32_t));
        uint8_t *f = (uint8_t *)xx_mem_alloc(cap);
        if (!g || !f) {
            xx_mem_free(g);
            xx_mem_free(f);
            return xc_error(a->ctx, "out of memory");
        }
        if (a->nw) {
            memcpy(g, a->w, a->nw * sizeof(uint32_t));
            memcpy(f, a->strword, a->nw);
        }
        xx_mem_free(a->w);
        xx_mem_free(a->strword);
        a->w = g;
        a->strword = f;
        a->capw = cap;
    }
    a->strword[a->nw] = (uint8_t)str;
    a->w[a->nw++] = v;
    return 1;
}

static int tokenize(xc_context *ctx, const char *text, spv_tok **out, size_t *count)
{
    size_t cap = 16, n = 0;
    spv_tok *t = (spv_tok *)xx_mem_alloc(cap * sizeof(*t));
    const char *p = text;
    if (!t) return xc_error(ctx, "out of memory");
    for (;;) {
        while (*p && isspace((unsigned char)*p)) ++p;
        if (!*p) break;
        if (n == cap) {
            spv_tok *g = (spv_tok *)xx_mem_alloc(cap * 2 * sizeof(*t));
            if (!g) {
                xx_mem_free(t);
                return xc_error(ctx, "out of memory");
            }
            memcpy(g, t, n * sizeof(*t));
            xx_mem_free(t);
            t = g;
            cap *= 2;
        }
        t[n].p = p;
        t[n].quoted = *p == '"';
        if (*p == '"') {
            ++p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) ++p;
                ++p;
            }
            if (*p != '"') {
                xx_mem_free(t);
                return xc_error(ctx, "unterminated string");
            }
            ++p;
        } else {
            while (*p && !isspace((unsigned char)*p)) ++p;
        }
        t[n].n = (size_t)(p - t[n].p);
        ++n;
    }
    *out = t;
    *count = n;
    return 1;
}

static const spv_tok *next_tok(spv_asm *a)
{
    return a->at < a->count ? &a->toks[a->at] : NULL;
}

/* ----------------------------------------------------------------- numbers */

/* An integer token: decimal or 0x hex, optional '-'; *neg set for '-'. */
static int parse_int(const spv_tok *t, uint64_t *v, int *neg)
{
    const char *p = t->p, *e = t->p + t->n;
    uint64_t x = 0;
    int base = 10, any = 0;
    *neg = 0;
    if (p < e && (*p == '-' || *p == '+')) {
        *neg = *p == '-';
        ++p;
    }
    if (e - p > 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }
    for (; p < e; ++p) {
        int d;
        if (isdigit((unsigned char)*p)) d = *p - '0';
        else if (base == 16 && isxdigit((unsigned char)*p)) d = tolower((unsigned char)*p) - 'a' + 10;
        else return 0;
        if (x > (UINT64_MAX - (uint64_t)d) / (uint64_t)base) return 0;
        x = x * (uint64_t)base + (uint64_t)d;
        any = 1;
    }
    if (*neg && x > (UINT64_C(1) << 63)) return 0; /* below INT64_MIN */
    *v = x;
    return any;
}

static int hex_digits_only(const spv_tok *t, size_t *digits)
{
    size_t i;
    if (t->n < 3 || t->p[0] != '0' || (t->p[1] != 'x' && t->p[1] != 'X')) return 0;
    for (i = 2; i < t->n; ++i)
        if (!isxdigit((unsigned char)t->p[i])) return 0;
    *digits = t->n - 2;
    return 1;
}

/* A hex float "[-]0x1.8p+3" / "0x0p+0": sign, significand bits (the
 * fraction aligned so that bit 63 is the units digit) and exponent. */
static int parse_hexfloat(const spv_tok *t, int *neg, uint64_t *sig, int *exp)
{
    const char *p = t->p, *e = t->p + t->n;
    uint64_t m = 0;
    int bits = 0, x = 0, xneg = 0, any = 0, unit;
    *neg = 0;
    if (p < e && (*p == '-' || *p == '+')) *neg = *p++ == '-';
    if (e - p < 4 || p[0] != '0' || (p[1] != 'x' && p[1] != 'X')) return 0;
    p += 2;
    if (*p != '0' && *p != '1') return 0;
    unit = *p++ - '0';
    m = (uint64_t)unit << 63;
    if (p < e && *p == '.') {
        ++p;
        while (p < e && isxdigit((unsigned char)*p)) {
            int d = isdigit((unsigned char)*p) ? *p - '0' : tolower((unsigned char)*p) - 'a' + 10;
            if (bits + 4 > 60) return 0;
            m |= (uint64_t)d << (59 - bits);
            bits += 4;
            ++p;
        }
    }
    if (p >= e || (*p != 'p' && *p != 'P')) return 0;
    ++p;
    if (p < e && (*p == '-' || *p == '+')) xneg = *p++ == '-';
    while (p < e && isdigit((unsigned char)*p)) {
        x = x * 10 + (*p++ - '0');
        if (x > 100000) return 0;
        any = 1;
    }
    if (p != e || !any) return 0;
    *sig = m;
    *exp = xneg ? -x : x;
    return 1;
}

/* Bits of a binary float with exp_bits / frac_bits from the hex float that
 * spirv-dis prints for it (exactly; the all-ones exponent for inf/NaN). */
static int hexfloat_bits(const spv_tok *t, unsigned eb, unsigned fb, uint64_t *out)
{
    int neg, e, bias = (1 << (eb - 1)) - 1;
    uint64_t sig, frac, expf;
    if (!parse_hexfloat(t, &neg, &sig, &e)) return 0;
    if (sig == 0) {
        *out = neg ? (uint64_t)1 << (eb + fb) : 0;
        return 1;
    }
    if (!(sig >> 63)) return 0;
    frac = (sig << 1) >> (64 - fb); /* fraction bits after the units digit */
    if (fb == 0) frac = 0;
    if (e > bias) {
        if (e != bias + 1) return 0;
        expf = ((uint64_t)1 << eb) - 1;
    } else if (e >= 1 - bias) {
        expf = (uint64_t)(e + bias);
    } else {
        /* denormal: 1.frac * 2^e = 0.f * 2^(1-bias) */
        int shift = (1 - bias) - e;
        uint64_t full = ((uint64_t)1 << fb) | frac;
        if (shift > (int)fb) return 0;
        frac = full >> shift;
        expf = 0;
    }
    *out = ((uint64_t)neg << (eb + fb)) | (expf << fb) | frac;
    return 1;
}

static int parse_float_token(const spv_tok *t, int dbl, uint64_t *bits)
{
    char buf[128];
    char *end;
    if (t->n >= sizeof(buf)) return 0;
    if (hexfloat_bits(t, dbl ? 11 : 8, dbl ? 52 : 23, bits)) return 1;
    memcpy(buf, t->p, t->n);
    buf[t->n] = 0;
    if (dbl) {
        double d = xc_strtod_c(buf, &end);
        uint64_t u;
        if (*end || end == buf) return 0;
        memcpy(&u, &d, 8);
        *bits = u;
    } else {
        float f = xc_strtof_c(buf, &end);
        uint32_t u;
        if (*end || end == buf) return 0;
        memcpy(&u, &f, 4);
        *bits = u;
    }
    return 1;
}

/* A typed literal (OpConstant / OpSpecConstant / OpSwitch), or raw words
 * when the type is unknown. all: the literal may take every remaining token. */
static int put_number(spv_asm *a, uint32_t type_id, int all)
{
    uint32_t width = 0, se = 0, words, i;
    int kind = type_id ? xxbyte_spirv_context_type(a->s->types, type_id, &width, &se) : XXBYTE_SPIRV_TYPE_NONE;
    const spv_tok *t;
    uint64_t v = 0;
    int neg;
    if (kind != XXBYTE_SPIRV_TYPE_INT && kind != XXBYTE_SPIRV_TYPE_FLOAT) {
        /* raw hex words, as xxbyte prints them without a context */
        do {
            size_t digits;
            t = next_tok(a);
            if (!t) {
                if (all) return 1;
                return xc_error(a->ctx, "missing literal");
            }
            if (t->p[0] == '%' && all) return 1;
            if (!parse_int(t, &v, &neg)) return xc_error(a->ctx, "invalid literal '%.*s'", (int)t->n, t->p);
            ++a->at;
            if (neg) v = (uint64_t)0 - v;
            if ((hex_digits_only(t, &digits) && digits > 8) || (!neg && v > 0xFFFFFFFFull)) {
                if (!put(a, (uint32_t)v, 0) || !put(a, (uint32_t)(v >> 32), 0)) return 0;
            } else if (!put(a, (uint32_t)v, 0)) return 0;
        } while (all);
        return 1;
    }
    words = ((width + 31u) / 32u) & 0xFFFFu; /* as spirv-dis counts them */
    if (words == 0) return xc_error(a->ctx, "a literal of width %u has no words", (unsigned)width);
    if (kind == XXBYTE_SPIRV_TYPE_INT) {
        if (words == 0 || words > 2) {
            /* spirv-dis prints nothing for these widths: zeros */
            for (i = 0; i < words; ++i)
                if (!put(a, 0, 0)) return 0;
            return 1;
        }
        t = next_tok(a);
        if (!t || !parse_int(t, &v, &neg)) return xc_error(a->ctx, "expected an integer literal%s%.*s", t ? " at " : "", t ? (int)t->n : 0, t ? t->p : "");
        ++a->at;
        if (neg) v = (uint64_t)0 - v;
        if (words == 1 && v > 0xFFFFFFFFull && !(neg && (int64_t)v >= INT32_MIN))
            return xc_error(a->ctx, "literal does not fit 32 bits");
        if (!put(a, (uint32_t)v, 0)) return 0;
        return words == 2 ? put(a, (uint32_t)(v >> 32), 0) : 1;
    }
    /* float */
    if (words == 2) {
        t = next_tok(a);
        if (!t || !parse_float_token(t, 1, &v)) return xc_error(a->ctx, "expected a 64-bit float literal");
        ++a->at;
        return put(a, (uint32_t)v, 0) && put(a, (uint32_t)(v >> 32), 0);
    }
    if (words != 1 || (!se && width != 16 && width != 32)) {
        for (i = 0; i < words; ++i)
            if (!put(a, 0, 0)) return 0;
        return 1;
    }
    t = next_tok(a);
    if (!t) return xc_error(a->ctx, "missing float literal");
    if (!se && width == 32) {
        if (!parse_float_token(t, 0, &v)) return xc_error(a->ctx, "invalid float literal '%.*s'", (int)t->n, t->p);
    } else if (!se) {
        if (!hexfloat_bits(t, 5, 10, &v)) return xc_error(a->ctx, "invalid half literal '%.*s'", (int)t->n, t->p);
    } else {
        int ok = 0;
        switch (se - 1) {
            case 0: ok = hexfloat_bits(t, 8, 7, &v); break;     /* BFloat16 */
            case 4214: ok = hexfloat_bits(t, 4, 3, &v); break;  /* E4M3 */
            case 4215: ok = hexfloat_bits(t, 5, 2, &v); break;  /* E5M2 */
            case 4223: ok = hexfloat_bits(t, 2, 3, &v); break;  /* E2M3 */
            case 4224: ok = hexfloat_bits(t, 3, 2, &v); break;  /* E3M2 */
            case 4225: ok = hexfloat_bits(t, 2, 1, &v); break;  /* E2M1 */
            case 4226: {                                        /* E8M0: 2^(raw - 127) */
                int n2, e;
                uint64_t sig;
                ok = parse_hexfloat(t, &n2, &sig, &e) && sig == (uint64_t)1 << 63 && !n2 && e >= -127 && e <= 128;
                v = (uint64_t)(e + 127);
                break;
            }
            case 4227: { /* MXInt8: int8 / 64 */
                int n2, e;
                uint64_t sig;
                ok = parse_hexfloat(t, &n2, &sig, &e);
                if (ok) {
                    /* value = sig * 2^(e - 63); raw = value * 64 */
                    int shift = 63 - 6 - e;
                    uint64_t mag = shift >= 64 ? 0 : shift >= 0 ? sig >> shift : 0;
                    ok = shift >= 0 && shift < 64 && (mag << shift) == sig && mag <= 128;
                    v = (uint64_t)(n2 ? -(int64_t)mag : (int64_t)mag) & 0xFFu;
                }
                break;
            }
            default: ok = 0; break;
        }
        if (!ok) return xc_error(a->ctx, "invalid literal '%.*s' for the float encoding", (int)t->n, t->p);
    }
    ++a->at;
    return put(a, (uint32_t)v, 0);
}

/* --------------------------------------------------------------- operands */

static int put_list(spv_asm *a, const xxbyte_spirv_operand_desc *d, uint32_t count, int depth);

static int put_id_tok(spv_asm *a, uint32_t *out)
{
    const spv_tok *t = next_tok(a);
    uint32_t id;
    if (!t) return xc_error(a->ctx, "missing id operand");
    if (t->p[0] != '%') return xc_error(a->ctx, "expected an id, not '%.*s'", (int)t->n, t->p);
    if (!resolve_id(a->ctx, a->s, t->p + 1, t->n - 1, &id)) return 0;
    if (id == 0) return xc_error(a->ctx, "id 0 is invalid");
    ++a->at;
    if (out) *out = id;
    return put(a, id, 0);
}

/* Four string bytes as a word: the first character in the low-order byte,
 * or (file_order, a big-endian OpExtInstImport name) in the first byte of
 * the word in the file, where spirv-dis looks for the import name. */
static uint32_t pack4(const uint8_t *b, int file_order)
{
    if (file_order) return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    return (uint32_t)b[3] << 24 | (uint32_t)b[2] << 16 | (uint32_t)b[1] << 8 | b[0];
}

static int put_string(spv_asm *a)
{
    const spv_tok *t = next_tok(a);
    uint8_t bytes[4];
    size_t i, k = 0;
    if (!t || !t->quoted) return xc_error(a->ctx, "expected a string%s%.*s", t ? ", not " : "", t ? (int)t->n : 0, t ? t->p : "");
    ++a->at;
    for (i = 1; i + 1 < t->n; ++i) {
        char c = t->p[i];
        if (c == '\\' && i + 2 < t->n) c = t->p[++i];
        bytes[k++] = (uint8_t)c;
        if (k == 4) {
            if (!put(a, pack4(bytes, a->big && a->opcode == 11), 1)) return 0;
            k = 0;
        }
    }
    memset(bytes + k, 0, 4 - k);
    return put(a, pack4(bytes, a->big && a->opcode == 11), 1);
}

static int put_one(spv_asm *a, const xxbyte_spirv_operand_desc *d, int depth)
{
    const spv_tok *t = next_tok(a);
    uint64_t v;
    int neg;
    if (depth > 8) return xc_error(a->ctx, "operands nest too deeply");
    switch (d->kind) {
        case XXBYTE_SPIRV_OPKIND_RESULT:
            if (!a->result) return xc_error(a->ctx, "this instruction needs a result id (%%id = ...)");
            a->result_used = 1;
            return put(a, a->result, 0);
        case XXBYTE_SPIRV_OPKIND_RESULT_TYPE: return put_id_tok(a, &a->rtype);
        case XXBYTE_SPIRV_OPKIND_ID: return put_id_tok(a, NULL);
        case XXBYTE_SPIRV_OPKIND_EXT_SET: return put_id_tok(a, NULL);
        case XXBYTE_SPIRV_OPKIND_LITERAL:
            if (!t || !parse_int(t, &v, &neg)) return xc_error(a->ctx, "expected an integer literal%s%.*s", t ? ", not " : "", t ? (int)t->n : 0, t ? t->p : "");
            if (neg) v = (uint64_t)0 - v;
            if (v > 0xFFFFFFFFull && !(neg && (int64_t)v >= INT32_MIN)) return xc_error(a->ctx, "literal does not fit 32 bits");
            ++a->at;
            return put(a, (uint32_t)v, 0);
        case XXBYTE_SPIRV_OPKIND_FLOAT_LITERAL:
            if (!t || !parse_float_token(t, 0, &v)) return xc_error(a->ctx, "expected a float literal");
            ++a->at;
            return put(a, (uint32_t)v, 0);
        case XXBYTE_SPIRV_OPKIND_STRING: return put_string(a);
        case XXBYTE_SPIRV_OPKIND_ENUM: {
            uint32_t value, n = 0;
            const xxbyte_spirv_operand_desc *params;
            if (!t) return xc_error(a->ctx, "missing %s operand", xxbyte_spirv_enum_kind_name(d->enum_kind));
            if (!xxbyte_spirv_enum_from_name(d->enum_kind, t->p, t->n, &value)) {
                if (!parse_int(t, &v, &neg) || neg || v > 0xFFFFFFFFull)
                    return xc_error(a->ctx, "unknown %s '%.*s'", xxbyte_spirv_enum_kind_name(d->enum_kind), (int)t->n, t->p);
                value = (uint32_t)v;
            }
            params = xxbyte_spirv_enum_params(d->enum_kind, value, &n);
            if (!params) return xc_error(a->ctx, "invalid %s %u", xxbyte_spirv_enum_kind_name(d->enum_kind), (unsigned)value);
            ++a->at;
            return put(a, value, 0) && (n == 0 || put_list(a, params, n, depth + 1));
        }
        case XXBYTE_SPIRV_OPKIND_MASK: {
            uint32_t value = 0, bit;
            size_t i, start;
            if (!t || t->p[0] == '%' || t->quoted) {
                /* a zero mask without a name for 0 prints as nothing */
                if (xxbyte_spirv_enum_params(d->enum_kind, 0, NULL)) return xc_error(a->ctx, "missing %s operand", xxbyte_spirv_enum_kind_name(d->enum_kind));
                if (!put(a, 0, 0)) return 0;
                return 1;
            }
            for (i = start = 0; i <= t->n; ++i) {
                if (i == t->n || t->p[i] == '|') {
                    uint32_t bitv;
                    if (i == start) return xc_error(a->ctx, "empty mask name in '%.*s'", (int)t->n, t->p);
                    if (!xxbyte_spirv_enum_from_name(d->enum_kind, t->p + start, i - start, &bitv)) {
                        spv_tok sub;
                        sub.p = t->p + start;
                        sub.n = i - start;
                        sub.quoted = 0;
                        if (!parse_int(&sub, &v, &neg) || neg || v > 0xFFFFFFFFull)
                            return xc_error(a->ctx, "unknown %s '%.*s'", xxbyte_spirv_enum_kind_name(d->enum_kind), (int)(i - start), t->p + start);
                        bitv = (uint32_t)v;
                    }
                    value |= bitv;
                    start = i + 1;
                }
            }
            for (bit = 0; bit < 32; ++bit)
                if (((value >> bit) & 1u) && !xxbyte_spirv_enum_params(d->enum_kind, UINT32_C(1) << bit, NULL))
                    return xc_error(a->ctx, "invalid %s bit 0x%x", xxbyte_spirv_enum_kind_name(d->enum_kind), (unsigned)(UINT32_C(1) << bit));
            ++a->at;
            if (!put(a, value, 0)) return 0;
            for (bit = 0; bit < 32; ++bit) {
                if ((value >> bit) & 1u) {
                    uint32_t n = 0;
                    const xxbyte_spirv_operand_desc *params = xxbyte_spirv_enum_params(d->enum_kind, UINT32_C(1) << bit, &n);
                    if (n && !put_list(a, params, n, depth + 1)) return 0;
                }
            }
            return 1;
        }
        case XXBYTE_SPIRV_OPKIND_NUMBER: return put_number(a, a->rtype, 1);
        case XXBYTE_SPIRV_OPKIND_SWITCH_LITERAL: {
            uint32_t sel = a->nw >= 2 ? a->w[1] : 0;
            return put_number(a, xxbyte_spirv_context_value_type(a->s->types, sel), 0);
        }
        case XXBYTE_SPIRV_OPKIND_EXT_NUMBER: {
            int set = a->nw >= 4 ? xxbyte_spirv_context_ext_set(a->s->types, a->w[3]) : -1;
            uint32_t number, n = 0;
            const xxbyte_spirv_operand_desc *ops = NULL;
            static const xxbyte_spirv_operand_desc rest = {XXBYTE_SPIRV_OPKIND_ID, XXBYTE_SPIRV_QUANT_STAR, 1, 0, 0xFFFFu};
            if (!t) return xc_error(a->ctx, "missing extended instruction");
            if (!xxbyte_spirv_ext_inst_from_name(set, t->p, t->n, &number)) {
                if (!parse_int(t, &v, &neg) || neg || v > 0xFFFFFFFFull) return xc_error(a->ctx, "unknown extended instruction '%.*s'", (int)t->n, t->p);
                number = (uint32_t)v;
            }
            ++a->at;
            if (!put(a, number, 0)) return 0;
            if (set >= 0) ops = xxbyte_spirv_ext_inst_operands(set, number, &n);
            if (set >= 0 && !ops && !xxbyte_spirv_ext_set_nonsemantic(set)) return xc_error(a->ctx, "invalid extended instruction number %u", (unsigned)number);
            if (ops) return n == 0 || put_list(a, ops, n, depth + 1);
            return put_list(a, &rest, 1, depth + 1);
        }
        case XXBYTE_SPIRV_OPKIND_SPEC_OPCODE: {
            char name[128];
            uint32_t op, n = 0, skip = 0;
            const xxbyte_spirv_operand_desc *ops;
            if (!t || t->n + 3 > sizeof(name)) return xc_error(a->ctx, "missing OpSpecConstantOp opcode");
            memcpy(name, "Op", 2);
            memcpy(name + 2, t->p, t->n);
            name[t->n + 2] = 0;
            if (!xxbyte_spirv_opcode_from_name(name, t->n + 2, &op)) {
                if (!parse_int(t, &v, &neg) || neg || v > 0xFFFF) return xc_error(a->ctx, "unknown opcode '%.*s'", (int)t->n, t->p);
                op = (uint32_t)v;
            }
            if (!xxbyte_spirv_spec_opcode(op)) return xc_error(a->ctx, "OpSpecConstantOp does not take %.*s", (int)t->n, t->p);
            ++a->at;
            if (!put(a, op, 0)) return 0;
            ops = xxbyte_spirv_opcode_operands(op, &n);
            while (skip < n && (ops[skip].kind == XXBYTE_SPIRV_OPKIND_RESULT || ops[skip].kind == XXBYTE_SPIRV_OPKIND_RESULT_TYPE)) ++skip;
            return skip == n || put_list(a, ops + skip, n - skip, depth + 1);
        }
        default: return xc_error(a->ctx, "internal: unknown operand kind %u", (unsigned)d->kind);
    }
}

static int put_list(spv_asm *a, const xxbyte_spirv_operand_desc *d, uint32_t count, int depth)
{
    uint32_t i = 0, j;
    while (i < count) {
        uint32_t g = d[i].group ? d[i].group : 1;
        if (i + g > count) g = count - i;
        if (d[i].quant == XXBYTE_SPIRV_QUANT_OPT) {
            if (a->at < a->count)
                for (j = 0; j < g; ++j)
                    if (!put_one(a, &d[i + j], depth)) return 0;
            i += g;
        } else if (d[i].quant == XXBYTE_SPIRV_QUANT_STAR) {
            while (a->at < a->count)
                for (j = 0; j < g; ++j)
                    if (!put_one(a, &d[i + j], depth)) return 0;
            i += g;
        } else {
            /* a result id comes from "%r =", not from the operand tokens */
            if (d[i].kind != XXBYTE_SPIRV_OPKIND_RESULT && d[i].kind != XXBYTE_SPIRV_OPKIND_MASK && d[i].kind != XXBYTE_SPIRV_OPKIND_NUMBER &&
                d[i].kind != XXBYTE_SPIRV_OPKIND_SWITCH_LITERAL && a->at >= a->count)
                return xc_error(a->ctx, "missing operand");
            if (!put_one(a, &d[i], depth)) return 0;
            ++i;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------- entry */

int xc_spirv_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid SPIR-V mode/options");
    if (mode != XXBYTE_SPIRV_MODE_LE && mode != XXBYTE_SPIRV_MODE_BE) return xc_error(ctx, "invalid SPIR-V mode");
    return xxbyte_check_mode(XXBYTE_FAMILY_SPIRV, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid SPIR-V mode");
}

static int encode_line(xc_context *ctx, xc_spirv_state *s, const char *name, char *text, uint8_t **bytes, size_t *size);

/*
 * Names get the ids the source does not use as numbers. A pass learns those
 * numbers as it goes, so once it meets a number it had already given to a
 * name (s->conflict), ids of names in that pass are provisional: the
 * errors they cause are dropped and the line takes one placeholder word.
 * The first pass always changes the layout, so another pass, which knows
 * every number, follows; the final pass reports every error.
 */
int xc_encode_spirv(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    xc_spirv_state *s = state_get(ctx);
    int had_error = ctx->error != NULL && ctx->error->message[0] != 0;
    if (!s) return xc_error(ctx, "out of memory");
    if (encode_line(ctx, s, name, text, bytes, size)) return 1;
    if (ctx->final || !s->conflict || had_error || ctx->error == NULL) return 0;
    ctx->error->message[0] = 0;
    ctx->error->line = 0;
    *bytes = (uint8_t *)xx_mem_alloc(4);
    if (!*bytes) return xc_error(ctx, "out of memory");
    memset(*bytes, 0, 4);
    *size = 4;
    return 1;
}

static int encode_line(xc_context *ctx, xc_spirv_state *s, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu, opcode, count = 0, i;
    const xxbyte_spirv_operand_desc *desc;
    const char *mnemonic = name, *rest = text;
    char mn[128];
    spv_asm a;
    xxbyte_instruction insn;
    xxbyte_status st;
    uint8_t *out;
    int ok = 0;
    memset(&a, 0, sizeof(a));
    a.ctx = ctx;
    a.s = s;
    a.big = mode == XXBYTE_SPIRV_MODE_BE;
    if (name[0] == '%') {
        const char *p = text, *q;
        size_t n = strlen(name);
        if (n > 1 && name[n - 1] == '=') { /* "%5= OpX" */
            --n;
        } else {
            while (*p && isspace((unsigned char)*p)) ++p;
            if (*p != '=') return xc_error(ctx, "expected '=' after %s", name);
            ++p;
        }
        if (!resolve_id(ctx, s, name + 1, n - 1, &a.result)) return 0;
        if (a.result == 0) return xc_error(ctx, "id 0 is invalid");
        while (*p && isspace((unsigned char)*p)) ++p;
        q = p;
        while (*q && !isspace((unsigned char)*q)) ++q;
        if ((size_t)(q - p) >= sizeof(mn)) return xc_error(ctx, "unknown SPIR-V instruction");
        memcpy(mn, p, (size_t)(q - p));
        mn[q - p] = 0;
        mnemonic = mn;
        rest = q;
    }
    if (!xxbyte_spirv_opcode_from_name(mnemonic, strlen(mnemonic), &opcode)) return xc_error(ctx, "unknown SPIR-V instruction '%s'", mnemonic);
    a.opcode = opcode;
    desc = xxbyte_spirv_opcode_operands(opcode, &count);
    if (!tokenize(ctx, rest, &a.toks, &a.count)) return 0;
    if (!put(&a, 0, 0)) goto done;
    if (count && !put_list(&a, desc, count, 0)) goto done;
    if (a.at != a.count) {
        xc_error(ctx, "unexpected operand '%.*s'", (int)a.toks[a.at].n, a.toks[a.at].p);
        goto done;
    }
    if (a.result && !a.result_used) {
        xc_error(ctx, "%s has no result id", mnemonic);
        goto done;
    }
    if (a.nw > 0xFFFF) {
        xc_error(ctx, "instruction too long (%u words)", (unsigned)a.nw);
        goto done;
    }
    if (a.result && xxbyte_spirv_context_defined(s->types, a.result)) {
        xc_error(ctx, "%s is defined twice", name);
        goto done;
    }
    a.w[0] = ((uint32_t)a.nw << 16) | opcode;
    out = (uint8_t *)xx_mem_alloc(a.nw * 4);
    if (!out) {
        xc_error(ctx, "out of memory");
        goto done;
    }
    for (i = 0; i < a.nw; ++i) {
        uint32_t v = a.w[i];
        uint8_t *p = out + 4 * i;
        if (a.big) {
            p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
        } else {
            p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
        }
    }
    /* check: the bytes decode again, with the module context when it knows
     * the types and sets involved, else without one */
    st = xxbyte_decode_ex(XXBYTE_FAMILY_SPIRV, mode, s->types, out, a.nw * 4, 0, &insn);
    if (st != XXBYTE_STATUS_OK) st = xxbyte_decode(XXBYTE_FAMILY_SPIRV, mode, out, a.nw * 4, 0, &insn);
    if (st != XXBYTE_STATUS_OK || insn.size != a.nw * 4) {
        xx_mem_free(out);
        xc_error(ctx, "internal: the assembled %s does not decode (%s)", mnemonic, xxbyte_status_string(st));
        goto done;
    }
    if (xxbyte_spirv_context_add(s->types, &insn) != XXBYTE_STATUS_OK) {
        xx_mem_free(out);
        xc_error(ctx, "out of memory");
        goto done;
    }
    *bytes = out;
    *size = a.nw * 4;
    ok = 1;
done:
    xx_mem_free(a.toks);
    xx_mem_free(a.w);
    xx_mem_free(a.strword);
    return ok;
}

#else
int xc_spirv_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "SPIR-V support is disabled");
}

int xc_encode_spirv(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "SPIR-V support is disabled");
}

void xc_spirv_reset(xc_context *ctx)
{
    (void)ctx;
}

void xc_spirv_release(xc_context *ctx)
{
    (void)ctx;
}
#endif
