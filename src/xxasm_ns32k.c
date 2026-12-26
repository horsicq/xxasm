/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* NS32000 encoder (NS32032/NS32332/NS32532, NS32081/NS32381 FPU, NS32082/
 * NS32382 MMU instructions).
 *
 * No catalog of its own: the encoder looks the mnemonic up in cdisasm's
 * NS32000 form table (cdisasm_ns32k_forms()), writes the operands into the
 * form's fields, index bytes, displacements and immediates, and keeps an
 * encoding only when cdisasm decodes it again as the same form, with the
 * same length and the same operands: so only what objdump decodes is
 * produced.
 *
 * Syntax is what GNU objdump prints (and what NS32000 assemblers write):
 *   r0-r7, f0-f7 (the operand's type selects r or f), $imm (integers;
 *   for float operands also 1.5, 1e+10, -0, ...), disp(rN),
 *   disp2(disp1(fp|sp|sb)), disp(fp|sp|sb), disp(pc), @addr (absolute),
 *   EXT(disp1) + disp2, tos, base[rN:b|w|d|q] (scaled index); a bare
 *   expression is a PC-relative address (the target, as objdump prints it).
 *   Branch, bsr, cxp and acb targets are addresses ("br" is accepted for
 *   objdump's "but"); ret/rxp/rett/enter
 *   displacements are numbers. Register lists [r0,r3], string options
 *   [b,w] / [b,u], setcfg [c,m,f,i], cinv [a,i,d], lpr/spr and lmr/smr
 *   register names, movm/cmpm lengths (in elements), inss/exts offset and
 *   length, as objdump prints them.
 * objdump's own texts are accepted too, so that everything it prints
 * assembles back: "$<undefined>" (immediate mode in an operand that is not
 * read: no bytes), "reserved" (mode 10011), "<<invalid float 0x...>>",
 * "undefined" register and option names, r0[r0:s][rN:t] (a scaled index
 * whose base is a scaled index, which objdump prints without its byte).
 * Displacements take the shortest encoding when the expression is a
 * number, 4 bytes when it names a symbol. objdump prints an absolute
 * address as the decimal displacement read as hexadecimal ("@0x1286" for
 * @1286); xxasm reads @expr as the address itself. */
#include "xxasm_internal.h"
#include "xxasm_float.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_NS32K

#include <cdisasm/cdisasm_ns32k.h>

#define XN_TEXT 192

typedef struct xn_gen {
    uint8_t mode;  /* 0x00-0x1B, base mode */
    uint8_t reg;   /* registers: 0-7 */
    bool freg;     /* written fN */
    bool rreg;     /* written rN */
    uint8_t index_mode, index_reg; /* outer scaled index, 0 none */
    uint8_t nested;                /* inner scale mode (0x1C-0x1F) of r0[r0:s][rN:t], 0 none */
    int64_t disp1, disp2;
    bool unresolved, symbolic;
    int imm;              /* 0 none, 1 expression, 2 "$<undefined>", 3 invalid float bits */
    char imm_text[XN_TEXT];
    uint64_t imm_bits;
} xn_gen;

static void xn_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static bool xn_equal(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
    return *a == *b;
}

static bool xn_symbolic(const char *t)
{
    const char *p = t;
    while (*p) {
        if (isdigit((unsigned char)*p)) {
            while (isalnum((unsigned char)*p) || *p == '_') ++p;
            continue;
        }
        if (isalpha((unsigned char)*p) || *p == '_' || *p == '.' || *p == '$' || *p == '@') return true;
        ++p;
    }
    return false;
}

static int xn_eval(xc_context *ctx, const char *text, int64_t *value, bool *unresolved, bool *symbolic)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    ctx->unresolved = false;
    if (symbolic && xn_symbolic(text)) *symbolic = true;
    if (!xc_eval(ctx, text, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    if (ctx->unresolved && unresolved) *unresolved = true;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

/* "r3" / "f5" */
static int xn_register(const char *s, uint8_t *reg, bool *f)
{
    if ((s[0] == 'r' || s[0] == 'R' || s[0] == 'f' || s[0] == 'F') && s[1] >= '0' && s[1] <= '7' && !s[2]) {
        *reg = (uint8_t)(s[1] - '0');
        *f = s[0] == 'f' || s[0] == 'F';
        return 1;
    }
    return 0;
}

static int xn_base_reg(const char *s)
{
    if (xn_equal(s, "fp")) return 0;
    if (xn_equal(s, "sp")) return 1;
    if (xn_equal(s, "sb")) return 2;
    if (xn_equal(s, "pc")) return 3;
    return -1;
}

static const char xn_scales[4] = {'b', 'w', 'd', 'q'};

/* "[rN:s]" (6 characters) at the end of t: removed, 1 */
static int xn_strip_index6(char *t, uint8_t *mode, uint8_t *reg)
{
    size_t n = strlen(t);
    int s;
    if (n < 7 || t[n - 1] != ']' || t[n - 6] != '[' || (t[n - 5] != 'r' && t[n - 5] != 'R') || t[n - 4] < '0' || t[n - 4] > '7' || t[n - 3] != ':')
        return 0;
    for (s = 0; s < 4; ++s)
        if (tolower((unsigned char)t[n - 2]) == xn_scales[s]) break;
    if (s == 4) return 0;
    *mode = (uint8_t)(CDISASM_NS32K_MODE_INDEX + s);
    *reg = (uint8_t)(t[n - 4] - '0');
    t[n - 6] = 0;
    xc_trim(t);
    return 1;
}

/* the expression before "(" of "...(inner)", when t ends with ")" */
static char *xn_split_paren(char *t, char **inner)
{
    size_t n = strlen(t);
    int depth = 0;
    size_t i;
    if (!n || t[n - 1] != ')') return NULL;
    for (i = n; i-- > 0;) {
        if (t[i] == ')') ++depth;
        else if (t[i] == '(' && --depth == 0) break;
    }
    if (i == (size_t)-1 || depth) return NULL;
    t[n - 1] = 0;
    t[i] = 0;
    *inner = xc_trim(t + i + 1);
    return xc_trim(t);
}

static int xn_parse_gen(xc_context *ctx, const char *source, xn_gen *g)
{
    char buf[XN_TEXT];
    char *t = buf, *inner = NULL, *outer;
    uint8_t m1 = 0, r1 = 0, m2 = 0, r2 = 0;
    int b;
    memset(g, 0, sizeof(*g));
    xn_copy(buf, sizeof(buf), source);
    xc_trim(t);
    if (xn_strip_index6(t, &m2, &r2)) {
        g->index_mode = m2;
        g->index_reg = r2;
        if (xn_strip_index6(t, &m1, &r1)) {
            /* r0[r0:s][rN:t]: a scaled index as the base of a scaled index */
            uint8_t reg;
            bool f;
            if (r1 != 0 || !xn_register(t, &reg, &f) || reg != 0)
                return xc_error(ctx, "invalid NS32000 operand '%s' (a scaled index as a base is only r0[r0:s][rN:t])", source);
            g->nested = m1;
            g->freg = f;
            g->rreg = !f;
            return 1;
        }
    }
    if (xn_register(t, &g->reg, &g->freg)) {
        g->rreg = !g->freg;
        g->mode = g->reg;
        return 1;
    }
    if (xn_equal(t, "tos")) return g->mode = CDISASM_NS32K_MODE_TOS, 1;
    if (xn_equal(t, "reserved")) return g->mode = CDISASM_NS32K_MODE_RESERVED, 1;
    if (!strcmp(t, "$<undefined>")) return g->mode = CDISASM_NS32K_MODE_IMM, g->imm = 2, 1;
    if (!strncmp(t, "<<invalid float 0x", 18) || !strncmp(t, "<<invalid double 0x", 19)) {
        char *end;
        const char *p = strstr(t, "0x") + 2;
        g->imm_bits = strtoull(p, &end, 16);
        if (strcmp(end, ">>")) return xc_error(ctx, "invalid NS32000 operand '%s'", source);
        g->mode = CDISASM_NS32K_MODE_IMM;
        g->imm = t[10] == 'f' ? 3 : 4;
        return 1;
    }
    if (t[0] == '$') {
        g->mode = CDISASM_NS32K_MODE_IMM;
        g->imm = 1;
        xn_copy(g->imm_text, sizeof(g->imm_text), xc_trim(t + 1));
        return g->imm_text[0] ? 1 : xc_error(ctx, "empty NS32000 immediate");
    }
    if (t[0] == '@') {
        g->mode = CDISASM_NS32K_MODE_ABS;
        return xn_eval(ctx, t + 1, &g->disp1, &g->unresolved, &g->symbolic);
    }
    if (!strncmp(t, "EXT(", 4) || !strncmp(t, "ext(", 4)) {
        char *close = strchr(t, ')'), *plus;
        if (!close) return xc_error(ctx, "invalid EXT operand '%s'", source);
        *close = 0;
        g->mode = CDISASM_NS32K_MODE_EXT;
        if (!xn_eval(ctx, t + 4, &g->disp1, &g->unresolved, &g->symbolic)) return 0;
        plus = xc_trim(close + 1);
        if (!*plus) return 1;
        if (*plus != '+') return xc_error(ctx, "invalid EXT operand '%s'", source);
        return xn_eval(ctx, plus + 1, &g->disp2, &g->unresolved, &g->symbolic);
    }
    outer = xn_split_paren(t, &inner);
    if (outer) {
        uint8_t reg;
        bool f;
        char *inner2 = NULL, *mid;
        if (xn_register(inner, &reg, &f) && !f) {
            g->mode = (uint8_t)(0x08u + reg);
            g->reg = reg;
            return xn_eval(ctx, *outer ? outer : "0", &g->disp1, &g->unresolved, &g->symbolic);
        }
        b = xn_base_reg(inner);
        if (b >= 0) {
            g->mode = (uint8_t)(CDISASM_NS32K_MODE_MEM + b);
            return xn_eval(ctx, *outer ? outer : "0", &g->disp1, &g->unresolved, &g->symbolic);
        }
        mid = xn_split_paren(inner, &inner2);
        if (mid && (b = xn_base_reg(inner2)) >= 0 && b < 3) {
            g->mode = (uint8_t)(CDISASM_NS32K_MODE_MEMREL + b);
            if (!xn_eval(ctx, *mid ? mid : "0", &g->disp1, &g->unresolved, &g->symbolic)) return 0;
            return xn_eval(ctx, *outer ? outer : "0", &g->disp2, &g->unresolved, &g->symbolic);
        }
        return xc_error(ctx, "invalid NS32000 operand '%s'", source);
    }
    /* a bare expression: PC-relative, the target address */
    g->mode = CDISASM_NS32K_MODE_PC;
    if (!xn_eval(ctx, t, &g->disp1, &g->unresolved, &g->symbolic)) return 0;
    if (!g->unresolved && (g->disp1 < -(INT64_C(1) << 31) || g->disp1 > INT64_C(0xFFFFFFFF)))
        return xc_error(ctx, "NS32000 address out of range (32 bits) in '%s'", source);
    g->disp1 = g->unresolved ? 0 : (int64_t)(int32_t)(uint32_t)((uint64_t)g->disp1 - ctx->pc); /* addresses are 32 bits */
    return 1;
}

typedef struct xn_out {
    uint8_t bytes[64];
    size_t n;
} xn_out;

/* shortest displacement (4 bytes for symbols) */
static int xn_disp(xc_context *ctx, xn_out *o, int64_t v, bool wide, bool unresolved)
{
    if (unresolved) v = 0, wide = true;
    if (!wide && v >= -64 && v <= 63) {
        o->bytes[o->n++] = (uint8_t)(v & 0x7F);
        return 1;
    }
    if (!wide && v >= -8192 && v <= 8191) {
        o->bytes[o->n++] = (uint8_t)(0x80 | ((v >> 8) & 0x3F));
        o->bytes[o->n++] = (uint8_t)v;
        return 1;
    }
    if (v < -(INT64_C(1) << 29) || v >= (INT64_C(1) << 29)) return xc_error(ctx, "NS32000 displacement %lld out of range (30 bits)", (long long)v);
    o->bytes[o->n++] = (uint8_t)(0xC0 | ((v >> 24) & 0x3F));
    o->bytes[o->n++] = (uint8_t)(v >> 16);
    o->bytes[o->n++] = (uint8_t)(v >> 8);
    o->bytes[o->n++] = (uint8_t)v;
    return 1;
}

static const uint8_t xn_size[6] = {1, 2, 4, 8, 4, 8};

/* immediate bytes of a read operand */
static int xn_immediate(xc_context *ctx, xn_out *o, const xn_gen *g, uint32_t type, bool *unresolved)
{
    uint64_t bits = 0;
    uint32_t size = xn_size[type], k;
    if (g->imm == 3 || g->imm == 4) {
        if ((g->imm == 3) != (type == CDISASM_NS32K_TYPE_F) || (type != CDISASM_NS32K_TYPE_F && type != CDISASM_NS32K_TYPE_L))
            return xc_error(ctx, "invalid float immediate for this operand");
        bits = g->imm_bits;
    } else if (type == CDISASM_NS32K_TYPE_F || type == CDISASM_NS32K_TYPE_L) {
        char *end;
        double d = xc_strtod_c(g->imm_text, &end);
        if (end == g->imm_text || *xc_trim(end)) {
            int64_t v = 0;
            bool sym = false;
            if (!xn_eval(ctx, g->imm_text, &v, unresolved, &sym)) return 0;
            d = (double)v;
        }
        if (type == CDISASM_NS32K_TYPE_F) {
            float f = (float)d;
            uint32_t b32;
            memcpy(&b32, &f, 4);
            bits = b32;
        } else {
            memcpy(&bits, &d, 8);
        }
    } else {
        int64_t v = 0;
        bool sym = false;
        if (!xn_eval(ctx, g->imm_text, &v, unresolved, &sym)) return 0;
        if (*unresolved) v = 0;
        if (size < 8 && (v < -(INT64_C(1) << (8 * size - 1)) || v >= (INT64_C(1) << (8 * size))))
            return xc_error(ctx, "immediate %lld out of range for a %u-byte operand", (long long)v, (unsigned)size);
        bits = (uint64_t)v;
    }
    for (k = size; k-- > 0;) o->bytes[o->n++] = (uint8_t)(bits >> (8 * k));
    return 1;
}

static int xn_list_word(const char *w, const char *const *names, const uint32_t *bits, uint32_t count, uint32_t undefined, uint32_t *value)
{
    uint32_t i;
    if (!strcmp(w, "undefined")) {
        *value |= undefined;
        return 1;
    }
    for (i = 0; i < count; ++i)
        if (!strcmp(w, names[i])) {
            *value |= bits[i];
            return 1;
        }
    return 0;
}

/* "[a,b,c]": the bits of the words, 1; 0 when a word is unknown */
static int xn_list(const char *text, const char *const *names, const uint32_t *bits, uint32_t count, uint32_t undefined, uint32_t *value)
{
    char buf[XN_TEXT], *p, *start;
    size_t n;
    xn_copy(buf, sizeof(buf), text);
    xc_trim(buf);
    n = strlen(buf);
    *value = 0;
    if (n < 2 || buf[0] != '[' || buf[n - 1] != ']') return 0;
    buf[n - 1] = 0;
    start = buf + 1;
    if (!*xc_trim(start)) return 1;
    for (p = start;; ++p) {
        if (*p == ',' || !*p) {
            char end = *p;
            *p = 0;
            if (!xn_list_word(xc_trim(start), names, bits, count, undefined, value)) return 0;
            if (!end) return 1;
            start = p + 1;
        }
    }
}

static int xn_name_index(const char *text, const char *(*name_of)(uint32_t), uint32_t count)
{
    uint32_t i;
    for (i = 0; i < count; ++i)
        if (!strcmp(text, name_of(i))) return (int)i;
    return -1;
}

/* Encodes one form; 1 with the bytes when cdisasm reads them back as that form with the same operands. */
static int xn_try(xc_context *ctx, uint32_t id, char **texts, size_t count, uint8_t *bytes, size_t *size, const char **why)
{
    const cdisasm_ns32k_form *form = &cdisasm_ns32k_forms()[id];
    xn_gen gens[CDISASM_NS32K_MAX_OPERANDS];
    int gen_of[CDISASM_NS32K_MAX_OPERANDS];
    uint32_t opcode = form->match, i, k, need = 0;
    xn_out o;
    bool unresolved = false;
    size_t t = 0;
    cdisasm_ns32k_instruction back;
    uint8_t want_value[CDISASM_NS32K_MAX_OPERANDS];
    int64_t want[CDISASM_NS32K_MAX_OPERANDS];
    memset(&o, 0, sizeof(o));
    memset(gens, 0, sizeof(gens));
    for (i = 0; i < form->operand_count; ++i) need += form->operand[i].kind == CDISASM_NS32K_OP_INSS ? 2u : 1u;
    if (count != need) return 0;
    /* general operands: fields and index bytes */
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_ns32k_form_operand *s = &form->operand[i];
        xn_gen *g = &gens[i];
        gen_of[i] = -1;
        want_value[i] = 0;
        want[i] = 0;
        if (s->kind == CDISASM_NS32K_OP_INSS) {
            t += 2;
            continue;
        }
        if (s->kind != CDISASM_NS32K_OP_GEN) {
            ++t;
            continue;
        }
        if (!xn_parse_gen(ctx, texts[t++], g)) return -1;
        {
            bool fl = s->type == CDISASM_NS32K_TYPE_F || s->type == CDISASM_NS32K_TYPE_L;
            if ((g->freg && !fl) || (g->rreg && fl)) return 0;
            if (g->mode == CDISASM_NS32K_MODE_IMM && (g->imm == 2) != (s->access != CDISASM_NS32K_ACCESS_READ)) {
                *why = g->imm == 2 ? "\"$<undefined>\" only stands for an immediate in an operand that is not read"
                                   : "an immediate is not allowed in this operand (it is written or an address)";
                return 0;
            }
        }
        gen_of[i] = (int)i;
        if (g->index_mode) {
            uint8_t base = g->nested ? g->nested : g->mode;
            opcode |= (uint32_t)g->index_mode << s->pos;
            if (s->access == CDISASM_NS32K_ACCESS_SHIFTED_INDEX) {
                /* objdump: base = (index & 7) << 2 | opcode bits 22-23 */
                if ((uint32_t)(base >> 2) != g->index_reg) {
                    *why = "sfsr: objdump reads the base mode of a scaled index from the index register (base mode >> 2 must be the index register)";
                    return 0;
                }
                opcode |= (uint32_t)(base & 3u) << 22;
            }
            o.bytes[o.n++] = (uint8_t)(base << 3 | g->index_reg);
        } else {
            opcode |= (uint32_t)g->mode << s->pos;
        }
    }
    /* general operand extensions */
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_ns32k_form_operand *s = &form->operand[i];
        xn_gen *g = &gens[i];
        uint32_t m = g->mode;
        bool wide = g->symbolic;
        if (gen_of[i] < 0 || g->nested) continue;
        if (g->unresolved) unresolved = true;
        if (m >= 0x08u && m <= 0x12u) {
            if (!xn_disp(ctx, &o, g->disp1, wide, g->unresolved)) return -1;
            if (m >= 0x10u && !xn_disp(ctx, &o, g->disp2, wide, g->unresolved)) return -1;
        } else if (m == CDISASM_NS32K_MODE_IMM) {
            if (g->imm != 2 && !xn_immediate(ctx, &o, g, s->type, &unresolved)) return -1;
        } else if (m == CDISASM_NS32K_MODE_ABS || m == CDISASM_NS32K_MODE_EXT || (m >= CDISASM_NS32K_MODE_MEM && m <= CDISASM_NS32K_MODE_PC)) {
            if (!xn_disp(ctx, &o, g->disp1, wide, g->unresolved)) return -1;
            if (m == CDISASM_NS32K_MODE_EXT && !xn_disp(ctx, &o, g->disp2, wide, g->unresolved)) return -1;
        }
    }
    /* implied operands */
    t = 0;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_ns32k_form_operand *s = &form->operand[i];
        const char *text = texts[t];
        int64_t v = 0;
        bool sym = false, unres = false;
        uint32_t list = 0;
        t += s->kind == CDISASM_NS32K_OP_INSS ? 2u : 1u;
        switch (s->kind) {
            case CDISASM_NS32K_OP_GEN: break;
            case CDISASM_NS32K_OP_QUICK:
                if (!xn_eval(ctx, text, &v, &unres, &sym)) return -1;
                if (unres) v = 0, unresolved = true;
                if (v < -8 || v > 7) {
                    *why = "quick value out of range (-8..7)";
                    return 0;
                }
                opcode |= (uint32_t)(v & 15) << 7;
                break;
            case CDISASM_NS32K_OP_PROCREG:
            case CDISASM_NS32K_OP_MMUREG: {
                int r = xn_name_index(text, s->kind == CDISASM_NS32K_OP_PROCREG ? cdisasm_ns32k_procreg_name : cdisasm_ns32k_mmureg_name, 16);
                if (r < 0) {
                    *why = "unknown register name";
                    return 0;
                }
                opcode |= (uint32_t)r << (s->kind == CDISASM_NS32K_OP_PROCREG ? 7 : 15);
                break;
            }
            case CDISASM_NS32K_OP_REG: {
                uint8_t r;
                bool f;
                if (!xn_register(text, &r, &f) || f) return 0;
                opcode |= (uint32_t)r << 11;
                break;
            }
            case CDISASM_NS32K_OP_STROPT: {
                /* b = bit 0; w = bits 1-2 01, u = 11; "undefined" = bit 3 */
                static const char *const names[3] = {"b", "w", "u"};
                static const uint32_t bits[3] = {1, 0x10, 0x20};
                if (!xn_list(text, names, bits, 3, 8, &list) || (list & 0x30u) == 0x30u) {
                    *why = "string options are [b], [w], [u], [b,w], [b,u]";
                    return 0;
                }
                list = (list & 9u) | (list & 0x10u ? 2u : 0u) | (list & 0x20u ? 6u : 0u);
                opcode |= list << 16;
                break;
            }
            case CDISASM_NS32K_OP_CFGOPT: {
                static const char *const names[4] = {"c", "m", "f", "i"};
                static const uint32_t bits[4] = {8, 4, 2, 1};
                if (!xn_list(text, names, bits, 4, 0x10, &list)) {
                    *why = "setcfg options are [c,m,f,i]";
                    return 0;
                }
                opcode |= list << 15;
                break;
            }
            case CDISASM_NS32K_OP_CINVOPT: {
                static const char *const names[3] = {"a", "i", "d"};
                static const uint32_t bits[3] = {4, 2, 1};
                if (!xn_list(text, names, bits, 3, 8, &list)) {
                    *why = "cinv options are [a,i,d]";
                    return 0;
                }
                opcode |= list << 15;
                break;
            }
            case CDISASM_NS32K_OP_DISP:
            case CDISASM_NS32K_OP_PCREL:
            case CDISASM_NS32K_OP_MOVMLEN:
                if (!xn_eval(ctx, text, &v, &unres, &sym)) return -1;
                if (unres) unresolved = true;
                if (!unres && (s->kind == CDISASM_NS32K_OP_PCREL || s->kind == CDISASM_NS32K_OP_MOVMLEN) &&
                    (v < -(INT64_C(1) << 31) || v > INT64_C(0xFFFFFFFF))) {
                    *why = s->kind == CDISASM_NS32K_OP_PCREL ? "branch target out of range (32 bits)" : "movm/cmpm length out of range";
                    return 0;
                }
                if (s->kind == CDISASM_NS32K_OP_PCREL) v = unres ? 0 : (int64_t)(int32_t)(uint32_t)((uint64_t)v - ctx->pc);
                if (s->kind == CDISASM_NS32K_OP_MOVMLEN) v = (v - 1) * (int64_t)xn_size[s->type];
                want_value[i] = 1;
                want[i] = v;
                if (!xn_disp(ctx, &o, v, sym && s->kind != CDISASM_NS32K_OP_MOVMLEN, unres)) return -1;
                break;
            case CDISASM_NS32K_OP_REGLIST:
            case CDISASM_NS32K_OP_REGLIST_REV: {
                static const char *const names[8] = {"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7"};
                static const uint32_t bits[8] = {1, 2, 4, 8, 16, 32, 64, 128};
                uint32_t r, out = 0;
                if (!xn_list(text, names, bits, 8, 0x100, &list) || list > 0xFF) {
                    *why = "register list expected: [r0,r1,...]";
                    return 0;
                }
                for (r = 0; r < 8; ++r)
                    if (list & (1u << r)) out |= 1u << (s->kind == CDISASM_NS32K_OP_REGLIST ? r : 7u - r);
                o.bytes[o.n++] = (uint8_t)out;
                break;
            }
            case CDISASM_NS32K_OP_INSS: {
                int64_t len = 0;
                if (!xn_eval(ctx, text, &v, &unres, &sym) || !xn_eval(ctx, texts[t - 1], &len, &unres, &sym)) return -1;
                if (unres) v = 0, len = 1, unresolved = true;
                if (v < 0 || v > 7 || len < 1 || len > 32) {
                    *why = "inss/exts offset 0..7 and length 1..32 expected";
                    return 0;
                }
                o.bytes[o.n++] = (uint8_t)(v << 5 | (len - 1));
                break;
            }
            default: return 0;
        }
    }
    if ((size_t)form->length + o.n > CDISASM_NS32K_MAX_LENGTH) {
        *why = "instruction too long";
        return 0;
    }
    for (k = 0; k < form->length; ++k) bytes[k] = (uint8_t)(opcode >> (8 * k));
    memcpy(bytes + form->length, o.bytes, o.n);
    *size = form->length + o.n;
    if (unresolved && !ctx->final) return 1;
    /* read it back */
    if (cdisasm_ns32k_decode(ctx->processor, 0, bytes, *size, ctx->pc, NULL, &back) != *size || back.form_id != id) {
        *why = "objdump does not decode this encoding as this instruction";
        return 0;
    }
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_ns32k_operand *b = &back.operand[i];
        const xn_gen *g = &gens[i];
        if (gen_of[i] >= 0) {
            uint8_t mode = g->nested ? g->nested : g->mode;
            if (b->mode != mode || b->index_mode != g->index_mode || (g->index_mode && b->index_reg != g->index_reg) ||
                (mode < 0x10u && b->reg != (mode & 7u))) {
                *why = "objdump reads this general operand otherwise";
                return 0;
            }
            if (!g->nested && !g->unresolved && mode >= 0x08u && mode != CDISASM_NS32K_MODE_IMM && mode != CDISASM_NS32K_MODE_TOS &&
                mode != CDISASM_NS32K_MODE_RESERVED && (b->disp1 != g->disp1 || b->disp2 != g->disp2)) {
                *why = "displacement out of range";
                return 0;
            }
        } else if (want_value[i] && !unresolved && b->disp1 != want[i]) {
            *why = "displacement out of range";
            return 0;
        }
    }
    return 1;
}

