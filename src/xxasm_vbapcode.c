/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. VBA p-code assembler: encoding facts come solely from xxbyte's public
 * VBA opcode table (xxbyte_vba_opcode_of, xxbyte_vba_opcode_operands), and
 * every encoding is checked by decoding it again with xxbyte.
 *
 * Syntax: what xxbyte prints. The exact form (XXBYTE_FORMAT_EXACT) is
 * lossless: "Ld/0x08 id_0208", "LitStr 0x0003 61 62 63",
 * "OnGoto 0x0004 08 02 0A 02". The default form is accepted too, where it
 * is unambiguous: op-type prefixes "(Call)", "(Lng)", "(Public Const)",
 * "(True)", "(Preserve)", "(Base 1)", "(Resume Next)", "(Next)",
 * "(WithEvents)", "(For Binary Access Read)", type-declaration suffixes
 * (Ld x$), "[name]", built-in names, and "text" strings with \xNN and \"
 * escapes. Project identifiers must be written id_XXXX.
 */
#include "xxasm_internal.h"
#if XXASM_USE_VBAPCODE
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_vba.h>
#include <ctype.h>
#include <string.h>
#include <stdlib.h>

#define VBA_MAX_BYTES 0x20000u

typedef struct vba_out {
    uint8_t *p;
    size_t n, cap;
    int be;
    int oom;
} vba_out;

static void out_bytes(vba_out *o, const void *data, size_t n)
{
    if (o->oom) return;
    if (o->n + n > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 64;
        uint8_t *g;
        while (cap < o->n + n) cap *= 2;
        g = (uint8_t *)xx_mem_alloc(cap);
        if (!g) {
            o->oom = 1;
            return;
        }
        if (o->n) memcpy(g, o->p, o->n);
        xx_mem_free(o->p);
        o->p = g;
        o->cap = cap;
    }
    memcpy(o->p + o->n, data, n);
    o->n += n;
}

static void out16(vba_out *o, uint32_t v)
{
    uint8_t b[2];
    b[o->be ? 1 : 0] = (uint8_t)v;
    b[o->be ? 0 : 1] = (uint8_t)(v >> 8);
    out_bytes(o, b, 2);
}

