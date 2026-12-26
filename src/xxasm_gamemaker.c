/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. GameMaker VM bytecode assembler (bytecode versions 13..17), through
 * the xxbyte gamemaker family: the opcode numbers are xxbyte's
 * (xxbyte_gamemaker_opcode), and every instruction is checked by decoding
 * and printing it again with xxbyte.
 *
 * Syntax, one instruction per line, as xxbyte prints it (docs/gamemaker.md):
 *   conv.i.v  add.v.v  neg.i  ret.v  exit.i  popz.v
 *   cmp.v.v LT          (LT LTE EQ NEQ GTE GT, or 0..255; 13/14: names)
 *   push.d 1.5  push.d NaN  push.d #0x7FF8000000000001
 *   push.i -7  push.l 123  push.e -1  pushi.e 5  push.s @3  push.s "x"@3
 *   push.v self.#16  pushglb.v global.[array]#0  pop.v.v other.#8
 *   pop.e.v 5           (a swap: the 16-bit field)
 *   dup.v 1  dup.i 0 5  callv.v 2  call.i #12(argc=2)
 *   b +3  bt -12  pushenv +5  popenv -4  popenv <drop>  (13/14: -8388608..
 *   8388607 words; 15+: -4194304..4194303 and 8388608..12582911; -1048576
 *   is <drop>)
 *   chkindex.e  pushref.i 5  break.e -12
 * A variable is [instance "."] ["[" vartype "]"] "#" chain: instance a name
 * (self other all noone global builtin local stacktop arg static) or a
 * signed number, none for 0; vartype array stacktop instance arraypushaf
 * arraypopaf or a number, none for a normal variable; chain the low 27
 * bits of the reference word. A function is "#" and the whole reference
 * word. Branches are signed offsets in words. A trailing "{0xWWWWWWWW}"
 * gives the whole first word (bits the text does not show); it must
 * decode to the same text. Mnemonics and names are case-insensitive.
 */
#include "xxasm_internal.h"
#include "xxasm_float.h"
#if XXASM_USE_GAMEMAKER
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_gamemaker.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static int ieqn(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n && b[i]; ++i)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return i == n && !b[i];
}

static const char *skip(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r') ++s;
    return s;
}

/* Decimal or 0x hexadecimal with an optional sign; advances *s. */
static int number(const char **s, int64_t min, int64_t max, int64_t *out)
{
    const char *p = *s;
    uint64_t v = 0;
    unsigned base = 10;
    int neg = 0, digits = 0;
    if (*p == '+' || *p == '-') neg = *p++ == '-';
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }
    for (;; ++p) {
        unsigned d;
        if (*p >= '0' && *p <= '9') d = (unsigned)(*p - '0');
        else if (base == 16 && *p >= 'a' && *p <= 'f') d = (unsigned)(*p - 'a' + 10);
        else if (base == 16 && *p >= 'A' && *p <= 'F') d = (unsigned)(*p - 'A' + 10);
        else break;
        if (v > (UINT64_MAX - d) / base) return 0;
        v = v * base + d;
        ++digits;
    }
    if (!digits) return 0;
    if (neg) {
        if (min >= 0 || v > (uint64_t)(-(min + 1)) + 1u) return 0;
        *out = v == 0 ? 0 : -(int64_t)(v - 1) - 1;
    } else {
        if (v > (uint64_t)max) return 0;
        *out = (int64_t)v;
    }
    *s = p;
    return 1;
}

static int end_of(xc_context *ctx, const char *s)
{
    s = skip(s);
    if (*s) return xc_error(ctx, "unexpected text '%s'", s);
    return 1;
}

static int type_of(const char *s, size_t n)
{
    int t;
    for (t = 0; t < 16; ++t)
        if (ieqn(s, n, xxbyte_gamemaker_type_name((uint32_t)t))) return t;
    return -1;
}

static void put32(uint8_t *out, size_t *n, uint32_t v)
{
    out[(*n)++] = (uint8_t)v;
    out[(*n)++] = (uint8_t)(v >> 8);
    out[(*n)++] = (uint8_t)(v >> 16);
    out[(*n)++] = (uint8_t)(v >> 24);
}

