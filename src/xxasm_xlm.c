/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Excel 4.0 macro (XLM) formula token assembler, BIFF8 ([MS-XLS]
 * 2.5.198). Function and command numbers come from xxbyte's tables
 * (xxbyte_xlm_function_from_name, xxbyte_xlm_function_params), and every
 * token is checked by decoding it again with xxbyte.
 *
 * Syntax, one item per line:
 *   token lines   what xxbyte prints for one token, for example
 *                 ptgStr "calc", ptgStr u"wide", ptgInt 1, ptgNum 1.5,
 *                 ptgRefV $A$1, ptgArea3d xti_0!A1:$B$2, ptgRefN R[-1]C2,
 *                 ptgName name_1, ptgNameX xti_0, name_2,
 *                 ptgFunc CHAR, ptgFuncVar 1, EXEC, ptgFuncVarV 2?, ALERT,
 *                 ptgAttrIf 7, ptgAttrChoose 2 [8, 12, 16],
 *                 ptgAttrSpace 0, 3, ptgList xti_0, 0x0000, 1, 0, 0.
 *                 Strings take "" for a quote, \\ for a backslash, \xNN and
 *                 \uNNNN; u"..." is UTF-16. Unknown functions and commands
 *                 are FUNC_n and CMD_n. Unused bytes (ptgArray, ptgMem*,
 *                 ptgRefErr and the like) are written as zeros.
 *   formula TEXT  an Excel formula, without the leading "=", compiled to tokens:
 *                 formula EXEC("calc"), formula IF(A1>2,GOTO(R5C1),HALT()).
 *                 Constants: numbers (ptgInt for 0..65535, else ptgNum),
 *                 "strings" (UTF-16 when a character is above U+00FF; \xNN
 *                 and \uNNNN are escapes, other backslashes literal), TRUE,
 *                 FALSE, #DIV/0! and the other errors, {...}. References:
 *                 A1, $A$1, A1:B2, xti_N!A1, xti_N!#REF!, R[n]C[n] (ptgRefN,
 *                 ptgAreaN), name_N. Operators with Excel's precedence:
 *                 ':' then prefix + -, then %, ^, * /, + -, &, comparisons;
 *                 (x) is ptgParen, an empty argument or operand ptgMissArg
 *                 (as Excel shows it: "IF(,1)", "1+"). Functions
 *                 with a fixed parameter count use ptgFunc, others ptgFuncVar;
 *                 commands ptgFuncVar with the command bit; name_N(...) a
 *                 user-defined call (ptgName, the arguments, ptgFuncVar 255).
 *                 Operands of operators get the value class (ptgRefV,
 *                 ptgFuncV), everything else the reference class; use token
 *                 lines where the class matters.
 */
#include "xxasm_internal.h"
#include "xxasm_float.h"
#if XXASM_USE_XLM
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_xlm.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define XLM_MAX_BYTES 0x10000u
#define XLM_MAX_DEPTH 200

typedef struct xlm_out {
    uint8_t *p;
    size_t n, cap;
    int oom;
} xlm_out;

static void out_bytes(xlm_out *o, const void *data, size_t n)
{
    if (o->oom) return;
    if (o->n + n > XLM_MAX_BYTES) {
        o->oom = 2;
        return;
    }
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

static void out8(xlm_out *o, uint32_t v)
{
    uint8_t b = (uint8_t)v;
    out_bytes(o, &b, 1);
}

static void out16(xlm_out *o, uint32_t v)
{
    uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
    out_bytes(o, b, 2);
}

static void out32(xlm_out *o, uint32_t v)
{
    out16(o, v & 0xFFFFu);
    out16(o, v >> 16);
}

static void outz(xlm_out *o, size_t n)
{
    static const uint8_t z[16] = {0};
    while (n) {
        size_t k = n < sizeof(z) ? n : sizeof(z);
        out_bytes(o, z, k);
        n -= k;
    }
}

/* ---- lexical helpers ---- */

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

static int ieq(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (!b[i] || tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return b[n] == 0;
}

static int ident_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '.' || (unsigned char)c >= 0x80u;
}

/* Unsigned decimal or 0x hexadecimal. */
static int parse_uint(const char **ps, uint64_t max, uint32_t *v)
{
    const char *s = skip_ws(*ps);
    uint64_t x = 0;
    int digits = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        while (isxdigit((unsigned char)*s)) {
            x = x * 16u + (uint64_t)(isdigit((unsigned char)*s) ? *s - '0' : (tolower((unsigned char)*s) - 'a' + 10));
            if (x > max) return 0;
            ++s;
            ++digits;
        }
    } else {
        while (isdigit((unsigned char)*s)) {
            x = x * 10u + (uint64_t)(*s - '0');
            if (x > max) return 0;
            ++s;
            ++digits;
        }
    }
    if (!digits) return 0;
    *v = (uint32_t)x;
    *ps = s;
    return 1;
}

static int parse_sint(const char **ps, int32_t lo, int32_t hi, int32_t *v)
{
    const char *s = skip_ws(*ps);
    int neg = 0;
    uint32_t u;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    if (!parse_uint(&s, (uint64_t)(neg ? -(int64_t)lo : hi), &u)) return 0;
    *v = neg ? -(int32_t)u : (int32_t)u;
    if (*v < lo || *v > hi) return 0;
    *ps = s;
    return 1;
}

static int expect_char(const char **ps, char c)
{
    const char *s = skip_ws(*ps);
    if (*s != c) return 0;
    *ps = s + 1;
    return 1;
}

