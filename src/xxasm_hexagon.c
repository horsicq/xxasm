/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Qualcomm Hexagon encoder.
 *
 * No catalog of its own: every instruction is matched against the text
 * templates of cdisasm's Hexagon form table (cdisasm_hexagon_forms(), the
 * syntax llvm-objdump prints), its operands are written into the form's bit
 * segments, and the finished packet is decoded again by cdisasm on the
 * selected processor and must give back the same forms and operand values.
 *
 * Syntax (llvm-mc's):
 *   { r0 = add(r1,r2); r3 = memw(r4+#8) }      one packet on one line
 *   {                                          or over several lines
 *     r0 = add(r1,r2)
 *     if (p0.new) jump:nt loop
 *   }:endloop0                                 :endloop0/:endloop1/:endloop01
 *   r0 = add(r1,r2)                            outside braces: a packet of its own
 * Instructions in a packet are separated by ';' or new lines; "//" starts a
 * comment ("sym = value" is an instruction here: use .set/.equ). Registers:
 * r0-r31 (sp, fp, lr), pairs r1:0, p0-p3, control registers by name (sa0,
 * lc0, usr, m0, ugp, gp, p3:0, ...) or cN, s/g registers by name or
 * number, v0-v31, v1:0, q0-q3. Immediates take '#'; "##" forces a constant
 * extender. Branch targets: an expression with a symbol is the target
 * address, a plain number the byte offset from the packet (as llvm-mc).
 *
 * Packet assembly follows llvm-mc: an immediate that does not fit its field
 * gets an immext word (when the form is extendable); two instructions that
 * have duplex sub-instruction forms of a valid duplex class are combined
 * into one duplex word placed last (the extended or slot-1 group one is the
 * high half, otherwise the earlier one); end-of-loop markers set the parse
 * bits and are padded with nops like llvm-mc does. llvm-mc's slot shuffling
 * (reordering of the other instructions) is not done: instructions keep
 * the source order (see docs/hexagon_coverage.md). */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_HEXAGON

#include <cdisasm/cdisasm_hexagon.h>

#define XH_TOKENS 128
#define XH_INSNS 8

enum { XH_IDENT, XH_NUM, XH_PUNCT, XH_OP, XH_EXT };

typedef struct xh_token {
    int kind;
    const char *s;
    size_t n;
    uint64_t num;
    int op; /* XH_OP: operand index; XH_EXT: 0x1d address, 0x1e unsigned, 0x1f signed; XH_NUM: 1 when the value overflowed 64 bits */
} xh_token;

typedef struct xh_value {
    int64_t v0, v1;     /* register numbers or value */
    bool unresolved;
    bool symbolic;
    int hashes;         /* '#' count before an immediate */
    char newreg[8];     /* new-value operand: the producer's register text */
} xh_value;

typedef struct xh_choice {
    uint32_t form;
    bool sub;          /* duplex sub-instruction encoding (13 bits) */
    bool extended;
    uint32_t bits;
    uint64_t ext_value;
    xh_value values[CDISASM_HEXAGON_MAX_OPERANDS];
} xh_choice;

typedef struct xh_insn {
    char text[256];
    size_t line;
    xh_choice word;   /* 32-bit encoding */
    xh_choice sub[4]; /* sub-instruction encodings in each matching group */
    int sub_count;
    bool sub_only;    /* no 32-bit encoding: only as half of a duplex */
} xh_insn;

static int xh_tokenize(const char *s, xh_token *t, int capacity)
{
    int n = 0;
    while (*s) {
        unsigned char c = (unsigned char)*s;
        if (isspace(c)) {
            ++s;
            continue;
        }
        if (n >= capacity) return -1;
        t[n].s = s;
        t[n].num = 0;
        t[n].op = 0;
        if ((c >= 1 && c <= 16) || c == 0x1d || c == 0x1e || c == 0x1f) {
            t[n].kind = c <= 16 ? XH_OP : XH_EXT;
            t[n].op = c <= 16 ? c - 1 : c;
            t[n].n = 1;
            ++s;
        } else if (isalpha(c) || c == '_') {
            const char *e = s;
            while (isalnum((unsigned char)*e) || *e == '_') ++e;
            t[n].kind = XH_IDENT;
            t[n].n = (size_t)(e - s);
            s = e;
        } else if (isdigit(c)) {
            const char *e = s;
            uint64_t v = 0;
            int overflow = 0;
            if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && isxdigit((unsigned char)s[2])) {
                e = s + 2;
                while (isxdigit((unsigned char)*e)) {
                    if (v >> 60) overflow = 1;
                    v = v * 16 + (uint64_t)(isdigit((unsigned char)*e) ? *e - '0' : (tolower((unsigned char)*e) - 'a' + 10));
                    ++e;
                }
            } else {
                while (isdigit((unsigned char)*e)) {
                    uint64_t d = (uint64_t)(*e++ - '0');
                    if (v > (UINT64_MAX - d) / 10u) overflow = 1;
                    v = v * 10 + d;
                }
            }
            /* a number glued to letters ("1f", "0b101") is an expression atom */
            while (isalnum((unsigned char)*e) || *e == '_') ++e;
            t[n].kind = XH_NUM;
            t[n].num = v;
            t[n].op = overflow; /* a wrapped value must not match a literal of the template or name a register */
            t[n].n = (size_t)(e - s);
            s = e;
        } else {
            t[n].kind = XH_PUNCT;
            t[n].n = 1;
            ++s;
        }
        ++n;
    }
    return n;
}

static bool xh_same(const xh_token *a, const xh_token *b)
{
    size_t i;
    if (a->kind != b->kind) return false;
    if (a->kind == XH_NUM) return a->num == b->num && !a->op && !b->op;
    if (a->n != b->n) return false;
    for (i = 0; i < a->n; ++i)
        if (tolower((unsigned char)a->s[i]) != tolower((unsigned char)b->s[i])) return false;
    return true;
}

static bool xh_ident_is(const xh_token *t, const char *s)
{
    size_t n = strlen(s), i;
    if (t->kind != XH_IDENT || t->n != n) return false;
    for (i = 0; i < n; ++i)
        if (tolower((unsigned char)t->s[i]) != s[i]) return false;
    return true;
}

/* register number from "<prefix><digits>" */
static int xh_numbered(const xh_token *t, char prefix, int limit)
{
    size_t i;
    int v = 0;
    if (t->kind != XH_IDENT || t->n < 2 || tolower((unsigned char)t->s[0]) != prefix) return -1;
    for (i = 1; i < t->n; ++i) {
        if (!isdigit((unsigned char)t->s[i])) return -1;
        v = v * 10 + (t->s[i] - '0');
        if (v >= limit) return -1;
    }
    if (t->n > 2 && t->s[1] == '0') return -1;
    return v;
}

static int xh_gpr(const xh_token *t)
{
    if (xh_ident_is(t, "sp")) return 29;
    if (xh_ident_is(t, "fp")) return 30;
    if (xh_ident_is(t, "lr")) return 31;
    return xh_numbered(t, 'r', 32);
}

/* Named register (control, system, guest): name or numbered form. */
static int xh_named(const xh_token *t, uint32_t kind, char prefix, int limit)
{
    int i;
    for (i = 0; i < limit; ++i) {
        const char *name = cdisasm_hexagon_register_name(kind, (uint32_t)i);
        if (name && strchr(name, ':') == NULL && xh_ident_is(t, name)) return i;
    }
    return xh_numbered(t, prefix, limit);
}

static bool xh_symbolic(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        if (isdigit((unsigned char)s[i])) {
            while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_')) ++i;
            continue;
        }
        if (isalpha((unsigned char)s[i]) || s[i] == '_' || s[i] == '.' || s[i] == '$' || s[i] == '@') return true;
        ++i;
    }
    return false;
}

typedef struct xh_span {
    int first, count; /* input tokens of the operand */
} xh_span;

/* Structural match of the input tokens against a template; spans per operand. */
static bool xh_match(const xh_token *tt, int tn, const xh_token *in, int n, xh_span *spans, int *ext_index, const cdisasm_hexagon_form *f)
{
    int i = 0, k;
    for (k = 0; k < tn; ++k) {
        const xh_token *t = &tt[k];
        if (t->kind == XH_OP || t->kind == XH_EXT) {
            int op = t->kind == XH_OP ? t->op : f->ext;
            uint32_t kind;
            int start = i, depth = 0;
            if (op >= (int)f->operand_count) return false;
            if (t->kind == XH_EXT) *ext_index = op;
            kind = cdisasm_hexagon_form_operands()[cdisasm_hexagon_form_operand_ids()[f->first_operand + op]].kind;
            if (t->kind == XH_EXT && kind != CDISASM_HEXAGON_OP_ADDR) kind = CDISASM_HEXAGON_OP_IMM;
            switch (kind) {
                case CDISASM_HEXAGON_OP_RR:
                case CDISASM_HEXAGON_OP_CC:
                case CDISASM_HEXAGON_OP_SS:
                case CDISASM_HEXAGON_OP_GG:
                case CDISASM_HEXAGON_OP_VV:
                    if (i + 3 > n || in[i].kind != XH_IDENT || in[i + 1].kind != XH_PUNCT || in[i + 1].s[0] != ':' || in[i + 2].kind != XH_NUM) return false;
                    i += 3;
                    break;
                case CDISASM_HEXAGON_OP_C:
                    if (i + 3 <= n && xh_ident_is(&in[i], "p3") && in[i + 1].kind == XH_PUNCT && in[i + 1].s[0] == ':' && in[i + 2].kind == XH_NUM &&
                        in[i + 2].num == 0) {
                        i += 3;
                        break;
                    }
                    /* fall through */
                case CDISASM_HEXAGON_OP_R:
                case CDISASM_HEXAGON_OP_P:
                case CDISASM_HEXAGON_OP_S:
                case CDISASM_HEXAGON_OP_G:
                case CDISASM_HEXAGON_OP_V:
                case CDISASM_HEXAGON_OP_Q:
                case CDISASM_HEXAGON_OP_NEW:
                case CDISASM_HEXAGON_OP_NEW_V:
                case CDISASM_HEXAGON_OP_PNEW:
                    if (i >= n || in[i].kind != XH_IDENT) return false;
                    ++i;
                    break;
                default: {
                    /* expression up to the next literal token of the template at depth 0 */
                    const xh_token *next = k + 1 < tn && tt[k + 1].kind != XH_OP && tt[k + 1].kind != XH_EXT ? &tt[k + 1] : NULL;
                    while (i < n) {
                        if (depth == 0 && next && xh_same(&in[i], next) && i > start) {
                            /* a '#' or a leading sign is part of the operand */
                            break;
                        }
                        if (in[i].kind == XH_PUNCT && in[i].s[0] == '(') ++depth;
                        if (in[i].kind == XH_PUNCT && in[i].s[0] == ')') {
                            if (!depth) break;
                            --depth;
                        }
                        ++i;
                    }
                    if (i == start || depth) return false;
                    if (k + 1 == tn && i != n) return false;
                    break;
                }
            }
            spans[op].first = start;
            spans[op].count = i - start;
        } else {
            if (i >= n || !xh_same(t, &in[i])) return false;
            ++i;
        }
    }
    return i == n;
}

/* Value of an operand from its tokens. 0 on error (message set), -1 when the tokens are not this kind. */
static int xh_value_of(xc_context *ctx, uint32_t kind, const xh_token *in, xh_span sp, xh_value *v, char *xh_eval_error)
{
    const xh_token *t = &in[sp.first];
    memset(v, 0, sizeof(*v));
    switch (kind) {
        case CDISASM_HEXAGON_OP_R: v->v0 = xh_gpr(t); return v->v0 < 0 ? -1 : 1;
        case CDISASM_HEXAGON_OP_P:
        case CDISASM_HEXAGON_OP_PNEW: v->v0 = xh_numbered(t, 'p', 4); return v->v0 < 0 ? -1 : 1;
        case CDISASM_HEXAGON_OP_Q: v->v0 = xh_numbered(t, 'q', 4); return v->v0 < 0 ? -1 : 1;
        case CDISASM_HEXAGON_OP_V: v->v0 = xh_numbered(t, 'v', 32); return v->v0 < 0 ? -1 : 1;
        case CDISASM_HEXAGON_OP_C:
            if (sp.count == 3) {
                v->v0 = 4; /* p3:0 */
                return 1;
            }
            v->v0 = xh_named(t, CDISASM_HEXAGON_OP_C, 'c', 32);
            return v->v0 < 0 ? -1 : 1;
        case CDISASM_HEXAGON_OP_S: v->v0 = xh_named(t, CDISASM_HEXAGON_OP_S, 's', 128); return v->v0 < 0 ? -1 : 1;
        case CDISASM_HEXAGON_OP_G: v->v0 = xh_named(t, CDISASM_HEXAGON_OP_G, 'g', 32); return v->v0 < 0 ? -1 : 1;
        case CDISASM_HEXAGON_OP_RR:
        case CDISASM_HEXAGON_OP_CC:
        case CDISASM_HEXAGON_OP_SS:
        case CDISASM_HEXAGON_OP_GG:
        case CDISASM_HEXAGON_OP_VV: {
            char prefix = kind == CDISASM_HEXAGON_OP_RR ? 'r' : kind == CDISASM_HEXAGON_OP_CC ? 'c' : kind == CDISASM_HEXAGON_OP_SS ? 's'
                                                         : kind == CDISASM_HEXAGON_OP_GG ? 'g' : 'v';
            int limit = kind == CDISASM_HEXAGON_OP_SS ? 128 : 32;
            v->v0 = xh_numbered(t, prefix, limit);
            v->v1 = (int64_t)in[sp.first + 2].num;
            if ((in[sp.first + 2].n > 1 && in[sp.first + 2].s[0] == '0') || in[sp.first + 2].op) return -1;
            return v->v0 < 0 || v->v1 >= limit ? -1 : 1;
        }
        case CDISASM_HEXAGON_OP_NEW:
        case CDISASM_HEXAGON_OP_NEW_V:
            if (t->n >= sizeof(v->newreg)) return -1;
            memcpy(v->newreg, t->s, t->n);
            v->newreg[t->n] = 0;
            if (xh_ident_is(t, "vtmp")) return 1;
            if (kind == CDISASM_HEXAGON_OP_NEW && xh_gpr(t) >= 0) {
                snprintf(v->newreg, sizeof(v->newreg), "r%d", xh_gpr(t));
                return 1;
            }
            return xh_numbered(t, 'v', 32) >= 0 ? 1 : -1;
        default: {
            const char *s = t->s, *e = in[sp.first + sp.count - 1].s + in[sp.first + sp.count - 1].n;
            char text[256];
            uint64_t value = 0;
            bool saved = ctx->unresolved;
            size_t len;
            while (s < e && *s == '#') {
                ++v->hashes;
                ++s;
            }
            if (v->hashes > 2) return -1;
            len = (size_t)(e - s);
            if (!len || len >= sizeof(text)) return -1;
            memcpy(text, s, len);
            text[len] = 0;
            v->symbolic = xh_symbolic(text, len);
            if ((kind == CDISASM_HEXAGON_OP_IMM || kind == CDISASM_HEXAGON_OP_IMMD) && !v->hashes) return -1; /* llvm-mc requires '#' */
            ctx->unresolved = false;
            if (!xc_eval(ctx, text, &value)) {
                /* not an expression: this template does not fit; keep the message in case none does */
                ctx->unresolved = saved;
                if (ctx->error && ctx->error->message[0]) {
                    if (!xh_eval_error[0]) snprintf(xh_eval_error, 256, "%s", ctx->error->message);
                    ctx->error->message[0] = 0;
                }
                return -1;
            }
            v->unresolved = ctx->unresolved;
            ctx->unresolved = saved || ctx->unresolved;
            v->v0 = (int64_t)value;
            return 1;
        }
    }
}

static const cdisasm_hexagon_form_operand *xh_spec(const cdisasm_hexagon_form *f, uint32_t i)
{
    return &cdisasm_hexagon_form_operands()[cdisasm_hexagon_form_operand_ids()[f->first_operand + i]];
}

/* Writes value into a component's segments, merging with the bits already set
 * (mask). 0 when no field value gives exactly this value. */
static int xh_put(const cdisasm_hexagon_component *c, int64_t value, uint32_t *bits, uint32_t *mask)
{
    const cdisasm_hexagon_segment *segs = cdisasm_hexagon_segments() + c->first_segment;
    uint32_t total = 0, i, field_mask = 0;
    for (i = 0; i < c->segment_count; ++i) {
        total += segs[i].width;
        field_mask |= ((segs[i].width >= 32 ? 0xFFFFFFFFu : ((1u << segs[i].width) - 1u)) << segs[i].pos);
    }
    if (total <= 12) {
        /* small field: try every value, respecting bits other operands fixed */
        uint32_t n;
        for (n = 0; n < (1u << total); ++n) {
            uint32_t w = 0, k = 0, j;
            for (i = 0; i < c->segment_count; ++i) {
                uint32_t part = (n >> k) & ((1u << segs[i].width) - 1u);
                w |= part << segs[i].pos;
                k += segs[i].width;
            }
            if ((w & *mask & field_mask) != (*bits & *mask & field_mask)) continue;
            if (cdisasm_hexagon_component_value(c, w) != value) continue;
            *bits = (*bits & ~field_mask) | w;
            *mask |= field_mask;
            (void)j;
            return 1;
        }
        return 0;
    } else {
        /* wide field: a mixed radix of powers of two, possibly with a negative sign segment */
        int64_t x = value - c->bias;
        uint32_t w = 0;
        for (i = 0; i < c->segment_count; ++i)
            if (segs[i].weight < 0) {
                if (x < 0) {
                    x -= segs[i].weight * (int64_t)((1u << segs[i].width) - 1u);
                    w |= ((1u << segs[i].width) - 1u) << segs[i].pos;
                }
            }
        for (i = 0; i < c->segment_count; ++i) {
            int64_t wt = segs[i].weight;
            uint64_t part;
            if (wt <= 0) continue;
            part = (uint64_t)(x / wt) & ((segs[i].width >= 32 ? 0xFFFFFFFFu : (1u << segs[i].width) - 1u));
            w |= (uint32_t)part << segs[i].pos;
        }
        if (cdisasm_hexagon_component_value(c, w) != value) return 0;
        if ((w & *mask & field_mask) != (*bits & *mask & field_mask)) return 0;
        *bits = (*bits & ~field_mask) | w;
        *mask |= field_mask;
        return 1;
    }
}

/* Encodes the operand values into the form; value of the extended operand
 * already reduced to its low 6 raw bits when extended. */
static int xh_encode_form(const cdisasm_hexagon_form *f, const xh_value *values, int ext_op, bool extended, uint32_t *out)
{
    uint32_t bits = f->match, mask = f->mask, i;
    int64_t ext_scale = 1;
    for (i = 0; i < f->operand_count; ++i) {
        const cdisasm_hexagon_form_operand *spec = xh_spec(f, i);
        const cdisasm_hexagon_component *c = cdisasm_hexagon_components() + spec->first_component;
        int64_t v0 = values[i].v0;
        uint32_t k;
        if (spec->kind == CDISASM_HEXAGON_OP_NEW || spec->kind == CDISASM_HEXAGON_OP_NEW_V) v0 = values[i].v1; /* the field */
        if (extended && (int)i == ext_op) {
            int64_t scale = 0;
            for (k = 0; k < c->segment_count; ++k) {
                int64_t w = cdisasm_hexagon_segments()[c->first_segment + k].weight;
                if (w < 0) w = -w;
                if (w && (!scale || w < scale)) scale = w;
            }
            if (!scale) scale = 1;
            v0 = (int64_t)((uint64_t)v0 & 0x3Fu) * scale;
            ext_scale = scale;
        }
        for (k = 0; k < spec->invalid_count; ++k)
            if (cdisasm_hexagon_invalid_values()[spec->first_invalid + k] == v0) return 0;
        if (!xh_put(c, v0, &bits, &mask)) {
            /* a signed field holds the low 6 bits as -32..31 */
            if (!(extended && (int)i == ext_op) || !xh_put(c, v0 - 64 * ext_scale, &bits, &mask)) return 0;
        }
        if (spec->component_count > 1 && !xh_put(c + 1, values[i].v1, &bits, &mask)) return 0;
    }
    *out = bits;
    return 1;
}

/* Quick filter: every literal word (3+ letters) of the template occurs in the lower-case source. */
static bool xh_words_present(const char *t, const char *lower)
{
    while (*t) {
        if (isalpha((unsigned char)*t)) {
            const char *e = t;
            char word[32];
            while (isalpha((unsigned char)*e) || *e == '_') ++e;
            if (e - t >= 3 && (size_t)(e - t) < sizeof(word)) {
                memcpy(word, t, (size_t)(e - t));
                word[e - t] = 0;
                if (!strstr(lower, word)) return false;
            }
            while (isalnum((unsigned char)*e) || *e == '_') ++e;
            t = e;
        } else {
            ++t;
        }
    }
    return true;
}

/* An immediate's fit test: the value the form gives back for the encoded field. */
static bool xh_try_form(xc_context *ctx, uint32_t id, const char *text, const char *lower, xh_choice *choice, uint32_t cpu_bit, char *eval_error)
{
    const cdisasm_hexagon_form *f = &cdisasm_hexagon_forms()[id];
    xh_token in[XH_TOKENS], tt[XH_TOKENS];
    int n = xh_tokenize(text, in, XH_TOKENS), pass;
    if (n <= 0 || !(f->cpus & cpu_bit) || (f->flags & CDISASM_HEXAGON_FLAG_REJECTED)) return false;
    for (pass = 0; pass < 2; ++pass) {
        uint32_t toff = pass ? f->ext_text : f->text, i;
        xh_span spans[CDISASM_HEXAGON_MAX_OPERANDS];
        int tn, ext_index = -1;
        bool want_ext = false, bad = false;
        if (toff == 0xFFFF || !xh_words_present(cdisasm_hexagon_text(toff), lower)) continue;
        tn = xh_tokenize(cdisasm_hexagon_text(toff), tt, XH_TOKENS);
        memset(spans, 0, sizeof(spans));
        if (tn < 0 || !xh_match(tt, tn, in, n, spans, &ext_index, f)) continue;
        memset(choice, 0, sizeof(*choice));
        choice->form = id;
        choice->sub = f->form_class == CDISASM_HEXAGON_FORM_SUB;
        for (i = 0; i < f->operand_count; ++i) {
            const cdisasm_hexagon_form_operand *spec = xh_spec(f, i);
            uint32_t kind = spec->kind;
            int r;
            if ((int)i == ext_index && kind != CDISASM_HEXAGON_OP_ADDR) kind = CDISASM_HEXAGON_OP_IMM;
            if (!spans[i].count) {
                bad = true;
                break;
            }
            r = xh_value_of(ctx, kind, in, spans[i], &choice->values[i], eval_error);
            if (r == 0) return false;
            if (r < 0) {
                bad = true;
                break;
            }
            if ((kind == CDISASM_HEXAGON_OP_IMM || kind == CDISASM_HEXAGON_OP_IMMD) && !pass && choice->values[i].hashes == 0) {
                bad = true; /* llvm-mc requires '#' */
                break;
            }
            if (choice->values[i].hashes == 2) {
                if (f->ext != i) {
                    bad = true;
                    break;
                }
                want_ext = true;
            }
            if (kind == CDISASM_HEXAGON_OP_ADDR && choice->values[i].symbolic) choice->values[i].v0 -= (int64_t)ctx->pc;
            /* a numeric target is an offset; 32-bit two's complement spellings (0xfffffff0) are negative */
            else if (kind == CDISASM_HEXAGON_OP_ADDR && choice->values[i].hashes == 0 && choice->values[i].v0 >= INT64_C(0x80000000) &&
                     choice->values[i].v0 <= INT64_C(0xFFFFFFFF))
                choice->values[i].v0 -= INT64_C(0x100000000);
        }
        if (bad) continue;
        if (pass || f->form_class == CDISASM_HEXAGON_FORM_EXT) want_ext = true;
        if (want_ext && f->ext >= f->operand_count && f->ext != CDISASM_HEXAGON_EXT_PAYLOAD) continue;
        choice->extended = want_ext;
        return true;
    }
    return false;
}

/* Fits the instruction into the form, deciding on an extender; 1 ok, 0 does not fit. */
static int xh_fit(xc_context *ctx, xh_choice *c)
{
    const cdisasm_hexagon_form *f = &cdisasm_hexagon_forms()[c->form];
    int ext_op = f->ext < f->operand_count ? f->ext : -1;
    uint32_t bits;
    bool unresolved = false;
    uint32_t i;
    for (i = 0; i < f->operand_count; ++i)
        if (c->values[i].unresolved) unresolved = true;
    if (!c->extended) {
        if (xh_encode_form(f, c->values, -1, false, &bits)) {
            c->bits = bits;
            return 1;
        }
        if (unresolved && !ctx->final && ext_op < 0) {
            /* layout pass: any value of the right size */
            xh_value zero[CDISASM_HEXAGON_MAX_OPERANDS];
            memcpy(zero, c->values, sizeof(zero));
            for (i = 0; i < f->operand_count; ++i)
                if (zero[i].unresolved) zero[i].v0 = 0;
            if (xh_encode_form(f, zero, -1, false, &bits)) {
                c->bits = bits;
                return 1;
            }
        }
        if (ext_op < 0) return 0;
        {
            /* a misaligned offset inside the field's range is an error, not a reason to extend */
            const cdisasm_hexagon_form_operand *spec = xh_spec(f, (uint32_t)ext_op);
            const cdisasm_hexagon_component *comp = cdisasm_hexagon_components() + spec->first_component;
            int64_t scale = 0, v = c->values[ext_op].v0;
            for (i = 0; i < comp->segment_count; ++i) {
                int64_t w = cdisasm_hexagon_segments()[comp->first_segment + i].weight;
                if (w < 0) w = -w;
                if (w && (!scale || w < scale)) scale = w;
            }
            if (scale > 1 && v % scale && !c->values[ext_op].unresolved) {
                xh_value aligned[CDISASM_HEXAGON_MAX_OPERANDS];
                memcpy(aligned, c->values, sizeof(aligned));
                aligned[ext_op].v0 = v - v % scale;
                if (xh_encode_form(f, aligned, -1, false, &bits)) return 0;
            }
        }
        c->extended = true;
    }
    if (ext_op < 0) return 0;
    c->ext_value = (uint64_t)c->values[ext_op].v0 & 0xFFFFFFFFu;
    if (c->values[ext_op].v0 < -(int64_t)0x80000000 || c->values[ext_op].v0 > (int64_t)0xFFFFFFFF) return 0;
    if (!xh_encode_form(f, c->values, ext_op, true, &bits)) return 0;
    c->bits = bits;
    return 1;
}

static bool xh_is_new(const cdisasm_hexagon_form *f)
{
    return f->form_class == CDISASM_HEXAGON_FORM_NEW;
}

/* Text of the producer register of an encoded instruction (for .new). */
static bool xh_producer_text(const xh_choice *c, char *out, size_t cap, int *pair_half)
{
    const cdisasm_hexagon_form *f = &cdisasm_hexagon_forms()[c->form];
    uint32_t p = f->new_producer;
    const cdisasm_hexagon_form_operand *spec;
    if (p == 0xFE) {
        snprintf(out, cap, "vtmp");
        return true;
    }
    if (p >= f->operand_count) return false;
    spec = xh_spec(f, p);
    if (spec->kind == CDISASM_HEXAGON_OP_R) snprintf(out, cap, "r%d", (int)c->values[p].v0);
    else if (spec->kind == CDISASM_HEXAGON_OP_V) snprintf(out, cap, "v%d", (int)c->values[p].v0);
    else if (spec->kind == CDISASM_HEXAGON_OP_VV) {
        *pair_half = 1;
        snprintf(out, cap, "v%d:v%d", (int)c->values[p].v0, (int)c->values[p].v1);
    } else return false;
    return true;
}

/* Field value (2*d [+1]) for a new-value operand naming reg, in the packet built so far. */
static int xh_new_field(const xh_insn *insns, int index, const char *reg, bool vector)
{
    int j, d = 0;
    for (j = index - 1; j >= 0; --j) {
        char t[24];
        int pair = 0;
        /* a vector consumer counts only vector (HVX) instructions, as llvm-objdump decodes it */
        if (vector && (insns[j].sub_only || (cdisasm_hexagon_forms()[insns[j].word.form].cpus & 0xFFFEu) != 0)) continue;
        ++d;
        if (d > 3) break;
        if (insns[j].sub_only || !xh_producer_text(&insns[j].word, t, sizeof(t), &pair)) continue;
        if (pair) {
            char a[8], b[8];
            int hi, lo;
            if (sscanf(t, "v%d:v%d", &hi, &lo) != 2) continue;
            snprintf(a, sizeof(a), "v%d", hi);
            snprintf(b, sizeof(b), "v%d", lo);
            if (!strcmp(reg, b)) return 2 * d;
            if (!strcmp(reg, a)) return 2 * d + 1;
            continue;
        }
        if (!strcmp(t, reg)) return 2 * d;
    }
    return -1;
}

static uint32_t xh_cpu_bit(xc_context *ctx)
{
    return UINT32_C(1) << (ctx->processor & 0xFFFFu);
}

/* Whether every literal immediate of a template ("#1", "#-1") is written the same way in the text. */
static bool xh_literals_exact(const char *t, const char *lower)
{
    for (; (t = strchr(t, '#')) != NULL; ++t) {
        char lit[16];
        size_t n = 0;
        const char *p;
        bool found = false;
        if (t[1] == '{' || t[1] == '#') continue;
        while (n + 1 < sizeof(lit) && (t[n] == '#' || t[n] == '-' || isalnum((unsigned char)t[n]))) {
            lit[n] = t[n];
            ++n;
        }
        lit[n] = 0;
        for (p = lower; (p = strstr(p, lit)) != NULL; ++p)
            if (!isalnum((unsigned char)p[n])) found = true;
        if (!found) {
            /* a hexadecimal literal ("#-0x1") prints in decimal in the decimal style */
            const char *h = strstr(lit, "0x");
            char dec[24];
            size_t m;
            if (!h) return false;
            snprintf(dec, sizeof(dec), "#%s%lu", lit[1] == '-' ? "-" : "", strtoul(h + 2, NULL, 16));
            m = strlen(dec);
            for (p = lower; (p = strstr(p, dec)) != NULL; ++p)
                if (!isalnum((unsigned char)p[m])) found = true;
            if (!found) return false;
        }
    }
    return true;
}

/* Duplex halves: prefer the form that prints the text as written, then no extender, then fewer operands. */
static bool xh_sub_better(const xh_choice *a, const xh_choice *b, const char *lower)
{
    const cdisasm_hexagon_form *forms = cdisasm_hexagon_forms();
    bool ea = xh_literals_exact(cdisasm_hexagon_text(forms[a->form].text), lower);
    bool eb = xh_literals_exact(cdisasm_hexagon_text(forms[b->form].text), lower);
    if (ea != eb) return ea;
    if (a->extended != b->extended) return !a->extended;
    return forms[a->form].operand_count < forms[b->form].operand_count;
}

/* All candidate encodings of one instruction text. */
static int xh_choose(xc_context *ctx, xh_insn *insns, int index)
{
    xh_insn *x = &insns[index];
    uint32_t count = cdisasm_hexagon_form_count(), id, bit = xh_cpu_bit(ctx);
    const cdisasm_hexagon_form *forms = cdisasm_hexagon_forms();
    bool found = false;
    char xh_eval_error[256] = "";
    char saved_error = ctx->error ? ctx->error->message[0] : 0;
    char lower[sizeof(x->text)];
    size_t k;
    for (k = 0; k + 1 < sizeof(lower) && x->text[k]; ++k) lower[k] = (char)tolower((unsigned char)x->text[k]);
    lower[k] = 0;
    char hinted[sizeof(x->text)];
    const char *text = x->text;
    int pass;
    x->sub_count = 0;
    x->sub_only = false;
    hinted[0] = 0;
    {
        /* llvm-mc takes a conditional jump/jumpr without a hint as :nt */
        const char *j = strstr(x->text, "jump");
        if (j && !strncmp(x->text, "if", 2)) {
            size_t at = (size_t)(j - x->text) + (strncmp(j, "jumpr", 5) ? 4 : 5);
            if (x->text[at] == ' ' && strlen(x->text) + 4 < sizeof(hinted)) {
                memcpy(hinted, x->text, at);
                memcpy(hinted + at, ":nt", 3);
                strcpy(hinted + at + 3, x->text + at);
            }
        }
    }
    for (pass = 0; pass < 2; ++pass)
    for (id = 0; id < count; ++id) {
        xh_choice c;
        const cdisasm_hexagon_form *f = &forms[id];
        uint32_t i;
        bool ok = true;
        if (pass) {
            if (found || !hinted[0] || f->form_class == CDISASM_HEXAGON_FORM_SUB) continue;
            if (text != hinted) {
                text = hinted;
                for (k = 0; k + 1 < sizeof(lower) && text[k]; ++k) lower[k] = (char)tolower((unsigned char)text[k]);
                lower[k] = 0;
            }
        }
        if (!xh_try_form(ctx, id, text, lower, &c, bit, xh_eval_error)) {
            if (ctx->error && !saved_error && ctx->error->message[0]) return 0;
            continue;
        }
        for (i = 0; i < f->operand_count; ++i) {
            const cdisasm_hexagon_form_operand *spec = xh_spec(f, i);
            if (spec->kind == CDISASM_HEXAGON_OP_NEW || spec->kind == CDISASM_HEXAGON_OP_NEW_V) {
                int field = xh_new_field(insns, index, c.values[i].newreg, spec->kind == CDISASM_HEXAGON_OP_NEW_V);
                if (field < 0) ok = false;
                c.values[i].v1 = field;
            }
        }
        if (!ok || !xh_fit(ctx, &c)) continue;
        if (f->form_class == CDISASM_HEXAGON_FORM_SUB) {
            /* prefer encodings without an extender (r = #-1 over r = ##-1) */
            int e;
            for (e = 0; e < x->sub_count && !xh_sub_better(&c, &x->sub[e], lower); ++e) {
            }
            if (e < x->sub_count) {
                int m = x->sub_count < 4 ? x->sub_count++ : 3;
                for (; m > e; --m) x->sub[m] = x->sub[m - 1];
                x->sub[e] = c;
            } else if (x->sub_count < 4) {
                x->sub[x->sub_count++] = c;
            }
        } else if (!found) {
            x->word = c;
            found = true;
        }
    }
    (void)xh_is_new;
    if (!found && x->sub_count) {
        x->sub_only = true;
        return 1;
    }
    if (!found && xh_eval_error[0]) return xc_error(ctx, "%s", xh_eval_error);
    if (!found) return xc_error(ctx, "invalid Hexagon instruction or operands: %s", x->text);
    return 1;
}

static void xh_put_word(uint8_t *out, uint32_t w)
{
    out[0] = (uint8_t)w;
    out[1] = (uint8_t)(w >> 8);
    out[2] = (uint8_t)(w >> 16);
    out[3] = (uint8_t)(w >> 24);
}

static uint32_t xh_immext(uint64_t value)
{
    uint32_t p = (uint32_t)(value >> 6);
    return ((p >> 14) << 16) | (p & 0x3FFFu);
}

static const xh_choice xh_nop_mark;
#define XH_NOP (&xh_nop_mark)

/* Verifies the packet by decoding it again: the decoded instructions are, in
 * order, the immext words (NULL), padding nops (XH_NOP) and the chosen forms
 * with the same operand values. */
static int xh_verify(xc_context *ctx, const uint8_t *bytes, uint32_t size, const xh_choice *const *order, int count)
{
    cdisasm_hexagon_packet packet;
    uint32_t length = cdisasm_hexagon_decode(ctx->processor, 0, bytes, size, ctx->pc, NULL, &packet);
    uint32_t i;
    int j;
    if (length != size || (int)packet.insn_count != count) return 0;
    for (j = 0; j < count; ++j) {
        const xh_choice *c = order[j];
        const cdisasm_hexagon_insn *insn = &packet.insn[j];
        const cdisasm_hexagon_form *f;
        if (!c) {
            if (insn->kind != CDISASM_HEXAGON_INSN_IMMEXT) return 0;
            continue;
        }
        if (insn->kind == CDISASM_HEXAGON_INSN_IMMEXT) return 0;
        f = &cdisasm_hexagon_forms()[insn->form_id];
        if (c == XH_NOP) {
            if (strcmp(cdisasm_hexagon_text(f->text), "nop")) return 0;
            continue;
        }
        if (insn->form_id != c->form) {
            /* probing split some forms into overlapping pieces: the same template and operand kinds are the same instruction */
            const cdisasm_hexagon_form *g = &cdisasm_hexagon_forms()[c->form];
            if (strcmp(cdisasm_hexagon_text(f->text), cdisasm_hexagon_text(g->text)) || f->operand_count != g->operand_count) return 0;
            for (i = 0; i < f->operand_count; ++i)
                if (xh_spec(f, i)->kind != xh_spec(g, i)->kind) return 0;
        }
        for (i = 0; i < f->operand_count; ++i) {
            const cdisasm_hexagon_operand *op = &insn->operand[i];
            const xh_value *v = &c->values[i];
            const cdisasm_hexagon_form_operand *spec = xh_spec(f, i);
            bool loose = v->unresolved && !ctx->final;
            switch (spec->kind) {
                case CDISASM_HEXAGON_OP_IMM:
                case CDISASM_HEXAGON_OP_IMMD:
                case CDISASM_HEXAGON_OP_ADDR:
                    if (c->extended && (int)i == f->ext) {
                        if (((uint64_t)op->value & 0xFFFFFFFFu) != (c->ext_value & 0xFFFFFFFFu) && !loose) return 0;
                    } else if (((uint64_t)op->value & 0xFFFFFFFFu) != ((uint64_t)v->v0 & 0xFFFFFFFFu) && !loose) return 0;
                    break;
                case CDISASM_HEXAGON_OP_NEW:
                case CDISASM_HEXAGON_OP_NEW_V:
                    if (!(op->flags & CDISASM_HEXAGON_OPERAND_NEW) || (op->value & 7) != v->v1) return 0;
                    break;
                default:
                    if (op->reg != v->v0) return 0;
                    if (spec->component_count > 1 && op->reg2 != v->v1) return 0;
                    break;
            }
        }
        if (c->extended && !(insn->flags & CDISASM_HEXAGON_FLAG_EXTENDED)) return 0;
    }
    return 1;
}

static void xh_reset_packet(xc_context *ctx)
{
    ctx->hexagon_open = false;
    ctx->hexagon_length = 0;
    ctx->hexagon_count = 0;
    ctx->hexagon_packet[0] = 0;
}

static bool xh_one_instruction(xc_context *ctx, const char *text);

/* Assembles the buffered instructions into one packet. endloop: bit 0/1. */
static int xh_emit_packet(xc_context *ctx, unsigned endloop)
{
    xh_insn insns[XH_INSNS];
    const xh_choice *order[2 * XH_INSNS + 8];
    uint32_t words[2 * XH_INSNS + 8];
    uint8_t bytes[4 * (2 * XH_INSNS + 8)];
    int n = 0, i, j, nwords = 0, norder = 0, hi = -1, lo = -1;
    uint32_t hi_class = 0;
    size_t saved_line = ctx->line;
    const char *p = ctx->hexagon_packet;
    /* split on the stored separators */
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len) {
            if (n >= XH_INSNS) return xc_error(ctx, "too many instructions in a Hexagon packet");
            if (len >= sizeof(insns[n].text)) return xc_error(ctx, "Hexagon instruction too long");
            memcpy(insns[n].text, p, len);
            insns[n].text[len] = 0;
            insns[n].line = ctx->hexagon_lines[n < 16 ? n : 15];
            ++n;
        }
        p = e ? e + 1 : p + len;
    }
    xh_reset_packet(ctx);
    if (!n) return 1;
    /* llvm-mc combines a compare and a .new jump into one compound instruction */
    for (i = 0; i + 1 < n; ++i) {
        char joined[sizeof(insns[0].text)];
        if ((size_t)snprintf(joined, sizeof(joined), "%s; %s", insns[i].text, insns[i + 1].text) >= sizeof(joined)) continue;
        if (!xh_one_instruction(ctx, joined)) continue;
        {
            /* join only when the compound form takes these operands (p0/p1, its target range) */
            char saved[sizeof(insns[0].text)];
            bool clean = !ctx->error || !ctx->error->message[0];
            int ok;
            memcpy(saved, insns[i].text, sizeof(saved));
            memcpy(insns[i].text, joined, sizeof(joined));
            ok = xh_choose(ctx, insns, i);
            memcpy(insns[i].text, saved, sizeof(saved));
            if (ok && insns[i].word.extended && !insns[i].sub_only) {
                /* compound + immext against two words: keep them apart when the jump fits without an extender */
                xh_insn probe = insns[i + 1];
                bool clean2 = !ctx->error || !ctx->error->message[0];
                if (xh_choose(ctx, insns, i + 1) && !insns[i + 1].sub_only && !insns[i + 1].word.extended) ok = 0;
                else if (clean2 && ctx->error) ctx->error->message[0] = 0;
                insns[i + 1] = probe;
            }
            if (!ok) {
                if (clean && ctx->error) ctx->error->message[0] = 0;
                continue;
            }
        }
        memcpy(insns[i].text, joined, sizeof(joined));
        for (j = i + 1; j + 1 < n; ++j) insns[j] = insns[j + 1];
        --n;
    }
    for (i = 0; i < n; ++i) {
        ctx->line = insns[i].line;
        if (!xh_choose(ctx, insns, i)) return 0;
    }
    ctx->line = saved_line;
    /* duplex: the first pair with sub-instruction forms of a valid class
     * (not in packets with new-value operands: their distances would change) */
    {
        bool newval = false;
        int only = 0;
        for (i = 0; i < n; ++i) {
            if (insns[i].sub_only) ++only;
            else if (cdisasm_hexagon_forms()[insns[i].word.form].form_class == CDISASM_HEXAGON_FORM_NEW) newval = true;
        }
        if (only > 2 || (only && newval)) return xc_error(ctx, "Hexagon instruction has no encoding in this packet: %s", insns[0].text);
        for (i = 0; i < n && hi < 0 && !newval; ++i)
            for (j = i + 1; j < n && hi < 0; ++j) {
                if (only && !insns[i].sub_only && !insns[j].sub_only) continue;
                if (only == 2 && !(insns[i].sub_only && insns[j].sub_only)) continue;
                int a, b;
                for (a = 0; a < insns[i].sub_count && hi < 0; ++a)
                    for (b = 0; b < insns[j].sub_count && hi < 0; ++b) {
                        const xh_choice *ca = &insns[i].sub[a], *cb = &insns[j].sub[b];
                        uint32_t ga = cdisasm_hexagon_forms()[ca->form].group, gb = cdisasm_hexagon_forms()[cb->form].group;
                        int cls, fwd = -1, rev = -1;
                        for (cls = 0; cls < 15; ++cls) {
                            uint32_t h, l;
                            cdisasm_hexagon_duplex_groups((uint32_t)cls, &h, &l);
                            if (h == ga && l == gb && fwd < 0) fwd = cls;
                            if (h == gb && l == ga && rev < 0) rev = cls;
                        }
                        if (cb->extended) fwd = -1; /* the extended one must be the high half */
                        if (ca->extended) rev = -1;
                        if (fwd >= 0) {
                            hi = i * 4 + a;
                            lo = j * 4 + b;
                            hi_class = (uint32_t)fwd;
                        } else if (rev >= 0) {
                            hi = j * 4 + b;
                            lo = i * 4 + a;
                            hi_class = (uint32_t)rev;
                        }
                    }
            }
    }
    for (i = 0; i < n; ++i) {
        if (hi >= 0 && (i == hi / 4 || i == lo / 4)) continue;
        if (insns[i].sub_only) {
            ctx->line = insns[i].line;
            return xc_error(ctx, "invalid Hexagon instruction or operands (only as half of a duplex): %s", insns[i].text);
        }
        if (insns[i].word.extended) {
            words[nwords++] = xh_immext(insns[i].word.ext_value);
            order[norder++] = NULL;
        }
        words[nwords++] = insns[i].word.bits;
        order[norder++] = &insns[i].word;
    }
    {
        int need = (endloop & 2u) ? 3 : (endloop & 1u) ? 2 : 1;
        int duplex_words = hi >= 0 ? 1 + (insns[hi / 4].sub[hi % 4].extended ? 1 : 0) : 0;
        int pad = need - (nwords + duplex_words);
        /* nops: after the other words, before a duplex (as llvm-mc) */
        for (; pad > 0 && nwords < 8; --pad) {
            words[nwords++] = 0x7F000000u;
            order[norder++] = XH_NOP;
        }
    }
    if (hi >= 0) {
        const xh_choice *h = &insns[hi / 4].sub[hi % 4], *l = &insns[lo / 4].sub[lo % 4];
        if (h->extended) {
            words[nwords++] = xh_immext(h->ext_value);
            order[norder++] = NULL;
        }
        words[nwords++] = ((hi_class >> 1) << 29) | (h->bits << 16) | ((hi_class & 1u) << 13) | l->bits;
        order[norder++] = h;
        order[norder++] = l;
    }
    if (nwords > 4) return xc_error(ctx, "Hexagon packet does not fit in 4 words");
    for (i = 0; i < nwords; ++i) {
        uint32_t parse = 1;
        if (i == nwords - 1) parse = hi >= 0 ? 0 : 3;
        if (i == 0 && (endloop & 1u)) parse = 2;
        if (i == 1 && (endloop & 2u)) parse = 2;
        words[i] = (words[i] & ~0xC000u) | (parse << 14);
        xh_put_word(bytes + 4 * i, words[i]);
    }
    if (!xh_verify(ctx, bytes, (uint32_t)(4 * nwords), order, norder))
        return xc_error(ctx, "Hexagon packet does not decode back to its instructions (invalid on this processor or packet rules)");
    return xc_append(ctx, bytes, (size_t)(4 * nwords));
}

