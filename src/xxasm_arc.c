/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Synopsys ARC (ARC600/ARC601, ARC700, ARCv2 EM and HS) encoder.
 *
 * No catalog of its own: the statement is matched against cdisasm's ARC
 * decode table (cdisasm_arc_forms() / cdisasm_arc_templates()). A form is
 * a candidate when its template has the mnemonic, the operand shape (the
 * text between the operands: "#,[#,#]") and suffixes that can spell the
 * statement's ".f", ".eq", ".d", ".ab", ... in order. Each operand is
 * parsed by the kind the template gives it (register, register or long
 * immediate, number, pc-relative target, fixed text) and its bits are
 * solved from the template's field expression. An encoding is accepted
 * only when cdisasm decodes the bytes again, for the selected processor
 * and address, as the same mnemonic, suffixes and operands; of those the
 * shortest is used, else the first in table order.
 *
 * The syntax is what GNU objdump prints (and arc-elf-as takes):
 *   "add.f r0,r1,0x10", "ld.ab r3,[sp,4]", "mov r0,0x12345678",
 *   "breq_s r0,0,0x2e", "j_s.d [blink]", "lr r1,[status32]".
 * A branch operand that is a plain number is the displacement, as objdump
 * prints it ("b 16 ;0x10010"); a label or any other expression ("b loop",
 * "b $+16") is the target. "ld_s r0,[pcl,0x10]" takes the offset. Numbers
 * may be expressions and labels. A long immediate (limm)
 * is chosen when the value does not fit a short form. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_ARC
#include <cdisasm/cdisasm_common.h>
#endif

/* The encoder compares candidate encodings by their cdisasm text: it needs the format layer. */
#if XXASM_ENABLE_ARC && defined(USE_ARCH_ARC) && USE_ARCH_ARC && defined(USE_DISASM_FORMAT) && USE_DISASM_FORMAT

#include <cdisasm/cdisasm_arc.h>

#define XA_TEXT 240
#define XA_ATOM 64
#define XA_MAX_ATOMS CDISASM_ARC_MAX_OPERANDS
#define XA_MAX_TOKENS 8

typedef struct xa_want {
    uint8_t type; /* CDISASM_ARC_OP_*; 0: not checked */
    int64_t value;
    uint16_t text;
} xa_want;

typedef struct xa_state {
    uint64_t bits; /* instruction word | limm << 32 */
    uint64_t set;  /* bits already fixed */
} xa_state;

typedef struct xa_statement {
    char name[XA_ATOM];
    char tokens[XA_MAX_TOKENS][24];
    size_t token_count;
    char shape[XA_TEXT];
    char atoms[XA_MAX_ATOMS][XA_ATOM];
    size_t atom_count;
} xa_statement;

static int xa_same(const char *text, const char *name)
{
    for (; *text && *name; ++text, ++name)
        if (tolower((unsigned char)*text) != tolower((unsigned char)*name)) return 0;
    return !*text && !*name;
}

/* "name.tok.tok" and "a,[b,c]" -> name, tokens, shape "#,[#,#]", atoms */
static int xa_parse(const char *word, const char *text, xa_statement *st)
{
    size_t i, n = 0, k = 0, s = 0;
    const char *p = word;
    memset(st, 0, sizeof(*st));
    while (*p && *p != '.') {
        if (n + 1 >= sizeof(st->name)) return 0;
        st->name[n++] = (char)tolower((unsigned char)*p++);
    }
    while (*p == '.') {
        ++p;
        if (st->token_count >= XA_MAX_TOKENS) return 0;
        k = 0;
        while (*p && *p != '.') {
            if (k + 1 >= sizeof(st->tokens[0])) return 0;
            st->tokens[st->token_count][k++] = (char)tolower((unsigned char)*p++);
        }
        ++st->token_count;
    }
    k = 0;
    for (i = 0;; ++i) {
        char c = text[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == ',' || c == '[' || c == ']' || c == 0) {
            if (k) {
                if (st->atom_count >= XA_MAX_ATOMS) return 0;
                st->atoms[st->atom_count++][k] = 0;
                k = 0;
                if (s + 1 >= sizeof(st->shape)) return 0;
                st->shape[s++] = '#';
            }
            if (!c) break;
            if (s + 1 >= sizeof(st->shape)) return 0;
            st->shape[s++] = c;
            continue;
        }
        if (c == ':') {
            /* "[cm:r0]": the prefix is part of the shape */
            size_t j;
            if (st->atom_count >= XA_MAX_ATOMS || s + k + 2 >= sizeof(st->shape)) return 0;
            for (j = 0; j < k; ++j) st->shape[s++] = (char)tolower((unsigned char)st->atoms[st->atom_count][j]);
            st->shape[s++] = ':';
            k = 0;
            continue;
        }
        if (st->atom_count >= XA_MAX_ATOMS || k + 1 >= XA_ATOM) return 0;
        st->atoms[st->atom_count][k++] = c;
    }
    st->shape[s] = 0;
    return 1;
}

