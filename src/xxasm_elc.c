/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Emacs Lisp byte-code assembler: one instruction per line, in the
 * text xxbyte prints for the ELC family, encoded into the bytes of a
 * byte-code string (the CODE of #[ARGS CODE CONSTANTS DEPTH ...]). Every
 * instruction is checked by decoding it again with xxbyte in the
 * processor's mode (elc19, elc24, elc25, elc26, elc = elc30).
 *
 * Syntax:
 *   MNEMONIC                       dup, return, string=, switch, ...
 *   MNEMONIC N                     constant 5, varref 0, call 2, unbind 1,
 *                                  stack-ref 3, stack-set 2, listN 5,
 *                                  discardN 2, discardN-preserve-tos 1
 *   MNEMONIC byte N / word N       the longer encodings of the index and
 *                                  count forms ("varref byte 3" = 0E 03,
 *                                  "constant word 5" = 81 05 00); also
 *                                  constant2 N and stack-set2 N
 *   goto TARGET                    goto*, pushcatch, pushconditioncase,
 *                                  Rgoto* (relative, elc19-elc25):
 *                                  TARGET is an offset in the code
 *                                  string, a number or a label
 * Mnemonics are case-insensitive. N is an expression.
 */
#include "xxasm_internal.h"
#if XXASM_USE_ELC
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_elc.h>
#include <ctype.h>
#include <string.h>

enum { E_NONE, E_RANGE, E_CONST, E_JUMP, E_RJUMP, E_BYTE, E_STACKSET, E_DISCARDN };

typedef struct elc_form {
    const char *name;
    uint8_t opcode; /* base opcode */
    uint8_t kind;
    uint8_t force;  /* 0 canonical, 2 word (constant2, stack-set2), 0x80 preserve-tos */
} elc_form;

static const elc_form elc_forms[] = {
    {"stack-ref", 0x00, E_RANGE, 0},
    {"varref", 0x08, E_RANGE, 0},
    {"varset", 0x10, E_RANGE, 0},
    {"varbind", 0x18, E_RANGE, 0},
    {"call", 0x20, E_RANGE, 0},
    {"unbind", 0x28, E_RANGE, 0},
    {"constant", 0xC0, E_CONST, 0},
    {"constant2", 0x81, E_CONST, 2},
    {"pushconditioncase", 0x31, E_JUMP, 0},
    {"pushcatch", 0x32, E_JUMP, 0},
    {"goto", 0x82, E_JUMP, 0},
    {"goto-if-nil", 0x83, E_JUMP, 0},
    {"goto-if-not-nil", 0x84, E_JUMP, 0},
    {"goto-if-nil-else-pop", 0x85, E_JUMP, 0},
    {"goto-if-not-nil-else-pop", 0x86, E_JUMP, 0},
    {"Rgoto", 0xAA, E_RJUMP, 0},
    {"Rgoto-if-nil", 0xAB, E_RJUMP, 0},
    {"Rgoto-if-not-nil", 0xAC, E_RJUMP, 0},
    {"Rgoto-if-nil-else-pop", 0xAD, E_RJUMP, 0},
    {"Rgoto-if-not-nil-else-pop", 0xAE, E_RJUMP, 0},
    {"listN", 0xAF, E_BYTE, 0},
    {"concatN", 0xB0, E_BYTE, 0},
    {"insertN", 0xB1, E_BYTE, 0},
    {"stack-set", 0xB2, E_STACKSET, 0},
    {"stack-set2", 0xB2, E_STACKSET, 2},
    {"discardN", 0xB6, E_DISCARDN, 0},
    {"discardN-preserve-tos", 0xB6, E_DISCARDN, 0x80},
};

static int ieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        ++a;
        ++b;
    }
    return *a == *b;
}

/* "byte " / "word " width keyword; returns 1 or 2, 0 when absent. */
static int width_keyword(char **ps)
{
    char *s = *ps;
    int w = 0;
    if (!strncmp(s, "byte", 4) || !strncmp(s, "BYTE", 4)) w = 1;
    else if (!strncmp(s, "word", 4) || !strncmp(s, "WORD", 4)) w = 2;
    if (!w || !isspace((unsigned char)s[4])) return 0;
    s += 4;
    while (isspace((unsigned char)*s)) ++s;
    *ps = s;
    return w;
}

static int value_of(xc_context *ctx, char *text, uint64_t max, uint64_t *v)
{
    if (!*text) return xc_error(ctx, "missing operand");
    if (!xc_eval(ctx, text, v)) return 0;
    if (!ctx->final && ctx->unresolved) {
        *v = 0;
        return 1;
    }
    if (*v > max) return xc_error(ctx, "operand %llu out of range (0..%llu)", (unsigned long long)*v, (unsigned long long)max);
    return 1;
}

