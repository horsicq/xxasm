/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Renesas H8/300 family encoder (H8/300, H8/300H, H8S, H8SX).
 *
 * No catalog of its own: the statement is matched against the print
 * templates of cdisasm's form table (cdisasm_h8300_forms()), the text
 * objdump prints, which is also h8300-elf-as's syntax:
 *   "mov.w @(0x1234:16,er0),r1", "bset #3,@er2", "bra label",
 *   "jsr @@0x10", "mov.l #0x12345678,er0".
 * Each '\1' token of a template is parsed by its kind (a register of the
 * form's table, a number or expression, a branch target) and written into
 * its field; an encoding is accepted only when every field holds its value
 * exactly and cdisasm decodes the bytes again to the same template and
 * values on the processor (CDISASM_H8300_MODE_STRICT: the forms its
 * levels). A number written in the style the form prints ("#4" / "#0x4")
 * comes first, then the shortest encoding, then on equal length the smaller
 * bytes (unused bits clear, as h8300-elf-as emits them).
 *   - An operand size ":2", ":3", ":8", ":16", ":24", ":32" may be left
 *     out: the shortest form that holds the value is taken.
 *   - Branch targets are absolute (numbers, labels, "." or "$" for the
 *     instruction address: ".+4" is the instruction address + 4, as in
 *     gas); objdump's ".+N (0xADDR)" is taken by its address.
 *   - On "h8300" the address registers are written as objdump prints them
 *     for that machine ("@r0", "@r1+"); "er0" is accepted too.
 * Code and data are big-endian. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_H8300

#include <cdisasm/cdisasm_h8300.h>

#define XH_TEXT 256

#define XH_CAND 64

typedef struct xh_token {
    uint32_t field;
    uint32_t cand[XH_CAND]; /* every field value with this text (registers, number tables) */
    uint32_t ncand;
    int64_t value; /* number value / target */
    bool unresolved;
} xh_token;

static void xh_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

/* lower case, no blanks except one between the mnemonic and the operands */
static int xh_normalize(const char *word, const char *text, char *out, size_t capacity)
{
    size_t n = 0;
    const char *p;
    for (p = word; *p; ++p) {
        if (n + 2 >= capacity) return 0;
        out[n++] = (char)tolower((unsigned char)*p);
    }
    p = text;
    while (*p && isspace((unsigned char)*p)) ++p;
    if (*p) out[n++] = ' ';
    for (; *p; ++p) {
        if (isspace((unsigned char)*p)) continue;
        if (n + 2 >= capacity) return 0;
        out[n++] = (char)tolower((unsigned char)*p);
    }
    out[n] = 0;
    return 1;
}

static const char *xh_table_text(const cdisasm_h8300_opspec *s, int h8300_names, uint32_t f)
{
    uint16_t t = h8300_names ? s->table3 : s->table, n = h8300_names ? s->table3_size : s->table_size;
    return f < n ? cdisasm_h8300_table_entry((uint32_t)t + f) : NULL;
}

/* register text -> field (primary names first, then the other machine's) */
static void xh_add_candidate(xh_token *tok, uint32_t f)
{
    uint32_t i;
    for (i = 0; i < tok->ncand; ++i)
        if (tok->cand[i] == f) return;
    if (tok->ncand < XH_CAND) tok->cand[tok->ncand++] = f;
}

static int xh_register(const cdisasm_h8300_opspec *s, int h8300_names, const char *text, xh_token *tok)
{
    int pass;
    if (!strcmp(text, "sp")) {
        xh_register(s, h8300_names, "er7", tok);
        xh_register(s, h8300_names, "r7", tok);
        return tok->ncand > 0;
    }
    for (pass = 0; pass < 2; ++pass) {
        int names = pass ? !h8300_names : h8300_names;
        uint16_t n = names ? s->table3_size : s->table_size;
        uint32_t f;
        for (f = 0; f < n; ++f) {
            const char *e = xh_table_text(s, names, f);
            if (e && !strcmp(e, text)) xh_add_candidate(tok, f);
        }
    }
    return tok->ncand > 0;
}

/* expression value: 1 ok, 0 empty, -1 not an expression (no error is left behind) */
static int xh_eval(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    int had_error = ctx->error && ctx->error->message[0];
    uint64_t v = 0;
    if (!text[0]) return 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, &v)) {
        /* not an error yet: another template may split the text differently */
        if (ctx->error && !had_error) ctx->error->message[0] = 0;
        ctx->unresolved = saved;
        return -1;
    }
    *unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