/* Expression: 1 done, 0 error reported. */
static int xa_value(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    if (ctx->unresolved) *unresolved = true;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

/* Sets one field bit; 0 when it is already fixed to the other value. */
static int xa_set_bit(xa_state *st, uint32_t bit, uint32_t value)
{
    uint64_t m = UINT64_C(1) << bit;
    if (st->set & m) return ((st->bits >> bit) & 1u) == value;
    st->set |= m;
    if (value) st->bits |= m;
    else st->bits &= ~m;
    return 1;
}

static int xa_set_field(xa_state *st, uint32_t pos, uint32_t width, uint32_t value)
{
    uint32_t i;
    xa_state saved = *st;
    for (i = 0; i < width; ++i)
        if (!xa_set_bit(st, pos + i, (value >> i) & 1u)) {
            *st = saved;
            return 0;
        }
    return 1;
}

/* Chooses the free bits of an expression so that it evaluates to value. */
static int xa_solve(uint32_t expr_id, int64_t value, xa_state *st)
{
    const cdisasm_arc_expr *e = &cdisasm_arc_exprs()[expr_id];
    const cdisasm_arc_term *terms = cdisasm_arc_terms() + e->first;
    uint8_t free_bit[64];
    int64_t free_coef[64];
    uint32_t n = 0, i, j, neg = 0, combo;
    int64_t rest;
    /* every operand is a 32-bit quantity: nothing larger can be encoded (and the sums below cannot overflow) */
    if (value > INT64_C(0x1FFFFFFFF) || value < -INT64_C(0x1FFFFFFFF)) return 0;
    rest = value - e->constant;
    for (i = 0; i < e->count; ++i) {
        uint64_t m = UINT64_C(1) << terms[i].bit;
        if (st->set & m) {
            if (st->bits & m) rest -= terms[i].coef;
        } else if (n < 64u) {
            free_bit[n] = terms[i].bit;
            free_coef[n++] = terms[i].coef;
        }
    }
    /* negative coefficients first, then by falling size */
    for (i = 0; i < n; ++i)
        for (j = i + 1; j < n; ++j) {
            int swap = (free_coef[j] < 0 && free_coef[i] >= 0) ||
                       ((free_coef[j] < 0) == (free_coef[i] < 0) && llabs((long long)free_coef[j]) > llabs((long long)free_coef[i]));
            if (swap) {
                uint8_t b = free_bit[i];
                int64_t c = free_coef[i];
                free_bit[i] = free_bit[j];
                free_coef[i] = free_coef[j];
                free_bit[j] = b;
                free_coef[j] = c;
            }
        }
    while (neg < n && free_coef[neg] < 0) ++neg;
    if (neg > 8u) return 0;
    for (combo = 0; combo < (1u << neg); ++combo) {
        int64_t r = rest;
        uint64_t take = 0;
        for (i = 0; i < neg; ++i)
            if ((combo >> i) & 1u) {
                r -= free_coef[i];
                take |= UINT64_C(1) << i;
            }
        for (i = neg; i < n && r > 0; ++i)
            if (free_coef[i] <= r) {
                r -= free_coef[i];
                take |= UINT64_C(1) << i;
            }
        if (r == 0) {
            for (i = 0; i < n; ++i) xa_set_bit(st, free_bit[i], (uint32_t)((take >> i) & 1u));
            return 1;
        }
    }
    /* not a binary ladder: try every choice of a small field */
    if (n <= 12u) {
        for (combo = 0; combo < (1u << n); ++combo) {
            int64_t r = rest;
            for (i = 0; i < n; ++i)
                if ((combo >> i) & 1u) r -= free_coef[i];
            if (r == 0) {
                for (i = 0; i < n; ++i) xa_set_bit(st, free_bit[i], (combo >> i) & 1u);
                return 1;
            }
        }
    }
    return 0;
}

static int xa_register(uint32_t column, const char *text, uint32_t *reg)
{
    uint32_t r;
    for (r = 0; r < 64u; ++r) {
        const char *n = cdisasm_arc_reg_name(column, r);
        if (n && xa_same(text, n)) {
            *reg = r;
            return 1;
        }
    }
    return 0;
}

/* A register pair: the two register names in a row ("r2r3", "gpfp", "r30blink"). */
static int xa_pair(uint32_t column, const char *text, uint32_t *reg)
{
    uint32_t r;
    for (r = 0; r < 63u; ++r) {
        const char *a = cdisasm_arc_reg_name(column, r), *b = cdisasm_arc_reg_name(column, r + 1u);
        char both[40];
        if (!a || !b) continue;
        snprintf(both, sizeof(both), "%s%s", a, b);
        if (xa_same(text, both)) {
            *reg = r;
            return 1;
        }
    }
    return 0;
}

static int xa_aux(uint32_t column, const char *text, uint32_t *value)
{
    const cdisasm_arc_aux *aux = cdisasm_arc_aux_table();
    uint32_t i, n = cdisasm_arc_aux_count();
    if (!isalpha((unsigned char)text[0]) && text[0] != '_') return 0;
    for (i = 0; i < n; ++i)
        if (((aux[i].columns >> column) & 1u) && xa_same(text, cdisasm_arc_string(aux[i].name))) {
            *value = aux[i].value;
            return 1;
        }
    return 0;
}

static int xa_expr_uses_limm(uint32_t expr_id)
{
    const cdisasm_arc_expr *e = &cdisasm_arc_exprs()[expr_id];
    const cdisasm_arc_term *terms = cdisasm_arc_terms() + e->first;
    uint32_t i;
    for (i = 0; i < e->count; ++i)
        if (terms[i].bit >= 32u) return 1;
    return 0;
}

/* Suffixes: the template's flags, in order, must spell the statement's tokens. */
static int xa_flags(const cdisasm_arc_template *t, uint32_t index, const xa_statement *s, size_t token, xa_state *st);

static int xa_flag_text(const cdisasm_arc_template *t, uint32_t index, const xa_statement *s, size_t token, xa_state *st, const char *text)
{
    /* text may hold several tokens ("f.c") or none */
    char buf[48];
    size_t n = strlen(text), k = 0;
    if (n >= sizeof(buf)) return 0;
    memcpy(buf, text, n + 1);
    if (n) {
        char *p = buf;
        while (p) {
            char *dot = strchr(p, '.');
            if (dot) *dot = 0;
            if (token + k >= s->token_count || strcmp(s->tokens[token + k], p)) return 0;
            ++k;
            p = dot ? dot + 1 : NULL;
        }
    }
    return xa_flags(t, index + 1u, s, token + k, st);
}

static int xa_flags(const cdisasm_arc_template *t, uint32_t index, const xa_statement *s, size_t token, xa_state *st)
{
    const cdisasm_arc_flag_desc *d;
    xa_state saved = *st;
    uint32_t v;
    if (index == t->flag_count) return token == s->token_count;
    d = &cdisasm_arc_flag_descs()[cdisasm_arc_flag_lists()[t->flag_first + index]];
    if (d->kind == 0u) return xa_flag_text(t, index, s, token, st, cdisasm_arc_string(d->a));
    if (d->kind == 1u) {
        for (v = 0; v < 2u; ++v) {
            *st = saved;
            if (!xa_set_bit(st, d->pos, v)) continue;
            if (xa_flag_text(t, index, s, token, st, cdisasm_arc_string(v ? d->a : d->b))) return 1;
        }
        *st = saved;
        return 0;
    }
    for (v = 0; v < (1u << d->width); ++v) {
        *st = saved;
        if (!xa_set_field(st, d->pos, d->width, v)) continue;
        if (xa_flag_text(t, index, s, token, st, cdisasm_arc_string(cdisasm_arc_tabs()[d->a + v]))) return 1;
    }
    *st = saved;
    return 0;
}

/* An operand is 32 bits wide: a value is taken as written from -2^31 to 2^32-1 (the two readings of a
 * 32-bit pattern); anything else would be cut, so it is refused. */
static int xa_fits32(int64_t v)
{
    return v >= -INT64_C(0x80000000) && v <= INT64_C(0xFFFFFFFF);
}

/* One operand: 1 set, 0 does not fit, -1 error reported. alt picks between the readings of a
 * register place (0: register / "0" as no register, 1: long immediate). */
static int xa_plain_number(const char *text)
{
    if (*text == '+' || *text == '-') ++text;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        text += 2;
        if (!*text) return 0;
        while (isxdigit((unsigned char)*text)) ++text;
        return !*text;
    }
    if (!*text) return 0;
    while (isdigit((unsigned char)*text)) ++text;
    return !*text;
}