static int at_end(const char *s)
{
    return *skip_ws(s) == 0;
}

static int hexval(const char *s, int n, uint32_t *v)
{
    int i;
    *v = 0;
    for (i = 0; i < n; ++i) {
        if (!isxdigit((unsigned char)s[i])) return 0;
        *v = *v * 16u + (uint32_t)(isdigit((unsigned char)s[i]) ? s[i] - '0' : (tolower((unsigned char)s[i]) - 'a' + 10));
    }
    return 1;
}

/* One UTF-8 character; 0 on a bad sequence. */
static int utf8_char(const char **ps, uint32_t *c)
{
    const unsigned char *s = (const unsigned char *)*ps;
    int n, i;
    if (s[0] < 0x80u) {
        *c = s[0];
        n = 1;
    } else if ((s[0] & 0xE0u) == 0xC0u) {
        *c = s[0] & 0x1Fu;
        n = 2;
    } else if ((s[0] & 0xF0u) == 0xE0u) {
        *c = s[0] & 0x0Fu;
        n = 3;
    } else {
        return 0;
    }
    for (i = 1; i < n; ++i) {
        if ((s[i] & 0xC0u) != 0x80u) return 0;
        *c = *c << 6 | (s[i] & 0x3Fu);
    }
    if ((n == 2 && *c < 0x80u) || (n == 3 && *c < 0x800u)) return 0;
    *ps += n;
    return 1;
}

/*
 * A string literal into UTF-16 code units. exact: the token-line form
 * (\\ is a backslash); otherwise the formula form (a backslash not
 * starting \xNN or \uNNNN is literal).
 */
static int parse_string(const char **ps, int exact, uint16_t *units, uint32_t *count, int *wide)
{
    const char *s = skip_ws(*ps);
    uint32_t n = 0, c;
    *wide = 0;
    if (*s == 'u' && s[1] == '"') {
        *wide = 1;
        ++s;
    }
    if (*s != '"') return 0;
    ++s;
    for (;;) {
        if (*s == 0) return 0;
        if (*s == '"') {
            if (s[1] != '"') break;
            c = '"';
            s += 2;
        } else if (*s == '\\' && (s[1] == 'x' || s[1] == 'X') && hexval(s + 2, 2, &c)) {
            s += 4;
        } else if (*s == '\\' && s[1] == 'u' && hexval(s + 2, 4, &c)) {
            s += 6;
        } else if (*s == '\\' && exact) {
            if (s[1] != '\\') return 0;
            c = '\\';
            s += 2;
        } else if (!utf8_char(&s, &c)) {
            return 0;
        }
        if (n >= 255) return 0;
        units[n++] = (uint16_t)c;
    }
    *ps = s + 1;
    *count = n;
    return 1;
}

static void out_string(xlm_out *o, const uint16_t *units, uint32_t n, int wide)
{
    uint32_t i;
    for (i = 0; i < n && !wide; ++i)
        if (units[i] > 0xFFu) wide = 1;
    out8(o, 0x17);
    out8(o, n);
    out8(o, wide ? 1 : 0);
    for (i = 0; i < n; ++i) {
        if (wide) out16(o, units[i]);
        else out8(o, units[i]);
    }
}

/* ---- cells ---- */

typedef struct xlm_cell {
    uint32_t row, col; /* encoded row, column word */
} xlm_cell;

/* $A$1 / A1: the row and the column word with the relative bits. */
static int parse_a1(const char **ps, xlm_cell *cell)
{
    const char *s = *ps;
    int col_abs = 0, row_abs = 0, letters = 0;
    uint32_t col = 0, row;
    if (*s == '$') {
        col_abs = 1;
        ++s;
    }
    while (isalpha((unsigned char)*s) && letters < 4) {
        col = col * 26u + (uint32_t)(toupper((unsigned char)*s) - 'A' + 1);
        ++s;
        ++letters;
    }
    if (!letters || col == 0 || col > 0x4000u) return 0;
    if (*s == '$') {
        row_abs = 1;
        ++s;
    }
    if (!isdigit((unsigned char)*s)) return 0;
    {
        const char *t = s;
        if (!parse_uint(&t, 65536u, &row) || row == 0) return 0;
        s = t;
    }
    if (ident_char(*s) && *s != '.') return 0;
    cell->row = row - 1u;
    cell->col = (col - 1u) | (col_abs ? 0u : 0x4000u) | (row_abs ? 0u : 0x8000u);
    *ps = s;
    return 1;
}

/* R1C1 part of ptgRefN / ptgAreaN: R, R[n], Rn, then C, C[n], Cn. */
static int parse_r1c1(const char **ps, xlm_cell *cell)
{
    const char *s = *ps;
    int32_t off;
    uint32_t v;
    uint32_t row, colword = 0;
    if (*s != 'R' && *s != 'r') return 0;
    ++s;
    if (*s == '[') {
        ++s;
        if (!parse_sint(&s, -32768, 32767, &off) || *s != ']') return 0;
        ++s;
        row = (uint16_t)off;
        colword |= 0x8000u;
    } else if (isdigit((unsigned char)*s)) {
        if (!parse_uint(&s, 65536u, &v) || v == 0) return 0;
        row = v - 1u;
    } else {
        row = 0;
        colword |= 0x8000u;
    }
    if (*s != 'C' && *s != 'c') return 0;
    ++s;
    if (*s == '[') {
        ++s;
        if (!parse_sint(&s, -128, 127, &off) || *s != ']') return 0;
        ++s;
        colword |= 0x4000u | ((uint32_t)off & 0xFFu);
    } else if (isdigit((unsigned char)*s)) {
        if (!parse_uint(&s, 0x4000u, &v) || v == 0) return 0;
        colword |= v - 1u;
    } else {
        colword |= 0x4000u;
    }
    if (ident_char(*s) && *s != '.') return 0;
    cell->row = row;
    cell->col = colword;
    *ps = s;
    return 1;
}

