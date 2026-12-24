/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* SPARC encoder (V8, V9 and the extensions cdisasm decodes).
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_sparc_forms()); each operand is matched against the form's print
 * template (the text llvm-objdump prints, with placeholders), written into
 * the form's fields, and an encoding is accepted only when every field holds
 * its value exactly, the form exists on the selected processor and cdisasm
 * decodes the word again on that processor as a word of the form. The
 * first form of the mnemonic that accepts the operands wins (cdisasm's
 * order: aliases and register forms first, as llvm-mc chooses).
 *
 * Syntax is what llvm-objdump and llvm-mc use: "ld [%o1+0x10], %g1",
 * "st %g1, [%sp+-4]", "lda [%g2] #ASI_P, %g1", "lda [%g2+4] %asi, %g1",
 * "bne,a 0x24", "ble,pn %icc, 0x40", "brz,a %o1, label", "ta %icc, %g1 + 5",
 * "membar #LoadLoad | #Sync", "prefetch [%g1], #one_read", "sethi
 * %hi(sym), %g1", "or %g1, %lo(sym), %g1". Registers: %g0-%g7, %o0-%o7,
 * %l0-%l7, %i0-%i7, %sp, %fp, %r0-%r31, %f0-%f63, %fcc0-%fcc3, %c0-%c31,
 * %asrN and the named state registers. Branch and call operands are
 * target addresses (as llvm-objdump prints them; "." is the location
 * counter, so llvm-mc's ".+16" works too). %hi, %lo, %hh, %hm, %lm, %h44,
 * %m44 and %l44 of an expression are resolved by xxasm.
 *
 * Synthetic instructions llvm-mc 21 accepts: set (mov, sethi or
 * sethi+or; a 32-bit value), setx (V9), not, neg, inc, dec, inccc, deccc, clr, clrb, clrh, btst,
 * bset, bclr, btog, signx, lduw, lduwa, mov to/from %y and %asrN, two-operand
 * wr, b, t, return (V9), illtrap, the condition spellings z, nz, geu, lu and gt,
 * the ",pt" prediction suffix, and V8 trap syntax on V9 (%icc). '!' starts
 * a comment; ".register %gN, #scratch|#ignore" is accepted and ignored. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_SPARC

#include <cdisasm/cdisasm_sparc.h>

#define XS_TEXT 256

typedef struct xs_state {
    xc_context *ctx;
    uint32_t features;
    int wide;
    uint64_t address;
    uint32_t word;
    bool unresolved;
} xs_state;

static void xs_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

/* snprintf that reports truncation (0) */
static int xs_fmt(char *out, size_t capacity, const char *format, ...)
{
    va_list args;
    int n;
    va_start(args, format);
    n = vsnprintf(out, capacity, format, args);
    va_end(args);
    return n >= 0 && (size_t)n < capacity;
}

static const char *xs_skip(const char *p)
{
    while (*p == ' ' || *p == '\t') ++p;
    return p;
}

static int xs_name_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '.' || c == '$';
}

/* "%name" at p (lower-cased into out); returns its length, 0 when not a %name. */
static size_t xs_percent_name(const char *p, char *out, size_t capacity)
{
    size_t n = 1;
    if (*p != '%' || !isalpha((unsigned char)p[1])) return 0;
    while (isalnum((unsigned char)p[n]) && n < capacity) {
        out[n - 1] = (char)tolower((unsigned char)p[n]);
        ++n;
    }
    if (n >= capacity) return 0;
    out[n - 1] = 0;
    return n;
}

static int xs_number_suffix(const char *s, const char *prefix, uint32_t limit, uint32_t *value)
{
    size_t n = strlen(prefix);
    uint32_t v = 0;
    const char *p;
    if (strncmp(s, prefix, n) || !isdigit((unsigned char)s[n])) return 0;
    if (s[n] == '0' && s[n + 1]) return 0;
    for (p = s + n; *p; ++p) {
        if (!isdigit((unsigned char)*p)) return 0;
        v = v * 10u + (uint32_t)(*p - '0');
        if (v >= limit) return 0;
    }
    *value = v;
    return 1;
}

/* Register classes. */
enum { XS_GPR, XS_FPR, XS_CPR, XS_FCC, XS_ASR };

static int xs_reg_name(const char *name, int kind, uint32_t *value)
{
    static const char bank[4] = {'g', 'o', 'l', 'i'};
    uint32_t i;
    switch (kind) {
        case XS_GPR:
            if (!strcmp(name, "sp")) return *value = 14, 1;
            if (!strcmp(name, "fp")) return *value = 30, 1;
            if (xs_number_suffix(name, "r", 32, value)) return 1;
            for (i = 0; i < 4; ++i)
                if (name[0] == bank[i] && name[1] >= '0' && name[1] <= '7' && !name[2]) return *value = i * 8u + (uint32_t)(name[1] - '0'), 1;
            return 0;
        case XS_FPR: return xs_number_suffix(name, "f", 64, value);
        case XS_CPR: return xs_number_suffix(name, "c", 32, value);
        case XS_FCC: return xs_number_suffix(name, "fcc", 4, value);
        case XS_ASR: return xs_number_suffix(name, "asr", 32, value);
        default: return 0;
    }
}

/* Register token at *p; advances past it. */
static int xs_register(const char **p, int kind, uint32_t *value)
{
    char name[16];
    size_t n = xs_percent_name(*p, name, sizeof(name));
    if (!n || !xs_reg_name(name, kind, value)) return 0;
    *p += n;
    return 1;
}

/* Resolves SPARC %hi()/%lo()-style operators and the "." location counter
 * in an expression, then evaluates it. */