static int xh_add(xc_context *ctx, const char *text, size_t len)
{
    while (len && isspace((unsigned char)*text)) {
        ++text;
        --len;
    }
    while (len && isspace((unsigned char)text[len - 1])) --len;
    if (!len) return 1;
    if (ctx->hexagon_length + len + 2 > sizeof(ctx->hexagon_packet)) return xc_error(ctx, "Hexagon packet too long");
    if (ctx->hexagon_count < 16) ctx->hexagon_lines[ctx->hexagon_count] = ctx->line;
    ++ctx->hexagon_count;
    memcpy(ctx->hexagon_packet + ctx->hexagon_length, text, len);
    ctx->hexagon_length += len;
    ctx->hexagon_packet[ctx->hexagon_length++] = '\n';
    ctx->hexagon_packet[ctx->hexagon_length] = 0;
    return 1;
}

/* Compound instructions contain "; ": joins pieces back when the joined text is one instruction. */
static bool xh_one_instruction(xc_context *ctx, const char *text)
{
    xh_token in[XH_TOKENS], tt[XH_TOKENS];
    int n = xh_tokenize(text, in, XH_TOKENS);
    uint32_t id, count = cdisasm_hexagon_form_count();
    char lower[512];
    size_t k;
    (void)ctx;
    if (n <= 0) return false;
    for (k = 0; k + 1 < sizeof(lower) && text[k]; ++k) lower[k] = (char)tolower((unsigned char)text[k]);
    lower[k] = 0;
    for (id = 0; id < count; ++id) {
        const cdisasm_hexagon_form *f = &cdisasm_hexagon_forms()[id];
        const char *t = cdisasm_hexagon_text(f->text);
        xh_span spans[CDISASM_HEXAGON_MAX_OPERANDS];
        int tn, e = -1;
        if (!strchr(t, ';') || !xh_words_present(t, lower)) continue;
        if (strchr(strchr(t, ';') + 1, ';') == NULL && strchr(strchr(text, ';') + 1, ';') != NULL) continue;
        tn = xh_tokenize(t, tt, XH_TOKENS);
        if (tn > 0 && xh_match(tt, tn, in, n, spans, &e, f)) return true;
    }
    return false;
}