static int parse_prefixed(const char **ps, const char *prefix, uint64_t max, uint32_t *v)
{
    const char *s = skip_ws(*ps);
    size_t n = strlen(prefix);
    if (strncmp(s, prefix, n) != 0) return 0;
    s += n;
    if (!isdigit((unsigned char)*s) || !parse_uint(&s, max, v)) return 0;
    if (ident_char(*s)) return 0;
    *ps = s;
    return 1;
}

static const struct {
    const char *text;
    uint8_t code;
} xlm_errors[] = {
    {"#NULL!", 0x00}, {"#DIV/0!", 0x07}, {"#VALUE!", 0x0F}, {"#REF!", 0x17}, {"#NAME?", 0x1D}, {"#NUM!", 0x24}, {"#N/A", 0x2A}, {"#GETTING_DATA", 0x2B},
};

static int parse_error(const char **ps, uint32_t *code)
{
    const char *s = skip_ws(*ps);
    size_t i;
    for (i = 0; i < sizeof(xlm_errors) / sizeof(xlm_errors[0]); ++i) {
        size_t n = strlen(xlm_errors[i].text);
        if (strncmp(s, xlm_errors[i].text, n) == 0) {
            *code = xlm_errors[i].code;
            *ps = s + n;
            return 1;
        }
    }
    if (strncmp(s, "#ERR", 4) == 0 && hexval(s + 4, 2, code)) {
        *ps = s + 6;
        return 1;
    }
    return 0;
}

/* Function (command 0) or command (1) by name, FUNC_n or CMD_n. */
static int parse_function(const char **ps, int allow_command, uint32_t *number, int *command)
{
    /* ptgFunc has a 16-bit index, ptgFuncVar 15 bits and the command bit */
    uint64_t max = allow_command ? 0x7FFFu : 0xFFFFu;
    const char *s = skip_ws(*ps), *start = s;
    char name[64];
    size_t n;
    int32_t f;
    uint32_t v;
    if (parse_prefixed(&s, "FUNC_", max, &v)) {
        *number = v;
        *command = 0;
        *ps = s;
        return 1;
    }
    if (allow_command && parse_prefixed(&s, "CMD_", 0x7FFFu, &v)) {
        *number = v;
        *command = 1;
        *ps = s;
        return 1;
    }
    while (ident_char(*s) || *s == ' ') ++s; /* "User Defined Function" */
    while (s > start && s[-1] == ' ') --s;
    n = (size_t)(s - start);
    if (n == 0 || n >= sizeof(name)) return 0;
    memcpy(name, start, n);
    name[n] = 0;
    f = xxbyte_xlm_function_from_name(name, 0);
    if (f >= 0) {
        *number = (uint32_t)f;
        *command = 0;
    } else if (allow_command && (f = xxbyte_xlm_function_from_name(name, 1)) >= 0) {
        *number = (uint32_t)f;
        *command = 1;
    } else if (ieq(name, n, "User Defined Function")) {
        *number = 255;
        *command = 0;
    } else {
        return 0;
    }
    *ps = s;
    return 1;
}

/* ---- token lines ---- */

enum {
    K_NONE,
    K_BARE,     /* no operand */
    K_STR,
    K_ERR,
    K_BOOL,
    K_INT,
    K_NUM,
    K_EXP,
    K_ARRAY,
    K_FUNC,
    K_FUNCVAR,
    K_NAME,
    K_REF,
    K_AREA,
    K_MEM,
    K_MEMFUNC,
    K_REFERR,
    K_AREAERR,
    K_REFN,
    K_AREAN,
    K_NAMEX,
    K_REF3D,
    K_AREA3D,
    K_REFERR3D,
    K_AREAERR3D
};

static const struct {
    const char *name;
    uint8_t ptg, kind;
} xlm_bases[] = {
    {"ptgExp", 0x01, K_EXP},     {"ptgTbl", 0x02, K_EXP},       {"ptgAdd", 0x03, K_BARE},     {"ptgSub", 0x04, K_BARE},    {"ptgMul", 0x05, K_BARE},
    {"ptgDiv", 0x06, K_BARE},    {"ptgPower", 0x07, K_BARE},    {"ptgConcat", 0x08, K_BARE},  {"ptgLT", 0x09, K_BARE},     {"ptgLE", 0x0A, K_BARE},
    {"ptgEQ", 0x0B, K_BARE},     {"ptgGE", 0x0C, K_BARE},       {"ptgGT", 0x0D, K_BARE},      {"ptgNE", 0x0E, K_BARE},     {"ptgIsect", 0x0F, K_BARE},
    {"ptgUnion", 0x10, K_BARE},  {"ptgRange", 0x11, K_BARE},    {"ptgUplus", 0x12, K_BARE},   {"ptgUminus", 0x13, K_BARE}, {"ptgPercent", 0x14, K_BARE},
    {"ptgParen", 0x15, K_BARE},  {"ptgMissArg", 0x16, K_BARE},  {"ptgStr", 0x17, K_STR},      {"ptgErr", 0x1C, K_ERR},     {"ptgBool", 0x1D, K_BOOL},
    {"ptgInt", 0x1E, K_INT},     {"ptgNum", 0x1F, K_NUM},
};