/* A table text that is a number: cdisasm gives it as an immediate. */
static int xa_text_number(const char *s, int64_t *value)
{
    char *end = NULL;
    if (!xa_plain_number(s)) return 0;
    *value = strtoll(s, &end, 0);
    return end && !*end;
}

/* Fixed or table text against the statement's operand: 1 equal, 0 not, -1 error reported. */
static int xa_text_match(xc_context *ctx, uint32_t column, uint16_t id, const char *atom, xa_want *want)
{
    const char *s = cdisasm_arc_string(id);
    int64_t n = 0, v = 0;
    uint32_t reg = 0;
    bool u = false;
    if (xa_text_number(s, &n)) {
        if (xa_same(atom, s)) v = n;
        else if (xa_register(column, atom, &reg) || !(isdigit((unsigned char)atom[0]) || atom[0] == '-' || atom[0] == '+' || atom[0] == '(')) return 0;
        else if (!xa_value(ctx, atom, &v, &u)) return -1;
        if (u || !xa_fits32(v) || (uint32_t)(uint64_t)v != (uint32_t)(uint64_t)n) return 0;
        want->type = CDISASM_ARC_OP_IMM;
        want->value = (int64_t)((uint64_t)n & 0xFFFFFFFFu);
        return 1;
    }
    if (!xa_same(atom, s)) return 0;
    want->type = CDISASM_ARC_OP_TEXT;
    want->text = id;
    return 1;
}