/* "immext(#value)" as llvm-objdump prints it */
static bool xh_is_immext(const char *s, size_t n)
{
    size_t i;
    while (n && isspace((unsigned char)*s)) ++s, --n;
    if (n < 7) return false;
    for (i = 0; i < 6; ++i)
        if (tolower((unsigned char)s[i]) != "immext"[i]) return false;
    return s[6] == '(' || isspace((unsigned char)s[6]);
}

/* Splits on ';' and buffers the pieces. */
static int xh_add_line(xc_context *ctx, const char *text)
{
    const char *pieces[16];
    size_t lens[16];
    int n = 0, i;
    const char *p = text;
    for (;;) {
        const char *e = strchr(p, ';');
        if (n >= 16) return xc_error(ctx, "too many instructions in a Hexagon packet");
        pieces[n] = p;
        lens[n] = e ? (size_t)(e - p) : strlen(p);
        ++n;
        if (!e) break;
        p = e + 1;
    }
    /* compound instructions are joined back when the packet is assembled */
    for (i = 0; i < n; ++i) {
        if (xh_is_immext(pieces[i], lens[i])) continue; /* llvm-mc drops printed immext(); "##" selects the extender */
        if (!xh_add(ctx, pieces[i], lens[i])) return 0;
    }
    return 1;
}