static int xh_is_register_name(const char *t)
{
    if (t[0] == 'e' && t[1] == 'r' && t[2] >= '0' && t[2] <= '7' && !t[3]) return 1;
    if ((t[0] == 'r' || t[0] == 'e') && t[1] >= '0' && t[1] <= '7' && (!t[2] || ((t[2] == 'h' || t[2] == 'l') && !t[3] && t[0] == 'r'))) return 1;
    return !strcmp(t, "sp");
}

/* field for a number token's value: 1 ok, 0 does not fit */
static int xh_number_field(const cdisasm_h8300_opspec *s, int64_t v, xh_token *tok)
{
    uint32_t w = cdisasm_h8300_field_width(s), f;
    uint32_t *field = &tok->field;
    if (s->style == CDISASM_H8300_STYLE_TABLE) {
        for (f = 0; f < s->table_size; ++f) {
            const char *e = cdisasm_h8300_table_entry((uint32_t)s->table + f);
            if (e) {
                int64_t x = (int64_t)strtoll(e, NULL, 0);
                if (x == v) xh_add_candidate(tok, f);
            }
        }
        return tok->ncand > 0;
    }
    if (!s->scale) return 0;
    v -= s->add;
    if (v % s->scale) return 0;
    v /= s->scale;
    if (w >= 32u) {
        if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX) return 0;
        return *field = (uint32_t)v, 1;
    }
    if (s->sign) {
        if (v < -(INT64_C(1) << (w - 1u)) || v >= (INT64_C(1) << (w - 1u))) return 0;
    } else if (v < 0 || v >= (INT64_C(1) << w)) {
        return 0;
    }
    return *field = (uint32_t)v & (uint32_t)((UINT64_C(1) << w) - 1u), 1;
}

/* the text of one token: 1 parsed (tok), 0 does not fit this form, -1 error reported */
static int xh_token_parse(xc_context *ctx, const cdisasm_h8300_opspec *s, int h8300_names, char *t, xh_token *tok)
{
    bool unres = false;
    int64_t v = 0;
    int r;
    memset(tok, 0, sizeof(*tok));
    if (!*t) return 0;
    switch (s->kind) {
        case CDISASM_H8300_OP_REG: return xh_register(s, h8300_names, t, tok);
        case CDISASM_H8300_OP_NUMBER:
            if (xh_is_register_name(t)) return 0;
            if ((r = xh_eval(ctx, t, &v, &unres)) <= 0) return r;
            tok->value = v;
            tok->unresolved = unres;
            if (unres) return 1;
            if (!xh_number_field(s, v, tok)) return 0;
            if (!tok->ncand) tok->cand[tok->ncand++] = tok->field;
            return 1;
        case CDISASM_H8300_OP_TARGET: {
            char *paren = strchr(t, '(');
            uint32_t w = cdisasm_h8300_field_width(s);
            int64_t d;
            int64_t want = 0;
            int has_want = 0;
            if (paren && t[0] == '.' && t[strlen(t) - 1] == ')') { /* objdump's ".+N (0xADDR)": the address, and N the displacement */
                char *e = NULL;
                want = (int64_t)strtoll(t + 1, &e, 10);
                has_want = e == paren;
                t[strlen(t) - 1] = 0;
                t = paren + 1;
            } else if (t[0] == '.') {
                t[0] = '$'; /* gas: "." is the instruction address */
            }
            if (xh_is_register_name(t)) return 0;
            if ((r = xh_eval(ctx, t, &v, &unres)) <= 0) return r;
            tok->unresolved = unres;
            if (unres) return 1;
            d = (int64_t)(int32_t)(uint32_t)(v - (int64_t)ctx->pc - s->pc_add);
            if (has_want && d != want) return 0; /* objdump prints the displacement of this form */
            tok->value = (int64_t)(ctx->pc + s->pc_add + (uint64_t)d); /* the target as cdisasm computes it */
            d -= s->add;
            if (!s->scale || d % s->scale) return 0;
            d /= s->scale;
            if (s->sign ? (d < -(INT64_C(1) << (w - 1u)) || d >= (INT64_C(1) << (w - 1u))) : (d < 0 || d >= (INT64_C(1) << w))) return 0;
            tok->field = (uint32_t)d & (uint32_t)((UINT64_C(1) << w) - 1u);
            tok->cand[0] = tok->field;
            tok->ncand = 1;
            return 1;
        }
        default: return 0;
    }
}

/* Splits the operand text by the template (after the mnemonic): tokens[] get the token texts
 * (in buf). Literal size marks ":NN" may be missing from the text. 1 matched, 0 not. */
