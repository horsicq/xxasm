/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Luau (Roblox) bytecode assembler: one instruction per line, the
 * text xxbyte prints for it (xxbyte_luau.h), with the operand layout taken
 * from xxbyte's opcode table (xxbyte_luau_opcode_info_get). Every
 * instruction is checked by decoding it again with xxbyte.
 *
 *   LOADN R1 -1            GETTABLEKS R4 R0 K0 slot=156
 *   JUMP L1                JUMPXEQKN R0 K3 L2 NOT
 *   GETIMPORT R2 1 [K0]    FORGLOOP R2 L0 2 [inext]
 *
 * Processors luau (version 14), luau3 .. luau14, luau100 / luau-classes;
 * the version decides which opcodes exist. Branch operands are
 * expressions giving the absolute byte target (labels, 0x14, . + 8); the
 * address is the byte offset in the function's code, so a function starts
 * at origin 0. "[...]" constant annotations at the end of a line (and
 * after the K operand of SUBRK and DIVRK) are accepted and ignored, except
 * that a complete quoted string annotation ('text') gives the slot field of
 * the slot opcodes its default, the low byte of the Luau string hash;
 * slot=N sets it explicitly, without either it is 0. GETIMPORT needs its
 * import path as constant indices ("[K1.K2]"); a public NEWCLASSMEMBER
 * its AUX constant ("[public] [K5]"). Fields the opcode does not use are
 * written as zero.
 */
#include "xxasm_internal.h"
#if XXASM_USE_LUAU
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_luau.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct luau_line {
    xc_context *ctx;
    char *p; /* the unparsed rest */
} luau_line;

static int lieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static char *next_token(luau_line *l)
{
    char *s = l->p, *e;
    while (isspace((unsigned char)*s)) ++s;
    if (!*s) {
        l->p = s;
        return NULL;
    }
    e = s;
    while (*e && !isspace((unsigned char)*e)) ++e;
    if (*e) *e++ = 0;
    l->p = e;
    return s;
}

static char *peek_token(luau_line *l, size_t *length)
{
    char *s = l->p, *e;
    while (isspace((unsigned char)*s)) ++s;
    e = s;
    while (*e && !isspace((unsigned char)*e)) ++e;
    *length = (size_t)(e - s);
    return s;
}

/* A decimal or 0x integer with an optional sign, the whole token. */
static int parse_int(const char *s, int64_t *value)
{
    int neg = 0;
    uint64_t v = 0;
    int digits = 0;
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        for (s += 2; isxdigit((unsigned char)*s); ++s, ++digits) {
            if (v > 0xFFFFFFFFFull) return 0;
            v = v * 16 + (uint64_t)(isdigit((unsigned char)*s) ? *s - '0' : tolower((unsigned char)*s) - 'a' + 10);
        }
    } else {
        for (; isdigit((unsigned char)*s); ++s, ++digits) {
            if (v > 0xFFFFFFFFFull) return 0;
            v = v * 10 + (uint64_t)(*s - '0');
        }
    }
    if (!digits || *s) return 0;
    *value = neg ? -(int64_t)v : (int64_t)v;
    return 1;
}

static int number(luau_line *l, const char *what, int64_t lo, int64_t hi, int64_t *value)
{
    char *t = next_token(l);
    if (t == NULL) return xc_error(l->ctx, "missing %s", what);
    if (!parse_int(t, value)) {
        uint64_t v;
        if (!xc_eval(l->ctx, t, &v)) return 0;
        *value = (int64_t)v;
    }
    if (*value < lo || *value > hi) return xc_error(l->ctx, "%s %lld out of range %lld..%lld", what, (long long)*value, (long long)lo, (long long)hi);
    return 1;
}

