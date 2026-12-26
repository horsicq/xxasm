/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Director Lingo bytecode assembler (processor "lingo"). The opcode
 * names, operand widths and reads are xxbyte's (xxbyte_lingo.h), and every
 * instruction is checked by decoding it again with xxbyte.
 *
 * Syntax, one bytecode per line, as xxbyte prints it (and ProjectorRays'
 * .lasm files hold it):
 *   [pos] mnemonic[.width] [operand] [... translation]
 *     "[pos]"      optional: the position xxbyte and ProjectorRays print
 *                  before a bytecode, from the handler's start. When it is
 *                  there, branch targets "[N]" are taken from the same
 *                  start (pc - pos), so a handler listing assembles at any
 *                  address; without it "[N]" is the address N.
 *     ".width"     1, 2 or 4: the operand's encoded width. Without it the
 *                  width is xxbyte_lingo_default_width (jmp/jmpifz 2 for
 *                  0..65535, pushfloat32 4, else the narrowest).
 *     operand      integers (decimal or 0x hex, signed where the read is
 *                  signed; a 4-byte operand takes -2^31..2^32-1);
 *                  jmp/jmpifz/endrepeat "[N]" or an expression (a label);
 *                  pushfloat32 a decimal/exponent number, nan, -nan, inf,
 *                  -inf, or 0xXXXXXXXX (the bits). Without an operand an
 *                  operand opcode encodes 0; "unk40" alone is byte 0x40
 *                  with operand 0 (ProjectorRays prints byte 0x40 without
 *                  its operand), "unk40 N" the 2-byte form.
 *     "..."        the rest of the line is ignored (ProjectorRays'
 *                  decompiled translation of the bytecode).
 * The structure lines of a .lasm listing ("on h a, b", "method h",
 * "end", "factory f", "property a, b", "global g") emit nothing.
 * Mnemonics are case-insensitive; "unkXX" names the opcodes without a
 * meaning.
 */
#include "xxasm_internal.h"
#include "xxasm_float.h"
#if XXASM_USE_LINGO
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_lingo.h>
#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int lieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        ++a;
        ++b;
    }
    return *a == *b;
}

/* decimal or 0x number with an optional sign, the whole string */
static int parse_int(const char *s, int64_t *out)
{
    int neg = 0;
    uint64_t v = 0;
    int base = 10, digits = 0;
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    for (; *s; ++s) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (base == 16 && isxdigit((unsigned char)*s)) d = tolower((unsigned char)*s) - 'a' + 10;
        else return 0;
        if (v > (UINT64_C(1) << 40)) return 0;
        v = v * (uint64_t)base + (uint64_t)d;
        ++digits;
    }
    if (!digits) return 0;
    *out = neg ? -(int64_t)v : (int64_t)v;
    return 1;
}

static int fits(uint32_t op, uint32_t width, int64_t v)
{
    if (width == 4) return v >= INT32_MIN && v <= (int64_t)UINT32_MAX;
    if (xxbyte_lingo_operand_signed(op, width)) return width == 1 ? v >= -128 && v <= 127 : v >= -32768 && v <= 32767;
    return v >= 0 && v <= (width == 1 ? 255 : 65535);
}

static int parse_float(const char *s, uint32_t *bits)
{
    char *end = NULL;
    float f;
    if ((s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) || ((s[0] == '-' || s[0] == '+') && s[1] == '0' && (s[2] == 'x' || s[2] == 'X'))) {
        int64_t v;
        if (s[0] == '-' || s[0] == '+' || !parse_int(s, &v) || v < 0 || v > (int64_t)UINT32_MAX) return 0;
        *bits = (uint32_t)v;
        return 1;
    }
    if (lieq(s, "nan") || lieq(s, "+nan")) {
        *bits = 0x7FC00000u;
        return 1;
    }
    if (lieq(s, "-nan")) {
        *bits = 0xFFC00000u;
        return 1;
    }
    if (!(isdigit((unsigned char)s[0]) || s[0] == '.' || ((s[0] == '-' || s[0] == '+') && (isdigit((unsigned char)s[1]) || s[1] == '.' || lieq(s + 1, "inf")))) &&
        !lieq(s, "inf"))
        return 0;
    f = xc_strtof_c(s, &end);
    if (!end || *end) return 0;
    memcpy(bits, &f, 4);
    return 1;
}

static int structure_line(const char *name)
{
    return lieq(name, "on") || lieq(name, "method") || lieq(name, "end") || lieq(name, "factory") || lieq(name, "property") || lieq(name, "global");
}

int xc_lingo_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid Lingo mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_LINGO, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid Lingo mode");
}