static int xs_eval(xs_state *st, const char *source, int64_t *out)
{
    static const struct {
        const char *name;
        uint32_t shift, bits;
    } ops[] = {{"hi", 10, 22}, {"lo", 0, 10}, {"hh", 42, 22}, {"hm", 32, 10}, {"lm", 10, 22},
               {"h44", 22, 22}, {"m44", 12, 10}, {"l44", 0, 12}, {"uhi", 42, 22}, {"ulo", 32, 10}};
    char text[XS_TEXT], out_text[XS_TEXT];
    uint64_t v;
    bool saved = st->ctx->unresolved;
    if (strlen(source) >= sizeof(text)) return xc_error(st->ctx, "SPARC operand too long"); /* not silently truncated */
    xs_copy(text, sizeof(text), source);
    for (;;) {
        char *pct = NULL, *p;
        for (p = text; *p; ++p) {
            if (*p == '\'' && p[1] && p[2] == '\'') {
                p += 2;
                continue;
            }
            if (*p == '%' && isalpha((unsigned char)p[1])) {
                pct = p;
                break;
            }
        }
        if (!pct) break;
        {
            char name[8];
            size_t n = 0, k;
            char *open, *q;
            int depth = 0;
            uint64_t inner;
            for (q = pct + 1; isalnum((unsigned char)*q) && n + 1 < sizeof(name); ++q) name[n++] = (char)tolower((unsigned char)*q);
            name[n] = 0;
            open = (char *)xs_skip(q);
            if (*open != '(') return xc_error(st->ctx, "unknown operator %%%s", name);
            for (k = 0; k < sizeof(ops) / sizeof(ops[0]); ++k)
                if (!strcmp(name, ops[k].name)) break;
            if (k == sizeof(ops) / sizeof(ops[0])) return xc_error(st->ctx, "unknown SPARC operator %%%s", name);
            for (q = open; *q; ++q) {
                if (*q == '(') ++depth;
                else if (*q == ')' && !--depth) break;
            }
            if (!*q) return xc_error(st->ctx, "missing ')' after %%%s", name);
            *q = 0;
            {
                int64_t iv;
                if (!xs_eval(st, open + 1, &iv)) return 0;
                inner = (uint64_t)iv;
            }
            inner = (inner >> ops[k].shift) & ((UINT64_C(1) << ops[k].bits) - 1u);
            *pct = 0;
            if (!xs_fmt(out_text, sizeof(out_text), "%s(%llu)%s", text, (unsigned long long)inner, q + 1)) return xc_error(st->ctx, "SPARC operand too long");
            xs_copy(text, sizeof(text), out_text);
        }
    }
    /* "." alone: the location counter */
    {
        char *p;
        for (p = text; *p; ++p) {
            if (*p == '\'' && p[1] && p[2] == '\'') {
                p += 2;
                continue;
            }
            if (*p == '.' && (p == text || !xs_name_char(p[-1])) && !xs_name_char(p[1])) {
                *p = 0;
                if (!xs_fmt(out_text, sizeof(out_text), "%s(%llu)%s", text, (unsigned long long)st->address, p + 1)) return xc_error(st->ctx, "SPARC operand too long");
                xs_copy(text, sizeof(text), out_text);
                p = text;
            }
        }
    }
    {
        char *e = xc_trim(text);
        if (!e[0]) return xc_error(st->ctx, "missing SPARC operand");
        if (e[0] == '%') return xc_error(st->ctx, "unexpected register '%s'", e);
        memmove(text, e, strlen(e) + 1);
    }
    st->ctx->unresolved = false;
    if (!xc_eval(st->ctx, text, &v)) {
        st->ctx->unresolved = saved || st->ctx->unresolved;
        return 0;
    }
    if (st->ctx->unresolved) st->unresolved = true;
    st->ctx->unresolved = saved || st->ctx->unresolved;
    *out = (int64_t)v;
    return 1;
}

/* An immediate value with st->unresolved: any value fits (pass 1). */
static int xs_fit_signed(xs_state *st, int64_t v, int64_t lo, int64_t hi)
{
    return st->unresolved || (v >= lo && v <= hi);
}

static void xs_field(xs_state *st, uint32_t pos, uint32_t width, uint64_t v)
{
    st->word |= (uint32_t)((v & ((UINT64_C(1) << width) - 1u)) << pos);
}

/* Parses the rest of an operand as an expression (up to end). */
static int xs_expr_rest(xs_state *st, const char **p, int64_t *v)
{
    if (!xs_eval(st, *p, v)) return 0;
    *p += strlen(*p);
    return 1;
}

static int xs_imm(xs_state *st, const char **p, uint32_t pos, uint32_t width, int64_t lo, int64_t hi)
{
    int64_t v;
    bool before = st->unresolved;
    st->unresolved = false;
    if (**p == '%' && !(isalpha((unsigned char)(*p)[1]) && strchr(*p, '('))) return 0;
    if (!xs_expr_rest(st, p, &v)) return -1;
    if (!xs_fit_signed(st, v, lo, hi)) {
        st->unresolved = before;
        return 0;
    }
    xs_field(st, pos, width, (uint64_t)v);
    st->unresolved = st->unresolved || before;
    return 1;
}

static int xs_fpr(xs_state *st, const char **p, uint32_t pos, uint32_t size)
{
    uint32_t n;
    if (!xs_register(p, XS_FPR, &n)) return 0;
    if (size == 4) {
        if (n > 31) return 0;
    } else if ((n & (size == 8 ? 1u : 3u)) != 0) {
        return 0;
    }
    xs_field(st, pos, 5, size == 4 ? n : ((n & 0x1Eu) | (n >> 5)));
    return 1;
}


static int xs_name_value(const char *text, uint32_t limit, const char *(*name_of)(uint32_t), uint32_t *value)
{
    uint32_t i;
    for (i = 0; i < limit; ++i) {
        const char *n = name_of(i);
        if (n && xc_equal(text, n)) return *value = i, 1;
    }
    return 0;
}

