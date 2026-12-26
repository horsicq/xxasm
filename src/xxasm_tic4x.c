/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* TI TMS320C3x / TMS320C4x encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form tables
 * (cdisasm_tic4x_forms(), for the tms320c30 processor
 * cdisasm_tic4x_c30_forms()), the operands are matched against each form's
 * operand kinds and written into its fields, and an encoding is accepted
 * only when cdisasm decodes the word again as the same form.
 *
 * Syntax: what cdisasm (and objdump -m tms320c3x / tms320c4x) prints,
 * case-insensitive:
 *   addi r1,r0               ldi 5,r4                 ldf 2.550781,r0
 *   ldi @0x1234,r0           sti r0,*+ar0(5)          addi *ar3++(ir0)b,r1
 *   addi r0,*+ar0(1),r0      bu 0x14                  dblo ar0,r5
 *   mpyf *+ar0(1),*+ar0(1),r0 || addf r0,r0,r2        (one statement, one word)
 *   ldi *ar1,r3 || sti r6,*-ar2(1)                    trapu 5
 * and, as TI's assembler and tic4x-coff-as take them:
 *   - an indirect operand without its displacement, which is then 1:
 *     "*+ar0", "*ar3++", "*ar3--%" (= "*+ar0(1)", "*ar3++(1)", "*ar3--(1)%");
 *   - the three-operand mnemonics with TI's "3" suffix: "addi3 r0,r1,r2",
 *     "mpyf3 ... || addf3 ...";
 *   - on the C4x the C3x register names ie, if, iof for die, iie, iif;
 *   - "nop" for "nop r0"; a negative C4x sti immediate (-16..-1 = 16..31).
 * A float immediate is any decimal number; it is rounded to the nearest
 * 16-bit short float (12-bit mantissa, exponent -7..7; 0 is encoded as
 * 0x8000) and must be 0 or have a magnitude in [2^-7, 256).
 *
 * Address units: the output is bytes, 4 per instruction word
 * (little-endian words; the "...be" processors / mode 1 store them
 * big-endian). Branch targets, the C3x absolute addresses of
 * br/brd/call/rptb and direct addresses ("@addr", of which the low 16 bits
 * are encoded) are WORD addresses and are written as they are; xxasm's
 * location counter and labels count bytes, so a label used as a branch
 * target must be divided by 4 ("bu start/4"). The word address of the
 * instruction itself, which PC-relative branches need, is the location
 * counter / 4; an instruction must start at a multiple of 4.
 *
 * Where several encodings print the same text the first form of cdisasm's
 * table is used (see docs/tic4x_coverage.md).
 *
 * tms320c30 / tms320c30le: the syntax of objdump -m tms320c30 (binutils'
 * tic30 disassembler) as cdisasm prints it for CDISASM_TIC4X_CPU_C30:
 *   addi3 r4,*+ar1,r0        ldf 2.55,r0              ldi @0x1234,r0
 *   addi *+ar2(5),r0         b 16                     dbned ar1,-4
 *   br 0x1FFFFF              trapuf 0x7               ldp 0x120000
 *   mpyf3 *+ar1(ir0),*-ar2(ir0),r1 || addf3 r5,r6,r2
 * Words are stored big-endian ("tms320c30le": little-endian). Differences
 * to the C3x syntax above: the operand of a conditional branch, dbCOND and
 * callCOND is the signed 16-bit DISPLACEMENT itself (what objdump prints),
 * not a target; "*+ar1" in a three-operand or parallel instruction has no
 * "(1)" and "*+ar2(d)" elsewhere always has its displacement; a float is
 * read with objdump's value model (exponent field 0..15 unsigned, exponent
 * 8 = 0.0), so that the value must be 0 or in [1, 256), [512, 65536),
 * [-256, -1) or [-65536, -512) (half a mantissa step or more outside is an
 * error: 256 and 65536 are not rounded in; "-1.00", the text of -1.000488,
 * is taken) and the nearest encoding is taken; "ldp" takes the page shifted left by
 * 16 as printed. A text with a blank operand ("absf ,r3": cdisasm's text
 * for a field value without a meaning) is not accepted. "db ar1,5" never
 * reaches this backend (db is xxasm's data directive): write "dbu ar1,5";
 * "dbud" is taken for "dbd" as well. Bits that objdump
 * does not look at are written as TI defines them (push/pop, the rotates,
 * the trap vector 0x20 + n, swi 0x66000000). "ldi N,dp" with N
 * in 0..255 is encoded as written although it is printed as "ldp". */
#include "xxasm_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_TIC4X

#include <cdisasm/cdisasm_tic4x.h>

#define XF_TEXT 240
#define XF_TOKENS 8

typedef struct xf_state {
    uint32_t word;
    bool unresolved;
    const char *target; /* token of a branch/call/rptb target address, for xf_warn_byte_label */
} xf_state;

/* In xxasm.c (added by the tic4x/tic54x plugins): is name a label, i.e. a symbol bound to the location counter? */
int xc_symbol_is_label(xc_context *ctx, const char *name);

/* A branch target that is nothing but a label (or the location counter) is a
 * BYTE address, four times the word address the instruction needs. The value
 * is encoded as written; this warns (xxasm_assemble_with_diagnostics). */
static void xf_warn_byte_label(xc_context *ctx, const char *name, const char *tok)
{
    xxasm_diagnostic message;
    size_t i;
    if (!ctx->final || !ctx->diagnostic || !tok) return;
    if (strcmp(tok, "$") && strcmp(tok, ".")) {
        if (!(isalpha((unsigned char)tok[0]) || tok[0] == '_' || tok[0] == '.')) return;
        for (i = 1; tok[i]; ++i)
            if (!(isalnum((unsigned char)tok[i]) || tok[i] == '_' || tok[i] == '.' || tok[i] == '$')) return;
        if (!xc_symbol_is_label(ctx, tok)) return;
    }
    memset(&message, 0, sizeof(message));
    message.line = ctx->line;
    message.severity = XXASM_DIAGNOSTIC_WARNING;
    snprintf(message.message, sizeof(message.message),
             "%s: the target '%.60s' is a byte address (labels count bytes) but TMS320C3x/C4x addresses count 32-bit words; write '%.60s/4'", name, tok, tok);
    ctx->diagnostic(&message, ctx->diagnostic_user);
}

static int xf_ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static uint32_t xf_cpu(const xc_context *ctx)
{
    return (uint32_t)ctx->processor & 0xFFFFu;
}

/* Register number for the CPU, or -1. */
static int xf_register(const xc_context *ctx, const char *t)
{
    uint32_t i, cpu = xf_cpu(ctx);
    for (i = 0; i < CDISASM_TIC4X_REG_COUNT_C4X; ++i) {
        const char *name = cdisasm_tic4x_register_name(ctx->processor, i);
        if (name && xf_ieq(t, name)) return (int)i;
    }
    if (cpu == 1u) {
        if (xf_ieq(t, "ie")) return CDISASM_TIC4X_REG_IE;
        if (xf_ieq(t, "if")) return CDISASM_TIC4X_REG_IF;
        if (xf_ieq(t, "iof")) return CDISASM_TIC4X_REG_IOF;
    }
    return -1;
}

static int xf_ar(const char *t, size_t n, uint32_t *ar)
{
    if (n == 3 && tolower((unsigned char)t[0]) == 'a' && tolower((unsigned char)t[1]) == 'r' && t[2] >= '0' && t[2] <= '7') return *ar = (uint32_t)(t[2] - '0'), 1;
    return 0;
}

/* Expression: 1 value, 0 not an expression here (empty, a register, an
 * indirect or direct operand), -1 error reported. Nothing that cannot be an
 * expression reaches xc_eval, so that a form that does not fit never raises
 * an error for the one that does. */
static int xf_value(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    if (!text[0] || text[0] == '*' || text[0] == '@' || xf_register(ctx, text) >= 0) return 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return -1;
    }
    if (ctx->unresolved) *unresolved = true, v = 0;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

/* A decimal floating-point literal: [-]digits[.digits][e[-]digits] with at least one digit. */
static int xf_float_literal(const char *t)
{
    int digits = 0;
    if (*t == '-' || *t == '+') ++t;
    for (; isdigit((unsigned char)*t); ++t) ++digits;
    if (*t == '.')
        for (++t; isdigit((unsigned char)*t); ++t) ++digits;
    if (!digits) return 0;
    if (*t == 'e' || *t == 'E') {
        ++t;
        if (*t == '-' || *t == '+') ++t;
        if (!isdigit((unsigned char)*t)) return 0;
        while (isdigit((unsigned char)*t)) ++t;
    }
    return !*t;
}

/* Value of a float literal (xf_float_literal): 0 when it is not finite ("1e999")
 * or when a literal that is not zero underflows to zero ("1e-400"). */
/* The literal is read here and not by strtod: strtod follows LC_NUMERIC and
 * stops at the '.' under a locale with a decimal comma (de_DE, ru_RU), and
 * the process locale is the application's. Up to 19 significant digits are
 * taken exactly; with at most 15 digits and a decimal exponent of at most
 * 22 in magnitude the result is the correctly rounded double (one exact
 * operation), which covers every text cdisasm prints. */
static int xf_float_value(const char *t, double *value)
{
    static const double pow10[23] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    uint64_t mantissa = 0;
    long exponent = 0, written = 0;
    int negative = 0, digits = 0, fraction = 0, exponent_negative = 0;
    double d;
    if (*t == '-' || *t == '+') negative = *t++ == '-';
    for (; isdigit((unsigned char)*t) || (*t == '.' && !fraction); ++t) {
        if (*t == '.') {
            fraction = 1;
            continue;
        }
        if (digits < 19) {
            mantissa = mantissa * 10u + (uint64_t)(*t - '0');
            if (mantissa) ++digits;
            if (fraction) --exponent;
        } else if (!fraction) {
            ++exponent; /* digits past the 19th only scale */
        }
    }
    if (*t == 'e' || *t == 'E') {
        ++t;
        if (*t == '-' || *t == '+') exponent_negative = *t++ == '-';
        for (; isdigit((unsigned char)*t); ++t)
            if (written < 100000) written = written * 10 + (*t - '0');
        exponent += exponent_negative ? -written : written;
    }
    if (*t) return 0;
    if (!mantissa) return *value = 0.0, 1;
    if (exponent > 330 || exponent < -360) return 0; /* overflows to infinity or underflows to zero */
    d = (double)mantissa;
    for (; exponent > 22; exponent -= 22) d *= 1e22;
    for (; exponent < -22; exponent += 22) d /= 1e22;
    d = exponent >= 0 ? d * pow10[exponent] : d / pow10[-exponent];
    if (!isfinite(d) || d == 0.0) return 0;
    *value = negative ? -d : d;
    return 1;
}

/* Nearest 16-bit short float; 0 when the value has no encoding. */
static int xf_short_float(double value, uint32_t *raw)
{
    int exponent = 0;
    double g;
    long fraction;
    if (!isfinite(value)) return 0;
    if (value == 0.0) return *raw = 0x8000u, 1;
    if (value > 0.0) {
        /* value = (1 + fraction/2048) * 2^exponent */
        g = frexp(value, &exponent) * 2.0; /* [1, 2) */
        --exponent;
        fraction = (long)floor((g - 1.0) * 2048.0 + 0.5);
        if (fraction == 2048) fraction = 0, ++exponent;
        if (exponent < -7 || exponent > 7) return 0;
        *raw = (uint32_t)(exponent & 15) << 12 | (uint32_t)fraction;
        return 1;
    }
    /* value = (-2 + fraction/2048) * 2^exponent, the mantissa in [-2, -1) */
    g = frexp(-value, &exponent) * 2.0; /* [1, 2) */
    --exponent;
    if (g == 1.0) g = 2.0, --exponent;
    fraction = (long)floor((2.0 - g) * 2048.0 + 0.5);
    if (fraction == 2048) fraction = 0, --exponent; /* -1 * 2^e is -2 * 2^(e-1) */
    if (exponent < -7 || exponent > 7) return 0;
    *raw = (uint32_t)(exponent & 15) << 12 | 0x800u | (uint32_t)fraction;
    return 1;
}

/* Indirect operand: mod, ar and displacement (has_disp 0: none written, 1:
 * a number, 2: unresolved). 1 parsed, 0 not an indirect operand, -1 error. */
static int xf_indirect(xc_context *ctx, const char *text, uint32_t *mod, uint32_t *ar, int64_t *disp, int *has_disp)
{
    char t[XF_TEXT], *p = t, *open, *close;
    const char *tail = "";
    uint32_t pre = 0, post = 0; /* 1 "+"/"++" ... */
    size_t n;
    int index = 0; /* 0 none/number, 1 ir0, 2 ir1 */
    bool unres = false;
    if (text[0] != '*' || strlen(text) >= sizeof(t)) return 0;
    strcpy(t, text + 1);
    p = xc_trim(t);
    *has_disp = 0;
    *disp = 1;
    if (p[0] == '+' && p[1] == '+') pre = 3, p += 2;
    else if (p[0] == '-' && p[1] == '-') pre = 4, p += 2;
    else if (p[0] == '+') pre = 1, p += 1;
    else if (p[0] == '-') pre = 2, p += 1;
    if (!xf_ar(p, 3, ar)) return 0;
    p += 3;
    if (p[0] == '+' && p[1] == '+') post = 1, p += 2;
    else if (p[0] == '-' && p[1] == '-') post = 2, p += 2;
    if (pre && post) return 0;
    open = p;
    if (*open == '(') {
        close = strchr(open, ')');
        if (!close) return 0;
        *close = 0;
        tail = close + 1;
        p = xc_trim(open + 1);
        if (xf_ieq(p, "ir0")) index = 1;
        else if (xf_ieq(p, "ir1")) index = 2;
        else {
            int r = xf_value(ctx, p, disp, &unres);
            if (r <= 0) return r;
            *has_disp = unres ? 2 : 1;
        }
    } else {
        tail = open;
    }
    n = strlen(tail);
    if (!pre && !post) {
        /* *arN */
        if (open[0] == '(' || n) return 0;
        *mod = CDISASM_TIC4X_MOD_PLAIN;
        return 1;
    }
    if (post == 1 && index == 1 && xf_ieq(tail, "b")) {
        *mod = CDISASM_TIC4X_MOD_BITREV;
        return 1;
    }
    if (pre) {
        if (n) return 0;
        *mod = pre - 1u;
    } else if (!n) {
        *mod = post == 1 ? CDISASM_TIC4X_MOD_POSTINC : CDISASM_TIC4X_MOD_POSTDEC;
    } else if (!strcmp(tail, "%")) {
        *mod = post == 1 ? CDISASM_TIC4X_MOD_POSTINC_CIRC : CDISASM_TIC4X_MOD_POSTDEC_CIRC;
    } else {
        return 0;
    }
    if (index) *mod += index == 1 ? CDISASM_TIC4X_MOD_IR0 : CDISASM_TIC4X_MOD_IR1;
    return 1;
}

static void xf_put(xf_state *s, uint32_t mask, unsigned shift, uint32_t value)
{
    s->word = (s->word & ~mask) | ((value << shift) & mask);
}

/* One operand: 1 written, 0 the token does not fit the kind, -1 error reported. */
static int xf_operand(xc_context *ctx, uint32_t kind, const char *tok, xf_state *s)
{
    uint32_t cpu = xf_cpu(ctx), limit = cpu == 1u ? CDISASM_TIC4X_REG_COUNT_C4X : CDISASM_TIC4X_REG_COUNT_C3X;
    uint32_t mod = 0, ar = 0, raw = 0, wordaddr = (uint32_t)(ctx->pc / 4u);
    int64_t v = 0, disp = 0;
    bool unres = false;
    int r, reg, has_disp = 0;
    unsigned shift = 0;
    switch (kind) {
        case CDISASM_TIC4X_OPK_RD:
        case CDISASM_TIC4X_OPK_RDA:
            if ((reg = xf_register(ctx, tok)) < 0 || reg > 31 || (uint32_t)reg >= limit) return 0;
            if (kind == CDISASM_TIC4X_OPK_RDA && (reg < (int)CDISASM_TIC4X_REG_AR0 || reg > (int)CDISASM_TIC4X_REG_SP)) return 0;
            xf_put(s, 0x001F0000u, 16, (uint32_t)reg);
            return 1;
        case CDISASM_TIC4X_OPK_RS:
            if ((reg = xf_register(ctx, tok)) < 0) return 0;
            xf_put(s, 0x0000FFFFu, 0, (uint32_t)reg);
            return 1;
        case CDISASM_TIC4X_OPK_R8H:
        case CDISASM_TIC4X_OPK_R8L:
            if ((reg = xf_register(ctx, tok)) < 0) return 0;
            if (kind == CDISASM_TIC4X_OPK_R8H) xf_put(s, 0x0000FF00u, 8, (uint32_t)reg);
            else xf_put(s, 0x000000FFu, 0, (uint32_t)reg);
            return 1;
        case CDISASM_TIC4X_OPK_Q22: shift += 3; /* fallthrough */
        case CDISASM_TIC4X_OPK_Q19: shift += 3; /* fallthrough */
        case CDISASM_TIC4X_OPK_Q16:
            shift += 16;
            if ((reg = xf_register(ctx, tok)) < 0 || reg > 7) return 0;
            xf_put(s, 7u << shift, shift, (uint32_t)reg);
            return 1;
        case CDISASM_TIC4X_OPK_D23:
            if ((reg = xf_register(ctx, tok)) < 0 || reg > 1) return 0;
            xf_put(s, 0x00800000u, 23, (uint32_t)reg);
            return 1;
        case CDISASM_TIC4X_OPK_D22:
            if ((reg = xf_register(ctx, tok)) < 2 || reg > 3) return 0;
            xf_put(s, 0x00400000u, 22, (uint32_t)reg - 2u);
            return 1;
        case CDISASM_TIC4X_OPK_AR22:
            if ((reg = xf_register(ctx, tok)) < (int)CDISASM_TIC4X_REG_AR0 || reg > (int)CDISASM_TIC4X_REG_AR7) return 0;
            xf_put(s, 0x01C00000u, 22, (uint32_t)reg - CDISASM_TIC4X_REG_AR0);
            return 1;
        case CDISASM_TIC4X_OPK_EXP:
        case CDISASM_TIC4X_OPK_EXPD:
            if ((reg = xf_register(ctx, tok)) < (int)CDISASM_TIC4X_REG_IVTP) return 0;
            if (kind == CDISASM_TIC4X_OPK_EXP) xf_put(s, 0x1Fu, 0, (uint32_t)reg - CDISASM_TIC4X_REG_IVTP);
            else xf_put(s, 0x001F0000u, 16, (uint32_t)reg - CDISASM_TIC4X_REG_IVTP);
            return 1;
        case CDISASM_TIC4X_OPK_DIR:
            if (tok[0] != '@') return 0;
            if ((r = xf_value(ctx, tok + 1 + strspn(tok + 1, " \t"), &v, &unres)) <= 0) return r;
            if (unres) s->unresolved = true;
            else if (v < 0 || v > (int64_t)0xFFFFFFFF) return 0;
            xf_put(s, 0xFFFFu, 0, (uint32_t)v & 0xFFFFu);
            return 1;
        case CDISASM_TIC4X_OPK_IND:
            if ((r = xf_indirect(ctx, tok, &mod, &ar, &disp, &has_disp)) <= 0) return r;
            /* a displacement that is not known yet (a symbol defined later) is checked in the final pass */
            if (has_disp == 2) s->unresolved = true, disp = 0;
            if (mod >= 8u) disp = 0;
            else if (disp < 0 || disp > 255) return 0;
            xf_put(s, 0xFFFFu, 0, mod << 11 | ar << 8 | (uint32_t)disp);
            return 1;
        case CDISASM_TIC4X_OPK_E8H:
        case CDISASM_TIC4X_OPK_E8L:
            if ((reg = xf_register(ctx, tok)) >= 0) {
                if (reg > 31) return 0;
                raw = 0xE0u | (uint32_t)reg;
                xf_put(s, kind == CDISASM_TIC4X_OPK_E8H ? 0xFF00u : 0xFFu, kind == CDISASM_TIC4X_OPK_E8H ? 8 : 0, raw);
                return 1;
            }
            /* fallthrough */
        case CDISASM_TIC4X_OPK_I8H:
        case CDISASM_TIC4X_OPK_I8L:
            if ((r = xf_indirect(ctx, tok, &mod, &ar, &disp, &has_disp)) <= 0) return r;
            if (has_disp == 2) s->unresolved = true;
            else if (mod < 8u && disp != 1) return 0;
            raw = mod << 3 | ar;
            if (kind == CDISASM_TIC4X_OPK_I8H || kind == CDISASM_TIC4X_OPK_E8H) xf_put(s, 0xFF00u, 8, raw);
            else xf_put(s, 0xFFu, 0, raw);
            return 1;
        case CDISASM_TIC4X_OPK_J8H:
        case CDISASM_TIC4X_OPK_J8L:
            if ((r = xf_indirect(ctx, tok, &mod, &ar, &disp, &has_disp)) <= 0) return r;
            if (mod != CDISASM_TIC4X_MOD_PRE_ADD) return 0;
            if (has_disp == 2) s->unresolved = true, disp = 0;
            else if (disp < 0 || disp > 31) return 0;
            raw = (uint32_t)disp << 3 | ar;
            if (kind == CDISASM_TIC4X_OPK_J8H) xf_put(s, 0xFF00u, 8, raw);
            else xf_put(s, 0xFFu, 0, raw);
            return 1;
        case CDISASM_TIC4X_OPK_FI: {
            double d = 0.0;
            if (!xf_float_literal(tok) || !xf_float_value(tok, &d) || !xf_short_float(d, &raw)) return 0;
            xf_put(s, 0xFFFFu, 0, raw);
            return 1;
        }
        default: break;
    }
    /* numbers */
    if ((r = xf_value(ctx, tok, &v, &unres)) <= 0) return r;
    switch (kind) {
        case CDISASM_TIC4X_OPK_SI:
            if (unres) s->unresolved = true;
            else if (v < -32768 || v > 32767) return 0;
            xf_put(s, 0xFFFFu, 0, (uint32_t)v & 0xFFFFu);
            return 1;
        case CDISASM_TIC4X_OPK_UI:
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 0xFFFF) return 0;
            xf_put(s, 0xFFFFu, 0, (uint32_t)v);
            return 1;
        case CDISASM_TIC4X_OPK_S8:
            if (unres) s->unresolved = true;
            else if (v < -128 || v > 127) return 0;
            xf_put(s, 0xFFu, 0, (uint32_t)v & 0xFFu);
            return 1;
        case CDISASM_TIC4X_OPK_U5:
            /* printed 0..31; TI sign-extends the field, so -16..-1 are the same as 16..31 */
            if (unres) s->unresolved = true;
            else if (v < -16 || v > 31) return 0;
            xf_put(s, 0x001F0000u, 16, (uint32_t)v & 31u);
            return 1;
        case CDISASM_TIC4X_OPK_TN5:
        case CDISASM_TIC4X_OPK_TN9:
            if (unres) s->unresolved = true;
            else if (v < 0 || v > (kind == CDISASM_TIC4X_OPK_TN5 ? 31 : 511)) return 0;
            /* the C3x trap number is written 0x20 + n (SPRU031); objdump ignores bit 5 */
            xf_put(s, 0x1FFu, 0, kind == CDISASM_TIC4X_OPK_TN5 ? 0x20u | (uint32_t)v : (uint32_t)v);
            return 1;
        case CDISASM_TIC4X_OPK_A24:
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 0xFFFFFF) return 0;
            xf_put(s, 0xFFFFFFu, 0, (uint32_t)v);
            s->target = tok;
            return 1;
        case CDISASM_TIC4X_OPK_P24:
        case CDISASM_TIC4X_OPK_P24D:
        case CDISASM_TIC4X_OPK_P16:
        case CDISASM_TIC4X_OPK_P16D: {
            int wide = kind == CDISASM_TIC4X_OPK_P24 || kind == CDISASM_TIC4X_OPK_P24D;
            uint32_t base = wordaddr + ((kind == CDISASM_TIC4X_OPK_P24D || kind == CDISASM_TIC4X_OPK_P16D) ? 3u : 1u);
            int32_t d;
            s->target = tok;
            if (unres) {
                s->unresolved = true;
                return 1;
            }
            if (v < 0 || v > (int64_t)0xFFFFFFFF) return 0;
            d = (int32_t)((uint32_t)v - base); /* addresses wrap at 32 bits, as objdump prints them */
            if (wide ? (d < -0x800000 || d > 0x7FFFFF) : (d < -0x8000 || d > 0x7FFF)) return 0;
            xf_put(s, wide ? 0xFFFFFFu : 0xFFFFu, 0, (uint32_t)d);
            return 1;
        }
        default: return 0;
    }
}