static const struct {
    const char *name;
    uint8_t index, kind;
} xlm_classes[] = {
    {"ptgArray", 0x00, K_ARRAY},     {"ptgFunc", 0x01, K_FUNC},         {"ptgFuncVar", 0x02, K_FUNCVAR},   {"ptgName", 0x03, K_NAME},
    {"ptgRef", 0x04, K_REF},         {"ptgArea", 0x05, K_AREA},         {"ptgMemArea", 0x06, K_MEM},       {"ptgMemErr", 0x07, K_MEM},
    {"ptgMemNoMem", 0x08, K_MEM},    {"ptgMemFunc", 0x09, K_MEMFUNC},   {"ptgRefErr", 0x0A, K_REFERR},     {"ptgAreaErr", 0x0B, K_AREAERR},
    {"ptgRefN", 0x0C, K_REFN},       {"ptgAreaN", 0x0D, K_AREAN},       {"ptgNameX", 0x19, K_NAMEX},       {"ptgRef3d", 0x1A, K_REF3D},
    {"ptgArea3d", 0x1B, K_AREA3D},   {"ptgRefErr3d", 0x1C, K_REFERR3D}, {"ptgAreaErr3d", 0x1D, K_AREAERR3D},
};

static const struct {
    const char *name;
    uint8_t type;
} xlm_attrs[] = {
    {"ptgAttrSemi", 0x01}, {"ptgAttrIf", 0x02},       {"ptgAttrChoose", 0x04}, {"ptgAttrGoto", 0x08},      {"ptgAttrSum", 0x10},
    {"ptgAttrBaxcel", 0x20}, {"ptgAttrBaxcelSemi", 0x21}, {"ptgAttrSpace", 0x40}, {"ptgAttrSpaceSemi", 0x41},
};

/* Mnemonic -> token byte (or 0x19xx / 0x18xx) and kind. */
static int lookup(const char *m, size_t n, uint32_t *ptg, int *kind)
{
    size_t i, k;
    for (i = 0; i < sizeof(xlm_bases) / sizeof(xlm_bases[0]); ++i)
        if (ieq(m, n, xlm_bases[i].name)) {
            *ptg = xlm_bases[i].ptg;
            *kind = xlm_bases[i].kind;
            return 1;
        }
    for (i = 0; i < sizeof(xlm_attrs) / sizeof(xlm_attrs[0]); ++i)
        if (ieq(m, n, xlm_attrs[i].name)) {
            *ptg = 0x1900u | xlm_attrs[i].type;
            *kind = K_NONE;
            return 1;
        }
    if (ieq(m, n, "ptgList") || ieq(m, n, "ptgSxName")) {
        *ptg = ieq(m, n, "ptgList") ? 0x1819u : 0x181Du;
        *kind = K_NONE;
        return 1;
    }
    for (i = 0; i < sizeof(xlm_classes) / sizeof(xlm_classes[0]); ++i) {
        size_t len = strlen(xlm_classes[i].name);
        static const char *const suffix[3] = {"", "V", "A"};
        if (n < len) continue;
        for (k = 0; k < 3; ++k) {
            if (n == len + strlen(suffix[k]) && ieq(m, len, xlm_classes[i].name) && (k == 0 || m[len] == suffix[k][0])) {
                *ptg = (uint32_t)(0x20u * (k + 1)) | xlm_classes[i].index;
                *kind = xlm_classes[i].kind;
                return 1;
            }
        }
    }
    return 0;
}