/* Address "[rs1]", "[rs1+rs2]", "[rs1+imm]", "[rs1-imm]", "[imm]" (brackets optional for jmpl/rett/flush). */
static int xs_address(xs_state *st, const char **p, int brackets, int immediate, int base_only)
{
    char inner[XS_TEXT];
    const char *s = *p, *end;
    uint32_t r1 = 0, r2 = 0;
    const char *q;
    size_t n;
    if (brackets) {
        if (*s != '[') return 0;
        end = strchr(s, ']');
        if (!end) return 0;
        n = (size_t)(end - s - 1);
        *p = end + 1;
        ++s;
    } else {
        n = strlen(s);
        *p = s + n;
    }
    if (n >= sizeof(inner)) return 0;
    memcpy(inner, s, n);
    inner[n] = 0;
    q = xc_trim(inner);
    if (*q == '%' && xs_register(&q, XS_GPR, &r1)) {
        q = xs_skip(q);
        if (!*q) {
            if (base_only) {
                xs_field(st, 14, 5, r1);
                return 1;
            }
            xs_field(st, 14, 5, r1);
            return 1; /* rs2 = %g0 or imm 0 */
        }
        if (base_only) return 0;
        if (*q == '+') {
            q = xs_skip(q + 1);
            if (!immediate) {
                if (!xs_register(&q, XS_GPR, &r2) || *xs_skip(q)) return 0;
                xs_field(st, 14, 5, r1);
                xs_field(st, 0, 5, r2);
                return 1;
            }
            if (*q == '%' && !strchr(q, '(')) return 0; /* a register: the other form */
            xs_field(st, 14, 5, r1);
            return xs_imm(st, &q, 0, 13, -4096, 8191) == 1 ? 1 : 0;
        }
        if (*q == '-' && immediate) {
            int64_t v;
            bool before = st->unresolved;
            st->unresolved = false;
            if (!xs_eval(st, q + 1, &v)) return 0;
            v = (int64_t)(0 - (uint64_t)v); /* no signed overflow for -INT64_MIN (rejected by the range check) */
            if (!xs_fit_signed(st, v, -4096, 4095)) return 0;
            st->unresolved = st->unresolved || before;
            xs_field(st, 14, 5, r1);
            xs_field(st, 0, 13, (uint64_t)v);
            return 1;
        }
        return 0;
    }
    if (!immediate || base_only) return 0;
    return xs_imm(st, &q, 0, 13, -4096, 8191) == 1 ? 1 : 0;
}

/* Trap operand: "rs2", "rs1 + rs2", "imm", "rs1 + imm". */
static int xs_trap(xs_state *st, const char **p, int immediate)
{
    const char *q = *p;
    uint32_t r1 = 0, r2;
    *p += strlen(*p);
    if (*q == '%' && xs_register(&q, XS_GPR, &r1)) {
        q = xs_skip(q);
        if (!*q) {
            if (immediate) return 0;
            xs_field(st, 0, 5, r1);
            return 1;
        }
        if (*q != '+') return 0;
        q = xs_skip(q + 1);
        xs_field(st, 14, 5, r1);
    }
    if (!immediate) {
        if (!xs_register(&q, XS_GPR, &r2) || *xs_skip(q)) return 0;
        xs_field(st, 0, 5, r2);
        return 1;
    }
    return xs_imm(st, &q, 0, 7, 0, 127) == 1;
}

static int xs_target(xs_state *st, const char **p, uint32_t ph)
{
    int64_t target, disp;
    uint32_t bits;
    bool before = st->unresolved;
    if (**p == '%') return 0;
    st->unresolved = false;
    if (!xs_expr_rest(st, p, &target)) return -1;
    if (st->unresolved) {
        st->unresolved = true;
        return 1;
    }
    st->unresolved = before;
    disp = (int64_t)((uint64_t)target - st->address);
    if (!st->wide) disp = (int64_t)(int32_t)(uint32_t)disp;
    if (disp & 3) return 0;
    disp /= 4;
    bits = ph == CDISASM_SPARC_PH_D30 ? 30u : ph == CDISASM_SPARC_PH_D22 ? 22u : ph == CDISASM_SPARC_PH_D19 ? 19u : ph == CDISASM_SPARC_PH_D16 ? 16u : 10u;
    if (ph == CDISASM_SPARC_PH_D30) {
        /* call reaches every 32-bit displacement (64-bit: +-2 GiB) */
        if (st->wide && (disp < -(INT64_C(1) << 29) || disp >= (INT64_C(1) << 29))) return 0;
    } else if (disp < -(INT64_C(1) << (bits - 1)) || disp >= (INT64_C(1) << (bits - 1))) {
        return 0;
    }
    switch (ph) {
        case CDISASM_SPARC_PH_D30: xs_field(st, 0, 30, (uint64_t)disp); break;
        case CDISASM_SPARC_PH_D22: xs_field(st, 0, 22, (uint64_t)disp); break;
        case CDISASM_SPARC_PH_D19: xs_field(st, 0, 19, (uint64_t)disp); break;
        case CDISASM_SPARC_PH_D16:
            xs_field(st, 0, 14, (uint64_t)disp);
            xs_field(st, 20, 2, (uint64_t)disp >> 14);
            break;
        default:
            xs_field(st, 5, 8, (uint64_t)disp);
            xs_field(st, 19, 2, (uint64_t)disp >> 8);
            break;
    }
    return 1;
}