/* Nearest short float in the value model of objdump -m tms320c30; 0 when there is none.
 * The value is rounded to the nearest 12-bit mantissa; when that falls past the end of a
 * binade, i.e. the value is half a mantissa step or more outside (256, 65535, 65536,
 * 255.97, 0.9997, -512), it is an error and is not rounded in. The one exception is the
 * text objdump prints, with its two decimals, for the end of a binade ("-1.00" is the
 * text of -1.000488, and -1.0 has no encoding). */
static int xf_c30_float(double value, uint32_t *raw)
{
    double best = 0.0;
    uint32_t e, sign, found = 0;
    if (!isfinite(value)) return 0;
    if (value == 0.0) return *raw = 0x8000u, 1;
    for (e = 0; e < 16u; ++e) {
        double scale = (double)(1u << e);
        if (e == 8u) continue;
        for (sign = 0; sign < 2u; ++sign) {
            double m = value / scale, f = sign ? (m + 2.0) * 2048.0 : (m - 1.0) * 2048.0, got, err;
            long fraction;
            int outside = 0;
            if (f < -1.0 || f > 2048.0) continue;
            fraction = (long)floor(f + 0.5);
            if (fraction < 0) fraction = 0, outside = 1;
            if (fraction > 2047) fraction = 2047, outside = 1;
            got = (sign ? -2.0 + (double)fraction / 2048.0 : 1.0 + (double)fraction / 2048.0) * scale;
            err = fabs(got - value);
            if (err > scale / 2048.0) continue; /* more than one step away: not this exponent */
            /* past the end of the binade: only the two-decimal text of that end itself is taken */
            if (outside && fabs(floor(got * 100.0 + 0.5) / 100.0 - value) > 1e-9) continue;
            if (!found || err < best) best = err, found = 1, *raw = e << 12 | sign << 11 | (uint32_t)fraction;
        }
    }
    return (int)found;
}