static int encode_token(xc_context *ctx, const char *m, size_t mlen, const char *p, xlm_out *o)
{
    uint32_t ptg, v, v2;
    int kind;
    xlm_cell a, b;
    if (!lookup(m, mlen, &ptg, &kind)) return xc_error(ctx, "unknown XLM token '%.*s'", (int)mlen, m);
    if (ptg >= 0x1900u && ptg < 0x1A00u) {
        uint32_t type = ptg & 0xFFu;
        out8(o, 0x19);
        out8(o, type);
        if (type == 0x04u) {
            uint32_t i;
            if (!parse_uint(&p, 0xFFFEu, &v) || !expect_char(&p, '[')) return xc_error(ctx, "ptgAttrChoose: expected count [offsets]");
            out16(o, v);
            for (i = 0; i <= v; ++i) {
                if ((i && !expect_char(&p, ',')) || !parse_uint(&p, 0xFFFFu, &v2)) return xc_error(ctx, "ptgAttrChoose: expected %u offsets", (unsigned)v + 1u);
                out16(o, v2);
            }
            if (!expect_char(&p, ']')) return xc_error(ctx, "ptgAttrChoose: expected ']'");
        } else if (type == 0x40u || type == 0x41u) {
            if (!parse_uint(&p, 0xFFu, &v) || !expect_char(&p, ',') || !parse_uint(&p, 0xFFu, &v2)) return xc_error(ctx, "expected space type, count");
            out8(o, v);
            out8(o, v2);
        } else {
            if (!parse_uint(&p, 0xFFFFu, &v)) return xc_error(ctx, "expected a 16-bit operand");
            out16(o, v);
        }
    } else if (ptg == 0x1819u) {
        uint32_t flags, table, c1, c2;
        if (!parse_prefixed(&p, "xti_", 0xFFFFu, &v) || !expect_char(&p, ',') || !parse_uint(&p, 0xFFFFu, &flags) || !expect_char(&p, ',') ||
            !parse_uint(&p, 0xFFFFFFFFu, &table) || !expect_char(&p, ',') || !parse_uint(&p, 0xFFFFu, &c1) || !expect_char(&p, ',') ||
            !parse_uint(&p, 0xFFFFu, &c2))
            return xc_error(ctx, "ptgList: expected xti_N, flags, table, first column, last column");
        out8(o, 0x18);
        out8(o, 0x19);
        out16(o, v);
        out16(o, flags);
        out32(o, table);
        out16(o, c1);
        out16(o, c2);
    } else if (ptg == 0x181Du) {
        if (!parse_uint(&p, 0xFFFFFFFFu, &v)) return xc_error(ctx, "ptgSxName: expected an index");
        out8(o, 0x18);
        out8(o, 0x1D);
        out32(o, v);
    } else {
        out8(o, ptg);
        switch (kind) {
            case K_BARE: break;
            case K_STR: {
                uint16_t units[256];
                uint32_t n;
                int wide;
                if (!parse_string(&p, 1, units, &n, &wide)) return xc_error(ctx, "invalid string (at most 255 characters)");
                o->n -= 1;
                out_string(o, units, n, wide);
                break;
            }
            case K_ERR:
                if (!parse_error(&p, &v)) return xc_error(ctx, "expected an error value (#DIV/0!, #ERRNN)");
                out8(o, v);
                break;
            case K_BOOL: {
                const char *s = skip_ws(p);
                if (ieq(s, 4, "TRUE") || (strncmp(s, "TRUE", 4) == 0)) {
                    v = 1;
                    p = s + 4;
                } else if (strncmp(s, "FALSE", 5) == 0) {
                    v = 0;
                    p = s + 5;
                } else if (!parse_uint(&p, 0xFFu, &v)) {
                    return xc_error(ctx, "expected TRUE or FALSE");
                }
                out8(o, v);
                break;
            }
            case K_INT:
                if (!parse_uint(&p, 0xFFFFu, &v)) return xc_error(ctx, "expected 0..65535");
                out16(o, v);
                break;
            case K_NUM: {
                const char *s = skip_ws(p);
                char *end;
                double d;
                uint64_t bits;
                if (strncmp(s, "nan", 3) == 0) {
                    bits = UINT64_C(0x7FF8000000000000);
                    p = s + 3;
                } else if (strncmp(s, "inf", 3) == 0 || strncmp(s, "-inf", 4) == 0) {
                    bits = s[0] == '-' ? UINT64_C(0xFFF0000000000000) : UINT64_C(0x7FF0000000000000);
                    p = s + (s[0] == '-' ? 4 : 3);
                } else {
                    d = xc_strtod_c(s, &end);
                    if (end == s) return xc_error(ctx, "expected a number");
                    memcpy(&bits, &d, sizeof(bits));
                    p = end;
                }
                out32(o, (uint32_t)bits);
                out32(o, (uint32_t)(bits >> 32));
                break;
            }
            case K_EXP: {
                const char *s = skip_ws(p);
                if ((*s != 'R' && *s != 'r')) return xc_error(ctx, "expected RnCn");
                ++s;
                if (!parse_uint(&s, 65536u, &v) || v == 0 || (*s != 'C' && *s != 'c')) return xc_error(ctx, "expected RnCn");
                ++s;
                if (!parse_uint(&s, 65536u, &v2) || v2 == 0) return xc_error(ctx, "expected RnCn");
                p = s;
                out16(o, v - 1u);
                out16(o, v2 - 1u);
                break;
            }
            case K_ARRAY:
                if (!expect_char(&p, '{') || !expect_char(&p, '.') || !expect_char(&p, '.') || !expect_char(&p, '.') || !expect_char(&p, '}'))
                    return xc_error(ctx, "expected {...}");
                outz(o, 7);
                break;
            case K_FUNC: {
                int command;
                if (!parse_function(&p, 0, &v, &command)) return xc_error(ctx, "unknown function");
                out16(o, v);
                break;
            }
            case K_FUNCVAR: {
                int command;
                uint32_t argc;
                if (!parse_uint(&p, 0x7Fu, &argc)) return xc_error(ctx, "expected an argument count 0..127");
                if (*p == '?') {
                    argc |= 0x80u;
                    ++p;
                }
                if (!expect_char(&p, ',') || !parse_function(&p, 1, &v, &command)) return xc_error(ctx, "expected count, function");
                out8(o, argc);
                out16(o, v | (command ? 0x8000u : 0u));
                break;
            }
            case K_NAME:
                if (!parse_prefixed(&p, "name_", 0xFFFFFFFFu, &v)) return xc_error(ctx, "expected name_N");
                out32(o, v);
                break;
            case K_NAMEX:
                if (!parse_prefixed(&p, "xti_", 0xFFFFu, &v) || !expect_char(&p, ',') || !parse_prefixed(&p, "name_", 0xFFFFFFFFu, &v2))
                    return xc_error(ctx, "expected xti_N, name_N");
                out16(o, v);
                out32(o, v2);
                break;
            case K_REF:
            case K_AREA:
            case K_REF3D:
            case K_AREA3D:
            case K_REFERR3D:
            case K_AREAERR3D: {
                const char *s;
                if (kind == K_REF3D || kind == K_AREA3D || kind == K_REFERR3D || kind == K_AREAERR3D) {
                    if (!parse_prefixed(&p, "xti_", 0xFFFFu, &v) || *p != '!') return xc_error(ctx, "expected xti_N!");
                    ++p;
                    out16(o, v);
                }
                s = skip_ws(p);
                if (kind == K_REFERR3D || kind == K_AREAERR3D) {
                    if (strncmp(s, "#REF!", 5) != 0) return xc_error(ctx, "expected #REF!");
                    p = s + 5;
                    outz(o, kind == K_REFERR3D ? 4 : 8);
                    break;
                }
                if (!parse_a1(&s, &a)) return xc_error(ctx, "expected a cell (A1, $A$1)");
                if (kind == K_AREA || kind == K_AREA3D) {
                    if (*s != ':') return xc_error(ctx, "expected an area (A1:B2)");
                    ++s;
                    if (!parse_a1(&s, &b)) return xc_error(ctx, "expected an area (A1:B2)");
                    out16(o, a.row);
                    out16(o, b.row);
                    out16(o, a.col);
                    out16(o, b.col);
                } else {
                    out16(o, a.row);
                    out16(o, a.col);
                }
                p = s;
                break;
            }
            case K_REFN:
            case K_AREAN: {
                const char *s = skip_ws(p);
                if (!parse_r1c1(&s, &a)) return xc_error(ctx, "expected R1C1 (R[-1]C2)");
                if (kind == K_AREAN) {
                    if (*s != ':') return xc_error(ctx, "expected R1C1:R1C1");
                    ++s;
                    if (!parse_r1c1(&s, &b)) return xc_error(ctx, "expected R1C1:R1C1");
                    out16(o, a.row);
                    out16(o, b.row);
                    out16(o, a.col);
                    out16(o, b.col);
                } else {
                    out16(o, a.row);
                    out16(o, a.col);
                }
                p = s;
                break;
            }
            case K_REFERR:
            case K_AREAERR: {
                const char *s = skip_ws(p);
                if (strncmp(s, "#REF!", 5) == 0) p = s + 5;
                outz(o, kind == K_REFERR ? 4 : 8);
                break;
            }
            case K_MEM:
                if (!parse_uint(&p, 0xFFFFu, &v)) return xc_error(ctx, "expected the subexpression size");
                outz(o, 4);
                out16(o, v);
                break;
            case K_MEMFUNC:
                if (!parse_uint(&p, 0xFFFFu, &v)) return xc_error(ctx, "expected the subexpression size");
                out16(o, v);
                break;
            default: return xc_error(ctx, "internal: XLM token kind");
        }
    }
    if (!at_end(p)) return xc_error(ctx, "unexpected '%s'", skip_ws(p));
    return 1;
}