static int xs_membar(xs_state *st, const char **p)
{
    const char *q = xs_skip(*p);
    uint32_t mask = 0;
    if (*q == '#') {
        for (;;) {
            char name[24];
            size_t n = 0;
            uint32_t bit;
            while ((isalnum((unsigned char)*q) || *q == '#' || *q == '_') && n + 1 < sizeof(name)) name[n++] = *q++;
            name[n] = 0;
            if (!xs_name_value(name, 7, cdisasm_sparc_membar_name, &bit)) return 0;
            mask |= UINT32_C(1) << bit;
            q = xs_skip(q);
            if (!*q) break;
            if (*q != '|') return 0;
            q = xs_skip(q + 1);
        }
        *p = q;
        xs_field(st, 0, 13, mask);
        return 1;
    }
    return xs_imm(st, p, 0, 13, 0, 8191) == 1;
}

/* One placeholder at *p. 1 ok, 0 no match, -1 error reported. */
static int xs_placeholder(xs_state *st, uint32_t ph, const char **p)
{
    uint32_t r;
    switch (ph) {
        case CDISASM_SPARC_PH_RD: case CDISASM_SPARC_PH_RS1: case CDISASM_SPARC_PH_RS2:
            if (!xs_register(p, XS_GPR, &r)) return 0;
            xs_field(st, ph == CDISASM_SPARC_PH_RD ? 25u : ph == CDISASM_SPARC_PH_RS1 ? 14u : 0u, 5, r);
            return 1;
        case CDISASM_SPARC_PH_RDP: {
            char name[16];
            size_t n = xs_percent_name(*p, name, sizeof(name));
            if (!n) return 0;
            if (!strcmp(name, "o6")) r = 14;
            else if (!strcmp(name, "i6")) r = 30;
            else if (!xs_reg_name(name, XS_GPR, &r)) return 0;
            if (r & 1u) return 0;
            *p += n;
            xs_field(st, 25, 5, r);
            return 1;
        }
        case CDISASM_SPARC_PH_FSRD: case CDISASM_SPARC_PH_FSRS1: case CDISASM_SPARC_PH_FSRS2: case CDISASM_SPARC_PH_FSRS3:
        case CDISASM_SPARC_PH_FDRD: case CDISASM_SPARC_PH_FDRS1: case CDISASM_SPARC_PH_FDRS2: case CDISASM_SPARC_PH_FDRS3:
        case CDISASM_SPARC_PH_FQRD: case CDISASM_SPARC_PH_FQRS1: case CDISASM_SPARC_PH_FQRS2: case CDISASM_SPARC_PH_FQRS3: {
            static const uint8_t pos[4] = {25, 14, 0, 9};
            uint32_t k = ph - CDISASM_SPARC_PH_FSRD;
            return xs_fpr(st, p, pos[k & 3u], 4u << (k >> 2));
        }
        case CDISASM_SPARC_PH_CRD: case CDISASM_SPARC_PH_CPRD:
            if (!xs_register(p, XS_CPR, &r)) return 0;
            if (ph == CDISASM_SPARC_PH_CPRD && (r & 1u)) return 0;
            xs_field(st, 25, 5, r);
            return 1;
        /* any 13-bit value, signed or unsigned, as llvm-mc 21 accepts it */
        case CDISASM_SPARC_PH_SIMM13: case CDISASM_SPARC_PH_UIMM13: return xs_imm(st, p, 0, 13, -4096, 8191);
        case CDISASM_SPARC_PH_SHCNT6: return xs_imm(st, p, 0, 6, 0, 63);
        case CDISASM_SPARC_PH_IMM22: case CDISASM_SPARC_PH_CONST22: return xs_imm(st, p, 0, 22, 0, 0x3FFFFF);
        case CDISASM_SPARC_PH_UIMM11: return xs_imm(st, p, 0, 11, -1024, 2047);
        case CDISASM_SPARC_PH_UIMM10: return xs_imm(st, p, 0, 10, -512, 1023);
        case CDISASM_SPARC_PH_SIMM5: return xs_imm(st, p, 0, 5, -16, 15);
        case CDISASM_SPARC_PH_SIMM5_9: return xs_imm(st, p, 9, 5, -16, 15);
        case CDISASM_SPARC_PH_UIMM3: return xs_imm(st, p, 0, 3, 0, 7);
        case CDISASM_SPARC_PH_MRR: return xs_address(st, p, 1, 0, 0);
        case CDISASM_SPARC_PH_MRI: return xs_address(st, p, 1, 1, 0);
        case CDISASM_SPARC_PH_MR: return xs_address(st, p, 1, 0, 1);
        case CDISASM_SPARC_PH_JRR: return xs_address(st, p, 0, 0, 0);
        case CDISASM_SPARC_PH_JRI: return xs_address(st, p, 0, 1, 0);
        case CDISASM_SPARC_PH_ASI:
            if (**p == '#') {
                uint32_t i;
                for (i = 0; i < 256; ++i) {
                    const char *n = cdisasm_sparc_asi_name(i);
                    if (n && xc_equal(xs_skip(*p), n)) {
                        xs_field(st, 5, 8, i);
                        *p += strlen(*p);
                        return 1;
                    }
                }
                return 0;
            }
            return xs_imm(st, p, 5, 8, 0, 255);
        case CDISASM_SPARC_PH_TRR: return xs_trap(st, p, 0);
        case CDISASM_SPARC_PH_TRI: return xs_trap(st, p, 1);
        case CDISASM_SPARC_PH_D30: case CDISASM_SPARC_PH_D22: case CDISASM_SPARC_PH_D19: case CDISASM_SPARC_PH_D16: case CDISASM_SPARC_PH_D10:
            return xs_target(st, p, ph);
        case CDISASM_SPARC_PH_FCC20: case CDISASM_SPARC_PH_FCC25:
            if (!xs_register(p, XS_FCC, &r)) return 0;
            xs_field(st, ph == CDISASM_SPARC_PH_FCC20 ? 20u : 25u, 2, r);
            return 1;
        case CDISASM_SPARC_PH_PF:
            if (**p == '#') {
                uint32_t v;
                if (!xs_name_value(xs_skip(*p), 32, cdisasm_sparc_prefetch_name, &v)) return 0;
                *p += strlen(*p);
                xs_field(st, 25, 5, v);
                return 1;
            }
            return xs_imm(st, p, 25, 5, 0, 31);
        case CDISASM_SPARC_PH_MEMBAR: return xs_membar(st, p);
        case CDISASM_SPARC_PH_ASR_RS1: case CDISASM_SPARC_PH_ASR_RD:
            if (!xs_register(p, XS_ASR, &r)) return 0;
            xs_field(st, ph == CDISASM_SPARC_PH_ASR_RD ? 25u : 14u, 5, r);
            return 1;
        default: return 0;
    }
}