int xc_encode_ns32k(xc_context *ctx, const xc_instruction *instruction)
{
    const cdisasm_ns32k_form *forms = cdisasm_ns32k_forms();
    char name[24], *texts[8];
    uint8_t best[CDISASM_NS32K_MAX_LENGTH];
    size_t i, count = instruction->count, best_size = 0;
    const char *why = "no form";
    uint32_t id;
    bool known = false;
    ctx->size = 0;
    if (strlen(instruction->mnemonic) >= sizeof(name)) return xc_error(ctx, "unknown NS32000 mnemonic '%s'", instruction->mnemonic);
    for (i = 0; instruction->mnemonic[i]; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    name[i] = 0;
    if (!strcmp(name, "br")) strcpy(name, "but"); /* National's name of the unconditional branch (objdump: "but") */
    if (count > 8) return xc_error(ctx, "too many operands");
    for (i = 0; i < count; ++i) texts[i] = instruction->operands[i];
    ctx->catalog_verified = true;
    for (id = 0; id < cdisasm_ns32k_form_count(); ++id) {
        uint8_t bytes[CDISASM_NS32K_MAX_LENGTH + 32];
        size_t size = 0;
        int r;
        if (strcmp(cdisasm_ns32k_name(forms[id].name_id), name)) continue;
        known = true;
        r = xn_try(ctx, id, texts, count, bytes, &size, &why);
        if (r < 0) return 0;
        if (!r) continue;
        if (!best_size || size < best_size) {
            memcpy(best, bytes, size);
            best_size = size;
        }
    }
    if (best_size) {
        memcpy(ctx->bytes, best, best_size);
        ctx->size = best_size;
        return 1;
    }
    if (!known) return xc_error(ctx, "unknown NS32000 mnemonic '%s'", instruction->mnemonic);
    if (strcmp(why, "no form")) return xc_error(ctx, "%s: %s", instruction->mnemonic, why);
    return xc_error(ctx, "%s: operands do not fit (count, register class or addressing mode)", instruction->mnemonic);
}

int xc_ns32k_processor_valid(xc_context *ctx)
{
    if (!cdisasm_ns32k_cpu_name(ctx->processor)) return xc_error(ctx, "unknown NS32000 processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_ns32k(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "NS32000 support is disabled in this xxasm build");
}

int xc_ns32k_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "NS32000 support is disabled in this xxasm build");
}

#endif