/* target: 0, or the template's comment base (2 pcl, 3 pc) when this operand is the displacement of the " ;0x..." target.
 * aux: this operand place takes auxiliary register names (in this form or in another form of the statement). */
static int xa_operand(xc_context *ctx, uint32_t column, const cdisasm_arc_operand_desc *d, const char *atom, uint32_t alt, uint32_t target, uint32_t aux,
                      xa_state *st, xa_want *want, bool *unresolved)
{
    uint32_t reg = 0, v32 = 0, k;
    int64_t v = 0;
    bool u = false;
    switch (d->kind) {
        case CDISASM_ARC_OPK_TEXT:
            if (alt) return 0;
            return xa_text_match(ctx, column, d->a, atom, want);
        case CDISASM_ARC_OPK_TABLE:
            if (alt) return 0;
            for (k = 0; k < (1u << d->width); ++k) {
                uint16_t id = cdisasm_arc_tabs()[d->a + k];
                xa_state saved = *st;
                int r;
                if (!id) continue;
                r = xa_text_match(ctx, column, id, atom, want);
                if (r < 0) return r;
                if (!r) continue;
                if (!xa_set_field(st, d->pos, d->width, k)) {
                    *st = saved;
                    want->type = 0;
                    continue;
                }
                return 1;
            }
            return 0;
        case CDISASM_ARC_OPK_REG:
        case CDISASM_ARC_OPK_PAIR:
            if (!alt) {
                if (d->kind == CDISASM_ARC_OPK_REG ? xa_register(column, atom, &reg) : xa_pair(column, atom, &reg)) {
                    if (reg == d->limm || reg == d->zero || !xa_solve(d->expr, reg, st)) return 0;
                    want->type = d->kind == CDISASM_ARC_OPK_REG ? CDISASM_ARC_OP_REG : CDISASM_ARC_OP_PAIR;
                    want->value = reg;
                    return 1;
                }
                if (d->zero != 255u && !strcmp(atom, "0")) {
                    if (!xa_solve(d->expr, d->zero, st)) return 0;
                    want->type = CDISASM_ARC_OP_ZERO;
                    return 1;
                }
                return 0;
            }
            if (d->limm == 255u || xa_register(column, atom, &reg) || xa_pair(column, atom, &reg)) return 0;
            if (aux && xa_aux(column, atom, &v32)) v = v32;
            else {
                if (!xa_value(ctx, atom, &v, &u)) return -1;
                if (u) *unresolved = true;
                else if (!xa_fits32(v)) return 0;
            }
            if (!xa_solve(d->expr, d->limm, st)) return 0;
            if (!xa_set_field(st, 32, 16, (uint32_t)v & 0xFFFFu) || !xa_set_field(st, 48, 16, ((uint32_t)v >> 16) & 0xFFFFu)) return 0;
            want->type = CDISASM_ARC_OP_LIMM;
            want->value = (int64_t)((uint64_t)v & 0xFFFFFFFFu);
            return 1;
        case CDISASM_ARC_OPK_IMM: {
            int64_t tries[3];
            if (alt) return 0;
            if (xa_register(column, atom, &reg) || xa_pair(column, atom, &reg)) return 0;
            if (aux && xa_aux(column, atom, &v32)) v = v32;
            else if (!xa_value(ctx, atom, &v, &u)) return -1;
            if (u) {
                *unresolved = true;
                want->type = 0;
                return 1;
            }
            if ((target && !xa_plain_number(atom)) || d->base) {
                /* An address: a label or an expression is the target (a plain number is the displacement, as
                 * objdump prints it); a pc-relative operand is printed with the pc added. The CPU's addresses
                 * are 32 bits and wrap: the address must be a 32-bit value, or lie in the same 4 GiB as the
                 * location counter (an origin above 4 GiB), and the distance is taken modulo 2^32. */
                uint32_t pc_base = (uint32_t)(((target ? target == 2u : d->base == 1u) ? (ctx->pc & ~UINT64_C(3)) : ctx->pc) & 0xFFFFFFFFu);
                uint32_t distance;
                if (!xa_fits32(v) && ((uint64_t)v >> 32) != (ctx->pc >> 32)) return 0;
                distance = (uint32_t)(uint64_t)v - pc_base;
                want->type = CDISASM_ARC_OP_IMM;
                want->value = d->base ? (int64_t)((uint64_t)v & 0xFFFFFFFFu) : (int64_t)distance;
                v = (int32_t)distance;
            } else {
                if (!xa_fits32(v)) return 0;
                want->type = CDISASM_ARC_OP_IMM;
                want->value = (int64_t)((uint64_t)v & 0xFFFFFFFFu);
            }
            tries[0] = v;
            tries[1] = (int32_t)(uint32_t)(uint64_t)v;
            tries[2] = (int64_t)((uint64_t)v & 0xFFFFFFFFu);
            for (k = 0; k < 3u; ++k) {
                xa_state saved = *st;
                if (k && tries[k] == tries[0]) continue;
                if (k == 2u && tries[2] == tries[1]) continue;
                if (xa_solve(d->expr, tries[k], st)) return 1;
                *st = saved;
            }
            return 0;
        }
        default: return 0;
    }
}