int xc_encode_lingo(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    char word[48], operand[160];
    const char *p;
    char *q;
    int64_t base = 0, value = 0;
    int have_pos = 0;
    int32_t op;
    uint32_t width = 0, raw = 0, encoded;
    uint8_t code[8];
    size_t n = 0, k;
    xxbyte_instruction insn;
    *bytes = NULL;
    *size = 0;
    /* the translation */
    for (q = text; *q; ++q) {
        if (q[0] == '.' && q[1] == '.' && q[2] == '.' && (q == text || q[-1] == ' ' || q[-1] == '\t')) {
            *q = 0;
            break;
        }
    }
    if (name[0] == '[') {
        /* "[pos]" (xc_word split "[  0]" at the blanks) */
        char number[32];
        const char *s = name + 1;
        size_t len = 0;
        int64_t pos;
        p = text;
        if (!*s) {
            while (*p == ' ' || *p == '\t') ++p;
            s = p;
        }
        while (s[len] && s[len] != ']' && s[len] != ' ' && s[len] != '\t') ++len;
        if (!len || len >= sizeof(number)) return xc_error(ctx, "invalid position prefix");
        memcpy(number, s, len);
        number[len] = 0;
        if (s[len] != ']' || !parse_int(number, &pos)) return xc_error(ctx, "invalid position prefix '[%s'", number);
        p = s + len + 1;
        if (s == name + 1 && !*p) p = text;
        while (*p == ' ' || *p == '\t') ++p;
        base = (int64_t)(ctx->pc - (uint64_t)pos); /* addresses wrap as uint64_t */
        have_pos = 1;
        len = 0;
        while (p[len] && p[len] != ' ' && p[len] != '\t') ++len;
        if (!len) return xc_error(ctx, "missing mnemonic after the position");
        if (len >= sizeof(word)) return xc_error(ctx, "unknown Lingo instruction");
        memcpy(word, p, len);
        word[len] = 0;
        p += len;
    } else {
        size_t len = strlen(name);
        if (structure_line(name)) return 1;
        if (len >= sizeof(word)) return xc_error(ctx, "unknown Lingo instruction '%s'", name);
        memcpy(word, name, len + 1);
        p = text;
    }
    while (*p == ' ' || *p == '\t') ++p;
    k = strlen(p);
    while (k && (p[k - 1] == ' ' || p[k - 1] == '\t' || p[k - 1] == '\r')) --k;
    if (k >= sizeof(operand)) return xc_error(ctx, "operand too long");
    memcpy(operand, p, k);
    operand[k] = 0;
    /* mnemonic[.width] */
    {
        char *dot = strrchr(word, '.');
        if (dot && (dot[1] == '1' || dot[1] == '2' || dot[1] == '4') && !dot[2]) {
            width = (uint32_t)(dot[1] - '0');
            *dot = 0;
        }
    }
    op = xxbyte_lingo_opcode_from_name(word);
    if (op < 0) return xc_error(ctx, "unknown Lingo instruction '%s'", word);
    if (op < 0x40) {
        if (width || operand[0]) return xc_error(ctx, "%s takes no operand", word);
        code[n++] = (uint8_t)op;
    } else {
        int branch = op == XXBYTE_LINGO_JMP || op == XXBYTE_LINGO_JMPIFZ || op == XXBYTE_LINGO_ENDREPEAT;
        if (!operand[0]) {
            value = 0;
        } else if (branch) {
            int64_t target;
            if (operand[0] == '[') {
                char *e = strchr(operand, ']');
                char *s = operand + 1;
                if (!e || e[1]) return xc_error(ctx, "invalid branch target '%s'", operand);
                *e = 0;
                while (*s == ' ') ++s;
                if (!parse_int(s, &target)) return xc_error(ctx, "invalid branch target '[%s]'", s);
                if (have_pos) target = (int64_t)((uint64_t)target + (uint64_t)base);
            } else {
                uint64_t v = 0;
                ctx->unresolved = false;
                if (!xc_eval(ctx, operand, &v)) return 0;
                target = (int64_t)v;
                if (ctx->unresolved && !ctx->final) target = (int64_t)ctx->pc;
            }
            value = (int64_t)(op == XXBYTE_LINGO_ENDREPEAT ? ctx->pc - (uint64_t)target : (uint64_t)target - ctx->pc);
            if (!width && !(op != XXBYTE_LINGO_ENDREPEAT && value >= 0 && value <= 0xFFFF) && !fits((uint32_t)op, 1, value) && !fits((uint32_t)op, 2, value))
                value = (int64_t)(int32_t)(uint32_t)(uint64_t)value; /* the 32-bit position ProjectorRays prints */
            else if (width == 4)
                value = (int64_t)(int32_t)(uint32_t)(uint64_t)value;
        } else if (op == XXBYTE_LINGO_PUSHFLOAT32) {
            if (!parse_float(operand, &raw)) return xc_error(ctx, "invalid float operand '%s'", operand);
            value = width && width != 4 ? (int64_t)raw : (int64_t)(int32_t)raw;
        } else if (!parse_int(operand, &value)) {
            return xc_error(ctx, "invalid %s operand '%s'", word, operand);
        }
        if (op == XXBYTE_LINGO_PUSHFLOAT32 && !width) width = 4;
        if (!width && op == 0x40 && !operand[0]) width = 1; /* "unk40": byte 0x40, printed without its operand */
        if (!width) width = xxbyte_lingo_default_width((uint32_t)op, value);
        if (!width && value > INT32_MAX && value <= (int64_t)UINT32_MAX) width = 4; /* 0x80000000..0xFFFFFFFF as written */
        if (!width || !fits((uint32_t)op, width, value)) return xc_error(ctx, "%s operand %lld out of range", word, (long long)value);
        encoded = (uint32_t)(uint64_t)value;
        code[n++] = (uint8_t)(op + (width == 1 ? 0x00 : width == 2 ? 0x40 : 0x80));
        if (width == 4) {
            code[n++] = (uint8_t)(encoded >> 24);
            code[n++] = (uint8_t)(encoded >> 16);
        }
        if (width >= 2) code[n++] = (uint8_t)(encoded >> 8);
        code[n++] = (uint8_t)encoded;
    }
    if (xxbyte_decode(XXBYTE_FAMILY_LINGO, mode, code, n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != n || insn.opcode != code[0])
        return xc_error(ctx, "internal: %s does not decode", word);
    *bytes = (uint8_t *)xx_mem_alloc(n);
    if (!*bytes) return xc_error(ctx, "out of memory");
    memcpy(*bytes, code, n);
    *size = n;
    return 1;
}

#else
int xc_lingo_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Lingo support is disabled");
}

int xc_encode_lingo(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Lingo support is disabled");
}
#endif