static int encode(xc_context *ctx, const elc_form *f, char *text, uint8_t *b, size_t *n)
{
    uint64_t v = 0;
    int w = 0;
    *n = 0;
    if (f->kind == E_RANGE || f->kind == E_CONST || f->kind == E_STACKSET) w = width_keyword(&text);
    switch (f->kind) {
        case E_RANGE:
            if (!value_of(ctx, text, 0xFFFF, &v)) return 0;
            if (w == 1 && v > 0xFF) return xc_error(ctx, "a byte operand is at most 255");
            if (w == 0) w = (v < 6 && !(f->opcode == 0 && v == 0)) ? 0 : v < 256 ? 1 : 2;
            if (w == 0) {
                b[0] = (uint8_t)(f->opcode + v);
                *n = 1;
            } else if (w == 1) {
                b[0] = (uint8_t)(f->opcode + 6);
                b[1] = (uint8_t)v;
                *n = 2;
            } else {
                b[0] = (uint8_t)(f->opcode + 7);
                b[1] = (uint8_t)v;
                b[2] = (uint8_t)(v >> 8);
                *n = 3;
            }
            return 1;
        case E_CONST:
            if (w == 1) return xc_error(ctx, "constant has no byte form");
            if (!value_of(ctx, text, 0xFFFF, &v)) return 0;
            if (f->force) w = 2;
            if (w == 0 && v < 64) {
                b[0] = (uint8_t)(0xC0 + v);
                *n = 1;
            } else {
                b[0] = 0x81;
                b[1] = (uint8_t)v;
                b[2] = (uint8_t)(v >> 8);
                *n = 3;
            }
            return 1;
        case E_STACKSET:
            if (w == 1) w = 0;
            if (!value_of(ctx, text, 0xFFFF, &v)) return 0;
            if (f->force) w = 2;
            if (w == 0 && v < 256) {
                b[0] = 0xB2;
                b[1] = (uint8_t)v;
                *n = 2;
            } else {
                b[0] = 0xB3;
                b[1] = (uint8_t)v;
                b[2] = (uint8_t)(v >> 8);
                *n = 3;
            }
            return 1;
        case E_JUMP:
            if (!value_of(ctx, text, 0xFFFF, &v)) return 0;
            b[0] = f->opcode;
            b[1] = (uint8_t)v;
            b[2] = (uint8_t)(v >> 8);
            *n = 3;
            return 1;
        case E_RJUMP: {
            uint64_t d;
            if (!*text) return xc_error(ctx, "missing operand");
            if (!xc_eval(ctx, text, &v)) return 0;
            /* modulo 2^64: no signed overflow for any target or origin */
            d = v - (uint64_t)(ctx->pc + 2u) + 128u;
            if (!ctx->final && ctx->unresolved) d = 128;
            if (d > 255) return xc_error(ctx, "relative jump target out of range");
            b[0] = f->opcode;
            b[1] = (uint8_t)d;
            *n = 2;
            return 1;
        }
        case E_BYTE:
            if (!value_of(ctx, text, 0xFF, &v)) return 0;
            b[0] = f->opcode;
            b[1] = (uint8_t)v;
            *n = 2;
            return 1;
        case E_DISCARDN:
            if (!value_of(ctx, text, 0x7F, &v)) return 0;
            b[0] = 0xB6;
            b[1] = (uint8_t)(v | f->force);
            *n = 2;
            return 1;
        default: break;
    }
    return xc_error(ctx, "internal: bad ELC form");
}

int xc_elc_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid ELC mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_ELC, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid ELC mode");
}

int xc_encode_elc(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    uint8_t b[4];
    size_t n = 0, i;
    const elc_form *form = NULL;
    xxbyte_instruction insn;
    uint8_t *out;

    text = xc_trim(text);
    for (i = 0; i < sizeof(elc_forms) / sizeof(elc_forms[0]); ++i)
        if (ieq(name, elc_forms[i].name)) form = &elc_forms[i];
    if (form) {
        if (!encode(ctx, form, text, b, &n)) return 0;
    } else {
        /* no-operand opcodes: every name xxbyte gives one */
        uint32_t op;
        for (op = 0; op < 256 && !n; ++op) {
            const char *m = xxbyte_elc_opcode_name(mode, op);
            if (m && ieq(name, m)) {
                uint8_t probe[3] = {(uint8_t)op, 0, 0};
                if (xxbyte_decode(XXBYTE_FAMILY_ELC, mode, probe, 3, 0, &insn) == XXBYTE_STATUS_OK && insn.size == 1 && insn.operand_count == 0) {
                    b[0] = (uint8_t)op;
                    n = 1;
                }
            }
        }
        if (!n) {
            for (op = 0; op < 256; ++op) {
                const char *m = xxbyte_elc_opcode_name(XXBYTE_ELC_MODE_MAX, op);
                const char *o = xxbyte_elc_opcode_name(XXBYTE_ELC_MODE_MIN, op);
                if ((m && ieq(name, m)) || (o && ieq(name, o))) return xc_error(ctx, "%s is not an opcode of Emacs %u byte-code", name, (unsigned)mode);
            }
            return xc_error(ctx, "unknown ELC instruction '%s'", name);
        }
        if (*text) return xc_error(ctx, "%s takes no operand", name);
    }
    /* decode it again in the processor's mode */
    if (xxbyte_decode(XXBYTE_FAMILY_ELC, mode, b, n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != n)
        return xc_error(ctx, "%s is not an opcode of Emacs %u byte-code", name, (unsigned)mode);
    if (form && insn.operand_count == 1 && (ctx->final || !ctx->unresolved)) {
        int64_t want;
        uint64_t v = 0;
        char *t = text;
        width_keyword(&t);
        (void)xc_eval(ctx, t, &v);
        want = (int64_t)v;
        if (insn.operands[0].value != want) return xc_error(ctx, "internal: ELC operand does not decode back");
    }
    out = (uint8_t *)xx_mem_alloc(n);
    if (!out) return xc_error(ctx, "out of memory");
    memcpy(out, b, n);
    *bytes = out;
    *size = n;
    return 1;
}

#else
int xc_elc_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "ELC support is disabled");
}

int xc_encode_elc(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "ELC support is disabled");
}
#endif