static void out32(vba_out *o, uint32_t v)
{
    if (o->be) {
        out16(o, v >> 16);
        out16(o, v & 0xFFFFu);
    } else {
        out16(o, v & 0xFFFFu);
        out16(o, v >> 16);
    }
}

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static int ieqn(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (!b[i] || tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return b[n] == 0;
}

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

/* Next space-delimited token (a bracketed "(...)" or "[...]" group or a
 * "..." string counts as one). */
static const char *token(const char *s, size_t *len)
{
    const char *e;
    s = skip_ws(s);
    e = s;
    if (*e == '(' || *e == '[') {
        char close = *e == '(' ? ')' : ']';
        while (*e && *e != close) ++e;
        if (*e) ++e;
        /* a suffix after "]" belongs to the token */
        while (*e && *e != ' ' && *e != '\t' && *e != ',') ++e;
    } else if (*e == '"') {
        ++e;
        while (*e && *e != '"') {
            if (*e == '\\' && e[1]) ++e;
            ++e;
        }
        if (*e) ++e;
    } else {
        while (*e && *e != ' ' && *e != '\t') ++e;
    }
    *len = (size_t)(e - s);
    return s;
}

static int parse_hex(const char *s, size_t n, uint32_t max_digits, uint32_t *v)
{
    uint32_t x = 0;
    size_t i;
    if (n == 0 || n > max_digits) return 0;
    for (i = 0; i < n; ++i) {
        int c = tolower((unsigned char)s[i]);
        unsigned d = isdigit(c) ? (unsigned)(c - '0') : (c >= 'a' && c <= 'f') ? (unsigned)(c - 'a' + 10) : 16u;
        if (d > 15) return 0;
        x = x * 16 + d;
    }
    *v = x;
    return 1;
}

/* "0x..." with up to digits hex digits, or a decimal number. */
static int parse_number(const char *s, size_t n, uint32_t digits, uint32_t *v)
{
    uint64_t x = 0;
    size_t i;
    if (n > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) return parse_hex(s + 2, n - 2, digits, v);
    if (n == 0 || n > 10) return 0;
    for (i = 0; i < n; ++i) {
        if (!isdigit((unsigned char)s[i])) return 0;
        x = x * 10 + (uint64_t)(s[i] - '0');
    }
    if (x > (digits <= 4 ? 0xFFFFu : 0xFFFFFFFFu)) return 0;
    *v = (uint32_t)x;
    return 1;
}

static int prefixed_hex(const char *s, size_t n, const char *prefix, uint32_t digits, uint32_t *v)
{
    size_t k = strlen(prefix);
    return n == k + digits && ieqn(s, prefix, k) ? parse_hex(s + k, digits, digits, v) : 0;
}

/* Identifier code of a name: id_XXXX or a built-in name. */
static int name_code(uint32_t mode, const char *s, size_t n, uint32_t *code)
{
    uint32_t c;
    if (prefixed_hex(s, n, "id_", 4, code)) return 1;
    for (c = 2; c < 0x200; c += 2) {
        const char *b = xxbyte_vba_builtin_name(mode, c);
        if (b && strlen(b) == n && strncmp(b, s, n) == 0) {
            *code = c;
            return 1;
        }
    }
    for (c = 2; c < 0x200; c += 2) {
        const char *b = xxbyte_vba_builtin_name(mode, c);
        if (b && ieqn(s, b, n)) {
            *code = c;
            return 1;
        }
    }
    return 0;
}

static int suffix_type(char c)
{
    switch (c) {
        case '%': return 2;
        case '&': return 3;
        case '!': return 4;
        case '#': return 5;
        case '@': return 6;
        case '$': return 8;
        case '?': return 1;
        default: return -1;
    }
}

/* A name operand: name, name<suffix>, [name]; sets *type when the text
 * implies an op type (-1 otherwise). */
static int parse_name(uint32_t mode, const char *s, size_t n, uint32_t *code, int *type)
{
    *type = -1;
    if (n >= 2 && s[0] == '[' && s[n - 1] == ']') {
        *type = 32;
        return name_code(mode, s + 1, n - 2, code);
    }
    if (name_code(mode, s, n, code)) return 1;
    if (n >= 2 && suffix_type(s[n - 1]) >= 0 && name_code(mode, s, n - 1, code)) {
        *type = suffix_type(s[n - 1]);
        return 1;
    }
    return 0;
}

static const char *const var_types[13] = {"Var", "?", "Int", "Lng", "Sng", "Dbl", "Cur", "Date", "Str", "Obj", "Err", "Bool", "Var"};
static const char *const specials[4] = {"False", "True", "Null", "Empty"};
static const char *const options[6] = {"Base 0", "Base 1", "Compare Text", "Compare Binary", "Explicit", "Private Module"};

/* "(inner)" token -> inner */
static int paren(const char *s, size_t n, const char **inner, size_t *inner_len)
{
    if (n < 2 || s[0] != '(' || s[n - 1] != ')') return 0;
    *inner = s + 1;
    *inner_len = n - 2;
    return 1;
}

static int parse_open_mode(const char *s, size_t n, uint32_t *word)
{
    static const char *const modes[] = {"Input", "Output", "Random", "Append", "Binary"};
    static const uint32_t mode_bits[] = {1, 2, 4, 8, 0x20};
    const char *inner;
    size_t len, i;
    char buf[96];
    char *p;
    uint32_t w = 0;
    if (!paren(s, n, &inner, &len) || len >= sizeof(buf) || len < 3 || !ieqn(inner, "For", 3)) return 0;
    memcpy(buf, inner, len);
    buf[len] = 0;
    p = buf + 3;
    p = (char *)skip_ws(p);
    for (i = 0; i < 5; ++i) {
        size_t k = strlen(modes[i]);
        if (!strncmp(p, modes[i], k) && (p[k] == 0 || p[k] == ' ')) {
            w |= mode_bits[i];
            p = (char *)skip_ws(p + k);
            break;
        }
    }
    if (!strncmp(p, "Access ", 7)) {
        p += 7;
        if (!strncmp(p, "Read Write", 10)) w |= 3u << 8, p += 10;
        else if (!strncmp(p, "Read", 4)) w |= 1u << 8, p += 4;
        else if (!strncmp(p, "Write", 5)) w |= 2u << 8, p += 5;
        else return 0;
        p = (char *)skip_ws(p);
    }
    if (!strncmp(p, "Shared", 6)) w |= 4u << 12, p += 6;
    else if (!strncmp(p, "Lock ", 5)) {
        p += 5;
        if (!strncmp(p, "Read Write", 10)) w |= 1u << 12, p += 10;
        else if (!strncmp(p, "Write", 5)) w |= 2u << 12, p += 5;
        else if (!strncmp(p, "Read", 4)) w |= 3u << 12, p += 4;
        else return 0;
    }
    if (*skip_ws(p)) return 0;
    *word = w;
    return 1;
}

/* Default-form op-type prefix of id; returns the op type or -1. */
static int parse_prefix(uint32_t id, const char *s, size_t n)
{
    const char *in;
    size_t len;
    int i;
    if (!paren(s, n, &in, &len)) return -1;
    if (id == XXBYTE_VBA_ID_COERCE || id == XXBYTE_VBA_ID_COERCEVAR || id == XXBYTE_VBA_ID_DEFTYPE) {
        uint32_t v;
        for (i = 0; i < 13; ++i)
            if (ieqn(in, var_types[i], len)) return i;
        if (ieqn(in, "Byte", len)) return 17;
        if (parse_number(in, len, 2, &v) && v < 64) return (int)v;
        return -1;
    }
    if (id == XXBYTE_VBA_ID_DIM || id == XXBYTE_VBA_ID_DIMIMPLICIT || id == XXBYTE_VBA_ID_TYPE) {
        static const char *const scopes[4] = {"Global", "Public", "Private", "Static"};
        int t = 0;
        size_t at = 0;
        for (i = 0; i < 4; ++i) {
            size_t k = strlen(scopes[i]);
            if (len >= k && !strncmp(in, scopes[i], k) && (len == k || in[k] == ' ')) {
                t |= 4 << i;
                at = k + (len > k);
                break;
            }
        }
        if (at < len) {
            if (id != XXBYTE_VBA_ID_TYPE && ieqn(in + at, "Const", len - at)) t |= 1;
            else return -1;
        }
        return t ? t : -1;
    }
    if (id == XXBYTE_VBA_ID_LITVARSPECIAL) {
        for (i = 0; i < 4; ++i)
            if (ieqn(in, specials[i], len)) return i;
        return -1;
    }
    if (id == XXBYTE_VBA_ID_OPTION) {
        for (i = 0; i < 6; ++i)
            if (ieqn(in, options[i], len)) return i;
        return -1;
    }
    if ((id == XXBYTE_VBA_ID_ARGSCALL || id == XXBYTE_VBA_ID_ARGSMEMCALL || id == XXBYTE_VBA_ID_ARGSMEMCALLWITH) && ieqn(in, "Call", len)) return 0x100;
    if ((id == XXBYTE_VBA_ID_REDIM || id == XXBYTE_VBA_ID_REDIMAS) && ieqn(in, "Preserve", len)) return 16;
    return -1;
}

/* Bytes of a "..." string with \xNN, \" and \\ escapes; UTF-8 above
 * U+007F is written as Latin-1 when it fits. */
static int parse_string(const char *s, size_t n, vba_out *o, size_t *count)
{
    size_t i;
    if (n < 2 || s[0] != '"' || s[n - 1] != '"') return 0;
    *count = 0;
    for (i = 1; i + 1 < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        uint8_t b;
        if (c == '\\' && i + 2 < n) {
            uint32_t v;
            if ((s[i + 1] == 'x' || s[i + 1] == 'X') && i + 4 < n && parse_hex(s + i + 2, 2, 2, &v)) {
                b = (uint8_t)v;
                i += 3;
            } else if (s[i + 1] == '"' || s[i + 1] == '\\') {
                b = (uint8_t)s[i + 1];
                ++i;
            } else {
                b = '\\';
            }
        } else if ((c & 0xE0) == 0xC0 && i + 2 < n && ((unsigned char)s[i + 1] & 0xC0) == 0x80 && c <= 0xC3) {
            b = (uint8_t)(((c & 0x1F) << 6) | ((unsigned char)s[i + 1] & 0x3F));
            ++i;
        } else if (c >= 0x80) {
            return 0;
        } else {
            b = c;
        }
        out_bytes(o, &b, 1);
        ++*count;
    }
    return 1;
}

int xc_vbapcode_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid VBA p-code mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_VBA, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid VBA p-code mode");
}