static int xh_split(const char *tpl, const char *text, char *buf, size_t capacity, char **tokens, uint32_t count, uint32_t alt)
{
    size_t at = 0;
    uint32_t k = 0;
    const char *p = tpl, *q = text;
    while (*p) {
        if (*p == ' ' && *q != ' ') { /* the text has no blanks inside the operands */
            ++p;
            continue;
        }
        if (!*q && k < count && !strcmp(p, "(\1)")) { /* "@@N" without objdump's "(0xN)" */
            tokens[k++] = NULL;
            p += 3;
            continue;
        }
        if (*p != '\1') {
            if (*q == *p) {
                ++p, ++q;
                continue;
            }
            /* an optional operand size ":digits" */
            if (*p == ':' && isdigit((unsigned char)p[1]) && *q != ':') {
                ++p;
                while (isdigit((unsigned char)*p)) ++p;
                continue;
            }
            return 0;
        }
        /* a token: up to the next literal of the template (outside parentheses) */
        {
            const char *lit = p + 1, *end;
            size_t litlen = 0;
            int depth = 0;
            if (k >= count) return 0;
            while (*lit == ' ') ++lit; /* blanks of the template are not in the text */
            while (lit[litlen] && lit[litlen] != '\1') ++litlen;
            if (litlen && lit[0] == ':' && isdigit((unsigned char)lit[1])) {
                /* the size may be missing: the token ends at ':' or at what follows the size */
                size_t s = 1;
                while (isdigit((unsigned char)lit[s])) ++s;
                for (end = q; *end; ++end) {
                    if (*end == '(') ++depth;
                    else if (*end == ')') {
                        if (!depth) break;
                        --depth;
                    }
                    if (!depth && (*end == ':' || (s < litlen && !strncmp(end, lit + s, 1)))) break;
                }
            } else if (!litlen) {
                end = q + strlen(q);
            } else {
                /* the token ends at the (alt-selected: "er-1-er0") occurrence of the next literal outside parentheses */
                uint32_t skip = k < 2 ? (alt >> (2 * k)) & 3u : 0;
                for (end = q; *end; ++end) {
                    if (!depth && !strncmp(end, lit, 1) && end != q) {
                        if (!skip) break;
                        --skip;
                    }
                    if (*end == '(') ++depth;
                    else if (*end == ')' && depth) --depth;
                }
                if (skip) return 0;
            }
            if (end == q || at + (size_t)(end - q) + 1 > capacity) return 0;
            memcpy(buf + at, q, (size_t)(end - q));
            buf[at + (size_t)(end - q)] = 0;
            tokens[k++] = buf + at;
            at += (size_t)(end - q) + 1;
            q = end;
            ++p;
        }
    }
    return !*q && k == count;
}

/* the decoded instruction has this template and these token values */
static int xh_same(const cdisasm_h8300_instruction *in, uint32_t template_id, int h8300_names, const xh_token *toks, uint32_t count)
{
    const cdisasm_h8300_form *f = &cdisasm_h8300_forms()[in->form_id];
    uint32_t i;
    if ((h8300_names ? f->template3_id : f->template_id) != template_id || in->operand_count != count) return 0;
    for (i = 0; i < count; ++i) {
        const cdisasm_h8300_operand *op = &in->operand[i];
        if (op->type == CDISASM_H8300_OP_REG) {
            const cdisasm_h8300_opspec *s = &cdisasm_h8300_opspecs()[f->op[i]];
            const char *want = xh_table_text(s, h8300_names, toks[i].field);
            (void)want;
            if (op->reg != toks[i].field) {
                /* another field value with the same name (an ignored register bit) */
                const char *a = op->text, *b = NULL;
                b = want;
                if (!a || !b || strcmp(a, b)) return 0;
            }
        } else if (op->value != toks[i].value) {
            return 0;
        }
    }
    return 1;
}

/* a plain number literal in the other style than the form prints (objdump "#4" vs "#0x4" forms) */
static int xh_style_ok(const cdisasm_h8300_opspec *s, const char *t)
{
    const char *p = t;
    int hex;
    if (s->kind != CDISASM_H8300_OP_NUMBER || s->style == CDISASM_H8300_STYLE_TABLE) return 1;
    if (*p == '-') ++p;
    hex = p[0] == '0' && p[1] == 'x';
    if (hex) {
        for (p += 2; *p; ++p)
            if (!isxdigit((unsigned char)*p)) return 1;
    } else {
        if (!*p) return 1;
        for (; *p; ++p)
            if (!isdigit((unsigned char)*p)) return 1;
    }
    return hex == (s->style == CDISASM_H8300_STYLE_HEX);
}

