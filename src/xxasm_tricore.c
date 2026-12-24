/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Infineon TriCore encoder.
 *
 * No catalog of its own: the encoder takes the forms of cdisasm's TriCore
 * table (cdisasm_tricore_forms()) with the mnemonic, matches the operand
 * text against each form's template (the text cdisasm and Capstone print:
 * "ld.w d2, [a4+]#8", "madd.q d0, d1, d2, d3l, #1", "st.w [p2+c]#4, d1"),
 * writes each operand into the form's bit segments, and accepts an
 * encoding only when the segments hold the value exactly (immediate
 * ranges, scaling, even register pairs, implicit d15/a15/sp operands) and
 * cdisasm decodes the result again, as the same form, on the selected
 * TriCore version.
 *
 * Where several forms have the same text (16-bit and 32-bit encodings),
 * the `encoding` policy picks: shortest (the default) or longest. Branch
 * and call operands are the target address, as disassemblers print it
 * ("j #0x80001000", "jne d1, d2, label"); '#' before a number and '%'
 * before a register (GNU style) are optional. A line with a symbol that
 * is not defined yet takes the longest matching form until it is known. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_TRICORE

#include <cdisasm/cdisasm_tricore.h>

#define XT_TEXT 200

typedef struct xt_operand {
    bool is_reg;
    uint8_t reg_kind; /* CDISASM_TRICORE_OP_D/A/E/P */
    int64_t value;
    bool unresolved;
} xt_operand;

/* Register at *p (advanced past it): d0-d15, a0-a15, sp, e0-e14, p0-p14; optional '%'. */
static int xt_register(const char **p, xt_operand *op)
{
    const char *s = *p;
    char c;
    int v;
    if (*s == '%') ++s;
    c = (char)tolower((unsigned char)s[0]);
    if (c == 's' && tolower((unsigned char)s[1]) == 'p' && !isalnum((unsigned char)s[2]) && s[2] != '_') {
        op->is_reg = true, op->reg_kind = CDISASM_TRICORE_OP_A, op->value = 10;
        *p = s + 2;
        return 1;
    }
    if ((c != 'd' && c != 'a' && c != 'e' && c != 'p') || !isdigit((unsigned char)s[1])) return 0;
    v = s[1] - '0';
    s += 2;
    if (isdigit((unsigned char)*s)) {
        if (v == 0) return 0;
        v = v * 10 + (*s++ - '0');
    }
    if (isdigit((unsigned char)*s) || v > 15) return 0;
    /* "d1l" is d1 followed by a template letter; "d1x" is a symbol */
    if ((isalnum((unsigned char)*s) || *s == '_') && !strchr("lu", tolower((unsigned char)*s))) return 0;
    op->is_reg = true;
    op->reg_kind = c == 'd' ? CDISASM_TRICORE_OP_D : c == 'a' ? CDISASM_TRICORE_OP_A : c == 'e' ? CDISASM_TRICORE_OP_E : CDISASM_TRICORE_OP_P;
    op->value = v;
    *p = s;
    return 1;
}

/* Matches text against a form's template: 1 match, 0 no match. An expression
 * that does not evaluate is no match; its message is kept in *message. */
static int xt_match(xc_context *ctx, const cdisasm_tricore_form *form, const char *text, xt_operand *ops, char *message, size_t capacity)
{
    const cdisasm_tricore_form_operand *specs = cdisasm_tricore_form_operands();
    const char *t = cdisasm_tricore_template(form->template_id), *s = text;
    uint32_t n = 0;
    for (; *t; ++t) {
        if (*t == ' ') {
            while (isspace((unsigned char)*s)) ++s;
            continue;
        }
        while (isspace((unsigned char)*s)) ++s;
        if (*t != '%') {
            if (tolower((unsigned char)*s) != *t) return 0;
            ++s;
            continue;
        }
        if (n >= form->operand_count) return 0;
        memset(&ops[n], 0, sizeof(ops[n]));
        if (specs[form->operand_id[n]].kind <= CDISASM_TRICORE_OP_P) {
            if (!xt_register(&s, &ops[n])) return 0;
        } else {
            /* a number: up to the template's next literal character */
            const char *u = t + 1, *e;
            char buf[XT_TEXT], stop;
            int depth = 0;
            size_t len;
            uint64_t v = 0;
            bool saved = ctx->unresolved;
            xt_operand probe;
            while (*u == ' ') ++u;
            stop = *u == '%' ? 0 : *u;
            for (e = s; *e; ++e) {
                if (*e == '(') ++depth;
                else if (*e == ')' && depth) --depth;
                else if (!depth && stop && tolower((unsigned char)*e) == stop) break;
            }
            if (stop && !*e) return 0;
            len = (size_t)(e - s);
            while (len && isspace((unsigned char)s[len - 1])) --len;
            if (len && *s == '#') ++s, --len;
            while (len && isspace((unsigned char)*s)) ++s, --len;
            if (!len || len >= sizeof(buf)) return 0;
            memcpy(buf, s, len);
            buf[len] = 0;
            if (strpbrk(buf, "[],")) return 0; /* an address or several operands, not a number */
            {
                const char *q = buf;
                memset(&probe, 0, sizeof(probe));
                if (xt_register(&q, &probe)) return 0; /* a register, not a number */
            }
            ctx->unresolved = false;
            if (!xc_eval(ctx, buf, &v)) {
                ctx->unresolved = saved || ctx->unresolved;
                if (ctx->error) {
                    if (message && !message[0]) snprintf(message, capacity, "%s", ctx->error->message);
                    ctx->error->message[0] = 0;
                }
                return 0;
            }
            ops[n].unresolved = ctx->unresolved;
            ctx->unresolved = saved || ctx->unresolved;
            ops[n].value = (int64_t)v;
            s = e;
        }
        ++n;
    }
    while (isspace((unsigned char)*s)) ++s;
    return !*s && n == form->operand_count;
}