/* Matches one operand against one template segment [seg, seg_end). */
static int xs_segment(xs_state *st, const unsigned char *seg, const unsigned char *seg_end, const char *text)
{
    const char *p = xs_skip(text);
    while (seg < seg_end) {
        if (*seg >= 0x80u) {
            char part[XS_TEXT];
            const char *q;
            int r;
            uint32_t ph = *seg++ - 0x80u;
            /* registers and brackets end at their token; the rest takes the operand up to the next literal */
            if (seg < seg_end && *seg == ' ' && ph != CDISASM_SPARC_PH_MRR && ph != CDISASM_SPARC_PH_MRI && ph != CDISASM_SPARC_PH_MR) {
                size_t n = strcspn(p, " \t");
                if (n >= sizeof(part)) return 0;
                memcpy(part, p, n);
                part[n] = 0;
                q = part;
                r = xs_placeholder(st, ph, &q);
                if (r <= 0) return r;
                if (*q) return 0;
                p += n;
            } else if (ph <= CDISASM_SPARC_PH_CPRD || ph == CDISASM_SPARC_PH_FCC20 || ph == CDISASM_SPARC_PH_FCC25 ||
                       ph == CDISASM_SPARC_PH_ASR_RS1 || ph == CDISASM_SPARC_PH_ASR_RD || ph == CDISASM_SPARC_PH_MRR ||
                       ph == CDISASM_SPARC_PH_MRI || ph == CDISASM_SPARC_PH_MR) {
                r = xs_placeholder(st, ph, &p);
                if (r <= 0) return r;
            } else {
                if (strlen(p) >= sizeof(part)) {
                    xc_error(st->ctx, "SPARC operand too long"); /* not silently truncated */
                    return -1;
                }
                xs_copy(part, sizeof(part), p);
                q = xc_trim(part);
                r = xs_placeholder(st, ph, &q);
                if (r <= 0) return r;
                p += strlen(p);
            }
            p = xs_skip(p);
        } else if (*seg == ' ') {
            ++seg;
            p = xs_skip(p);
        } else {
            if (tolower((unsigned char)*p) != tolower(*seg)) return 0;
            ++p;
            ++seg;
            if (seg == seg_end || *seg == ' ' || *seg >= 0x80u) p = xs_skip(p);
        }
    }
    return *xs_skip(p) == 0;
}

/* Tries a form with the operands. 1 encoded, 0 no match, -1 error. */
static int xs_try(xs_state *st, uint32_t id, char **operands, size_t count, const char **why)
{
    const cdisasm_sparc_form *form = &cdisasm_sparc_forms()[id];
    const unsigned char *t = (const unsigned char *)cdisasm_sparc_template(form->template_id), *seg;
    size_t k = 0;
    cdisasm_sparc_instruction in;
    if (form->any && !(st->features & form->any)) {
        *why = "not available on the selected processor";
        return 0;
    }
    if (st->features & form->none) {
        *why = "not available on the selected processor";
        return 0;
    }
    st->word = 0;
    st->unresolved = false;
    if (!*t) {
        if (count) return 0;
    } else if (form->operand_count == 1 && t[0] == 0x80u + CDISASM_SPARC_PH_MEMBAR && !t[1] && count == 0) {
        /* "membar" (empty mask), as llvm-objdump prints it */
    } else {
        seg = t;
        for (;;) {
            const unsigned char *end = seg;
            int r;
            while (*end && !(end[0] == ',' && end[1] == ' ')) ++end;
            if (k >= count) return 0;
            r = xs_segment(st, seg, end, operands[k++]);
            if (r < 0) return -1;
            if (!r) {
                *why = "operands do not match";
                return 0;
            }
            if (!*end) break;
            seg = end + 2;
        }
        if (k != count) return 0;
    }
    st->word = (st->word & ~form->mask) | form->match;
    if (st->unresolved && !st->ctx->final) return 1;
    if (!cdisasm_sparc_decode_word(st->features, st->wide, st->word, st->address, &in) || (st->word & form->mask) != form->match) {
        *why = "not available on the selected processor";
        return 0;
    }
    return 1;
}

static void xs_store(xs_state *st, uint8_t *out)
{
    uint32_t w = st->word;
    if (st->ctx->big_endian) {
        out[0] = (uint8_t)(w >> 24), out[1] = (uint8_t)(w >> 16), out[2] = (uint8_t)(w >> 8), out[3] = (uint8_t)w;
    } else {
        out[0] = (uint8_t)w, out[1] = (uint8_t)(w >> 8), out[2] = (uint8_t)(w >> 16), out[3] = (uint8_t)(w >> 24);
    }
}