/* tries the candidate field values of tokens i.. (overlapping fields must agree): 1 bytes found */
static int xh_search(xc_context *ctx, const cdisasm_h8300_form *form, uint32_t tid, int h8300_names, char **tokens, xh_token *toks, uint32_t i,
                     uint8_t *bytes, uint32_t *budget)
{
    const cdisasm_h8300_opspec *specs = cdisasm_h8300_opspecs();
    cdisasm_h8300_instruction in;
    uint32_t c, k;
    if (i < form->operand_count) {
        if (!tokens[i]) return xh_search(ctx, form, tid, h8300_names, tokens, toks, i + 1, bytes, budget);
        for (c = 0; c < toks[i].ncand; ++c) {
            toks[i].field = toks[i].cand[c];
            if (xh_search(ctx, form, tid, h8300_names, tokens, toks, i + 1, bytes, budget)) return 1;
            if (!*budget) return 0;
        }
        return 0;
    }
    if (!*budget) return 0;
    --*budget;
    memcpy(bytes, form->match, form->length);
    for (k = 0; k < form->operand_count; ++k)
        if (tokens[k]) cdisasm_h8300_field_put(&specs[form->op[k]], bytes, toks[k].field);
    for (k = 0; k < form->operand_count; ++k) /* a later field overwrote shared bits of an earlier one */
        if (tokens[k] && cdisasm_h8300_field_get(&specs[form->op[k]], bytes) != toks[k].field) return 0;
    if (cdisasm_h8300_decode(ctx->processor, CDISASM_H8300_MODE_STRICT, bytes, form->length, ctx->pc, NULL, &in) != form->length) return 0;
    for (k = 0; k < form->operand_count; ++k)
        if (!tokens[k]) toks[k].value = in.operand[k].value, toks[k].field = in.operand[k].field;
    return xh_same(&in, tid, h8300_names, toks, form->operand_count);
}

int xc_encode_h8300(xc_context *ctx, const char *word, const char *text)
{
    char line[XH_TEXT], name[32], buf[XH_TEXT], tbuf[XH_TEXT];
    const cdisasm_h8300_form *forms = cdisasm_h8300_forms();
    uint32_t nforms = cdisasm_h8300_form_count(), lo = 0, hi = cdisasm_h8300_name_count(), f, level = cdisasm_h8300_cpu_level(ctx->processor);
    int h8300_names = (ctx->processor & 0xFFFFu) == 0u, level_rejected = 0, matched = 0;
    uint32_t best_len = 0, unres_len = 0;
    int best_style = 0;
    uint8_t best[CDISASM_H8300_MAX_LENGTH], unres_bytes[CDISASM_H8300_MAX_LENGTH];
    const char *ops;
    size_t n;
    ctx->size = 0;
    ctx->catalog_verified = true;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "H8/300 instruction at an odd address");
    if (!xh_normalize(word, text, line, sizeof(line))) return xc_error(ctx, "H8/300 statement too long");
    ops = strchr(line, ' ');
    n = ops ? (size_t)(ops - line) : strlen(line);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown H8/300 mnemonic '%s'", line);
    memcpy(name, line, n);
    name[n] = 0;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_h8300_name(mid), name);
        if (!c) {
            lo = mid;
            break;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= cdisasm_h8300_name_count() || strcmp(cdisasm_h8300_name(lo), name)) return xc_error(ctx, "unknown H8/300 mnemonic '%s'", name);
    for (f = 0; f < nforms; ++f) {
        const cdisasm_h8300_form *form = &forms[f];
        uint32_t tid = h8300_names ? form->template3_id : form->template_id, i;
        const char *tpl = cdisasm_h8300_template(tid);
        char *tokens[CDISASM_H8300_MAX_OPERANDS];
        xh_token toks[CDISASM_H8300_MAX_OPERANDS];
        uint8_t bytes[CDISASM_H8300_MAX_LENGTH];
        uint32_t budget, alt;
        int ok = 0, unres = 0, style = 1;
        if (form->name_id != lo || !tpl) continue;
        for (alt = 0; alt < 16 && !ok; ++alt) {
          if (!xh_split(tpl + n, line + n, buf, sizeof(buf), tokens, form->operand_count, alt)) continue;
          ok = 1, unres = 0, style = 1;
          for (i = 0; i < form->operand_count && ok; ++i) {
            int r;
            if (!tokens[i]) { /* an omitted "(address)" repeat: the other token writes the field */
                memset(&toks[i], 0, sizeof(toks[i]));
                continue;
            }
            xh_copy(tbuf, sizeof(tbuf), tokens[i]);
            r = xh_token_parse(ctx, &cdisasm_h8300_opspecs()[form->op[i]], h8300_names, tbuf, &toks[i]);
            if (r <= 0) ok = 0; /* an expression error means the text is split wrongly for this template */
            if (toks[i].unresolved) unres = 1;
            if (ok && !xh_style_ok(&cdisasm_h8300_opspecs()[form->op[i]], tokens[i])) style = 0;
          }
        }
        if (!ok) continue;
        matched = 1;
        if (form->level > level) {
            level_rejected = 1;
            continue;
        }
        if (unres) {
            /* not known yet: only the length matters in this pass; take the longest candidate */
            if (form->length > unres_len) {
                memcpy(unres_bytes, form->match, form->length);
                unres_len = form->length;
            }
            continue;
        }
        /* a canonical form before an alternative encoding, a number written as objdump prints this
         * form (hex / decimal) first, then the shortest */
        if (!(form->flags & CDISASM_H8300_FLAG_ALTERNATIVE)) style += 2;
        if (best_len && (style < best_style || (style == best_style && form->length > best_len))) continue;
        budget = 4096;
        if (!xh_search(ctx, form, tid, h8300_names, tokens, toks, 0, bytes, &budget)) continue;
        /* equal length: the encoding with the unused bits clear (smaller bytes), as h8300-elf-as */
        if (best_len && style == best_style && form->length == best_len && memcmp(bytes, best, best_len) >= 0) continue;
        memcpy(best, bytes, form->length);
        best_len = form->length;
        best_style = style;
    }
    if (!best_len && unres_len) {
        if (ctx->final) return xc_error(ctx, "undefined symbol in H8/300 operand");
        memcpy(best, unres_bytes, unres_len);
        best_len = unres_len;
    }
    if (!best_len) {
        if (level_rejected) return xc_error(ctx, "%s: not available on %s", name, cdisasm_h8300_cpu_name(ctx->processor));
        return xc_error(ctx, matched ? "%s: operand out of range" : "%s: invalid operands", name);
    }
    memcpy(ctx->bytes, best, best_len);
    ctx->size = best_len;
    return 1;
}