/* One operand of the tms320c30 table: 1 written, 0 the token does not fit, -1 error reported. */
static int xf_c30_operand(xc_context *ctx, uint32_t kind, const char *tok, xf_state *s)
{
    uint32_t mod = 0, ar = 0, raw = 0;
    int64_t v = 0, disp = 0;
    bool unres = false;
    int r, reg, has_disp = 0;
    unsigned shift = 0;
    switch (kind) {
        case CDISASM_TIC4X_OPK_KRD: shift += 8; /* fallthrough */
        case CDISASM_TIC4X_OPK_KR8H: shift += 8; /* fallthrough */
        case CDISASM_TIC4X_OPK_KRS:
        case CDISASM_TIC4X_OPK_KR8L:
            if ((reg = xf_register(ctx, tok)) < 0) return 0;
            xf_put(s, 0x1Fu << shift, shift, (uint32_t)reg);
            return 1;
        case CDISASM_TIC4X_OPK_Q22: shift += 3; /* fallthrough */
        case CDISASM_TIC4X_OPK_Q19: shift += 3; /* fallthrough */
        case CDISASM_TIC4X_OPK_Q16:
            shift += 16;
            if ((reg = xf_register(ctx, tok)) < 0 || reg > 7) return 0;
            xf_put(s, 7u << shift, shift, (uint32_t)reg);
            return 1;
        case CDISASM_TIC4X_OPK_D23:
            if ((reg = xf_register(ctx, tok)) < 0 || reg > 1) return 0;
            xf_put(s, 0x00800000u, 23, (uint32_t)reg);
            return 1;
        case CDISASM_TIC4X_OPK_D22:
            if ((reg = xf_register(ctx, tok)) < 2 || reg > 3) return 0;
            xf_put(s, 0x00400000u, 22, (uint32_t)reg - 2u);
            return 1;
        case CDISASM_TIC4X_OPK_AR22:
            if ((reg = xf_register(ctx, tok)) < (int)CDISASM_TIC4X_REG_AR0 || reg > (int)CDISASM_TIC4X_REG_AR0 + 7) return 0;
            xf_put(s, 0x01C00000u, 22, (uint32_t)reg - CDISASM_TIC4X_REG_AR0);
            return 1;
        case CDISASM_TIC4X_OPK_KDIR:
            if (tok[0] != '@') return 0;
            if ((r = xf_value(ctx, tok + 1 + strspn(tok + 1, " \t"), &v, &unres)) <= 0) return r;
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 0xFFFF) return 0;
            xf_put(s, 0xFFFFu, 0, (uint32_t)v);
            return 1;
        case CDISASM_TIC4X_OPK_KIND:
        case CDISASM_TIC4X_OPK_KI8H:
        case CDISASM_TIC4X_OPK_KI8L:
            if ((r = xf_indirect(ctx, tok, &mod, &ar, &disp, &has_disp)) <= 0) return r;
            if (kind == CDISASM_TIC4X_OPK_KIND) {
                /* the displacement is always written in this syntax; without one it is 1 as in TI's */
                if (has_disp == 2) s->unresolved = true, disp = 0;
                else if (mod >= 8u && has_disp) return 0;
                if (mod < 8u && (disp < 0 || disp > 255)) return 0;
                xf_put(s, 0xFFFFu, 0, mod << 11 | ar << 8 | (mod < 8u ? (uint32_t)disp : 0u));
                return 1;
            }
            /* no displacement field: "*+arN" (or TI's "*+arN(1)") */
            if (has_disp == 2) s->unresolved = true;
            else if (has_disp && (mod >= 8u || disp != 1)) return 0;
            if (kind == CDISASM_TIC4X_OPK_KI8H) xf_put(s, 0xFF00u, 8, mod << 3 | ar);
            else xf_put(s, 0xFFu, 0, mod << 3 | ar);
            return 1;
        case CDISASM_TIC4X_OPK_KFI: {
            double d = 0.0;
            if (!xf_float_literal(tok) || !xf_float_value(tok, &d) || !xf_c30_float(d, &raw)) return 0;
            xf_put(s, 0xFFFFu, 0, raw);
            return 1;
        }
        default: break;
    }
    if ((r = xf_value(ctx, tok, &v, &unres)) <= 0) return r;
    switch (kind) {
        case CDISASM_TIC4X_OPK_KSI:
        case CDISASM_TIC4X_OPK_KP16:
        case CDISASM_TIC4X_OPK_KP16D:
            if (unres) s->unresolved = true;
            else if (v < -32768 || v > 32767) return 0;
            xf_put(s, 0xFFFFu, 0, (uint32_t)v & 0xFFFFu);
            return 1;
        case CDISASM_TIC4X_OPK_KUI:
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 0xFFFF) return 0;
            xf_put(s, 0xFFFFu, 0, (uint32_t)v);
            return 1;
        case CDISASM_TIC4X_OPK_KTN:
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 31) return 0;
            xf_put(s, 0x3Fu, 0, 0x20u | (uint32_t)v); /* TI writes 0x20 + n; objdump does not look at bit 5 */
            return 1;
        case CDISASM_TIC4X_OPK_KDP:
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 0xFF0000 || (v & 0xFFFF)) return 0;
            xf_put(s, 0xFFu, 0, (uint32_t)(v >> 16));
            return 1;
        case CDISASM_TIC4X_OPK_KA24:
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 0xFFFFFF) return 0;
            xf_put(s, 0xFFFFFFu, 0, (uint32_t)v);
            s->target = tok;
            return 1;
        default: return 0;
    }
}