int xc_encode_vbapcode(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    char mnem[64];
    const char *slash = strchr(name, '/');
    size_t mlen = slash ? (size_t)(slash - name) : strlen(name);
    uint32_t id, k, nk;
    int32_t opcode;
    int op_type = -1;  /* explicit or implied by the text */
    int exact = 0;
    int name_type = -1;
    uint8_t kinds[XXBYTE_VBA_MAX_KINDS];
    const char *p = text;
    vba_out o;
    size_t at_word;
    xxbyte_instruction insn;

    memset(&o, 0, sizeof(o));
    o.be = (mode & XXBYTE_VBA_MODE_BIG_ENDIAN) != 0;
    if (mlen == 0 || mlen >= sizeof(mnem)) return xc_error(ctx, "invalid VBA mnemonic");
    memcpy(mnem, name, mlen);
    mnem[mlen] = 0;
    id = xxbyte_vba_id_from_mnemonic(mnem);
    if (id == 0) return xc_error(ctx, "unknown VBA p-code mnemonic '%s'", mnem);
    opcode = xxbyte_vba_opcode_of(mode, id);
    if (opcode < 0) return xc_error(ctx, "%s is not a %s opcode", mnem, xxbyte_vba_mode_name(mode));
    if (slash) {
        uint32_t v;
        if (!parse_number(slash + 1, strlen(slash + 1), 2, &v) || v > 63) return xc_error(ctx, "invalid VBA op type '%s'", slash + 1);
        op_type = (int)v;
        exact = 1;
    }
    nk = xxbyte_vba_opcode_operands(id, kinds);

    /* default-form prefix */
    if (!exact) {
        size_t n;
        const char *t = token(p, &n);
        int pre = n ? parse_prefix(id, t, n) : -1;
        if (pre >= 0) {
            op_type = pre == 0x100 ? -2 : pre; /* -2: (Call), op type below 16 */
            p = t + n;
        } else if ((id == XXBYTE_VBA_ID_ARGSCALL || id == XXBYTE_VBA_ID_ARGSMEMCALL || id == XXBYTE_VBA_ID_ARGSMEMCALLWITH)) {
            op_type = -3; /* no (Call): op type 16 and up */
        } else if (id == XXBYTE_VBA_ID_ONERROR && n && (ieqn(t, "(Resume Next)", n) || ieqn(t, "(GoTo 0)", n))) {
            op_type = ieqn(t, "(Resume Next)", n) ? 1 : 2;
        } else if (id == XXBYTE_VBA_ID_RESUME && (n == 0 || ieqn(t, "(Next)", n))) {
            op_type = n ? 1 : 2;
        }
    }

    out16(&o, 0); /* opcode word, patched below */
    at_word = 0;
    for (k = 0; k < nk; ++k) {
        size_t n;
        const char *t = token(p, &n);
        uint32_t v;
        switch (kinds[k]) {
            case XXBYTE_VBA_KIND_NAME: {
                int type = -1;
                if (!exact && id == XXBYTE_VBA_ID_ONERROR && (op_type == 1 || op_type == 2)) {
                    if (n && (ieqn(t, "(Resume Next)", n) || ieqn(t, "(GoTo 0)", n))) p = t + n;
                    out16(&o, 0);
                    break;
                }
                if (!exact && id == XXBYTE_VBA_ID_RESUME && op_type >= 1) {
                    if (n && ieqn(t, "(Next)", n)) p = t + n;
                    out16(&o, 0);
                    break;
                }
                if (!n || !parse_name(mode, t, n, &v, &type)) return xc_error(ctx, "VBA identifier expected (id_XXXX or a built-in name)");
                if (!exact && id != XXBYTE_VBA_ID_ONERROR && id != XXBYTE_VBA_ID_RESUME && type >= 0) {
                    if (name_type >= 0 && name_type != type) return xc_error(ctx, "conflicting type suffixes");
                    name_type = type;
                } else if (exact && type >= 0 && t[0] != '[') {
                    /* exact form: a suffix is part of a built-in name only */
                    return xc_error(ctx, "type suffix in exact VBA syntax; use /0xNN");
                }
                out16(&o, v);
                p = t + n;
                break;
            }
            case XXBYTE_VBA_KIND_IMM:
                if (!n || !parse_number(t, n, 4, &v)) return xc_error(ctx, "16-bit VBA immediate expected");
                out16(&o, v);
                p = t + n;
                break;
            case XXBYTE_VBA_KIND_OPEN_MODE:
                if (!n || !(parse_number(t, n, 4, &v) || (!exact && parse_open_mode(t, n, &v)))) return xc_error(ctx, "Open mode expected");
                out16(&o, v);
                p = t + n;
                break;
            case XXBYTE_VBA_KIND_OBJECT:
                if (!n || !prefixed_hex(t, n, "imp_", 4, &v)) return xc_error(ctx, "object-table offset imp_XXXX expected");
                out16(&o, v);
                p = t + n;
                break;
            case XXBYTE_VBA_KIND_FUNCTION:
            case XXBYTE_VBA_KIND_VARIABLE:
            case XXBYTE_VBA_KIND_RECORD:
            case XXBYTE_VBA_KIND_TYPE:
            case XXBYTE_VBA_KIND_CONTEXT: {
                static const char *const prefixes[] = {"func_", "var_", "rec_", "type_", "context_"};
                const char *pre = prefixes[kinds[k] - XXBYTE_VBA_KIND_FUNCTION];
                if (!exact && kinds[k] == XXBYTE_VBA_KIND_VARIABLE && n && ieqn(t, "(WithEvents)", n)) {
                    op_type = (op_type < 0 ? 0 : op_type) | 0x20;
                    t = token(t + n, &n);
                }
                if (!n || !prefixed_hex(t, n, pre, 8, &v)) return xc_error(ctx, "%sXXXXXXXX expected", pre);
                out32(&o, v);
                p = t + n;
                if (kinds[k] == XXBYTE_VBA_KIND_VARIABLE) {
                    const char *t2 = token(p, &n);
                    if (n && parse_number(t2, n, 4, &v) && (exact ? (op_type >= 0 && (op_type & 0x10)) : 1)) {
                        if (!exact) op_type = (op_type < 0 ? 0 : op_type) | 0x10;
                        out16(&o, v);
                        p = t2 + n;
                    } else if (op_type >= 0 && (op_type & 0x10)) {
                        return xc_error(ctx, "op type 0x10 needs the variable's 16-bit word");
                    }
                }
                if (kinds[k] == XXBYTE_VBA_KIND_CONTEXT && (mode & XXBYTE_VBA_MODE_64BIT)) {
                    const char *t2 = token(p, &n);
                    if (!n || !parse_number(t2, n, 8, &v)) return xc_error(ctx, "64-bit VBA7 context needs a second 32-bit word");
                    out32(&o, v);
                    p = t2 + n;
                }
                break;
            }
            default: { /* STRING, LABELS, BYTES */
                uint32_t length;
                size_t len_at, count = 0;
                if (!n || !parse_number(t, n, 4, &length)) return xc_error(ctx, "byte count expected");
                p = t + n;
                len_at = o.n;
                out16(&o, length);
                t = token(p, &n);
                if (!exact && kinds[k] == XXBYTE_VBA_KIND_STRING && n && t[0] == '"') {
                    if (!parse_string(t, n, &o, &count)) return xc_error(ctx, "invalid VBA string");
                    p = t + n;
                } else if (!exact && kinds[k] == XXBYTE_VBA_KIND_LABELS) {
                    const char *q = skip_ws(p);
                    while (*q) {
                        const char *e = q;
                        int type;
                        while (*e && *e != ',') ++e;
                        while (e > q && (e[-1] == ' ' || e[-1] == '\t')) --e;
                        if (!parse_name(mode, q, (size_t)(e - q), &v, &type) || type >= 0) return xc_error(ctx, "label identifier expected");
                        out16(&o, v);
                        count += 2;
                        q = skip_ws(e);
                        if (*q == ',') q = skip_ws(q + 1);
                        else break;
                    }
                    p = q;
                } else {
                    for (;;) {
                        const char *t2 = token(p, &n);
                        uint8_t b;
                        if (n != 2 || !parse_hex(t2, 2, 2, &v)) break;
                        b = (uint8_t)v;
                        out_bytes(&o, &b, 1);
                        ++count;
                        p = t2 + n;
                    }
                }
                if (count != length) return xc_error(ctx, "byte count 0x%04X does not match %u data bytes", (unsigned)length, (unsigned)count);
                if (length & 1u) {
                    uint8_t z = 0;
                    out_bytes(&o, &z, 1);
                }
                (void)len_at;
                break;
            }
        }
        if (o.oom) break;
    }
    if (o.oom) {
        xx_mem_free(o.p);
        return xc_error(ctx, "out of memory encoding VBA p-code");
    }
    if (*skip_ws(p)) {
        xx_mem_free(o.p);
        return xc_error(ctx, "unexpected VBA operand text '%s'", skip_ws(p));
    }
    /* resolve the op type */
    if (op_type == -2 || op_type == -3) {
        int base = name_type >= 0 ? name_type : 0;
        if (op_type == -2 && base >= 16) {
            xx_mem_free(o.p);
            return xc_error(ctx, "(Call) cannot take this name form");
        }
        op_type = op_type == -2 ? base : base + 16;
    } else if (op_type < 0) {
        op_type = name_type >= 0 ? name_type : 0;
    } else if (!exact && name_type >= 0 && name_type != op_type) {
        if (id == XXBYTE_VBA_ID_REDIM || id == XXBYTE_VBA_ID_REDIMAS) {
            xx_mem_free(o.p);
            return xc_error(ctx, "(Preserve) and a type suffix cannot be combined");
        }
        op_type |= name_type;
    }
    if (!xxbyte_vba_op_type_valid(id, (uint32_t)op_type)) {
        xx_mem_free(o.p);
        return xc_error(ctx, "op type 0x%02X is invalid for %s", (unsigned)op_type, mnem);
    }
    if (o.be) {
        o.p[at_word] = (uint8_t)(((uint32_t)opcode | (uint32_t)op_type << 10) >> 8);
        o.p[at_word + 1] = (uint8_t)((uint32_t)opcode | (uint32_t)op_type << 10);
    } else {
        o.p[at_word] = (uint8_t)((uint32_t)opcode | (uint32_t)op_type << 10);
        o.p[at_word + 1] = (uint8_t)(((uint32_t)opcode | (uint32_t)op_type << 10) >> 8);
    }
    if (o.n > VBA_MAX_BYTES || xxbyte_decode(XXBYTE_FAMILY_VBA, mode, o.p, o.n, 0, &insn) != XXBYTE_STATUS_OK || insn.size != o.n || insn.id != id) {
        xx_mem_free(o.p);
        return xc_error(ctx, "VBA encoding does not decode back");
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}
#endif