/* Writes value into a field; 0 when the field cannot hold it exactly (mod32: compare the low 32 bits). */
static int xt_put(uint32_t *word, const cdisasm_tricore_field *f, int64_t value, int mod32)
{
    uint64_t v = (uint64_t)value - (uint64_t)(int64_t)f->bias, rebuilt = 0;
    unsigned i;
    if (!f->segment_count) return mod32 ? (((uint64_t)value ^ (uint64_t)(int64_t)f->bias) & 0xFFFFFFFFu) == 0 : value == f->bias;
    for (i = 0; i < f->segment_count; ++i) {
        const cdisasm_tricore_segment *s = &f->segment[i];
        uint64_t part = (v >> s->shift) & ((UINT64_C(1) << s->width) - 1u);
        *word |= (uint32_t)(part << s->pos);
        rebuilt |= part << s->shift;
    }
    if (f->is_signed) {
        unsigned top = f->segment[0].shift + f->segment[0].width;
        if (top < 64 && (rebuilt >> (top - 1)) & 1u) rebuilt |= ~UINT64_C(0) << top;
    }
    return mod32 ? ((rebuilt ^ v) & 0xFFFFFFFFu) == 0 : rebuilt == v;
}

/* Bits a field occupies in the instruction. */
static uint32_t xt_field_bits(const cdisasm_tricore_field *f)
{
    uint32_t bits = 0;
    unsigned i;
    for (i = 0; i < f->segment_count; ++i) bits |= (uint32_t)(((UINT64_C(1) << f->segment[i].width) - 1u) << f->segment[i].pos);
    return bits;
}

/* 1 encoded, 0 not this form (why set) */
static int xt_try(xc_context *ctx, uint32_t id, const xt_operand *ops, const char **why)
{
    const cdisasm_tricore_form *form = &cdisasm_tricore_forms()[id];
    const cdisasm_tricore_form_operand *specs = cdisasm_tricore_form_operands();
    uint64_t address = ctx->pc;
    uint32_t word = 0, used = 0, i;
    uint8_t code[4];
    cdisasm_tricore_instruction decoded;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_tricore_form_operand *spec = &specs[form->operand_id[i]];
        const xt_operand *op = &ops[i];
        uint32_t part = 0, bits = xt_field_bits(&spec->field);
        int ok;
        if (spec->kind <= CDISASM_TRICORE_OP_P) {
            if (!op->is_reg || op->reg_kind != spec->kind) {
                *why = "operand of the wrong kind";
                return 0;
            }
            ok = xt_put(&part, &spec->field, op->value, 0);
        } else if (op->is_reg) {
            *why = "operand of the wrong kind";
            return 0;
        } else if (op->unresolved) {
            ok = 1;
        } else if (spec->kind == CDISASM_TRICORE_OP_REL) {
            int64_t disp = (int64_t)(int32_t)(uint32_t)((uint64_t)op->value - address);
            ok = (((uint64_t)op->value >> 32) == 0 || ((uint64_t)op->value >> 31) == UINT64_C(0x1FFFFFFFF)) && xt_put(&part, &spec->field, disp, 0);
        } else if (spec->kind == CDISASM_TRICORE_OP_UIMM) {
            ok = (((uint64_t)op->value >> 32) == 0 || ((uint64_t)op->value >> 31) == UINT64_C(0x1FFFFFFFF)) && xt_put(&part, &spec->field, op->value, 1);
        } else {
            ok = xt_put(&part, &spec->field, op->value, 0);
        }
        if (!ok) {
            *why = spec->kind == CDISASM_TRICORE_OP_REL ? "branch target out of range or misaligned" : "operand out of range";
            return 0;
        }
        /* fields that share bits (st.t: the bit number and the address) must agree */
        if (!op->unresolved) {
            if ((part ^ word) & used & bits) {
                *why = "operands that share encoding bits do not agree";
                return 0;
            }
            used |= bits;
        }
        word |= part;
    }
    word = (word & ~form->mask) | form->match;
    code[0] = (uint8_t)word, code[1] = (uint8_t)(word >> 8), code[2] = (uint8_t)(word >> 16), code[3] = (uint8_t)(word >> 24);
    if (!ctx->final) {
        for (i = 0; i < form->operand_count; ++i)
            if (ops[i].unresolved) {
                memset(ctx->bytes, 0, form->size);
                ctx->size = form->size;
                return 1;
            }
    }
    if (cdisasm_tricore_decode(ctx->processor, 0, code, form->size, address, NULL, &decoded) != form->size || decoded.form_id != id) {
        *why = "the encoding decodes as another instruction";
        return 0;
    }
    memcpy(ctx->bytes, code, form->size);
    ctx->size = form->size;
    return 1;
}