/* [instance "."] ["[" vartype "]"] "#" chain -> instance, reference word */
static int variable(xc_context *ctx, const char **sp, int32_t *instance, uint32_t *word)
{
    const char *s = *sp;
    uint32_t vartype = 0xA0;
    int64_t v;
    *instance = 0;
    if (*s != '[' && *s != '#') {
        const char *dot = strchr(s, '.');
        int32_t i;
        if (!dot) return xc_error(ctx, "invalid variable '%s' (instance.[vartype]#chain)", s);
        for (i = -1; i >= -16; --i) {
            const char *name = xxbyte_gamemaker_instance_name(i);
            if (name && ieqn(s, (size_t)(dot - s), name)) break;
        }
        if (i >= -16) *instance = i;
        else {
            const char *p = s;
            if (!number(&p, -32768, 32767, &v) || p != dot) return xc_error(ctx, "invalid instance in '%s'", s);
            *instance = (int32_t)v;
        }
        s = dot + 1;
    }
    if (*s == '[') {
        const char *close = strchr(s, ']');
        uint32_t t;
        if (!close) return xc_error(ctx, "invalid vartype in '%s'", s);
        for (t = 0; t < 256; t += 8) {
            const char *name = xxbyte_gamemaker_vartype_name(t);
            if (name && ieqn(s + 1, (size_t)(close - s - 1), name)) break;
        }
        if (t < 256) vartype = t;
        else {
            const char *p = s + 1;
            if (!number(&p, 0, 255, &v) || p != close || (v & 7) != 0) return xc_error(ctx, "invalid vartype in '%s' (a multiple of 8)", s);
            vartype = (uint32_t)v;
        }
        s = close + 1;
    }
    if (*s != '#') return xc_error(ctx, "variables are assembled from their reference word ('#chain'), not by name: '%s'", *sp);
    ++s;
    if (!number(&s, 0, 0x07FFFFFF, &v)) return xc_error(ctx, "invalid reference chain in '%s' (0..134217727)", *sp);
    *word = (vartype << 24) | (uint32_t)v;
    *sp = s;
    return 1;
}

static int find_id(const char *name, size_t n)
{
    uint32_t id;
    for (id = 1; id < XXBYTE_GAMEMAKER_ID_COUNT; ++id)
        if (ieqn(name, n, xxbyte_gamemaker_id_name(id))) return (int)id;
    return 0;
}

static size_t format(uint32_t mode, const uint8_t *code, size_t n, char *text, size_t size, uint32_t *length)
{
    xxbyte_instruction insn;
    if (xxbyte_decode(XXBYTE_FAMILY_GAMEMAKER, mode, code, n, 0, &insn) != XXBYTE_STATUS_OK) return 0;
    *length = insn.size;
    return xxbyte_format(&insn, 0, text, size);
}

int xc_gamemaker_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid GameMaker mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_GAMEMAKER, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid GameMaker bytecode version");
}