/* ---- formula compiler ---- */

typedef struct xlm_parser {
    xc_context *ctx;
    const char *s;
    xlm_out *o;
    int depth;
    int failed;
} xlm_parser;

#define NO_HEAD ((size_t)-1)

static int perr(xlm_parser *ps, const char *what)
{
    if (!ps->failed) xc_error(ps->ctx, "formula: %s at '%s'", what, ps->s);
    ps->failed = 1;
    return 0;
}

/* Gives a single-token operand (its class byte at head) the value class. */
static void value_class(xlm_parser *ps, size_t head)
{
    if (head != NO_HEAD && head < ps->o->n && ps->o->p[head] >= 0x20u) ps->o->p[head] = (uint8_t)((ps->o->p[head] & 0x9Fu) | 0x40u);
}

static int expr(xlm_parser *ps, int level, size_t *head);

static int arguments(xlm_parser *ps, uint32_t *argc)
{
    size_t h;
    *argc = 0;
    ps->s = skip_ws(ps->s);
    if (*ps->s == ')') {
        ++ps->s;
        return 1;
    }
    for (;;) {
        ps->s = skip_ws(ps->s);
        if (!expr(ps, 0, &h)) return 0; /* an empty argument is ptgMissArg */
        if (++*argc > 127) return perr(ps, "more than 127 arguments");
        ps->s = skip_ws(ps->s);
        if (*ps->s == ',') {
            ++ps->s;
            continue;
        }
        if (*ps->s == ')') {
            ++ps->s;
            return 1;
        }
        return perr(ps, "expected ',' or ')'");
    }
}

