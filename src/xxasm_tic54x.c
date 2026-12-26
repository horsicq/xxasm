/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* TI TMS320C54x encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_tic54x_forms()), the operands are matched against each form's
 * operand kinds and written into its fields, and an encoding is accepted
 * only when cdisasm decodes the words again as the same form.
 *
 * Syntax: what cdisasm (and objdump) prints, case-insensitive:
 *   add *ar3+,a              ld #5,a                  stl a,DP+0x12
 *   add *ar4(0x94c),14,a,b   mar *+ar3(5)%            ld *(0x1234),b
 *   bc 0x1234,ntc, nbio      xc 2,aeq, aov            rc bgt
 *   st a,*ar4 || add *ar3,a  ld *ar3,a || mac *ar4,b  (one statement, one word)
 *   ssbx st1,sxm             ldm ar2,a                portr pa5,DP+0x12
 * and, as TI's assembler and tic54x-coff-as take them:
 *   - a direct address without "DP+" (its low 7 bits are used): add 0x12,a;
 *   - a memory-mapped register as "MMR(n)" or a number 0..127, a port as a
 *     plain number, a status bit as a number, "ssbx sxm" without "st1,";
 *   - optional operands written out: "add #5,0,a,a", "and a,0,a".
 * When an immediate fits a short form and a long one ("ld #5,a": e805 or
 * f020 0005; "rpt #5") the short form is used if the operand is a plain
 * number; an expression with symbols takes the long form, so that the size
 * does not depend on the symbol's value.
 *
 * Address units: the output is bytes, 2 per word (little-endian words; the
 * "tms320c54xbe" processor / mode 1 stores them big-endian). Program and
 * data address operands (pmad, dmad, far addresses) are WORD addresses and
 * are written as they are; xxasm's location counter and labels count
 * bytes, so a label used as a C54x address must be halved ("b start/2").
 * Condition codes that test nothing or print "??" (objdump's text for
 * codes without a TI meaning) cannot be assembled. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_TIC54X

#include <cdisasm/cdisasm_tic54x.h>

#define XT_TEXT 240
#define XT_TOKENS 12

typedef struct xt_state {
    uint32_t word, set;   /* first word: bits written so far */
    uint32_t word2, set2; /* second opcode word (6Fxx page) or the 16-bit constant */
    uint32_t lk;
    bool has_lk, dopt_skipped, xdopt_skipped, unresolved;
    const char *target; /* token of a branch/call/rptb target address, for xt_warn_byte_label */
} xt_state;

/* In xxasm.c (added by the tic54x/tic4x plugins): is name a label, i.e. a symbol bound to the location counter? */
int xc_symbol_is_label(xc_context *ctx, const char *name);

/* A branch target that is nothing but a label (or the location counter) is a
 * BYTE address, twice the word address the instruction needs. The value is
 * encoded as written; this warns (xxasm_assemble_with_diagnostics). */
static void xt_warn_byte_label(xc_context *ctx, const char *name, const char *tok)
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
             "%s: the target '%.60s' is a byte address (labels count bytes) but TMS320C54x addresses count 16-bit words; write '%.60s/2'", name, tok, tok);
    ctx->diagnostic(&message, ctx->diagnostic_user);
}

static int xt_ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static int xt_iprefix(const char *text, const char *prefix)
{
    for (; *prefix; ++text, ++prefix)
        if (tolower((unsigned char)*text) != tolower((unsigned char)*prefix)) return 0;
    return 1;
}

/* A plain number: [-]digits or [-]0x... */
static int xt_literal(const char *t)
{
    if (*t == '-') ++t;
    if (!isdigit((unsigned char)*t)) return 0;
    for (; *t; ++t)
        if (!isalnum((unsigned char)*t)) return 0;
    return 1;
}