/* 1 when cdisasm decodes the bytes, for the processor, as the statement. */
static int xa_check(xc_context *ctx, const uint8_t *bytes, uint32_t length, uint16_t name, uint16_t shape, const xa_statement *s, const xa_want *want)
{
    cdisasm_arc_instruction in;
    uint32_t i;
    if (cdisasm_arc_decode(ctx->processor, ctx->mode, bytes, length, ctx->pc, NULL, &in) != length) return 0;
    if (in.name_id != name || in.shape_id != shape || in.operand_count != s->atom_count || in.suffix_count != s->token_count) {
        /* a suffix string may hold several tokens */
        char joined[XA_TEXT] = "", given[XA_TEXT] = "";
        if (in.name_id != name || in.shape_id != shape || in.operand_count != s->atom_count) return 0;
        for (i = 0; i < in.suffix_count; ++i) {
            strncat(joined, ".", sizeof(joined) - strlen(joined) - 1);
            strncat(joined, cdisasm_arc_string(in.suffix[i]), sizeof(joined) - strlen(joined) - 1);
        }
        for (i = 0; i < s->token_count; ++i) {
            strncat(given, ".", sizeof(given) - strlen(given) - 1);
            strncat(given, s->tokens[i], sizeof(given) - strlen(given) - 1);
        }
        if (strcmp(joined, given)) return 0;
    } else {
        for (i = 0; i < in.suffix_count; ++i)
            if (strcmp(cdisasm_arc_string(in.suffix[i]), s->tokens[i])) return 0;
    }
    for (i = 0; i < in.operand_count; ++i) {
        const cdisasm_arc_operand *op = &in.operand[i];
        if (!want[i].type) continue;
        if (op->type != want[i].type) return 0;
        switch (op->type) {
            case CDISASM_ARC_OP_TEXT:
                if (op->text != want[i].text && strcmp(cdisasm_arc_string(op->text), cdisasm_arc_string(want[i].text))) return 0;
                break;
            case CDISASM_ARC_OP_IMM:
            case CDISASM_ARC_OP_LIMM:
                if ((uint32_t)(uint64_t)op->value != (uint32_t)(uint64_t)want[i].value) return 0;
                break;
            case CDISASM_ARC_OP_ZERO: break;
            default:
                if (op->value != want[i].value) return 0;
                break;
        }
    }
    /* 2: cdisasm prints the statement as it was written */
    {
        char printed[XA_TEXT], given[XA_TEXT];
        size_t at = 0, atom = 0;
        const char *p;
        if (!cdisasm_arc_format(&in, CDISASM_ARC_FORMAT_NO_COMMENT, printed, sizeof(printed))) return 1;
        at += (size_t)snprintf(given + at, sizeof(given) - at, "%s", s->name);
        for (i = 0; i < s->token_count && at < sizeof(given); ++i) at += (size_t)snprintf(given + at, sizeof(given) - at, ".%s", s->tokens[i]);
        if (s->shape[0] && at < sizeof(given)) at += (size_t)snprintf(given + at, sizeof(given) - at, " ");
        for (p = s->shape; *p && at + XA_ATOM + 2u < sizeof(given); ++p) {
            if (*p == '#') at += (size_t)snprintf(given + at, sizeof(given) - at, "%s", s->atoms[atom++]);
            else given[at++] = *p, given[at] = 0;
        }
        return xa_same(printed, given) ? 2 : 1;
    }
}