/* Encodes one instruction (name, operands) at st->address into ctx->bytes + ctx->size. */
static int xs_encode_one(xs_state *st, const char *name, char **operands, size_t count)
{
    uint32_t i, n = cdisasm_sparc_form_count();
    const char *why = NULL;
    int seen = 0;
    char first[256] = "";
    bool clean = !st->ctx->error || !st->ctx->error->message[0];
    if (st->ctx->size + 4 > sizeof(st->ctx->bytes)) return xc_error(st->ctx, "SPARC statement too long");
    for (i = 0; i < n; ++i) {
        int r;
        if (strcmp(cdisasm_sparc_name(cdisasm_sparc_forms()[i].name_id), name)) continue;
        seen = 1;
        r = xs_try(st, i, operands, count, &why);
        if (r <= 0 && clean && st->ctx->error && st->ctx->error->message[0]) {
            /* an expression error while probing this form: keep the first one, try the others */
            if (!first[0]) xs_copy(first, sizeof(first), st->ctx->error->message);
            st->ctx->error->message[0] = 0;
            r = 0;
        }
        if (r < 0) return 0;
        if (r) {
            xs_store(st, st->ctx->bytes + st->ctx->size);
            st->ctx->size += 4;
            st->address += 4;
            return 1;
        }
    }
    if (!seen) return -1;
    if (first[0]) return xc_error(st->ctx, "%s", first);
    return xc_error(st->ctx, "%s: %s", name, why ? why : "invalid operands");
}

static int xs_encode_text(xs_state *st, const char *name, const char *operands)
{
    char buffer[XS_TEXT * 2];
    char *parts[8];
    int count;
    int r;
    xs_copy(buffer, sizeof(buffer), operands);
    count = xc_split(buffer, parts, 8);
    if (count < 0) return xc_error(st->ctx, "invalid SPARC operands");
    r = xs_encode_one(st, name, parts, (size_t)count);
    if (r < 0) return xc_error(st->ctx, "unknown SPARC mnemonic '%s'", name);
    return r;
}

static int xs_is_symbolic(const char *t)
{
    const char *p = t;
    while (*p) {
        if (*p == '\'' && p[1] && p[2] == '\'') {
            p += 3;
            continue;
        }
        if (isdigit((unsigned char)*p)) {
            while (isalnum((unsigned char)*p) || *p == '_') ++p;
            continue;
        }
        if (*p == '%' && isalpha((unsigned char)p[1])) {
            ++p;
            while (isalnum((unsigned char)*p)) ++p;
            continue;
        }
        if (isalpha((unsigned char)*p) || *p == '_' || *p == '.' || *p == '$') return 1;
        ++p;
    }
    return 0;
}

/* set value, %rd: mov, sethi or sethi + or, as llvm-mc chooses. */
static int xs_set(xs_state *st, char **ops, size_t count)
{
    int64_t v;
    char text[XS_TEXT];
    bool symbolic;
    if (count != 2) return xc_error(st->ctx, "set: 2 operands expected");
    symbolic = xs_is_symbolic(ops[0]) != 0;
    st->unresolved = false;
    if (!xs_eval(st, ops[0], &v)) return 0;
    if (v >= INT64_C(0x80000000) && v <= INT64_C(0xFFFFFFFF)) v = (int64_t)(int32_t)(uint32_t)v; /* 32-bit value */
    if (!symbolic && !st->unresolved && v >= -4096 && v <= 4095) {
        if (!xs_fmt(text, sizeof(text), "%lld, %s", (long long)v, ops[1])) return xc_error(st->ctx, "SPARC operand too long");
        return xs_encode_text(st, "mov", text);
    }
    v = (int64_t)(uint32_t)v;
    if (!xs_fmt(text, sizeof(text), "%llu, %s", (unsigned long long)(((uint64_t)v >> 10) & 0x3FFFFFu), ops[1])) return xc_error(st->ctx, "SPARC operand too long");
    if (!xs_encode_text(st, "sethi", text)) return 0;
    if (!symbolic && !st->unresolved && !(v & 0x3FF)) return 1;
    if (!xs_fmt(text, sizeof(text), "%s, %llu, %s", ops[1], (unsigned long long)(v & 0x3FF), ops[1])) return xc_error(st->ctx, "SPARC operand too long");
    return xs_encode_text(st, "or", text);
}

/* setx value, %rtmp, %rd: mov, sethi+or, or the six-instruction 64-bit
 * sequence (always for symbols), as llvm-mc 21 expands it. */
static int xs_setx(xs_state *st, char **ops, size_t count)
{
    int64_t v;
    uint64_t u;
    char text[XS_TEXT];
    bool symbolic;
    if (count != 3) return xc_error(st->ctx, "setx: 3 operands expected");
    symbolic = xs_is_symbolic(ops[0]) != 0;
    st->unresolved = false;
    if (!xs_eval(st, ops[0], &v)) return 0;
    u = (uint64_t)v;
    if (!symbolic && !st->unresolved && v >= -4096 && v <= 4095) {
        if (!xs_fmt(text, sizeof(text), "%lld, %s", (long long)v, ops[2])) return xc_error(st->ctx, "SPARC operand too long");
        return xs_encode_text(st, "mov", text);
    }
    if (!xs_fmt(text, sizeof(text), "%llu, %s", (unsigned long long)((u >> 10) & 0x3FFFFFu), ops[2]) || !xs_encode_text(st, "sethi", text)) return 0;
    if (!xs_fmt(text, sizeof(text), "%s, %llu, %s", ops[2], (unsigned long long)(u & 0x3FFu), ops[2]) || !xs_encode_text(st, "or", text)) return 0;
    if (!symbolic && !st->unresolved && !(u >> 32)) return 1;
    if (!xs_fmt(text, sizeof(text), "%llu, %s", (unsigned long long)((u >> 42) & 0x3FFFFFu), ops[1]) || !xs_encode_text(st, "sethi", text)) return 0;
    if (!xs_fmt(text, sizeof(text), "%s, %llu, %s", ops[1], (unsigned long long)((u >> 32) & 0x3FFu), ops[1]) || !xs_encode_text(st, "or", text)) return 0;
    if (!xs_fmt(text, sizeof(text), "%s, 32, %s", ops[1], ops[1]) || !xs_encode_text(st, "sllx", text)) return 0;
    if (!xs_fmt(text, sizeof(text), "%s, %s, %s", ops[1], ops[2], ops[2]) || !xs_encode_text(st, "or", text)) return 0;
    return 1;
}