/* Splits text at top-level commas into trimmed tokens; -1 on unbalanced parentheses, an empty token or too many. */
static int xf_split(char *text, char **tokens, size_t capacity)
{
    size_t count = 0;
    int depth = 0;
    char *start, *p;
    text = xc_trim(text);
    if (!*text) return 0;
    start = text;
    for (p = text;; ++p) {
        if (*p == '(') ++depth;
        else if (*p == ')') {
            if (--depth < 0) return -1;
        }
        if ((*p == ',' && !depth) || !*p) {
            int last = !*p;
            *p = 0;
            if (count == capacity) return -1;
            tokens[count] = xc_trim(start);
            if (!*tokens[count]) return -1;
            ++count;
            if (last) break;
            start = p + 1;
        }
    }
    return depth ? -1 : (int)count;
}

static int xf_name(char *text, char *name, size_t capacity, char **rest)
{
    char *p = xc_trim(text);
    size_t n = 0, i;
    while (p[n] && !isspace((unsigned char)p[n])) ++n;
    if (!n || n >= capacity) return 0;
    for (i = 0; i < n; ++i) name[i] = (char)tolower((unsigned char)p[i]);
    name[n] = 0;
    *rest = p + n;
    return 1;
}

/* TI's second names of seven conditions (SPRU031, condition codes):
 * c = lo, nc = hs, z = eq, nz = ne, p = gt, n = lt, nn = ge. Rewrites
 * "bz", "bnzd", "callnc", "ldin", "retsp", "dbnnd", "bzat" ... in place to
 * the name of the form table; 0 when the mnemonic is not of that kind. */