int xc_encode_gamemaker(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    const char *dot = strchr(name, '.'), *s;
    size_t base_len = dot ? (size_t)(dot - name) : strlen(name);
    int id = find_id(name, base_len);
    int types[2] = {-1, -1}, ntypes = 0, want;
    int32_t opcode;
    uint32_t word, t1, t2, v16 = 0;
    uint8_t code[16];
    size_t n = 0;
    char *brace;
    uint32_t raw = 0;
    int has_raw = 0;
    int64_t v;

    if (!id) return xc_error(ctx, "unknown GameMaker instruction '%s'", name);
    while (dot) {
        const char *next = strchr(dot + 1, '.');
        size_t len = next ? (size_t)(next - dot - 1) : strlen(dot + 1);
        if (ntypes == 2 || (types[ntypes] = type_of(dot + 1, len)) < 0) return xc_error(ctx, "invalid type in '%s'", name);
        ++ntypes;
        dot = next;
    }
    switch (id) {
        case XXBYTE_GAMEMAKER_ID_B:
        case XXBYTE_GAMEMAKER_ID_BT:
        case XXBYTE_GAMEMAKER_ID_BF:
        case XXBYTE_GAMEMAKER_ID_PUSHENV:
        case XXBYTE_GAMEMAKER_ID_POPENV: want = 0; break;
        case XXBYTE_GAMEMAKER_ID_CMP:
        case XXBYTE_GAMEMAKER_ID_POP: want = 2; break;
        default: want = (id <= XXBYTE_GAMEMAKER_ID_SHR && id != XXBYTE_GAMEMAKER_ID_NEG && id != XXBYTE_GAMEMAKER_ID_NOT) ? 2 : 1; break;
    }
    if (ntypes != want) return xc_error(ctx, "%s takes %d type%s ('%s')", xxbyte_gamemaker_id_name((uint32_t)id), want, want == 1 ? "" : "s", name);
    t1 = types[0] < 0 ? 0u : (uint32_t)types[0];
    t2 = types[1] < 0 ? 0u : (uint32_t)types[1];
    /* the whole first word, if given */
    {
        /* only at the end: a string ("...{"@3) ends with its index */
        size_t len = strlen(text);
        while (len && (text[len - 1] == ' ' || text[len - 1] == '\t' || text[len - 1] == '\r')) text[--len] = 0;
        brace = len && text[len - 1] == '}' ? strrchr(text, '{') : NULL;
    }
    if (brace) {
        const char *p = brace + 1;
        if (!number(&p, 0, UINT32_MAX, &v) || *p != '}' || !end_of(ctx, p + 1)) return xc_error(ctx, "invalid raw word '%s'", brace);
        raw = (uint32_t)v;
        has_raw = 1;
        *brace = 0;
    }
    s = skip(text);
    opcode = xxbyte_gamemaker_opcode(mode, (uint32_t)id);
    if (opcode < 0) return xc_error(ctx, "bytecode %u has no %s", (unsigned)mode, xxbyte_gamemaker_id_name((uint32_t)id));
    switch (id) {
        case XXBYTE_GAMEMAKER_ID_CMP: {
            uint32_t kind;
            for (kind = 1; kind <= 6; ++kind) {
                const char *k = xxbyte_gamemaker_comparison_name(kind);
                size_t len = strlen(k);
                if (ieqn(s, len, k) && (s[len] == 0 || isspace((unsigned char)s[len]))) {
                    s += len;
                    break;
                }
            }
            if (kind > 6) {
                if (mode <= 14 || !number(&s, 0, 255, &v)) return xc_error(ctx, "invalid comparison '%s'", s);
                kind = (uint32_t)v;
            }
            if (!end_of(ctx, s)) return 0;
            if (mode <= 14) opcode = 0x10 + (int32_t)kind;
            else v16 = kind << 8;
            put32(code, &n, ((uint32_t)opcode << 24) | (t2 << 20) | (t1 << 16) | v16);
            break;
        }
        case XXBYTE_GAMEMAKER_ID_POP:
            if (t1 == XXBYTE_GAMEMAKER_TYPE_INT16) {
                if (!number(&s, 0, 65535, &v) || !end_of(ctx, s)) return xc_error(ctx, "pop.e takes a 16-bit number");
                put32(code, &n, ((uint32_t)opcode << 24) | (t2 << 20) | (t1 << 16) | (uint32_t)v);
            } else {
                int32_t instance;
                uint32_t ref;
                if (!variable(ctx, &s, &instance, &ref) || !end_of(ctx, s)) return 0;
                put32(code, &n, ((uint32_t)opcode << 24) | (t2 << 20) | (t1 << 16) | ((uint32_t)instance & 0xFFFFu));
                put32(code, &n, ref);
            }
            break;
        case XXBYTE_GAMEMAKER_ID_PUSH:
        case XXBYTE_GAMEMAKER_ID_PUSHI:
        case XXBYTE_GAMEMAKER_ID_PUSHLOC:
        case XXBYTE_GAMEMAKER_ID_PUSHGLB:
        case XXBYTE_GAMEMAKER_ID_PUSHBLTN: {
            uint32_t head = ((uint32_t)opcode << 24) | (t1 << 16);
            switch (t1) {
                case XXBYTE_GAMEMAKER_TYPE_DOUBLE: {
                    uint64_t bits;
                    double d;
                    if (*s == '#') {
                        ++s;
                        if (!number(&s, 0, INT64_MAX, &v)) {
                            /* bits above 2^63 */
                            const char *p = s;
                            uint64_t u = 0;
                            int digits = 0;
                            if (p[0] != '0' || (p[1] != 'x' && p[1] != 'X')) return xc_error(ctx, "invalid double bits '%s'", s);
                            for (p += 2; isxdigit((unsigned char)*p); ++p, ++digits)
                                u = (u << 4) | (uint64_t)(isdigit((unsigned char)*p) ? *p - '0' : (tolower((unsigned char)*p) - 'a' + 10));
                            if (!digits || digits > 16) return xc_error(ctx, "invalid double bits '%s'", s);
                            bits = u;
                            s = p;
                        } else bits = (uint64_t)v;
                    } else {
                        char *e = NULL;
                        if (ieqn(s, 3, "NaN") && !isalnum((unsigned char)s[3])) {
                            bits = UINT64_C(0xFFF8000000000000);
                            s += 3;
                        } else if (ieqn(s, 8, "Infinity") && !isalnum((unsigned char)s[8])) {
                            bits = UINT64_C(0x7FF0000000000000);
                            s += 8;
                        } else if (ieqn(s, 9, "-Infinity") && !isalnum((unsigned char)s[9])) {
                            bits = UINT64_C(0xFFF0000000000000);
                            s += 9;
                        } else {
                            if (!(isdigit((unsigned char)*s) || ((*s == '-' || *s == '+' || *s == '.') && s[1]))) return xc_error(ctx, "invalid double '%s'", s);
                            d = xc_strtod_c(s, &e);
                            if (e == s) return xc_error(ctx, "invalid double '%s'", s);
                            memcpy(&bits, &d, sizeof(bits));
                            s = e;
                        }
                    }
                    if (!end_of(ctx, s)) return 0;
                    put32(code, &n, head);
                    put32(code, &n, (uint32_t)bits);
                    put32(code, &n, (uint32_t)(bits >> 32));
                    break;
                }
                case XXBYTE_GAMEMAKER_TYPE_INT64:
                    if (!number(&s, INT64_MIN, INT64_MAX, &v) || !end_of(ctx, s)) return xc_error(ctx, "invalid Int64 operand");
                    put32(code, &n, head);
                    put32(code, &n, (uint32_t)(uint64_t)v);
                    put32(code, &n, (uint32_t)((uint64_t)v >> 32));
                    break;
                case XXBYTE_GAMEMAKER_TYPE_INT32:
                    if (!number(&s, INT32_MIN, INT32_MAX, &v) || !end_of(ctx, s)) return xc_error(ctx, "invalid Int32 operand");
                    put32(code, &n, head);
                    put32(code, &n, (uint32_t)(int32_t)v);
                    break;
                case XXBYTE_GAMEMAKER_TYPE_INT16:
                    if (!number(&s, -32768, 32767, &v) || !end_of(ctx, s)) return xc_error(ctx, "invalid Int16 operand (-32768..32767)");
                    put32(code, &n, head | ((uint32_t)v & 0xFFFFu));
                    break;
                case XXBYTE_GAMEMAKER_TYPE_STRING:
                    if (*s == '"') {
                        /* UTMT's "text"@index: the index counts */
                        for (++s; *s && *s != '"'; ++s)
                            if (*s == '\\' && s[1]) ++s;
                        if (*s != '"') return xc_error(ctx, "unterminated string");
                        ++s;
                    }
                    if (*s != '@') return xc_error(ctx, "push.s takes @index");
                    ++s;
                    if (!number(&s, 0, UINT32_MAX, &v) || !end_of(ctx, s)) return xc_error(ctx, "invalid string index");
                    put32(code, &n, head);
                    put32(code, &n, (uint32_t)v);
                    break;
                case XXBYTE_GAMEMAKER_TYPE_VARIABLE: {
                    int32_t instance;
                    uint32_t ref;
                    if (!variable(ctx, &s, &instance, &ref) || !end_of(ctx, s)) return 0;
                    put32(code, &n, head | ((uint32_t)instance & 0xFFFFu));
                    put32(code, &n, ref);
                    break;
                }
                default:
                    if (!end_of(ctx, s)) return 0;
                    put32(code, &n, head);
                    break;
            }
            break;
        }
        case XXBYTE_GAMEMAKER_ID_DUP: {
            int64_t count, extra = -1;
            if (!number(&s, 0, 255, &count)) return xc_error(ctx, "dup takes a count (0..255)");
            s = skip(s);
            if (*s && !number(&s, 0, 127, &extra)) return xc_error(ctx, "invalid dup extra (0..127)");
            if (!end_of(ctx, s)) return 0;
            v16 = (uint32_t)count | (extra < 0 ? 0u : (uint32_t)(extra == 0 ? 0x80 : extra) << 8);
            put32(code, &n, ((uint32_t)opcode << 24) | (t1 << 16) | v16);
            break;
        }
        case XXBYTE_GAMEMAKER_ID_CALLV:
            if (!number(&s, 0, 255, &v) || !end_of(ctx, s)) return xc_error(ctx, "callv takes an argument count (0..255)");
            put32(code, &n, ((uint32_t)opcode << 24) | (t1 << 16) | (uint32_t)v);
            break;
        case XXBYTE_GAMEMAKER_ID_CALL: {
            int64_t ref, argc;
            if (*s != '#') return xc_error(ctx, "functions are assembled from their reference word ('#word(argc=N)'), not by name");
            ++s;
            if (!number(&s, 0, UINT32_MAX, &ref)) return xc_error(ctx, "invalid function reference");
            s = skip(s);
            if (strncmp(s, "(argc=", 6) != 0) return xc_error(ctx, "call takes #word(argc=N)");
            s += 6;
            if (!number(&s, 0, 65535, &argc) || *s != ')' || !end_of(ctx, s + 1)) return xc_error(ctx, "invalid argument count");
            put32(code, &n, ((uint32_t)opcode << 24) | (t1 << 16) | (uint32_t)argc);
            put32(code, &n, (uint32_t)ref);
            break;
        }
        case XXBYTE_GAMEMAKER_ID_B:
        case XXBYTE_GAMEMAKER_ID_BT:
        case XXBYTE_GAMEMAKER_ID_BF:
        case XXBYTE_GAMEMAKER_ID_PUSHENV:
        case XXBYTE_GAMEMAKER_ID_POPENV: {
            uint32_t field;
            if (!strncmp(s, "<drop>", 6)) {
                s += 6;
                field = 0xF00000u;
            } else {
                /* 13/14: 24-bit signed; 15+: sign bit 22, bit 23 a value bit of a positive offset */
                if (!number(&s, mode <= 14 ? -0x800000 : -0x400000, mode <= 14 ? 0x7FFFFF : 0xBFFFFF, &v)) return xc_error(ctx, "invalid branch offset (words)");
                if ((mode > 14 && v >= 0x400000 && v < 0x800000) || v == -0x100000) return xc_error(ctx, "branch offset %lld cannot be encoded", (long long)v);
                field = (uint32_t)v & (mode <= 14 ? 0xFFFFFFu : v < 0 ? 0x7FFFFFu : 0xFFFFFFu);
            }
            if (!end_of(ctx, s)) return 0;
            put32(code, &n, ((uint32_t)opcode << 24) | field);
            break;
        }
        case XXBYTE_GAMEMAKER_ID_BREAK:
            if (!number(&s, -32768, 32767, &v)) return xc_error(ctx, "break takes a code (-32768..32767)");
            v16 = (uint32_t)v & 0xFFFFu;
            goto break_operand;
        default:
            if (id >= XXBYTE_GAMEMAKER_ID_CHKINDEX && id <= XXBYTE_GAMEMAKER_ID_PUSHREF) {
                v16 = (uint32_t)xxbyte_gamemaker_break_code((uint32_t)id) & 0xFFFFu;
            break_operand:
                word = ((uint32_t)opcode << 24) | (t1 << 16) | v16;
                s = skip(s);
                if (mode >= 17 && t1 == XXBYTE_GAMEMAKER_TYPE_INT32) {
                    if (!number(&s, INT32_MIN, INT32_MAX, &v) || !end_of(ctx, s)) return xc_error(ctx, "%s.i takes an Int32", name);
                    put32(code, &n, word);
                    put32(code, &n, (uint32_t)(int32_t)v);
                } else {
                    if (!end_of(ctx, s)) return 0;
                    put32(code, &n, word);
                }
                break;
            }
            /* conv, arithmetic and the one-type instructions */
            if (!end_of(ctx, s)) return 0;
            put32(code, &n, ((uint32_t)opcode << 24) | (t2 << 20) | (t1 << 16));
            break;
    }
    {
        char a[512], b[512];
        uint32_t len_a = 0, len_b = 0;
        size_t fa = format(mode, code, n, a, sizeof(a), &len_a);
        if (!fa || len_a != n) return xc_error(ctx, "internal: %s does not decode", name);
        if (has_raw) {
            uint8_t alt[16];
            char *cut;
            memcpy(alt, code, n);
            alt[0] = (uint8_t)raw;
            alt[1] = (uint8_t)(raw >> 8);
            alt[2] = (uint8_t)(raw >> 16);
            alt[3] = (uint8_t)(raw >> 24);
            if (!format(mode, alt, n, b, sizeof(b), &len_b) || len_b != n) return xc_error(ctx, "raw word 0x%08X does not decode as %s", (unsigned)raw, name);
            cut = strstr(b, " {0x");
            if (cut) *cut = 0;
            if (strcmp(a, b) != 0) return xc_error(ctx, "raw word 0x%08X is not %s (it is '%s')", (unsigned)raw, name, b);
            memcpy(code, alt, 4);
        }
    }
    *bytes = (uint8_t *)xx_mem_alloc(n);
    if (!*bytes) return xc_error(ctx, "out of memory");
    memcpy(*bytes, code, n);
    *size = n;
    return 1;
}

#else
int xc_gamemaker_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "GameMaker support is disabled");
}

int xc_encode_gamemaker(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "GameMaker support is disabled");
}
#endif