static void xa_bytes(const xa_state *st, uint32_t word_bytes, uint32_t length, uint32_t mode, uint8_t *out)
{
    uint16_t half[4];
    uint32_t i, n = 0;
    uint32_t word = (uint32_t)st->bits, limm = (uint32_t)(st->bits >> 32);
    if (word_bytes == 4u) half[n++] = (uint16_t)(word >> 16);
    half[n++] = (uint16_t)word;
    half[n++] = (uint16_t)(limm >> 16);
    half[n++] = (uint16_t)limm;
    for (i = 0; i < length / 2u && i < n; ++i) {
        if (mode & CDISASM_ARC_MODE_BIG_ENDIAN) {
            out[2 * i] = (uint8_t)(half[i] >> 8);
            out[2 * i + 1] = (uint8_t)half[i];
        } else {
            out[2 * i] = (uint8_t)half[i];
            out[2 * i + 1] = (uint8_t)(half[i] >> 8);
        }
    }
}

/* Tries one form with one reading of the operands: 1 encoded (bytes, length), 0 no, -1 error. */
static int xa_try(xc_context *ctx, uint32_t space, const cdisasm_arc_form *form, uint32_t columns, const xa_statement *s, uint32_t alts,
                  uint32_t aux_places, uint8_t *bytes, uint32_t *length, bool *unresolved)
{
    const cdisasm_arc_template *t = &cdisasm_arc_templates()[form->template_id];
    const uint16_t *list = cdisasm_arc_operand_lists() + t->operand_first;
    uint32_t word_bytes = (space & 1u) ? 2u : 4u, i, column = 0, uses_limm = 0;
    xa_want want[XA_MAX_ATOMS];
    xa_state st;
    memset(want, 0, sizeof(want));
    /* a column of the processor: the auxiliary register names are per column */
    while (column < 32u && !(((form->columns & columns) >> column) & 1u)) ++column;
    st.bits = (uint64_t)form->match | (uint64_t)(form->fill & ~form->mask) | ((uint64_t)form->limm_match << 32);
    st.set = (uint64_t)form->mask | ((uint64_t)form->limm_mask << 32);
    if (word_bytes == 2u) st.set |= UINT64_C(0xFFFF0000);
    *unresolved = false;
    if (!xa_flags(t, 0, s, 0, &st)) return 0;
    for (i = 0; i < t->operand_count; ++i) {
        const cdisasm_arc_operand_desc *d = &cdisasm_arc_operand_descs()[list[i]];
        uint32_t alt = (alts >> i) & 1u;
        uint32_t target = (d->kind == CDISASM_ARC_OPK_IMM && !d->base && t->comment_base >= 2u && d->expr == t->comment_expr) ? t->comment_base : 0u;
        int r = xa_operand(ctx, column, d, s->atoms[i], alt, target, d->aux || ((aux_places >> i) & 1u), &st, &want[i], unresolved);
        if (r <= 0) return r;
        if (((d->kind == CDISASM_ARC_OPK_REG || d->kind == CDISASM_ARC_OPK_PAIR) && alt) || (d->kind == CDISASM_ARC_OPK_IMM && xa_expr_uses_limm(d->expr))) uses_limm = 1;
    }
    *length = t->length + (uses_limm ? 4u : 0u);
    if (*length > CDISASM_ARC_MAX_LENGTH) return 0;
    xa_bytes(&st, word_bytes, *length, ctx->mode, bytes);
    if (*unresolved) return 1;
    {
        /* The table is a priority list: a form can also depend on bits that neither its mask nor its
         * operands name (an earlier form takes the other value). When the plain filling decodes to
         * another form, try the bits nothing fixed: one, then two at a time. */
        int r = xa_check(ctx, bytes, *length, t->name, t->shape, s, want), best = r;
        uint32_t free_bits[32], n = 0, a, b, limit = word_bytes * 8u;
        xa_state base = st;
        if (r == 2) return r;
        for (a = 0; a < limit; ++a)
            if (!((st.set >> a) & 1u)) free_bits[n++] = a;
        for (a = 0; a < n && best != 2; ++a) {
            uint8_t trial[CDISASM_ARC_MAX_LENGTH];
            xa_state v = base;
            v.bits ^= UINT64_C(1) << free_bits[a];
            memset(trial, 0, sizeof(trial));
            xa_bytes(&v, word_bytes, *length, ctx->mode, trial);
            r = xa_check(ctx, trial, *length, t->name, t->shape, s, want);
            if (r > best) {
                best = r;
                memcpy(bytes, trial, sizeof(trial));
            }
        }
        for (a = 0; a < n && !best; ++a) {
            for (b = a + 1u; b < n && !best; ++b) {
                uint8_t trial[CDISASM_ARC_MAX_LENGTH];
                xa_state v = base;
                v.bits ^= (UINT64_C(1) << free_bits[a]) | (UINT64_C(1) << free_bits[b]);
                memset(trial, 0, sizeof(trial));
                xa_bytes(&v, word_bytes, *length, ctx->mode, trial);
                r = xa_check(ctx, trial, *length, t->name, t->shape, s, want);
                if (r) {
                    best = r;
                    memcpy(bytes, trial, sizeof(trial));
                }
            }
        }
        return best;
    }
}