static const char *xs_cond_alias(const char *c)
{
    static const char *const map[][2] = {{"z", "e"}, {"nz", "ne"}, {"geu", "cc"}, {"lu", "cs"}, {"gt", "g"}};
    size_t i;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); ++i)
        if (!strcmp(c, map[i][0])) return map[i][1];
    return NULL;
}

/* Rewrites a branch/trap spelling: ",pt" dropped, b -> ba, t -> ta, condition aliases. */
static void xs_canonical(char *name)
{
    char *comma, suffix[16] = "", base[32];
    size_t n;
    const char *prefixes[] = {"fb", "b", "t", "fmovs", "fmovd", "fmovq", "mov", NULL};
    size_t i;
    /* drop ",pt" */
    for (;;) {
        char *pt = strstr(name, ",pt");
        if (!pt || (pt[3] && pt[3] != ',')) break;
        memmove(pt, pt + 3, strlen(pt + 3) + 1);
    }
    comma = strchr(name, ',');
    if (comma) {
        xs_copy(suffix, sizeof(suffix), comma);
        *comma = 0;
    }
    xs_copy(base, sizeof(base), name);
    if (!strcmp(base, "b") || !strcmp(base, "t")) {
        (void)xs_fmt(name, 32, "%sa%s", base, suffix);
        return;
    }
    for (i = 0; prefixes[i]; ++i) {
        n = strlen(prefixes[i]);
        if (!strncmp(base, prefixes[i], n)) {
            const char *alias = xs_cond_alias(base + n);
            if (alias) {
                (void)xs_fmt(name, 32, "%s%s%s", prefixes[i], alias, suffix);
                return;
            }
        }
    }
    (void)xs_fmt(name, 32, "%s%s", base, suffix);
}

static int xs_is_trap(const char *name)
{
    static const char *const conds[] = {"n", "e", "le", "l", "leu", "cs", "neg", "vs", "a", "ne", "g", "ge", "gu", "cc", "pos", "vc"};
    size_t i;
    for (i = 0; i < sizeof(conds) / sizeof(conds[0]); ++i)
        if (!strcmp(name + 1, conds[i])) return 1;
    return 0;
}

static int xs_is_special_register(const char *text)
{
    char name[16];
    const char *p = xs_skip(text);
    size_t n = xs_percent_name(p, name, sizeof(name));
    uint32_t r;
    if (!n || *xs_skip(p + n)) return 0;
    if (xs_reg_name(name, XS_GPR, &r) || xs_reg_name(name, XS_FPR, &r) || xs_reg_name(name, XS_CPR, &r) || xs_reg_name(name, XS_FCC, &r)) return 0;
    return 1;
}