/* R<n>, U<n>, K<n>, P<n>. */
static int indexed(luau_line *l, char prefix, int64_t lo, int64_t hi, int64_t *value)
{
    static const char *names[] = {"register", "upvalue", "constant", "function"};
    const char *what = names[prefix == 'R' ? 0 : prefix == 'U' ? 1 : prefix == 'K' ? 2 : 3];
    char *t = next_token(l);
    if (t == NULL) return xc_error(l->ctx, "missing %s", what);
    if (toupper((unsigned char)t[0]) != prefix || !parse_int(t + 1, value) || t[1] == '+') return xc_error(l->ctx, "expected %c<n> (%s), got '%s'", prefix, what, t);
    if (*value < lo || *value > hi) return xc_error(l->ctx, "%s %c%lld out of range", what, prefix, (long long)*value);
    return 1;
}

static int keyword(luau_line *l, const char *word)
{
    size_t n;
    char *t = peek_token(l, &n);
    if (n == strlen(word) && !strncmp(t, word, n)) {
        (void)next_token(l);
        return 1;
    }
    return 0;
}

static int bracketed(luau_line *l, const char *what, int64_t lo, int64_t hi, int64_t *value)
{
    char *t = next_token(l);
    size_t n;
    if (t == NULL || t[0] != '[' || (n = strlen(t)) < 3 || t[n - 1] != ']') return xc_error(l->ctx, "expected [%s]", what);
    t[n - 1] = 0;
    if (!parse_int(t + 1, value)) return xc_error(l->ctx, "invalid [%s]", what);
    if (*value < lo || *value > hi) return xc_error(l->ctx, "%s %lld out of range", what, (long long)*value);
    return 1;
}

/* The branch item: an expression for the absolute byte target; the
 * instruction count from the next one (D jumps, JUMPX) or the one after
 * (FASTCALL family). */
static int branch(luau_line *l, int skip, int64_t lo, int64_t hi, int64_t *field)
{
    xc_context *ctx = l->ctx;
    char *t = next_token(l);
    uint64_t v;
    int64_t delta;
    if (t == NULL) return xc_error(ctx, "missing branch target");
    if (!xc_eval(ctx, t, &v)) return 0;
    if (!ctx->final && ctx->unresolved) {
        *field = 0;
        return 1;
    }
    delta = (int64_t)v - (int64_t)ctx->pc;
    if (delta % 4) return xc_error(ctx, "branch target 0x%llx is not a multiple of 4 from the instruction", (unsigned long long)v);
    *field = delta / 4 - skip;
    if (*field < lo || *field > hi) return xc_error(ctx, "branch target 0x%llx out of range", (unsigned long long)v);
    return 1;
}

static int fastcall_op(uint32_t op)
{
    return op == XXBYTE_LUAU_OP_FASTCALL || op == XXBYTE_LUAU_OP_FASTCALL1 || op == XXBYTE_LUAU_OP_FASTCALL2 || op == XXBYTE_LUAU_OP_FASTCALL2K ||
           op == XXBYTE_LUAU_OP_FASTCALL3 || op == XXBYTE_LUAU_OP_FASTPCALL || op == XXBYTE_LUAU_OP_FINCONSTRUCT;
}