static int xf_condition_alias(char *name, size_t capacity)
{
    static const char *const prefix[] = {"call", "trap", "rets", "reti", "ldi", "ldf", "laj", "lat", "db", "b"};
    static const char *const alias[][2] = {{"nc", "hs"}, {"nz", "ne"}, {"nn", "ge"}, {"c", "lo"}, {"z", "eq"}, {"p", "gt"}, {"n", "lt"}};
    static const char *const suffix[] = {"", "d", "at", "af"};
    size_t p, a, x;
    for (p = 0; p < sizeof(prefix) / sizeof(prefix[0]); ++p) {
        size_t n = strlen(prefix[p]);
        if (strncmp(name, prefix[p], n)) continue;
        for (a = 0; a < sizeof(alias) / sizeof(alias[0]); ++a) {
            size_t m = strlen(alias[a][0]);
            if (strncmp(name + n, alias[a][0], m)) continue;
            for (x = 0; x < sizeof(suffix) / sizeof(suffix[0]); ++x)
                if (!strcmp(name + n + m, suffix[x])) {
                    char canon[16];
                    snprintf(canon, sizeof(canon), "%s%s%s", prefix[p], alias[a][1], suffix[x]);
                    if (strlen(canon) >= capacity) return 0;
                    memcpy(name, canon, strlen(canon) + 1);
                    return 1;
                }
        }
    }
    return 0;
}