static int primary(xlm_parser *ps, size_t *head)
{
    const char *s = skip_ws(ps->s);
    xlm_out *o = ps->o;
    uint32_t v;
    xlm_cell a, b;
    *head = NO_HEAD;
    ps->s = s;
    if (*s == '(') {
        size_t h;
        ps->s = s + 1;
        if (!expr(ps, 0, &h)) return 0;
        if (!expect_char(&ps->s, ')')) return perr(ps, "expected ')'");
        out8(o, 0x15);
        return 1;
    }
    if (*s == '"' || (*s == 'u' && s[1] == '"')) {
        uint16_t units[256];
        uint32_t n;
        int wide;
        if (!parse_string(&ps->s, 0, units, &n, &wide)) return perr(ps, "invalid string (at most 255 characters)");
        out_string(o, units, n, 0);
        return 1;
    }
    if (isdigit((unsigned char)*s) || (*s == '.' && isdigit((unsigned char)s[1]))) {
        char *end;
        double d = xc_strtod_c(s, &end);
        const char *t;
        int integral = 1;
        for (t = s; t < end; ++t)
            if (!isdigit((unsigned char)*t)) integral = 0;
        if (integral && d <= 65535.0) {
            out8(o, 0x1E);
            out16(o, (uint32_t)d);
        } else {
            uint64_t bits;
            memcpy(&bits, &d, sizeof(bits));
            out8(o, 0x1F);
            out32(o, (uint32_t)bits);
            out32(o, (uint32_t)(bits >> 32));
        }
        ps->s = end;
        return 1;
    }
    if (*s == '#') {
        if (!parse_error(&ps->s, &v)) return perr(ps, "unknown error value");
        out8(o, 0x1C);
        out8(o, v);
        return 1;
    }
    if (*s == '{') {
        if (strncmp(s, "{...}", 5) != 0) return perr(ps, "array constants are written {...}");
        *head = o->n;
        out8(o, 0x20);
        outz(o, 7);
        ps->s = s + 5;
        return 1;
    }
    /* NAME( is a call even when NAME looks like a cell (LOG10, A1.R1C1) */
    {
        const char *t = s;
        while (ident_char(*t)) ++t;
        if (t > s && *skip_ws(t) == '(') goto identifier;
    }
    /* xti_N!... */
    {
        const char *t = s;
        if (parse_prefixed(&t, "xti_", 0xFFFFu, &v) && *t == '!') {
            ++t;
            *head = o->n;
            if (strncmp(t, "#REF!", 5) == 0) {
                out8(o, 0x3C);
                out16(o, v);
                outz(o, 4);
                ps->s = t + 5;
                return 1;
            }
            if (!parse_a1(&t, &a)) return perr(ps, "expected a cell after xti_N!");
            if (*t == ':' && (ps->s = t + 1, parse_a1(&ps->s, &b))) {
                out8(o, 0x3B);
                out16(o, v);
                out16(o, a.row);
                out16(o, b.row);
                out16(o, a.col);
                out16(o, b.col);
                return 1;
            }
            out8(o, 0x3A);
            out16(o, v);
            out16(o, a.row);
            out16(o, a.col);
            ps->s = t;
            return 1;
        }
    }
    /* A1, A1:B2 */
    {
        const char *t = s;
        if (parse_a1(&t, &a)) {
            const char *u = t + 1;
            *head = o->n;
            if (*t == ':' && parse_a1(&u, &b)) {
                out8(o, 0x25);
                out16(o, a.row);
                out16(o, b.row);
                out16(o, a.col);
                out16(o, b.col);
                ps->s = u;
                return 1;
            }
            out8(o, 0x24);
            out16(o, a.row);
            out16(o, a.col);
            ps->s = t;
            return 1;
        }
    }
    /* R1C1 (shared-formula references) */
    {
        const char *t = s;
        if (parse_r1c1(&t, &a) && *t != '(') {
            const char *u = t + 1;
            *head = o->n;
            if (*t == ':' && parse_r1c1(&u, &b)) {
                out8(o, 0x2D);
                out16(o, a.row);
                out16(o, b.row);
                out16(o, a.col);
                out16(o, b.col);
                ps->s = u;
                return 1;
            }
            out8(o, 0x2C);
            out16(o, a.row);
            out16(o, a.col);
            ps->s = t;
            return 1;
        }
    }
    /* identifiers: names, functions, commands, TRUE / FALSE */
identifier:
    if (ident_char(*s)) {
        const char *t = s;
        size_t n;
        uint32_t name_index;
        int is_name;
        while (ident_char(*t)) ++t;
        n = (size_t)(t - s);
        {
            const char *u = s;
            is_name = parse_prefixed(&u, "name_", 0xFFFFFFFFu, &name_index) && u == t;
        }
        if (*skip_ws(t) == '(') {
            uint32_t argc, number = 0;
            int command = 0;
            const char *u = s;
            size_t call;
            ps->s = skip_ws(t) + 1;
            if (is_name) {
                *head = NO_HEAD;
                out8(o, 0x23);
                out32(o, name_index);
                if (!arguments(ps, &argc)) return 0;
                if (argc + 1 > 127) return perr(ps, "too many arguments");
                call = o->n;
                out8(o, 0x22);
                out8(o, argc + 1);
                out16(o, 255);
                *head = call;
                return 1;
            }
            if (!parse_function(&u, 1, &number, &command) || u != t) return perr(ps, "unknown function or command");
            if (!arguments(ps, &argc)) return 0;
            call = o->n;
            {
                uint32_t lo, hi;
                if (!command && number != 255 && xxbyte_xlm_function_params(number, &lo, &hi) && lo == hi && lo == argc) {
                    out8(o, 0x21);
                    out16(o, number);
                } else {
                    out8(o, 0x22);
                    out8(o, argc);
                    out16(o, number | (command ? 0x8000u : 0u));
                }
            }
            *head = call;
            return 1;
        }
        if (ieq(s, n, "TRUE") || ieq(s, n, "FALSE")) {
            out8(o, 0x1D);
            out8(o, ieq(s, n, "TRUE") ? 1 : 0);
            ps->s = t;
            return 1;
        }
        if (is_name) {
            *head = o->n;
            out8(o, 0x23);
            out32(o, name_index);
            ps->s = t;
            return 1;
        }
        return perr(ps, "unknown name (defined names are name_N)");
    }
    /* nothing before an operator, ')' or ',' (or at the end): an empty
     * operand, as Excel shows ptgMissArg */
    if (*s == 0 || *s == ')' || *s == ',' || strchr("+-*/^&=<>%:", *s)) {
        out8(o, 0x16);
        return 1;
    }
    return perr(ps, "expected an operand");
}