int xc_encode_tricore(xc_context *ctx, const char *mnemonic, const char *text)
{
    const cdisasm_tricore_form *forms = cdisasm_tricore_forms();
    uint32_t count = cdisasm_tricore_form_count(), bit = cdisasm_tricore_cpu_bit(ctx->processor);
    uint32_t lo = 0, hi = count, first, last, pass, i;
    xt_operand ops[CDISASM_TRICORE_MAX_OPERANDS];
    char name[32];
    const char *why = NULL;
    char message[256] = "";
    bool syntax = false, other_cpu = false;
    size_t n = strlen(mnemonic);
    ctx->size = 0;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "TriCore instruction at an odd address");
    if (n >= sizeof(name)) return xc_error(ctx, "unknown TriCore mnemonic '%s'", mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)mnemonic[i]);
    /* forms are sorted by mnemonic */
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (strcmp(cdisasm_tricore_name(forms[mid].name_id), name) < 0) lo = mid + 1;
        else hi = mid;
    }
    first = lo;
    for (last = first; last < count && !strcmp(cdisasm_tricore_name(forms[last].name_id), name); ++last) {
    }
    if (first == last) return xc_error(ctx, "unknown TriCore mnemonic '%s'", mnemonic);
    ctx->catalog_verified = true;
    /* unresolved, not final: the longest form whose text matches */
    if (!ctx->final) {
        uint32_t best = 0xFFFFFFFFu;
        bool unresolved = false;
        for (i = first; i < last; ++i) {
            int m;
            uint32_t k;
            if (!(forms[i].cpus & bit)) continue;
            m = xt_match(ctx, &forms[i], text, ops, message, sizeof(message));
            if (!m) continue;
            for (k = 0; k < forms[i].operand_count; ++k) unresolved = unresolved || ops[k].unresolved;
            if (best == 0xFFFFFFFFu || forms[i].size > forms[best].size) best = i;
        }
        if (unresolved && best != 0xFFFFFFFFu) {
            memset(ctx->bytes, 0, forms[best].size);
            ctx->size = forms[best].size;
            return 1;
        }
    }
    for (pass = 0; pass < 2; ++pass) {
        uint32_t size = (pass == 0) == (ctx->encoding != XXASM_ENCODING_LONGEST) ? 2u : 4u;
        for (i = first; i < last; ++i) {
            int m;
            if (forms[i].size != size) continue;
            m = xt_match(ctx, &forms[i], text, ops, message, sizeof(message));
            if (!m) continue;
            syntax = true;
            if (!(forms[i].cpus & bit)) {
                other_cpu = true;
                continue;
            }
            if (xt_try(ctx, i, ops, &why)) return 1;
        }
    }
    if (why) return xc_error(ctx, "%s: %s", name, why);
    if (other_cpu) return xc_error(ctx, "%s: not available on the selected TriCore version", name);
    if (message[0]) return xc_error(ctx, "%s", message);
    if (!syntax) return xc_error(ctx, "%s: invalid operands '%s'", name, text);
    return xc_error(ctx, "%s: no encoding", name);
}

int xc_tricore_processor_valid(xc_context *ctx)
{
    if (!cdisasm_tricore_cpu_bit(ctx->processor)) return xc_error(ctx, "unknown TriCore processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_tricore(xc_context *ctx, const char *mnemonic, const char *text)
{
    (void)mnemonic;
    (void)text;
    return xc_error(ctx, "TriCore support is disabled in this xxasm build");
}

int xc_tricore_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "TriCore support is disabled in this xxasm build");
}

#endif