static int xf_name_is(const char *form_name, const char *name, size_t operands)
{
    size_t n;
    if (!form_name) return 0;
    if (!strcmp(form_name, name)) return 1;
    /* TI's "3" suffix of the three-operand mnemonics (cmpi3 and tstb3 take two) */
    n = strlen(form_name);
    return operands >= 2 && strlen(name) == n + 1 && !memcmp(form_name, name, n) && name[n] == '3';
}

int xc_encode_tic4x(xc_context *ctx, const char *word, const char *text)
{
    char line[XF_TEXT * 2], name[16], name2[16] = "", *rest, *rest2 = NULL, *sep, *tokens[XF_TOKENS];
    uint32_t f, cpu = xf_cpu(ctx), best = 0xFFFFFFFFu, w = 0;
    const cdisasm_tic4x_form *forms = cpu == 2u ? cdisasm_tic4x_c30_forms() : cdisasm_tic4x_forms();
    uint32_t total = cpu == 2u ? cdisasm_tic4x_c30_form_count() : cdisasm_tic4x_form_count();
    const char *c30name;
    size_t count, split;
    int n, n2 = 0;
    bool known = false, unresolved = false;
    const char *target = NULL;
    int attempt;
    cdisasm_tic4x_instruction decoded;
    ctx->size = 0;
    ctx->catalog_verified = true;
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "TMS320C3x/C4x instruction at a byte address that is not a multiple of 4");
    if (strlen(word) + strlen(text) + 2 >= sizeof(line)) return xc_error(ctx, "TMS320C3x/C4x statement too long");
    {
        size_t word_size = strlen(word), text_size = strlen(text);
        memcpy(line, word, word_size);
        line[word_size] = ' ';
        memcpy(line + word_size + 1, text, text_size + 1);
    }
    sep = strstr(line, "||");
    if (sep) {
        *sep = 0;
        if (strstr(sep + 2, "||")) return xc_error(ctx, "a TMS320C3x/C4x statement has at most one '||'");
        if (!xf_name(sep + 2, name2, sizeof(name2), &rest2)) return xc_error(ctx, "missing instruction after '||'");
    }
    if (!xf_name(line, name, sizeof(name), &rest)) return xc_error(ctx, "invalid TMS320C3x/C4x instruction");
    n = xf_split(rest, tokens, XF_TOKENS);
    if (n >= 0 && rest2) n2 = xf_split(rest2, tokens + n, XF_TOKENS - (size_t)n);
    if (n < 0 || n2 < 0) return xc_error(ctx, "invalid TMS320C3x/C4x operands (unbalanced parentheses, an empty operand or too many operands)");
    split = (size_t)n;
    count = (size_t)(n + n2);
    if (!count && !sep && cpu != 2u && !strcmp(name, "nop")) {
        /* TI's "nop" is "nop r0" (objdump prints the operand) */
        static char r0[] = "r0";
        tokens[0] = r0;
        split = count = 1;
    }
    /* tms320c30: "db" is xxasm's data directive, so the unconditional dbCOND is also taken as "dbu" ("dbud") */
    for (attempt = 0; attempt < 2; ++attempt) {
        c30name = cpu == 2u && !strcmp(name, "dbu") ? "db" : cpu == 2u && !strcmp(name, "dbud") ? "dbd" : name;
        for (f = 0; f < total && best == 0xFFFFFFFFu; ++f) {
            const cdisasm_tic4x_form *form = &forms[f];
            xf_state s;
            uint32_t k;
            size_t t = 0;
            int ok = 1;
            if (!(form->cpus >> cpu & 1u)) continue;
            const char *fname = cpu == 2u ? cdisasm_tic4x_c30_name(form->name_id) : cdisasm_tic4x_name(form->name_id);
            const char *fname2 = form->name2_id == CDISASM_TIC4X_NO_NAME ? NULL : cpu == 2u ? cdisasm_tic4x_c30_name(form->name2_id) : cdisasm_tic4x_name(form->name2_id);
            if (cpu == 2u ? !fname || strcmp(fname, c30name) : !xf_name_is(fname, name, split)) continue;
            /* "cmpi3 a,b" (cmpf3, tstb3) is the three-operand opcode, not "cmpi a,b" */
            if (cpu != 2u && fname && strcmp(fname, name) && !(form->match >> 29)) continue;
            if (cpu == 2u && form->match != 0x66000000u && !strcmp(name, "swi")) continue; /* objdump prints swi for 0x65/0x67 too */
            if ((form->name2_id != CDISASM_TIC4X_NO_NAME) != (sep != NULL)) {
                known = true;
                continue;
            }
            if (sep && (cpu == 2u ? !fname2 || strcmp(fname2, name2) : !xf_name_is(fname2, name2, count - split))) continue;
            known = true;
            s.word = form->match;
            s.unresolved = false;
            s.target = NULL;
            for (k = 0; k < form->kind_count && ok; ++k) {
                int r;
                if (form->kind[k] == CDISASM_TIC4X_OPK_PAR) {
                    ok = t == split;
                    continue;
                }
                if (form->kind[k] == CDISASM_TIC4X_OPK_KNONE) continue; /* a slot without text */
                if (t >= count) {
                    ok = 0;
                    break;
                }
                r = cpu == 2u ? xf_c30_operand(ctx, form->kind[k], tokens[t], &s) : xf_operand(ctx, form->kind[k], tokens[t], &s);
                if (r < 0) return 0;
                if (!r) ok = 0;
                ++t;
            }
            if (!ok || t != count) continue;
            if ((s.word & form->mask) != form->match) continue;
            best = f;
            w = s.word;
            if (cpu == 2u) {
                /* bits objdump -m tms320c30 does not look at, as TI (and gas) write them */
                static const struct {
                    const char *name;
                    uint32_t bits;
                } ti[] = {{"pop", 0x00200000u}, {"popf", 0x00200000u}, {"push", 0x00200000u}, {"pushf", 0x00200000u},
                          {"rol", 0x00600001u}, {"rolc", 0x00600001u}, {"ror", 0x0060FFFFu}, {"rorc", 0x0060FFFFu}, {"rpts", 0x001B0000u}};
                size_t i;
                for (i = 0; i < sizeof(ti) / sizeof(ti[0]); ++i)
                    if (!strcmp(name, ti[i].name)) w |= ti[i].bits & form->ignored;
            }
            unresolved = s.unresolved;
            target = s.target;
        }
        /* an unknown mnemonic may carry one of TI's other condition names: once more with objdump's */
        if (best != 0xFFFFFFFFu || known || attempt || !xf_condition_alias(name, sizeof(name))) break;
    }
    if (best == 0xFFFFFFFFu) {
        if (!known) return xc_error(ctx, "unknown %s instruction '%s%s%s'", cdisasm_tic4x_cpu_name(ctx->processor), name, sep ? " || " : "", name2);
        return xc_error(ctx, "%s%s%s: invalid operands", name, sep ? " || " : "", name2);
    }
    if (unresolved && ctx->final) return xc_error(ctx, "undefined symbol in TMS320C3x/C4x operand");
    xf_warn_byte_label(ctx, name, target);
    if (!unresolved) {
        /* the same form again, or a form listed before it that takes some of its words (C30: "ldp" for "ldi N,dp") */
        if (!cdisasm_tic4x_decode_word(ctx->processor, w, ctx->pc / 4u, &decoded) ||
            (decoded.form_id != best && (decoded.form_id > best || (forms[decoded.form_id].match & forms[best].mask) != forms[best].match)))
            return xc_error(ctx, "%s: the encoding does not decode as written (internal check)", name);
    }
    if (((ctx->mode & CDISASM_TIC4X_MODE_BIG) != 0) != (cpu == 2u)) ctx->bytes[0] = (uint8_t)(w >> 24), ctx->bytes[1] = (uint8_t)(w >> 16), ctx->bytes[2] = (uint8_t)(w >> 8), ctx->bytes[3] = (uint8_t)w;
    else ctx->bytes[3] = (uint8_t)(w >> 24), ctx->bytes[2] = (uint8_t)(w >> 16), ctx->bytes[1] = (uint8_t)(w >> 8), ctx->bytes[0] = (uint8_t)w;
    ctx->size = 4;
    return 1;
}

int xc_tic4x_processor_valid(xc_context *ctx)
{
    if (!cdisasm_tic4x_cpu_name(ctx->processor)) return xc_error(ctx, "unknown TMS320C3x/C4x processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode > 1u) return xc_error(ctx, "TMS320C3x/C4x mode is 0 (the default byte order of the processor) or 1 (the other one)");
    return 1;
}

#else

int xc_encode_tic4x(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "TMS320C3x/C4x support is disabled in this xxasm build");
}

int xc_tic4x_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "TMS320C3x/C4x support is disabled in this xxasm build");
}

#endif