static uint32_t xa_cpu_columns(cdisasm_arc_cpu_id cpu)
{
    uint32_t mask = 0, i, c = cdisasm_arc_column(cpu, 0xFFFFFFFFu);
    if (c != 0xFFFFFFFFu) mask |= 1u << c;
    for (i = 0; i < CDISASM_ARC_FEATURE_COUNT; ++i) {
        if (!((cpu >> (4u + i)) & 1u)) continue;
        c = cdisasm_arc_column(cpu, i);
        if (c != 0xFFFFFFFFu) mask |= 1u << c;
    }
    return mask;
}

int xc_encode_arc(xc_context *ctx, const char *word, const char *text)
{
    xa_statement s;
    uint32_t columns, pass, best_length = 0xFFu, name_known = 0, best_prefer = 0, aux_places = 0;
    int best_exact = 0, failed = 0;
    /* an operand that does not evaluate in one form (a register-pair or auxiliary register name read
     * as a symbol) must not hide the form that takes it */
    bool had_error = ctx->error && ctx->error->message[0];
    uint8_t best[CDISASM_ARC_MAX_LENGTH];
    bool best_unresolved = false;
    const cdisasm_arc_template *templates = cdisasm_arc_templates();
    ctx->size = 0;
    ctx->catalog_verified = true;
    if (strlen(word) >= XA_ATOM || strlen(text) >= XA_TEXT) return xc_error(ctx, "ARC statement too long");
    if (!xa_parse(word, text, &s)) return xc_error(ctx, "invalid ARC statement (too many operands or suffixes)");
    columns = xa_cpu_columns(ctx->processor);
    memset(best, 0, sizeof(best));
    /* The operand places that take an auxiliary register name in some form of this statement. The forms of one
     * instruction are split by value ranges and not every range prints names: a name read as a number in one form
     * and as an undefined symbol in another would give a short encoding in the early passes and the long one in
     * the last ("layout changed"), e.g. aex.nv r12,[jli_base]. */
    for (pass = 0; pass < 2u; ++pass) {
        uint32_t space = cdisasm_arc_cpu_space(ctx->processor, pass == 0u);
        const cdisasm_arc_form *forms = cdisasm_arc_forms(space);
        uint32_t f, i, count = cdisasm_arc_form_count(space);
        for (f = 0; f < count; ++f) {
            const cdisasm_arc_template *t;
            if (!forms[f].template_id || !(forms[f].columns & columns)) continue;
            t = &templates[forms[f].template_id];
            if (t->operand_count != s.atom_count || strcmp(cdisasm_arc_string(t->name), s.name) || strcmp(cdisasm_arc_string(t->shape), s.shape)) continue;
            for (i = 0; i < t->operand_count; ++i)
                if (cdisasm_arc_operand_descs()[cdisasm_arc_operand_lists()[t->operand_first + i]].aux) aux_places |= 1u << i;
        }
    }
    for (pass = 0; pass < 2u; ++pass) {
        /* 16-bit forms first: of equal length the first form found is kept */
        uint32_t space = cdisasm_arc_cpu_space(ctx->processor, pass == 0u);
        const cdisasm_arc_form *forms = cdisasm_arc_forms(space);
        uint32_t f, count = cdisasm_arc_form_count(space);
        for (f = 0; f < count; ++f) {
            const cdisasm_arc_template *t;
            uint32_t alts, limm_places = 0, i;
            if (!forms[f].template_id) continue;
            t = &templates[forms[f].template_id];
            if (strcmp(cdisasm_arc_string(t->name), s.name)) continue;
            name_known = 1;
            if (!(forms[f].columns & columns) || t->operand_count != s.atom_count || strcmp(cdisasm_arc_string(t->shape), s.shape)) continue;
            /* the shortest encoding; of equal ones the one that prints exactly as written, then the one
             * GNU as emits, then the first found */
            if (best_length != 0xFFu && (t->length > best_length || (t->length == best_length && best_exact && forms[f].prefer <= best_prefer))) continue;
            for (i = 0; i < t->operand_count; ++i) {
                const cdisasm_arc_operand_desc *d = &cdisasm_arc_operand_descs()[cdisasm_arc_operand_lists()[t->operand_first + i]];
                if ((d->kind == CDISASM_ARC_OPK_REG || d->kind == CDISASM_ARC_OPK_PAIR) && d->limm != 255u) limm_places |= 1u << i;
            }
            /* every reading of the register-or-limm places, fewest long immediates first */
            for (alts = 0; alts <= limm_places; ++alts) {
                uint8_t bytes[CDISASM_ARC_MAX_LENGTH];
                uint32_t length = 0;
                bool unresolved = false;
                int r;
                if (alts & ~limm_places) continue;
                memset(bytes, 0, sizeof(bytes));
                r = xa_try(ctx, space, &forms[f], columns, &s, alts, aux_places, bytes, &length, &unresolved);
                if (r < 0) {
                    failed = 1;
                    continue;
                }
                if (!r) continue;
                if (best_length != 0xFFu && !(length < best_length) && !(length == best_length && r == 2 && !best_exact) &&
                    !(length == best_length && (r == 2) == best_exact && forms[f].prefer > best_prefer))
                    continue;
                best_prefer = forms[f].prefer;
                best_exact = r == 2;
                best_length = length;
                best_unresolved = unresolved;
                memcpy(best, bytes, sizeof(best));
            }
        }
    }
    if (best_length != 0xFFu && failed && !had_error && ctx->error) ctx->error->message[0] = 0;
    if (best_length == 0xFFu) {
        if (failed) return 0;
        if (!name_known) return xc_error(ctx, "unknown ARC mnemonic '%s'", s.name);
        return xc_error(ctx, "%s: invalid operands or not available on this ARC processor", s.name);
    }
    if (best_unresolved && ctx->final) return xc_error(ctx, "undefined symbol in ARC operand");
    memcpy(ctx->bytes, best, best_length);
    ctx->size = best_length;
    return 1;
}

int xc_arc_processor_valid(xc_context *ctx)
{
    if (!cdisasm_arc_cpu_name(ctx->processor)) return xc_error(ctx, "unknown ARC processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode > 1u) return xc_error(ctx, "ARC mode must be 0 (little-endian) or 1 (big-endian)");
    return 1;
}

#else

int xc_encode_arc(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "ARC support is disabled in this xxasm build (it needs cdisasm with USE_ARCH_ARC and USE_DISASM_FORMAT)");
}

/* Only the encoder is missing: data directives, labels and expressions do not need it, so a source without ARC
 * instructions still assembles (xxasm lists the ARC processors in this build, and one of them may be the default).
 * With XXASM_ENABLE_ARC off no ARC processor is listed and an ARC processor ID is refused. */
int xc_arc_processor_valid(xc_context *ctx)
{
#if XXASM_ENABLE_ARC
    if (ctx->mode > 1u) return xc_error(ctx, "ARC mode must be 0 (little-endian) or 1 (big-endian)");
    return 1;
#else
    return xc_error(ctx, "ARC support is disabled in this xxasm build (it needs cdisasm with USE_ARCH_ARC and USE_DISASM_FORMAT)");
#endif
}

#endif