/* Removes trailing name=value extras. */
static int take_extras(xc_context *ctx, char *text, int64_t *slot, int64_t *args, int64_t *hits)
{
    for (;;) {
        size_t n = strlen(text);
        char *t, *eq;
        int64_t v;
        while (n && isspace((unsigned char)text[n - 1])) text[--n] = 0;
        t = text + n;
        while (t > text && !isspace((unsigned char)t[-1])) --t;
        eq = strchr(t, '=');
        if (eq == NULL || t[0] == '[' || !parse_int(eq + 1, &v)) return 1;
        *eq = 0;
        if (!strcmp(t, "slot")) {
            if (*slot >= 0) return xc_error(ctx, "slot= given twice");
            if (v < 0 || v > 255) return xc_error(ctx, "slot= out of range 0..255");
            *slot = v;
        } else if (!strcmp(t, "args")) {
            if (*args >= 0) return xc_error(ctx, "args= given twice");
            if (v < 0 || v > 255) return xc_error(ctx, "args= out of range 0..255");
            *args = v;
        } else if (!strcmp(t, "hits")) {
            if (*hits >= 0) return xc_error(ctx, "hits= given twice");
            if (v < 0 || v > 0xFFFFFF) return xc_error(ctx, "hits= out of range 0..16777215");
            *hits = v;
        } else {
            *eq = '=';
            return 1;
        }
        *t = 0;
    }
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* GETIMPORT's path "[K1.K2.K3]" (or "[]"). */
static int import_path(const char *s, size_t n, uint32_t *aux)
{
    uint32_t count = 0, ids[3] = {0, 0, 0};
    size_t i = 1;
    if (n < 2 || s[0] != '[' || s[n - 1] != ']') return 0;
    while (i < n - 1) {
        uint32_t v = 0;
        size_t digits = 0;
        if (count == 3 || (s[i] != 'K' && s[i] != 'k')) return 0;
        for (++i; i < n - 1 && isdigit((unsigned char)s[i]); ++i, ++digits) {
            v = v * 10 + (uint32_t)(s[i] - '0');
            if (v > 1023) return 0;
        }
        if (!digits) return 0;
        ids[count++] = v;
        if (i < n - 1) {
            if (s[i] != '.' || i + 1 == n - 1) return 0;
            ++i;
        }
    }
    *aux = (count << 30) | (ids[0] << 20) | (ids[1] << 10) | ids[2];
    return 1;
}

/* An annotation: "[...]" over the whole of s (no checks inside). */
static int annotation(const char *s, size_t n)
{
    return n >= 2 && s[0] == '[' && s[n - 1] == ']';
}

static int encode(xc_context *ctx, uint32_t mode, const char *name, char *text, uint8_t out[8], size_t *size)
{
    xxbyte_luau_opcode_info info;
    int32_t op = xxbyte_luau_opcode_from_name(mode, name);
    luau_line l;
    uint32_t A = 0, B = 0, C = 0, aux = 0, word;
    int64_t v, slot = -1, args = -1, hits = -1, D = 0, E = 0;
    int have_d = 0, have_e = 0, slot_item = 0;
    const char *s;
    char *ann = NULL;
    size_t ann_n = 0;
    if (op < 0) {
        int32_t any = xxbyte_luau_opcode_from_name(XXBYTE_LUAU_MODE_CLASSES, name);
        if (any >= 0 && xxbyte_luau_opcode_info_get(XXBYTE_LUAU_MODE_CLASSES, (uint32_t)any, &info))
            return xc_error(ctx, "%s needs Luau bytecode version %u (processor luau%u)", info.name, info.min_version, info.min_version);
        return xc_error(ctx, "unknown Luau instruction '%s'", name);
    }
    if (!xxbyte_luau_opcode_info_get(mode, (uint32_t)op, &info)) return xc_error(ctx, "internal: no Luau opcode info");
    if (!take_extras(ctx, text, &slot, &args, &hits)) return 0;
    l.ctx = ctx;
    l.p = text;
    for (s = info.syntax; *s; ++s) {
        switch (*s) {
            case 'a': if (!indexed(&l, 'R', 0, 255, &v)) return 0; A = (uint32_t)v; break;
            case 'b': if (!indexed(&l, 'R', 0, 255, &v)) return 0; B = (uint32_t)v; break;
            case 'c': if (!indexed(&l, 'R', 0, 255, &v)) return 0; C = (uint32_t)v; break;
            case 'x': if (!indexed(&l, 'R', INT32_MIN, INT32_MAX, &v)) return 0; aux = (uint32_t)(int32_t)v; break;
            case 'y': if (!indexed(&l, 'R', 0, 255, &v)) return 0; aux |= (uint32_t)v; break;
            case 'z': if (!indexed(&l, 'R', 0, 255, &v)) return 0; aux |= (uint32_t)v << 8; break;
            case 'u': if (!indexed(&l, 'U', 0, 255, &v)) return 0; B = (uint32_t)v; break;
            case 'v': if (!indexed(&l, 'U', 0, 255, &v)) return 0; C = (uint32_t)v; break;
            case 'k': if (!indexed(&l, 'K', INT16_MIN, INT16_MAX, &D)) return 0; have_d = 1; break;
            case 'K': if (!indexed(&l, 'K', 0, 255, &v)) return 0; C = (uint32_t)v; break;
            case 'j': {
                char *rest;
                if (!indexed(&l, 'K', 0, 255, &v)) return 0;
                B = (uint32_t)v;
                rest = l.p;
                while (isspace((unsigned char)*rest)) ++rest;
                if (*rest == '[') {
                    /* the annotation runs to the last operand */
                    char *end = rest + strlen(rest);
                    while (end > rest && isspace((unsigned char)end[-1])) --end;
                    while (end > rest && !isspace((unsigned char)end[-1])) --end;
                    if (end == rest) return xc_error(ctx, "missing register after the annotation");
                    end[-1] = 0;
                    ann = rest;
                    ann_n = strlen(rest);
                    while (ann_n && isspace((unsigned char)ann[ann_n - 1])) ann[--ann_n] = 0;
                    if (!annotation(ann, ann_n)) return xc_error(ctx, "invalid annotation");
                    l.p = end;
                }
                break;
            }
            case 'q': if (!indexed(&l, 'K', INT32_MIN, INT32_MAX, &v)) return 0; aux = (uint32_t)(int32_t)v; break;
            case 'Q': if (!indexed(&l, 'K', 0, 0xFFFFFF, &v)) return 0; aux |= (uint32_t)v; break;
            case 'w': if (!indexed(&l, 'K', 0, 0xFFFF, &v)) return 0; aux |= (uint32_t)v; break;
            case 'p': if (!indexed(&l, 'P', INT16_MIN, INT16_MAX, &D)) return 0; have_d = 1; break;
            case 'g': {
                char *rest;
                size_t n;
                if (!number(&l, "import constant", INT16_MIN, INT16_MAX, &D)) return 0;
                have_d = 1;
                rest = l.p;
                while (isspace((unsigned char)*rest)) ++rest;
                n = strlen(rest);
                while (n && isspace((unsigned char)rest[n - 1])) rest[--n] = 0;
                if (!import_path(rest, n, &aux)) return xc_error(ctx, "GETIMPORT needs its import path as constant indices, [K1] to [K1.K2.K3]");
                l.p = rest + n;
                break;
            }
            case 'A': case 'F':
                if (*s == 'F') {
                    char *t = next_token(&l);
                    if (t == NULL || (strcmp(t, "pcall") && strcmp(t, "xpcall"))) return xc_error(ctx, "expected pcall or xpcall");
                    A = t[0] == 'x';
                } else {
                    if (!number(&l, "A", 0, 255, &v)) return 0;
                    A = (uint32_t)v;
                }
                break;
            case 'B': if (!number(&l, "B", 0, 255, &v)) return 0; B = (uint32_t)v; break;
            case 'D': if (!number(&l, "D", INT16_MIN, INT16_MAX, &D)) return 0; have_d = 1; break;
            case '1': if (!number(&l, "count", -1, 254, &v)) return 0; B = (uint32_t)(v + 1); break;
            case '2': if (!number(&l, "count", -1, 254, &v)) return 0; C = (uint32_t)(v + 1); break;
            case '3': if (!number(&l, "index", 1, 256, &v)) return 0; C = (uint32_t)(v - 1); break;
            case 'n':
                if (!number(&l, "hash size", INT32_MIN, 0x80000000ll, &v)) return 0;
                if (v == 0) B = 0;
                else {
                    uint32_t u = (uint32_t)(int32_t)(v == 0x80000000ll ? INT32_MIN : v), b = 1;
                    if (u & (u - 1)) return xc_error(ctx, "hash size %lld is not 0 or a power of 2", (long long)v);
                    while ((UINT32_C(1) << (b - 1)) != u) ++b;
                    B = b;
                }
                break;
            case 'N': case 'Z':
                if (*s == 'Z' && !keyword(&l, "slot")) return xc_error(ctx, "expected slot <n>");
                if (!number(&l, "value", INT32_MIN, UINT32_MAX, &v)) return 0;
                aux = (uint32_t)v;
                break;
            case 's': if (!bracketed(&l, "n", INT32_MIN, INT32_MAX, &v)) return 0; aux = (uint32_t)(int32_t)v; break;
            case 'h': {
                char *t = next_token(&l);
                if (t == NULL || t[0] != '#' || !parse_int(t + 1, &v) || v < INT32_MIN || v > INT32_MAX) return xc_error(ctx, "expected #<proto id>");
                aux = (uint32_t)(int32_t)v;
                break;
            }
            case 'L': {
                int64_t f;
                if (fastcall_op((uint32_t)op)) {
                    if (!branch(&l, 2, 0, 255, &f)) return 0;
                    C = (uint32_t)f;
                } else if (op == XXBYTE_LUAU_OP_JUMPX) {
                    if (!branch(&l, 1, -0x800000, 0x7FFFFF, &E)) return 0;
                    have_e = 1;
                } else {
                    if (!branch(&l, 1, INT16_MIN, INT16_MAX, &D)) return 0;
                    have_d = 1;
                }
                break;
            }
            case 'l': {
                size_t n;
                char *t = peek_token(&l, &n);
                if (n && t[0] == '+') {
                    (void)next_token(&l);
                    if (!parse_int(t + 1, &v) || v < 1 || v > 255) return xc_error(ctx, "LOADB skip +%s out of range 1..255", t + 1);
                    C = (uint32_t)v;
                }
                break;
            }
            case 'f':
                if (!number(&l, "variable count", 0, 255, &v)) return 0;
                aux = (uint32_t)v;
                if (keyword(&l, "[inext]")) aux |= 0x80000000u;
                break;
            case 'o': if (!number(&l, "boolean", 0, 1, &v)) return 0; aux = (uint32_t)v; break;
            case '!': if (keyword(&l, "NOT")) aux |= 0x80000000u; break;
            case 'T': {
                char *t = next_token(&l);
                if (t == NULL) return xc_error(ctx, "expected VAL, REF or UPVAL");
                if (!strcmp(t, "VAL")) A = 0;
                else if (!strcmp(t, "REF")) A = 1;
                else if (!strcmp(t, "UPVAL")) A = 2;
                else return xc_error(ctx, "expected VAL, REF or UPVAL");
                if (!indexed(&l, A == 2 ? 'U' : 'R', 0, 255, &v)) return 0;
                B = (uint32_t)v;
                break;
            }
            case '@': slot_item = 1; break;
            case '#': if (args >= 0) B = (uint32_t)args; args = -1; break;
            case 'H': if (hits >= 0) E = hits; have_e = 1; hits = -1; break;
            case 'M':
                if (!indexed(&l, 'R', 0, 255, &v)) return 0;
                A = (uint32_t)v;
                if (!indexed(&l, 'R', 0, 255, &v)) return 0;
                C = (uint32_t)v;
                if (keyword(&l, "[public]")) {
                    char *rest = l.p;
                    size_t n;
                    while (isspace((unsigned char)*rest)) ++rest;
                    n = strlen(rest);
                    while (n && isspace((unsigned char)rest[n - 1])) rest[--n] = 0;
                    if (n < 4 || rest[0] != '[' || (rest[1] != 'K' && rest[1] != 'k') || rest[n - 1] != ']') return xc_error(ctx, "a public NEWCLASSMEMBER needs its constant as [K<n>]");
                    rest[n - 1] = 0;
                    if (!parse_int(rest + 2, &v) || v < INT32_MIN || v > INT32_MAX) return xc_error(ctx, "invalid constant [%s]", rest + 1);
                    aux = (uint32_t)(int32_t)v;
                    l.p = rest + n;
                    B = 0;
                } else {
                    if (!number(&l, "private slot", 0, 255, &v)) return 0;
                    aux = (uint32_t)v;
                    if (!keyword(&l, "[private]")) return xc_error(ctx, "expected [public] or <slot> [private]");
                    B = 1;
                }
                break;
            case 'X':
                if (!indexed(&l, 'R', 0, 255, &v)) return 0;
                A = (uint32_t)v;
                if (keyword(&l, "no_base")) B = 0xFF;
                else {
                    if (!indexed(&l, 'R', 0, 254, &v)) return 0;
                    B = (uint32_t)v;
                }
                if (!indexed(&l, 'K', INT32_MIN, INT32_MAX, &v)) return 0;
                aux = (uint32_t)(int32_t)v;
                if (!number(&l, "C", 0, 255, &v)) return 0;
                C = (uint32_t)v;
                break;
            case 'G':
                if (!number(&l, "private slot", 0, 255, &v)) return 0;
                aux = (uint32_t)v;
                if (keyword(&l, "[static]")) aux |= 0x100u;
                else if (!keyword(&l, "[instance]")) return xc_error(ctx, "expected [instance] or [static]");
                if (keyword(&l, "[namecall]")) aux |= 0x200u;
                break;
            case 'S': if (!number(&l, "private slot", 0, 255, &v)) return 0; aux = (uint32_t)v; break;
            default: return xc_error(ctx, "internal: Luau syntax item '%c'", *s);
        }
    }
    /* what is left: one "[...]" annotation, where luau prints one */
    {
        char *rest = l.p;
        size_t n;
        while (isspace((unsigned char)*rest)) ++rest;
        n = strlen(rest);
        while (n && isspace((unsigned char)rest[n - 1])) rest[--n] = 0;
        if (n) {
            if (!info.annotated || ann != NULL || !annotation(rest, n)) return xc_error(ctx, "unexpected text '%s'", rest);
            ann = rest;
            ann_n = n;
        }
    }
    if (args >= 0) return xc_error(ctx, "args= applies to FASTPCALL");
    if (hits >= 0) return xc_error(ctx, "hits= applies to COVERAGE");
    if (slot_item) {
        if (slot >= 0) C = (uint32_t)slot;
        else if (ann != NULL) {
            uint8_t str[64];
            size_t n = 0;
            if (xxbyte_luau_annotation_string(ann + 1, ann_n - 2, str, sizeof(str), &n)) C = xxbyte_luau_string_hash(str, n) & 0xFFu;
        }
    } else if (slot >= 0) {
        return xc_error(ctx, "slot= applies to the GETGLOBAL, SETGLOBAL, GETTABLEKS, SETTABLEKS, NAMECALL and *UDATA* instructions");
    }
    word = (uint32_t)op | (A << 8);
    if (have_e) word |= ((uint32_t)E & 0xFFFFFFu) << 8;
    else if (have_d) word |= ((uint32_t)D & 0xFFFFu) << 16;
    else word |= (B << 16) | (C << 24);
    if (have_d && (B || C)) return xc_error(ctx, "internal: Luau D and B/C both set");
    put32(out, word);
    *size = 4;
    if (info.words == 2) {
        put32(out + 4, aux);
        *size = 8;
    }
    return 1;
}

int xc_luau_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid Luau mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_LUAU, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid Luau bytecode version");
}

int xc_encode_luau(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    uint8_t out[8];
    size_t n = 0;
    xxbyte_instruction insn;
    uint8_t *p;
    if (!encode(ctx, mode, name, text, out, &n)) return 0;
    if (xxbyte_decode(XXBYTE_FAMILY_LUAU, mode, out, n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != n || insn.mnemonic == NULL ||
        !lieq(insn.mnemonic, name))
        return xc_error(ctx, "internal: Luau instruction does not decode as %s", name);
    p = (uint8_t *)xx_mem_alloc(n);
    if (p == NULL) return xc_error(ctx, "out of memory");
    memcpy(p, out, n);
    *bytes = p;
    *size = n;
    return 1;
}

#else
int xc_luau_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Luau support is disabled");
}

int xc_encode_luau(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Luau support is disabled");
}
#endif