int xc_h8300_processor_valid(xc_context *ctx)
{
    if (!cdisasm_h8300_cpu_name(ctx->processor)) return xc_error(ctx, "unknown H8/300 processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode) return xc_error(ctx, "H8/300 mode must be 0");
    return 1;
}

#else

/* tries the candidate field values of tokens i.. (overlapping fields must agree): 1 bytes found */
static int xh_search(xc_context *ctx, const cdisasm_h8300_form *form, uint32_t tid, int h8300_names, char **tokens, xh_token *toks, uint32_t i,
                     uint8_t *bytes, uint32_t *budget)
{
    const cdisasm_h8300_opspec *specs = cdisasm_h8300_opspecs();
    cdisasm_h8300_instruction in;
    uint32_t c, k;
    if (i < form->operand_count) {
        if (!tokens[i]) return xh_search(ctx, form, tid, h8300_names, tokens, toks, i + 1, bytes, budget);
        for (c = 0; c < toks[i].ncand; ++c) {
            toks[i].field = toks[i].cand[c];
            if (xh_search(ctx, form, tid, h8300_names, tokens, toks, i + 1, bytes, budget)) return 1;
            if (!*budget) return 0;
        }
        return 0;
    }
    if (!*budget) return 0;
    --*budget;
    memcpy(bytes, form->match, form->length);
    for (k = 0; k < form->operand_count; ++k)
        if (tokens[k]) cdisasm_h8300_field_put(&specs[form->op[k]], bytes, toks[k].field);
    for (k = 0; k < form->operand_count; ++k) /* a later field overwrote shared bits of an earlier one */
        if (tokens[k] && cdisasm_h8300_field_get(&specs[form->op[k]], bytes) != toks[k].field) return 0;
    if (cdisasm_h8300_decode(ctx->processor, CDISASM_H8300_MODE_STRICT, bytes, form->length, ctx->pc, NULL, &in) != form->length) return 0;
    for (k = 0; k < form->operand_count; ++k)
        if (!tokens[k]) toks[k].value = in.operand[k].value, toks[k].field = in.operand[k].field;
    return xh_same(&in, tid, h8300_names, toks, form->operand_count);
}

int xc_encode_h8300(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "H8/300 support is disabled in this xxasm build");
}

int xc_h8300_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "H8/300 support is disabled in this xxasm build");
}

#endif