int xc_encode_sparc(xc_context *ctx, const xc_instruction *instruction)
{
    char name[32];
    char text[XS_TEXT * 2];
    char *ops[8];
    size_t count = instruction->count, i, n;
    xs_state st;
    int r;
    ctx->size = 0;
    memset(&st, 0, sizeof(st));
    st.ctx = ctx;
    st.features = cdisasm_sparc_cpu_features(ctx->processor);
    st.wide = (ctx->mode & 0xFFu) ? (ctx->mode & 0xFFu) == 64 : cdisasm_sparc_cpu_is_v9(ctx->processor);
    st.address = ctx->pc;
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "SPARC instruction at an address that is not a multiple of 4");
    n = strlen(instruction->mnemonic);
    if (n >= sizeof(name) - 4) return xc_error(ctx, "unknown SPARC mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    for (i = 0; i < count && i < 8; ++i) ops[i] = instruction->operands[i];
    ctx->catalog_verified = true;

    /* synthetic instructions (as llvm-mc 21 expands them) */
    if (!strcmp(name, "set")) return xs_set(&st, ops, count);
    if (!strcmp(name, "setx")) {
        if (!(st.features & CDISASM_SPARC_FEATURE_V9)) return xc_error(ctx, "setx needs a V9 processor");
        return xs_setx(&st, ops, count);
    }
    if ((!strcmp(name, "not") || !strcmp(name, "neg")) && (count == 1 || count == 2)) {
        if (!xs_fmt(text, sizeof(text), name[1] == 'o' ? "%s, %%g0, %s" : "%%g0, %s, %s", ops[0], ops[count - 1])) return xc_error(ctx, "SPARC operand too long");
        return xs_encode_text(&st, name[1] == 'o' ? "xnor" : "sub", text);
    }
    if ((!strcmp(name, "inc") || !strcmp(name, "dec") || !strcmp(name, "inccc") || !strcmp(name, "deccc")) && (count == 1 || count == 2)) {
        const char *base = name[0] == 'i' ? (name[3] ? "addcc" : "add") : (name[3] ? "subcc" : "sub");
        if (!xs_fmt(text, sizeof(text), "%s, %s, %s", ops[count - 1], count == 2 ? ops[0] : "1", ops[count - 1])) return xc_error(ctx, "SPARC operand too long");
        return xs_encode_text(&st, base, text);
    }
    if (!strcmp(name, "clr") && count == 1) {
        if (xs_skip(ops[0])[0] == '[') {
            if (!xs_fmt(text, sizeof(text), "%%g0, %s", ops[0])) return xc_error(ctx, "SPARC operand too long");
            return xs_encode_text(&st, "st", text);
        }
        if (!xs_fmt(text, sizeof(text), "%%g0, %s", ops[0])) return xc_error(ctx, "SPARC operand too long");
        return xs_encode_text(&st, "mov", text);
    }
    if ((!strcmp(name, "clrb") || !strcmp(name, "clrh")) && count == 1) {
        if (!xs_fmt(text, sizeof(text), "%%g0, %s", ops[0])) return xc_error(ctx, "SPARC operand too long");
        return xs_encode_text(&st, name[3] == 'b' ? "stb" : "sth", text);
    }
    if ((!strcmp(name, "btst") || !strcmp(name, "bset") || !strcmp(name, "bclr") || !strcmp(name, "btog")) && count == 2) {
        static const char *const base[] = {"andcc", "or", "andn", "xor"};
        int k = name[1] == 't' && name[2] == 's' ? 0 : name[1] == 's' ? 1 : name[1] == 'c' ? 2 : 3;
        if (!xs_fmt(text, sizeof(text), "%s, %s, %s", ops[1], ops[0], k ? ops[1] : "%g0")) return xc_error(ctx, "SPARC operand too long");
        return xs_encode_text(&st, base[k], text);
    }
    if (!strcmp(name, "signx") && (count == 1 || count == 2)) {
        if (!xs_fmt(text, sizeof(text), "%s, %%g0, %s", ops[0], ops[count - 1])) return xc_error(ctx, "SPARC operand too long");
        return xs_encode_text(&st, "sra", text);
    }
    if (!strcmp(name, "lduw") || !strcmp(name, "lduwa")) xs_copy(name, sizeof(name), name[4] ? "lda" : "ld");
    if (!strcmp(name, "return")) {
        if (!(st.features & CDISASM_SPARC_FEATURE_V9)) return xc_error(ctx, "return needs a V9 processor (rett on V8)");
        xs_copy(name, sizeof(name), "rett");
    }
    if (!strcmp(name, "illtrap")) xs_copy(name, sizeof(name), "unimp");
    if (!strcmp(name, "unimp") && count == 0) return xs_encode_text(&st, "unimp", "0");
    if (!strcmp(name, "mov") && count == 2) {
        if (xs_is_special_register(ops[0])) {
            if (!xs_fmt(text, sizeof(text), "%s, %s", ops[0], ops[1])) return xc_error(ctx, "SPARC operand too long");
            return xs_encode_text(&st, "rd", text);
        }
        if (xs_is_special_register(ops[1])) {
            if (!xs_fmt(text, sizeof(text), "%%g0, %s, %s", ops[0], ops[1])) return xc_error(ctx, "SPARC operand too long");
            return xs_encode_text(&st, "wr", text);
        }
    }
    if (!strcmp(name, "wr") && count == 2) {
        if (!xs_fmt(text, sizeof(text), "%%g0, %s, %s", ops[0], ops[1])) return xc_error(ctx, "SPARC operand too long");
        return xs_encode_text(&st, "wr", text);
    }
    xs_canonical(name);
    if ((st.features & CDISASM_SPARC_FEATURE_V9) && count == 1 && name[0] == 't' && xs_is_trap(name)) {
        /* V8 trap syntax on V9: %icc */
        static char icc[] = "%icc";
        ops[1] = ops[0];
        ops[0] = icc;
        count = 2;
    }
    r = xs_encode_one(&st, name, ops, count);
    if (r < 0) return xc_error(ctx, "unknown SPARC mnemonic '%s'", instruction->mnemonic);
    return r;
}

/* ".register %gN, #scratch|#ignore": accepted and ignored, as llvm-mc does. */
int xc_sparc_register_directive(xc_context *ctx, const char *text)
{
    char buffer[XS_TEXT];
    char *parts[4];
    int count;
    xs_copy(buffer, sizeof(buffer), text);
    count = xc_split(buffer, parts, 4);
    /* llvm-mc 21 accepts any register and any #name here */
    if (count != 2 || parts[0][0] != '%' || parts[1][0] != '#') return xc_error(ctx, ".register requires %%register, #scratch or #ignore");
    return 1;
}

/* Size of a SPARC data directive: .word 4, .xword 8 (V9 only), .nword 4 or 8
 * by address width; 0 when the word is no SPARC data directive. */
int xc_sparc_data_size(xc_context *ctx, const char *word)
{
    int wide = (ctx->mode & 0xFFu) ? (ctx->mode & 0xFFu) == 64 : cdisasm_sparc_cpu_is_v9(ctx->processor);
    if (xc_equal(word, ".word")) return 4;
    if (xc_equal(word, ".nword")) return wide ? 8 : 4;
    if (xc_equal(word, ".xword")) return wide ? 8 : (xc_error(ctx, ".xword needs a 64-bit SPARC processor"), -1);
    return 0;
}

int xc_sparc_processor_valid(xc_context *ctx)
{
    uint32_t width = ctx->mode & 0xFFu;
    if (!cdisasm_sparc_cpu_name(ctx->processor)) return xc_error(ctx, "unknown SPARC processor ID 0x%08x", (unsigned)ctx->processor);
    if (width != 0 && width != 32 && width != 64) return xc_error(ctx, "SPARC mode must be 0, 32 or 64");
    return 1;
}

#else

int xc_encode_sparc(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "SPARC support is disabled in this xxasm build");
}

int xc_sparc_register_directive(xc_context *ctx, const char *text)
{
    (void)text;
    return xc_error(ctx, "SPARC support is disabled in this xxasm build");
}

int xc_sparc_data_size(xc_context *ctx, const char *word)
{
    (void)word;
    return xc_error(ctx, "SPARC support is disabled in this xxasm build") - 1;
}

int xc_sparc_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "SPARC support is disabled in this xxasm build");
}

#endif