static int xt_keyword(const char *t)
{
    static const char *const words[] = {"a", "b", "t", "trn", "asm", "ts", "dp", "arp"};
    size_t i;
    for (i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        if (xt_ieq(t, words[i])) return 1;
    return 0;
}

/* Expression: 1 value, 0 not an expression (empty or a keyword), -1 error reported. */
static int xt_value(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    if (!text[0] || xt_keyword(text) || text[0] == '*' || text[0] == '#' || xt_iprefix(text, "dp+")) return 0;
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

static int xt_acc(const char *t, uint32_t *acc)
{
    if (xt_ieq(t, "a")) return *acc = 0, 1;
    if (xt_ieq(t, "b")) return *acc = 1, 1;
    return 0;
}

static int xt_ar(const char *t, uint32_t *ar)
{
    if (tolower((unsigned char)t[0]) == 'a' && tolower((unsigned char)t[1]) == 'r' && t[2] >= '0' && t[2] <= '7' && !t[3]) return *ar = (uint32_t)(t[2] - '0'), 1;
    return 0;
}

/* Writes value into the bits of mask of the first word; 0 on a conflict with a bit already written or fixed. */
static int xt_write(const cdisasm_tic54x_form *form, xt_state *s, uint32_t mask, uint32_t value)
{
    value &= mask;
    if ((s->word ^ value) & s->set & mask) return 0;
    if ((form->match ^ value) & form->mask & mask) return 0;
    s->word = (s->word & ~mask) | value;
    s->set |= mask;
    return 1;
}

static int xt_write2(const cdisasm_tic54x_form *form, xt_state *s, uint32_t mask, uint32_t value)
{
    value &= mask;
    if ((s->word2 ^ value) & s->set2 & mask) return 0;
    if ((form->match2 ^ value) & form->mask2 & mask) return 0;
    s->word2 = (s->word2 & ~mask) | value;
    s->set2 |= mask;
    return 1;
}

/* Smem: 1 done, 0 no match, -1 error. */
static int xt_smem(xc_context *ctx, const cdisasm_tic54x_form *form, xt_state *s, const char *text)
{
    char t[XT_TEXT], *p = t, *open, *close;
    uint32_t ar = 0, mod;
    int64_t v = 0;
    bool unres = false;
    int r;
    if (strlen(text) >= sizeof(t)) return 0;
    strcpy(t, text);
    if (*p != '*') {
        if (xt_iprefix(p, "dp+")) p += 3;
        if ((r = xt_value(ctx, xc_trim(p), &v, &unres)) <= 0) return r;
        if (unres) s->unresolved = true;
        else if (p != t && (v < 0 || v > 127)) return 0;
        else if (v < -32768 || v > 0xFFFF) return 0;
        return xt_write(form, s, 0xFFu, (uint32_t)v & 0x7Fu);
    }
    ++p;
    open = strchr(p, '(');
    if (open) {
        size_t n;
        close = strrchr(p, ')');
        if (!close || close < open) return 0;
        *open = 0;
        *close = 0;
        n = strlen(close + 1);
        if (!*p && !n) mod = CDISASM_TIC54X_MOD_ABSOLUTE;
        else if (xt_ar(p, &ar) && !n) mod = CDISASM_TIC54X_MOD_OFFSET;
        else if (p[0] == '+' && xt_ar(p + 1, &ar) && !n) mod = CDISASM_TIC54X_MOD_PREOFFSET;
        else if (p[0] == '+' && xt_ar(p + 1, &ar) && !strcmp(close + 1, "%")) mod = CDISASM_TIC54X_MOD_PREOFFSET_CIRC;
        else return 0;
        if ((r = xt_value(ctx, xc_trim(open + 1), &v, &unres)) < 0) return r;
        if (!r) return 0;
        if (unres) s->unresolved = true;
        else if (v < -32768 || v > 0xFFFF) return 0;
        if (s->has_lk) return 0;
        s->has_lk = true;
        s->lk = (uint32_t)v & 0xFFFFu;
        return xt_write(form, s, 0xFFu, 0x80u | mod << 3 | ar);
    }
    if (p[0] == '+') {
        if (!xt_ar(p + 1, &ar)) return 0;
        mod = CDISASM_TIC54X_MOD_PREINC;
    } else {
        static const struct {
            const char *suffix;
            uint32_t mod;
        } modes[] = {{"", CDISASM_TIC54X_MOD_PLAIN}, {"-", CDISASM_TIC54X_MOD_DEC}, {"+", CDISASM_TIC54X_MOD_INC}, {"-0b", CDISASM_TIC54X_MOD_SUB0B},
                     {"-0", CDISASM_TIC54X_MOD_SUB0}, {"+0", CDISASM_TIC54X_MOD_ADD0}, {"+0b", CDISASM_TIC54X_MOD_ADD0B}, {"-%", CDISASM_TIC54X_MOD_DEC_CIRC},
                     {"-0%", CDISASM_TIC54X_MOD_SUB0_CIRC}, {"+%", CDISASM_TIC54X_MOD_INC_CIRC}, {"+0%", CDISASM_TIC54X_MOD_ADD0_CIRC}};
        char reg[4];
        size_t i;
        if (strlen(p) < 3) return 0;
        memcpy(reg, p, 3);
        reg[3] = 0;
        if (!xt_ar(reg, &ar)) return 0;
        for (i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i)
            if (xt_ieq(p + 3, modes[i].suffix)) break;
        if (i == sizeof(modes) / sizeof(modes[0])) return 0;
        mod = modes[i].mod;
    }
    return xt_write(form, s, 0xFFu, 0x80u | mod << 3 | ar);
}

/* Xmem/Ymem field (4 bits): 1 done (*field), 0 no match. */
static int xt_xymem(const char *t, uint32_t *field)
{
    uint32_t ar = 0, mode;
    char reg[4];
    if (t[0] != '*' || strlen(t) < 4) return 0;
    memcpy(reg, t + 1, 3);
    reg[3] = 0;
    if (!xt_ar(reg, &ar) || ar < 2 || ar > 5) return 0;
    if (!t[4]) mode = 0;
    else if (!strcmp(t + 4, "-")) mode = 1;
    else if (!strcmp(t + 4, "+")) mode = 2;
    else if (!strcmp(t + 4, "+0%")) mode = 3;
    else return 0;
    *field = mode << 2 | (ar - 2u);
    return 1;
}

static int xt_mmr(xc_context *ctx, const char *text, uint32_t first, uint32_t last, uint32_t *mmr, xt_state *s)
{
    uint32_t i;
    int64_t v = 0;
    bool unres = false;
    int r;
    for (i = first; i <= last; ++i) {
        const char *name = cdisasm_tic54x_mmr_name(i);
        if (name && xt_ieq(text, name)) return *mmr = i, 1;
    }
    if (xt_iprefix(text, "mmr(") && text[strlen(text) - 1] == ')') {
        char t[XT_TEXT];
        if (strlen(text) >= sizeof(t)) return 0;
        strcpy(t, text + 4);
        t[strlen(t) - 1] = 0;
        r = xt_value(ctx, xc_trim(t), &v, &unres);
    } else {
        r = xt_value(ctx, text, &v, &unres);
    }
    if (r <= 0) return r;
    if (unres) s->unresolved = true, v = first;
    if (v < (int64_t)first || v > (int64_t)last) return 0;
    *mmr = (uint32_t)v;
    return 1;
}

/* Condition list in tokens [at, end): the 8-bit code, or 0x100 when not one. */
static uint32_t xt_condition(char **tokens, size_t at, size_t end)
{
    static const struct {
        const char *name;
        uint32_t code;
    } names[] = {{"bio", 0x03}, {"nbio", 0x02}, {"c", 0x0C}, {"nc", 0x08}, {"tc", 0x30}, {"ntc", 0x20},
                 {"aeq", 0x45}, {"aneq", 0x44}, {"agt", 0x46}, {"ageq", 0x42}, {"alt", 0x43}, {"aleq", 0x47}, {"aov", 0x70}, {"anov", 0x60},
                 {"beq", 0x4D}, {"bneq", 0x4C}, {"bgt", 0x4E}, {"bgeq", 0x4A}, {"blt", 0x4B}, {"bleq", 0x4F}, {"bov", 0x78}, {"bnov", 0x68}};
    uint32_t code = 0, fields = 0;
    size_t i, k;
    if (at >= end) return 0x100u;
    if (end - at == 1 && xt_ieq(tokens[at], "unc")) return 0;
    for (i = at; i < end; ++i) {
        uint32_t c, field;
        for (k = 0; k < sizeof(names) / sizeof(names[0]); ++k)
            if (xt_ieq(tokens[i], names[k].name)) break;
        if (k == sizeof(names) / sizeof(names[0])) return 0x100u;
        c = names[k].code;
        /* one test per field; accumulator tests and status tests do not mix, nor do a and b */
        field = (c & 0x40u) ? ((c & 0x20u) ? 0x10u : 0x20u) : (c & 0x30u) ? 1u : (c & 0x0Cu) ? 2u : 4u;
        if (fields & field) return 0x100u;
        if (fields && (((code ^ c) & 0x40u) || ((c & 0x40u) && ((code ^ c) & 0x08u)))) return 0x100u;
        fields |= field;
        code |= c;
    }
    return code;
}

/* Matches kinds [k..] of form against tokens [t..count); split: index of the first token after "||" (count when none). */
static int xt_match(xc_context *ctx, const cdisasm_tic54x_form *form, uint32_t k, char **tokens, size_t t, size_t count, size_t split, xt_state *s)
{
    uint32_t kind, acc = 0, field = 0;
    const char *tok;
    int64_t v = 0;
    bool unres = false;
    int r;
    xt_state saved;
    if (k == form->kind_count) return t == count;
    kind = form->kind[k];
    if (kind == CDISASM_TIC54X_OPK_PAR) return t == split ? xt_match(ctx, form, k + 1, tokens, t, count, split, s) : 0;
    /* optional operands: try with the token, then without */
    if (kind == CDISASM_TIC54X_OPK_DOPT || kind == CDISASM_TIC54X_OPK_XDOPT || kind == CDISASM_TIC54X_OPK_SHIFT || kind == CDISASM_TIC54X_OPK_SHFT ||
        kind == CDISASM_TIC54X_OPK_XSHIFT) {
        saved = *s;
        if (t < count) {
            tok = tokens[t];
            r = 0;
            if (kind == CDISASM_TIC54X_OPK_DOPT) {
                if (xt_acc(tok, &acc)) r = xt_write(form, s, 0x100u, acc << 8);
            } else if (kind == CDISASM_TIC54X_OPK_XDOPT) {
                if (xt_acc(tok, &acc)) r = xt_write2(form, s, 0x100u, acc << 8);
            } else {
                r = xt_value(ctx, tok, &v, &unres);
                if (r < 0) return -1;
                /* a count that is not known yet (a symbol defined later) is checked in the final pass */
                if (r && unres) s->unresolved = true, v = 0;
                if (r) {
                    if (kind == CDISASM_TIC54X_OPK_SHFT) r = v >= 0 && v <= 15 ? xt_write(form, s, 0xFu, (uint32_t)v) : 0;
                    else if (kind == CDISASM_TIC54X_OPK_SHIFT) r = v >= -16 && v <= 15 ? xt_write(form, s, 0x1Fu, (uint32_t)v & 0x1Fu) : 0;
                    else r = v >= -16 && v <= 15 ? xt_write2(form, s, 0x1Fu, (uint32_t)v & 0x1Fu) : 0;
                }
            }
            if (r) {
                r = xt_match(ctx, form, k + 1, tokens, t + 1, count, split, s);
                if (r) return r;
            }
            *s = saved;
        }
        if (kind == CDISASM_TIC54X_OPK_DOPT) s->dopt_skipped = true;
        else if (kind == CDISASM_TIC54X_OPK_XDOPT) s->xdopt_skipped = true;
        else if (kind == CDISASM_TIC54X_OPK_XSHIFT) {
            if (!xt_write2(form, s, 0x1Fu, 0)) return 0;
        } else if (!xt_write(form, s, kind == CDISASM_TIC54X_OPK_SHIFT ? 0x1Fu : 0xFu, 0)) return 0;
        r = xt_match(ctx, form, k + 1, tokens, t, count, split, s);
        if (!r) *s = saved;
        return r;
    }
    if (kind == CDISASM_TIC54X_OPK_COND) {
        /* always the last operand of its part */
        size_t end = t <= split ? split : count;
        uint32_t code = xt_condition(tokens, t, end);
        /* "rc unc": code 0 is ret, so the other unconditional code */
        if (!code && cdisasm_tic54x_find_form(form->match) != (uint32_t)(form - cdisasm_tic54x_forms())) code = 0x80u;
        if (code > 0xFFu || !xt_write(form, s, 0xFFu, code)) return 0;
        return xt_match(ctx, form, k + 1, tokens, end, count, split, s);
    }
    if (t >= count) return 0;
    tok = tokens[t];
    switch (kind) {
        case CDISASM_TIC54X_OPK_SMEM:
            r = xt_smem(ctx, form, s, tok);
            if (r <= 0) return r;
            break;
        case CDISASM_TIC54X_OPK_MMR:
            if ((r = xt_mmr(ctx, tok, 0, 127, &field, s)) <= 0) return r;
            if (!xt_write(form, s, 0xFFu, field)) return 0;
            break;
        case CDISASM_TIC54X_OPK_MMRX:
        case CDISASM_TIC54X_OPK_MMRY:
            if ((r = xt_mmr(ctx, tok, 0x10, 0x1F, &field, s)) <= 0) return r;
            field -= 0x10u;
            if (!(kind == CDISASM_TIC54X_OPK_MMRX ? xt_write(form, s, 0xF0u, field << 4) : xt_write(form, s, 0xFu, field))) return 0;
            break;
        case CDISASM_TIC54X_OPK_XMEM:
            if (!xt_xymem(tok, &field) || !xt_write(form, s, 0xF0u, field << 4)) return 0;
            break;
        case CDISASM_TIC54X_OPK_YMEM:
            if (!xt_xymem(tok, &field) || !xt_write(form, s, 0xFu, field)) return 0;
            break;
        case CDISASM_TIC54X_OPK_A8:
            if (!xt_acc(tok, &acc) || !xt_write(form, s, 0x100u, acc << 8)) return 0;
            break;
        case CDISASM_TIC54X_OPK_A9:
            if (!xt_acc(tok, &acc) || !xt_write(form, s, 0x200u, acc << 9)) return 0;
            break;
        case CDISASM_TIC54X_OPK_A8N:
            if (!xt_acc(tok, &acc) || !xt_write(form, s, 0x100u, (acc ^ 1u) << 8)) return 0;
            break;
        case CDISASM_TIC54X_OPK_XA8:
            if (!xt_acc(tok, &acc) || !xt_write2(form, s, 0x100u, acc << 8)) return 0;
            break;
        case CDISASM_TIC54X_OPK_XA9:
            if (!xt_acc(tok, &acc) || !xt_write2(form, s, 0x200u, acc << 9)) return 0;
            break;
        case CDISASM_TIC54X_OPK_LA:
            if (!xt_ieq(tok, "a")) return 0;
            break;
        case CDISASM_TIC54X_OPK_LB:
            if (!xt_ieq(tok, "b")) return 0;
            break;
        case CDISASM_TIC54X_OPK_T:
        case CDISASM_TIC54X_OPK_TRN:
        case CDISASM_TIC54X_OPK_ASM:
        case CDISASM_TIC54X_OPK_TS:
        case CDISASM_TIC54X_OPK_DP:
        case CDISASM_TIC54X_OPK_ARP:
            if (!xt_ieq(tok, cdisasm_tic54x_register_name(kind == CDISASM_TIC54X_OPK_T     ? CDISASM_TIC54X_REG_T
                                                          : kind == CDISASM_TIC54X_OPK_TRN ? CDISASM_TIC54X_REG_TRN
                                                          : kind == CDISASM_TIC54X_OPK_ASM ? CDISASM_TIC54X_REG_ASM
                                                          : kind == CDISASM_TIC54X_OPK_TS  ? CDISASM_TIC54X_REG_TS
                                                          : kind == CDISASM_TIC54X_OPK_DP  ? CDISASM_TIC54X_REG_DP
                                                                                           : CDISASM_TIC54X_REG_ARP)))
                return 0;
            break;
        case CDISASM_TIC54X_OPK_AR:
            if (!xt_ar(tok, &field) || !xt_write(form, s, 7u, field)) return 0;
            break;
        case CDISASM_TIC54X_OPK_CC4: {
            uint32_t c;
            for (c = 0; c < 16u; ++c)
                if (strcmp(cdisasm_tic54x_cc_name(c), "??") && xt_ieq(tok, cdisasm_tic54x_cc_name(c))) break;
            if (c == 16u || !xt_write(form, s, 0xFu, c)) return 0;
            break;
        }
        case CDISASM_TIC54X_OPK_CMPCC: {
            static const char *const cc[4] = {"eq", "lt", "gt", "neq"};
            uint32_t c;
            for (c = 0; c < 4u; ++c)
                if (xt_ieq(tok, cc[c])) break;
            if (c == 4u) {
                if ((r = xt_value(ctx, tok, &v, &unres)) < 0) return r;
                if (!r) return 0;
                if (unres) s->unresolved = true, v = 0;
                else if (v < 0 || v > 3) return 0;
                c = (uint32_t)v;
            }
            if (!xt_write(form, s, 0x300u, c << 8)) return 0;
            break;
        }
        case CDISASM_TIC54X_OPK_SBIT: {
            /* "st0,ovb", "st1,5", or the bit name alone */
            uint32_t st = 2, bit = 16, b, n;
            const char *bit_text = tok;
            if ((xt_ieq(tok, "st0") || xt_ieq(tok, "st1") || !strcmp(tok, "0") || !strcmp(tok, "1")) && t + 1 < count) {
                st = (uint32_t)(tok[strlen(tok) - 1] - '0');
                bit_text = tokens[++t];
            }
            for (n = 0; n < 2u && bit == 16u; ++n) {
                if (st != 2u && st != n) continue;
                for (b = 0; b < 16u; ++b) {
                    const char *name = cdisasm_tic54x_status_bit_name(n, b);
                    if (name && xt_ieq(bit_text, name)) {
                        st = n, bit = b;
                        break;
                    }
                }
            }
            if (bit == 16u) {
                if (st == 2u) return 0;
                if ((r = xt_value(ctx, bit_text, &v, &unres)) < 0) return r;
                if (!r) return 0;
                if (unres) s->unresolved = true, v = 0;
                else if (v < 0 || v > 15) return 0;
                bit = (uint32_t)v;
            }
            if (!xt_write(form, s, 0x20Fu, st << 9 | bit)) return 0;
            break;
        }
        case CDISASM_TIC54X_OPK_PA:
            if (xt_iprefix(tok, "pa") && isdigit((unsigned char)tok[2])) tok += 2;
            if ((r = xt_value(ctx, tok, &v, &unres)) <= 0) return r;
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 0xFFFF) return 0;
            s->word2 = (uint32_t)v & 0xFFFFu;
            break;
        case CDISASM_TIC54X_OPK_ADDR:
            if ((r = xt_value(ctx, tok, &v, &unres)) <= 0) return r;
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 0xFFFF) return 0;
            s->word2 = (uint32_t)v & 0xFFFFu;
            if (form->form_flags & (CDISASM_TIC54X_FORM_BRANCH | CDISASM_TIC54X_FORM_CALL | CDISASM_TIC54X_FORM_REPEAT)) s->target = tok;
            break;
        case CDISASM_TIC54X_OPK_FAR:
            if ((r = xt_value(ctx, tok, &v, &unres)) <= 0) return r;
            if (unres) s->unresolved = true;
            else if (v < 0 || v > 0x7FFFFF) return 0;
            s->word2 = (uint32_t)v & 0xFFFFu;
            if (!xt_write(form, s, 0x7Fu, (uint32_t)(v >> 16) & 0x7Fu)) return 0;
            s->target = tok;
            break;
        default: {
            /* numbers: "#n" immediates and plain counts */
            bool hash = tok[0] == '#';
            bool wants_hash = kind == CDISASM_TIC54X_OPK_K8 || kind == CDISASM_TIC54X_OPK_K9 || kind == CDISASM_TIC54X_OPK_K3 || kind == CDISASM_TIC54X_OPK_K5S ||
                              kind == CDISASM_TIC54X_OPK_LKS || kind == CDISASM_TIC54X_OPK_LKU;
            char num[XT_TEXT];
            if (hash != wants_hash || strlen(tok) >= sizeof(num)) return 0;
            strcpy(num, tok + (hash ? 1 : 0));
            if ((r = xt_value(ctx, xc_trim(num), &v, &unres)) <= 0) return r;
            if (unres) {
                /* not known yet (a symbol defined later): any value the field takes; the final pass checks the real one */
                s->unresolved = true;
                v = kind == CDISASM_TIC54X_OPK_S16 ? 16 : (kind == CDISASM_TIC54X_OPK_IDLEK || kind == CDISASM_TIC54X_OPK_XCN) ? 1 : 0;
            }
            switch (kind) {
                case CDISASM_TIC54X_OPK_K8:
                    if (v < 0 || v > 255 || !xt_write(form, s, 0xFFu, (uint32_t)v)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_K9:
                    if (v < 0 || v > 511 || !xt_write(form, s, 0x1FFu, (uint32_t)v)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_K3:
                    if (v < 0 || v > 7 || !xt_write(form, s, 7u, (uint32_t)v)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_K5S:
                    if (v < -16 || v > 15 || !xt_write(form, s, 0x1Fu, (uint32_t)v & 0x1Fu)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_K5:
                    if (v < 0 || v > 31 || !xt_write(form, s, 0x1Fu, (uint32_t)v)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_FRAME:
                    if (v < -128 || v > 127 || !xt_write(form, s, 0xFFu, (uint32_t)v & 0xFFu)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_BITC:
                case CDISASM_TIC54X_OPK_SHFTA:
                    if (v < 0 || v > 15 || !xt_write(form, s, 0xFu, (uint32_t)v)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_SHIFTA:
                    if (v < -16 || v > 15 || !xt_write(form, s, 0x1Fu, (uint32_t)v & 0x1Fu)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_S16:
                    if (v != 16) return 0;
                    break;
                case CDISASM_TIC54X_OPK_IDLEK:
                    if (v < 1 || v > 3 || !xt_write(form, s, 0x300u, v == 1 ? 0u : v == 2 ? 0x200u : 0x100u)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_XCN:
                    if (v < 1 || v > 2 || !xt_write(form, s, 0x200u, (uint32_t)(v - 1) << 9)) return 0;
                    break;
                case CDISASM_TIC54X_OPK_LKS:
                case CDISASM_TIC54X_OPK_LKU:
                    if (!unres && (v < -32768 || v > 0xFFFF)) return 0;
                    s->word2 = (uint32_t)v & 0xFFFFu;
                    break;
                default: return 0;
            }
            break;
        }
    }
    return xt_match(ctx, form, k + 1, tokens, t + 1, count, split, s);
}

/* Splits text at top-level commas into trimmed tokens; -1 on unbalanced parentheses, an empty token or too many. */
static int xt_split(char *text, char **tokens, size_t capacity)
{
    size_t count = 0;
    int depth = 0;
    char *start = text, *p;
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

static int xt_name(char *text, char *name, size_t capacity, char **rest)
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

static int xt_immediate_symbolic(char **tokens, size_t count)
{
    size_t i;
    for (i = 0; i < count; ++i)
        if (tokens[i][0] == '#' && !xt_literal(xc_trim(tokens[i] + 1))) return 1;
    return 0;
}

int xc_encode_tic54x(xc_context *ctx, const char *word, const char *text)
{
    char line[XT_TEXT * 2], name[16], name2[16] = "", *rest, *rest2 = NULL, *sep, *tokens[XT_TOKENS];
    const cdisasm_tic54x_form *forms = cdisasm_tic54x_forms();
    uint32_t f, total = cdisasm_tic54x_form_count(), want, best = 0xFFFFFFFFu;
    size_t count, split;
    int n, n2 = 0, pass;
    bool known = false, symbolic;
    xt_state best_state;
    uint32_t words[3], length = 0, i;
    cdisasm_tic54x_instruction decoded;
    ctx->size = 0;
    ctx->catalog_verified = true;
    memset(&best_state, 0, sizeof(best_state));
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "TMS320C54x instruction at an odd byte address");
    if (strlen(word) + strlen(text) + 2 >= sizeof(line)) return xc_error(ctx, "TMS320C54x statement too long");
    {
        size_t word_size = strlen(word), text_size = strlen(text);
        memcpy(line, word, word_size);
        line[word_size] = ' ';
        memcpy(line + word_size + 1, text, text_size + 1);
    }
    sep = strstr(line, "||");
    if (sep) {
        *sep = 0;
        if (strstr(sep + 2, "||")) return xc_error(ctx, "a TMS320C54x statement has at most one '||'");
        if (!xt_name(sep + 2, name2, sizeof(name2), &rest2)) return xc_error(ctx, "missing instruction after '||'");
    }
    if (!xt_name(line, name, sizeof(name), &rest)) return xc_error(ctx, "invalid TMS320C54x instruction");
    n = xt_split(rest, tokens, XT_TOKENS);
    if (n >= 0 && rest2) n2 = xt_split(rest2, tokens + n, XT_TOKENS - (size_t)n);
    if (n < 0 || n2 < 0) return xc_error(ctx, "invalid TMS320C54x operands (unbalanced parentheses, an empty operand or too many operands)");
    split = sep ? (size_t)n : (size_t)(n + n2);
    count = (size_t)(n + n2);
    symbolic = xt_immediate_symbolic(tokens, count);
    /* the shortest form that takes the operands; a symbolic immediate takes the longest */
    for (pass = 0; pass < 3 && best == 0xFFFFFFFFu; ++pass) {
        want = symbolic ? 3u - (uint32_t)pass : 1u + (uint32_t)pass;
        for (f = 0; f < total; ++f) {
            xt_state s;
            const char *n1 = cdisasm_tic54x_name(forms[f].name_id);
            int r;
            if (strcmp(n1, name)) continue;
            if ((forms[f].name2_id != CDISASM_TIC54X_NO_NAME) != (sep != NULL)) {
                known = true;
                continue;
            }
            if (sep && strcmp(cdisasm_tic54x_name(forms[f].name2_id), name2)) continue;
            known = true;
            memset(&s, 0, sizeof(s));
            s.word = forms[f].match;
            s.word2 = forms[f].match2;
            r = xt_match(ctx, &forms[f], 0, tokens, 0, count, split, &s);
            if (r < 0) return 0;
            if (!r) continue;
            if (s.dopt_skipped) s.word = (s.word & ~0x100u) | ((s.word >> 1) & 0x100u);
            if (s.xdopt_skipped) s.word2 = (s.word2 & ~0x100u) | ((s.word2 >> 1) & 0x100u);
            if ((uint32_t)forms[f].words + (s.has_lk ? 1u : 0u) != want) continue;
            best = f;
            best_state = s;
            break;
        }
    }
    if (best == 0xFFFFFFFFu) {
        if (!known) return xc_error(ctx, "unknown TMS320C54x instruction '%s%s%s'", name, sep ? " || " : "", name2);
        return xc_error(ctx, "%s%s%s: invalid operands", name, sep ? " || " : "", name2);
    }
    if (best_state.unresolved && ctx->final) return xc_error(ctx, "undefined symbol in TMS320C54x operand");
    xt_warn_byte_label(ctx, name, best_state.target);
    words[length++] = best_state.word & 0xFFFFu;
    if (best_state.has_lk) words[length++] = best_state.lk;
    if (forms[best].words == 2) words[length++] = best_state.word2 & 0xFFFFu;
    if (!best_state.unresolved) {
        uint16_t w16[3];
        for (i = 0; i < length; ++i) w16[i] = (uint16_t)words[i];
        if (cdisasm_tic54x_decode_words(w16, length, ctx->pc / 2u, &decoded) != length || decoded.form_id != best)
            return xc_error(ctx, "%s: the encoding does not decode as written (internal check)", name);
    }
    for (i = 0; i < length; ++i) {
        if (ctx->mode & CDISASM_TIC54X_MODE_BIG) ctx->bytes[2 * i] = (uint8_t)(words[i] >> 8), ctx->bytes[2 * i + 1] = (uint8_t)words[i];
        else ctx->bytes[2 * i] = (uint8_t)words[i], ctx->bytes[2 * i + 1] = (uint8_t)(words[i] >> 8);
    }
    ctx->size = 2u * length;
    return 1;
}

int xc_tic54x_processor_valid(xc_context *ctx)
{
    if (!cdisasm_tic54x_cpu_name(ctx->processor)) return xc_error(ctx, "unknown TMS320C54x processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode > 1u) return xc_error(ctx, "TMS320C54x mode is 0 (little-endian words) or 1 (big-endian words)");
    return 1;
}

#else

int xc_encode_tic54x(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "TMS320C54x support is disabled in this xxasm build");
}

int xc_tic54x_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "TMS320C54x support is disabled in this xxasm build");
}

#endif