/* Binary operator at s for a precedence level; returns its token and length. */
static int binary_op(const char *s, int level, uint32_t *ptg, size_t *len)
{
    static const struct {
        const char *text;
        uint8_t ptg, level;
    } ops[] = {
        {"<=", 0x0A, 1}, {">=", 0x0C, 1}, {"<>", 0x0E, 1}, {"<", 0x09, 1}, {">", 0x0D, 1}, {"=", 0x0B, 1}, {"&", 0x08, 2}, {"+", 0x03, 3},
        {"-", 0x04, 3},  {"*", 0x05, 4},  {"/", 0x06, 4},  {"^", 0x07, 5}, {":", 0x11, 7},
    };
    size_t i;
    for (i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
        size_t n = strlen(ops[i].text);
        if (ops[i].level == level && strncmp(s, ops[i].text, n) == 0) {
            *ptg = ops[i].ptg;
            *len = n;
            return 1;
        }
    }
    return 0;
}

/*
 * Levels: 0 = whole expression (comparisons), 1 comparisons, 2 &, 3 + -,
 * 4 * /, 5 ^, 6 prefix + - and postfix %, 7 ':' range, 8 primary.
 */
static int expr(xlm_parser *ps, int level, size_t *head)
{
    size_t h, h2;
    uint32_t ptg;
    size_t len;
    if (level == 0) level = 1;
    if (++ps->depth > XLM_MAX_DEPTH) return perr(ps, "nested too deeply");
    if (level == 6) {
        const char *s = skip_ws(ps->s);
        if (*s == '-' || *s == '+') {
            ps->s = s + 1;
            if (!expr(ps, 6, &h)) return 0;
            value_class(ps, h);
            out8(ps->o, *s == '-' ? 0x13 : 0x12);
            *head = NO_HEAD;
        } else {
            if (!expr(ps, 7, head)) return 0;
        }
        while (*(s = skip_ws(ps->s)) == '%') {
            value_class(ps, *head);
            out8(ps->o, 0x14);
            *head = NO_HEAD;
            ps->s = s + 1;
        }
        --ps->depth;
        return 1;
    }
    if (level == 8) {
        int r = primary(ps, head);
        --ps->depth;
        return r;
    }
    if (!expr(ps, level + 1, &h)) return 0;
    for (;;) {
        const char *s = skip_ws(ps->s);
        if (!binary_op(s, level, &ptg, &len)) break;
        ps->s = s + len;
        if (!expr(ps, level + 1, &h2)) return 0;
        value_class(ps, h);
        value_class(ps, h2);
        out8(ps->o, ptg);
        h = NO_HEAD;
    }
    *head = h;
    --ps->depth;
    return 1;
}

static int compile_formula(xc_context *ctx, const char *text, xlm_out *o)
{
    xlm_parser ps;
    size_t h;
    memset(&ps, 0, sizeof(ps));
    ps.ctx = ctx;
    ps.o = o;
    ps.s = skip_ws(text);
    if (!expr(&ps, 0, &h)) return 0;
    if (!at_end(ps.s)) return perr(&ps, "unexpected text");
    return 1;
}

/* ---- entry points ---- */

int xc_xlm_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid XLM mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_XLM, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid XLM mode");
}

int xc_encode_xlm(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFu;
    xlm_out o;
    size_t at;
    int ok;
    memset(&o, 0, sizeof(o));
    if (ieq(name, strlen(name), "formula")) ok = compile_formula(ctx, text, &o);
    else ok = encode_token(ctx, name, strlen(name), text, &o);
    if (!ok) {
        xx_mem_free(o.p);
        return 0;
    }
    if (o.oom) {
        xx_mem_free(o.p);
        return xc_error(ctx, o.oom == 2 ? "formula too long" : "out of memory");
    }
    /* every token must decode, back to back */
    for (at = 0; at < o.n;) {
        xxbyte_instruction insn;
        if (xxbyte_decode(XXBYTE_FAMILY_XLM, mode, o.p + at, o.n - at, 0, &insn) != XXBYTE_STATUS_OK || insn.size == 0) {
            xx_mem_free(o.p);
            return xc_error(ctx, "internal: XLM token at +%u does not decode", (unsigned)at);
        }
        at += insn.size;
    }
    if (ieq(name, strlen(name), "formula")) {
        char t[16];
        size_t length = 0;
        if (xxbyte_xlm_formula(mode, o.p, o.n, 0, 0, NULL, t, sizeof(t), &length) != XXBYTE_STATUS_OK) {
            xx_mem_free(o.p);
            return xc_error(ctx, "formula does not form one expression");
        }
    } else {
        xxbyte_instruction insn;
        if (xxbyte_decode(XXBYTE_FAMILY_XLM, mode, o.p, o.n, 0, &insn) != XXBYTE_STATUS_OK || insn.size != o.n || !insn.mnemonic ||
            !ieq(name, strlen(name), insn.mnemonic)) {
            xx_mem_free(o.p);
            return xc_error(ctx, "internal: XLM token does not decode as %s", name);
        }
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}

#else
int xc_xlm_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "XLM support is disabled");
}

int xc_encode_xlm(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "XLM support is disabled");
}
#endif