static int xh_endloop(xc_context *ctx, const char *s, unsigned *endloop)
{
    while (*s) {
        while (isspace((unsigned char)*s)) ++s;
        if (!*s) break;
        if (!strncmp(s, ":endloop01", 10)) *endloop |= 3u, s += 10;
        else if (!strncmp(s, ":endloop0", 9)) *endloop |= 1u, s += 9;
        else if (!strncmp(s, ":endloop1", 9)) *endloop |= 2u, s += 9;
        else if (!strncmp(s, ":mem_noshuf", 11)) s += 11;
        else return xc_error(ctx, "unexpected text after Hexagon packet: %s", s);
    }
    return 1;
}

int xc_hexagon_statement(xc_context *ctx, const char *word, const char *rest)
{
    char line[2048];
    char *s, *close;
    unsigned endloop = 0;
    int n = snprintf(line, sizeof(line), "%s%s%s", word, *rest ? " " : "", rest);
    if (n < 0 || (size_t)n >= sizeof(line)) return xc_error(ctx, "Hexagon source line too long");
    if ((ctx->pc & 3u) && ctx->final && !ctx->hexagon_open) return xc_error(ctx, "Hexagon packet at an address that is not a multiple of 4");
    s = xc_trim(line);
    if (*s == '{') {
        if (ctx->hexagon_open) return xc_error(ctx, "nested Hexagon packet");
        ctx->hexagon_open = true;
        ++s;
    } else if (!ctx->hexagon_open) {
        /* an instruction outside braces: one packet each */
        if (strchr(s, '}')) return xc_error(ctx, "'}' without '{'");
        if (!xh_add_line(ctx, s)) return 0;
        return xh_emit_packet(ctx, 0);
    }
    close = strchr(s, '}');
    if (close) {
        *close = 0;
        if (strchr(close + 1, '{') || strchr(close + 1, '}')) return xc_error(ctx, "one Hexagon packet per line");
        if (!xh_endloop(ctx, close + 1, &endloop)) return 0;
    }
    if (!xh_add_line(ctx, s)) return 0;
    if (close) return xh_emit_packet(ctx, endloop);
    return 1;
}

int xc_hexagon_finish(xc_context *ctx)
{
    if (ctx->hexagon_open) {
        xh_reset_packet(ctx);
        return xc_error(ctx, "unterminated Hexagon packet ('{' without '}')");
    }
    return 1;
}

void xc_hexagon_reset(xc_context *ctx)
{
    xh_reset_packet(ctx);
}

int xc_hexagon_processor_valid(xc_context *ctx)
{
    if (!cdisasm_hexagon_cpu_name(ctx->processor)) return xc_error(ctx, "unknown Hexagon processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_hexagon_statement(xc_context *ctx, const char *word, const char *rest)
{
    (void)word;
    (void)rest;
    return xc_error(ctx, "Hexagon support is disabled in this xxasm build");
}

int xc_hexagon_finish(xc_context *ctx)
{
    (void)ctx;
    return 1;
}

void xc_hexagon_reset(xc_context *ctx)
{
    (void)ctx;
}

int xc_hexagon_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Hexagon support is disabled in this xxasm build");
}

#endif
