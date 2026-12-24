/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* HP PA-RISC encoder (PA-RISC 1.0, 1.1, 2.0 and 2.0W).
 *
 * No table of its own: the statement is matched against the text
 * templates of cdisasm's PA-RISC forms (cdisasm_hppa_forms()), in table
 * order. A template is literal text (the mnemonic and its fixed
 * completers, punctuation) and tokens (registers, numbers, branch
 * targets, completer tables); white space is not significant. Each token's
 * value is written into the form's bits with cdisasm_hppa_token_insert(),
 * which refuses values the bits cannot hold exactly, and the word is
 * accepted only when cdisasm decodes it again as that form (or as an alias
 * the form's bits also match) with every token's value, on the selected
 * level (CDISASM_HPPA_MODE_STRICT_LEVEL). Words are stored big-endian.
 *
 * Syntax is what cdisasm prints with CDISASM_HPPA_FORMAT_HEX_PREFIX, with or
 * without FORMAT_PERCENT (GNU as register syntax) or FORMAT_NUMERIC:
 * "ldw -0x4(%sp),%rp", "add,l,tr r1,rp,r3", "cmpb,=,n r1,rp,0x18",
 * "ldil L%0x12345000,r1", "fmpyadd,sgl %fr16R,%fr17,%fr18,%fr19,%fr20".
 * Numbers are expressions (decimal unless 0x...); GNU objdump's text has
 * hexadecimal numbers without the prefix, which this backend does not
 * read. A branch target is the target address, as disassemblers print it
 * (a number, a label, "$+N" or ".+N"). addil's implied r1 may be left
 * out. The 16-bit displacements of PA-RISC 2.0 are accepted on every
 * level, as GNU objdump prints them (GNU as allows 14 bits on narrow
 * levels). "L%" keeps the left 21 bits of a value
 * and "R%" the right 11, as in GNU as. ".level 1.0", ".level 1.1",
 * ".level 2.0" and ".level 2.0w" select the PA-RISC level. As GNU as
 * does, permh writes its source register into both register fields. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_HPPA

#include <cdisasm/cdisasm_hppa.h>

#define XH_TEXT 256

typedef struct xh_match {
    xc_context *ctx;
    const cdisasm_hppa_token *tokens;
    uint32_t count;
    int64_t value[CDISASM_HPPA_MAX_FIELDS];
    bool unresolved[CDISASM_HPPA_MAX_FIELDS];
    uint8_t token[CDISASM_HPPA_MAX_FIELDS];
    bool implied_tail; /* a trailing implied register may be left out */
} xh_match;

static int xh_lower(int c)
{
    return tolower((unsigned char)c);
}

static int xh_name_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

/* Copies text without white space. */
static void xh_compact(char *out, size_t capacity, const char *text)
{
    size_t n = 0;
    for (; *text && n + 1 < capacity; ++text)
        if (!isspace((unsigned char)*text)) out[n++] = *text;
    out[n] = 0;
}

/* Case-insensitive prefix: returns the characters of s used for the
 * (compacted) literal, -1 when it does not match. */
static int xh_prefix(const char *s, const char *literal)
{
    int n = 0;
    for (; *literal; ++literal) {
        if (isspace((unsigned char)*literal)) continue;
        if (xh_lower(s[n]) != xh_lower(*literal)) return -1;
        ++n;
    }
    return n;
}

/* Register name at p; returns its length (0 when none) and the cdisasm value. */
static size_t xh_register(const char *p, uint32_t kind, int64_t *value)
{
    static const struct {
        const char *name;
        uint8_t reg;
    } gpr[] = {{"rp", 2}, {"dp", 27}, {"sp", 30}, {"ret0", 28}, {"ret1", 29}, {"arg0", 26}, {"arg1", 25}, {"arg2", 24}, {"arg3", 23}, {"mrp", 31}};
    static const char *const cr[32] = {"rctr", NULL,    NULL,  NULL,   NULL,  NULL,   NULL,  NULL,  "pidr1", "pidr2", "ccr", "sar", "pidr3", "pidr4", "iva",  "eiem",
                                       "itmr", "pcsq", "pcoq", "iir", "isr", "ior", "ipsw", "eirr", "tr0",  "tr1",   "tr2", "tr3", "tr4",   "tr5",   "tr6",  "tr7"};
    char name[16];
    size_t n = 0, skip = 0, i;
    unsigned long v;
    char *end;
    if (*p == '%') skip = 1;
    while (xh_name_char(p[skip + n]) && n + 1 < sizeof(name)) {
        name[n] = (char)xh_lower(p[skip + n]);
        ++n;
    }
    name[n] = 0;
    if (!n || xh_name_char(p[skip + n])) return 0;
    switch (kind) {
        case CDISASM_HPPA_TOKEN_GPR:
            for (i = 0; i < sizeof(gpr) / sizeof(gpr[0]); ++i)
                if (!strcmp(name, gpr[i].name)) return *value = gpr[i].reg, skip + n;
            if (name[0] == 'r' && isdigit((unsigned char)name[1])) {
                v = strtoul(name + 1, &end, 10);
                if (!*end && v < 32 && !(name[1] == '0' && name[2])) return *value = (int64_t)v, skip + n;
            }
            return 0;
        case CDISASM_HPPA_TOKEN_FPR:
        case CDISASM_HPPA_TOKEN_FPR_HALF:
        case CDISASM_HPPA_TOKEN_FPR_X:
            if (!strncmp(name, "fpe", 3) && name[3] >= '1' && name[3] <= '7' && !name[4]) return *value = name[3] - '0', skip + n;
            if (name[0] == 'f' && name[1] == 'r' && isdigit((unsigned char)name[2])) {
                v = strtoul(name + 2, &end, 10);
                if (v >= 32 || (name[2] == '0' && end > name + 3)) return 0;
                if (!*end) return *value = (int64_t)(v * 2u), skip + n;
                if ((end[0] == 'l' || end[0] == 'r') && !end[1]) return *value = (int64_t)(v * 2u + (end[0] == 'r')), skip + n;
            }
            return 0;
        case CDISASM_HPPA_TOKEN_SR:
        case CDISASM_HPPA_TOKEN_SR_OPT:
            if (name[0] == 's' && name[1] == 'r' && name[2] >= '0' && name[2] <= '7' && !name[3]) return *value = name[2] - '0', skip + n;
            return 0;
        case CDISASM_HPPA_TOKEN_CR:
            for (i = 0; i < 32; ++i)
                if (cr[i] && !strcmp(name, cr[i])) return *value = (int64_t)i, skip + n;
            if (name[0] == 'c' && name[1] == 'r' && isdigit((unsigned char)name[2])) {
                v = strtoul(name + 2, &end, 10);
                if (!*end && v < 32 && !(name[2] == '0' && name[3])) return *value = (int64_t)v, skip + n;
            }
            return 0;
        default: return 0;
    }
}

/* Evaluates an expression without leaving an error behind (the matcher
 * backtracks): 1 ok, 0 not an expression. "R%x" keeps the right 11 bits,
 * "L%x" the left 21. */
static int xh_eval(xh_match *m, const char *text, int64_t *value, bool *unresolved)
{
    xc_context *ctx = m->ctx;
    char saved_message = ctx->error ? ctx->error->message[0] : 1;
    size_t saved_line = ctx->error ? ctx->error->line : 0;
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    int select = 0, ok;
    if ((text[0] == 'R' || text[0] == 'r') && text[1] == '%') select = 1, text += 2;
    else if ((text[0] == 'L' || text[0] == 'l') && text[1] == '%') select = 2, text += 2;
    if (!*text || *text == '%') return 0;
    {
        /* GNU as's location counter "." is xxasm's "$" */
        char copy[XH_TEXT];
        size_t i;
        snprintf(copy, sizeof(copy), "%s", text);
        for (i = 0; copy[i]; ++i)
            if (copy[i] == '.' && (i == 0 || !xh_name_char(copy[i - 1])) && !xh_name_char(copy[i + 1]) && copy[i + 1] != '.') copy[i] = '$';
        ctx->unresolved = false;
        ok = xc_eval(ctx, copy, &v);
    }
    *unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    if (!ok) {
        if (ctx->error && !saved_message) {
            ctx->error->message[0] = 0;
            ctx->error->line = saved_line;
        }
        ctx->unresolved = saved;
        return 0;
    }
    if (select == 1) v &= 0x7FFu;
    else if (select == 2) v &= ~(uint64_t)0x7FFu;
    *value = (int64_t)v;
    return 1;
}

static int xh_run(xh_match *m, const uint8_t *t, const char *p);

/* Number token: the expression ends where the template's next literal
 * text matches (each place tried, shortest first) or at the end. */
static int xh_number(xh_match *m, const uint8_t *t, const char *p, uint32_t k)
{
    char expr[XH_TEXT];
    const uint8_t *next = t;
    size_t len, total = strlen(p);
    while (*next && *next != CDISASM_HPPA_TEMPLATE_TOKEN && isspace(*next)) ++next;
    for (len = 1; len <= total; ++len) {
        int64_t v = 0;
        bool unresolved = false;
        if (len >= sizeof(expr)) break;
        if (!*next) {
            if (len != total) continue;
        } else if (*next != CDISASM_HPPA_TEMPLATE_TOKEN) {
            if (len == total || xh_lower(p[len]) != xh_lower(*next)) continue;
        }
        memcpy(expr, p, len);
        expr[len] = 0;
        if (!xh_eval(m, expr, &v, &unresolved)) continue;
        m->value[k] = v;
        m->unresolved[k] = unresolved;
        if (xh_run(m, t, p + len)) return 1;
    }
    return 0;
}

static int xh_run(xh_match *m, const uint8_t *t, const char *p)
{
    for (;;) {
        const cdisasm_hppa_token *tok;
        uint32_t k;
        if (!*t) return *p == 0;
        /* addil's implied r1 may be left out, as GNU as writes it: "addil L%x,%r5" */
        if (!*p && m->implied_tail && t[0] == ',' && t[1] == CDISASM_HPPA_TEMPLATE_TOKEN && !t[3] && !m->tokens[t[2]].segment_count) {
            m->token[m->count] = t[2];
            m->unresolved[m->count] = false;
            m->value[m->count++] = m->tokens[t[2]].bias;
            return 1;
        }
        if (*t != CDISASM_HPPA_TEMPLATE_TOKEN) {
            if (isspace(*t)) {
                ++t;
                continue;
            }
            if (xh_lower(*p) != xh_lower(*t)) return 0;
            ++t, ++p;
            continue;
        }
        if (m->count >= CDISASM_HPPA_MAX_FIELDS) return 0;
        k = m->count++;
        m->token[k] = t[1];
        tok = &m->tokens[t[1]];
        t += 2;
        m->unresolved[k] = false;
        switch (tok->kind) {
            case CDISASM_HPPA_TOKEN_TABLE: {
                uint32_t size = cdisasm_hppa_table_size(tok->table), i, best;
                int used[64];
                bool tried[64];
                memset(tried, 0, sizeof(tried));
                for (i = 0; i < size && i < 64; ++i) {
                    const char *e = cdisasm_hppa_table_entry(tok->table, i);
                    used[i] = e ? xh_prefix(p, e) : -1;
                }
                /* longest text first, the lowest index among equal texts */
                for (;;) {
                    int len = -1;
                    best = size;
                    for (i = 0; i < size && i < 64; ++i)
                        if (!tried[i] && used[i] > len) len = used[i], best = i;
                    if (best == size) break;
                    tried[best] = true;
                    m->value[k] = (int64_t)best;
                    m->count = k + 1;
                    if (xh_run(m, t, p + len)) return 1;
                }
                break;
            }
            case CDISASM_HPPA_TOKEN_GPR:
            case CDISASM_HPPA_TOKEN_FPR:
            case CDISASM_HPPA_TOKEN_FPR_HALF:
            case CDISASM_HPPA_TOKEN_FPR_X:
            case CDISASM_HPPA_TOKEN_SR:
            case CDISASM_HPPA_TOKEN_CR: {
                int64_t v = 0;
                size_t n = xh_register(p, tok->kind, &v);
                if (!n) break;
                m->value[k] = v;
                if (xh_run(m, t, p + n)) return 1;
                break;
            }
            case CDISASM_HPPA_TOKEN_SR_OPT: {
                int64_t v = 0;
                size_t n = xh_register(p, CDISASM_HPPA_TOKEN_SR, &v);
                if (n && p[n] == ',') {
                    m->value[k] = v;
                    if (xh_run(m, t, p + n + 1)) return 1;
                    m->count = k + 1;
                }
                m->value[k] = 0;
                if (xh_run(m, t, p)) return 1;
                break;
            }
            default:
                if (xh_number(m, t, p, k)) return 1;
                break;
        }
        m->count = k;
        return 0;
    }
}

static int xh_level_directive(xc_context *ctx, const char *text)
{
    static const char *const names[CDISASM_HPPA_CPU_COUNT] = {"1.0", "1.1", "2.0", "2.0w"};
    char t[16];
    uint32_t i;
    xh_compact(t, sizeof(t), text);
    for (i = 0; i < CDISASM_HPPA_CPU_COUNT; ++i) {
        if (!strcmp(t, names[i]) || (i == 3 && !strcmp(t, "2.0W"))) {
            ctx->processor = CDISASM_CPU_GROUP_HPPA | i;
            return 1;
        }
    }
    return xc_error(ctx, ".level requires 1.0, 1.1, 2.0 or 2.0w");
}

/* Fills the word of a form from the matched values; 0 when a value does not fit. */
static int xh_build(xc_context *ctx, uint32_t id, xh_match *m, uint32_t *out, const char **why)
{
    const cdisasm_hppa_form *form = &cdisasm_hppa_forms()[id];
    uint64_t address = ctx->pc + ctx->size;
    int wide = cdisasm_hppa_cpu_is_wide(ctx->processor);
    uint32_t word = form->match, k;
    bool pending = false;
    for (k = 0; k < m->count; ++k) {
        const cdisasm_hppa_token *tok = &m->tokens[m->token[k]];
        int64_t v = m->value[k];
        if (m->unresolved[k]) {
            if (ctx->final) {
                *why = "undefined symbol";
                return 0;
            }
            pending = true;
            continue;
        }
        if (tok->kind == CDISASM_HPPA_TOKEN_REL) {
            v = (int64_t)((uint64_t)v - (address + 8u));
            if (!wide) v = (int64_t)(int32_t)(uint32_t)v;
        } else if (tok->kind == CDISASM_HPPA_TOKEN_SHEX && tok->is_signed && tok->segment_count) {
            /* a 32-bit field (ldil/addil L%): 0x80000000-0xffffffff are the negative values */
            uint32_t bits = 0, i;
            for (i = 0; i < tok->segment_count; ++i) bits += tok->segment[i].width;
            if (bits + tok->scale == 32 && v >= INT64_C(0x80000000) && v <= INT64_C(0xFFFFFFFF)) v -= INT64_C(0x100000000);
        }
        m->value[k] = v;
        if (!cdisasm_hppa_token_insert(tok, v, &word)) {
            *why = tok->kind == CDISASM_HPPA_TOKEN_REL ? "branch target out of range or not a multiple of 4" : "operand out of range";
            return 0;
        }
    }
    /* permh: GNU as writes the source register into both register fields
     * (the decoder reads the first) */
    if (!strcmp(cdisasm_hppa_name(form->name_id), "permh")) word = (word & ~UINT32_C(0x001F0000)) | (((word >> 21) & 31u) << 16);
    if ((word & form->mask) != form->match) {
        *why = "operands conflict with the form";
        return 0;
    }
    if (pending) {
        *out = word;
        return 2;
    }
    for (k = 0; k < m->count; ++k)
        if (cdisasm_hppa_token_value(&m->tokens[m->token[k]], word) != m->value[k]) {
            *why = "operands conflict with each other";
            return 0;
        }
    *out = word;
    return 1;
}

/* bits that the form's match or one of its tokens reads */
static uint32_t xh_cover(const cdisasm_hppa_form *form)
{
    const uint8_t *t = cdisasm_hppa_templates() + form->text;
    uint32_t cover = form->mask;
    for (; *t; ++t)
        if (*t == CDISASM_HPPA_TEMPLATE_TOKEN) cover |= cdisasm_hppa_token_mask(&cdisasm_hppa_tokens()[*++t]);
    return cover;
}

/* The word must decode as the form, on the selected level: 1. When an
 * earlier, more specific form takes it, bits the form does not read are
 * set so that it does not (GNU objdump picks such forms by bits outside the
 * operands, for example fcnv against fcnvff). 2: the word is the form's,
 * but decodes as an earlier alias of the same bits (used only when no form
 * gives an exact word). */
static int xh_verify(xc_context *ctx, uint32_t id, uint32_t *word, uint64_t address, const char **why)
{
    const cdisasm_hppa_form *forms = cdisasm_hppa_forms();
    uint32_t free_bits = ~xh_cover(&forms[id]), tries;
    cdisasm_hppa_instruction in;
    for (tries = 0; tries < 8; ++tries) {
        uint32_t w = *word, other, bits;
        uint8_t code[4] = {(uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w};
        if (cdisasm_hppa_find_form(w) == id) {
            if (cdisasm_hppa_decode(ctx->processor, CDISASM_HPPA_MODE_STRICT_LEVEL, code, 4, address, NULL, &in) == 4) return 1;
            if (cdisasm_hppa_decode(ctx->processor, 0, code, 4, address, NULL, &in) == 4)
                *why = in.level == CDISASM_HPPA_LEVEL_20 ? "requires PA-RISC 2.0" : "requires PA-RISC 1.1";
            else
                *why = "reserved encoding";
            return 0;
        }
        other = cdisasm_hppa_find_form(w);
        if (other == 0xFFFFFFFFu || other > id) break;
        bits = forms[other].mask & free_bits;
        if (!bits) {
            /* no bit to spare: the earlier form is GNU objdump's name for
             * these same bits (nop for "or r0,r0,r0", copy, ...) */
            if ((w & forms[id].mask) != forms[id].match) break;
            if (cdisasm_hppa_decode(ctx->processor, CDISASM_HPPA_MODE_STRICT_LEVEL, code, 4, address, NULL, &in) == 4) return 2;
            *why = "not available on the selected PA-RISC level";
            return 0;
        }
        *word = w ^ (bits & (0u - bits)); /* the lowest such bit */
    }
    *why = "decodes as another instruction";
    return 0;
}

int xc_encode_hppa(xc_context *ctx, const char *word, const char *text)
{
    char line[XH_TEXT], base[16];
    const cdisasm_hppa_form *forms = cdisasm_hppa_forms();
    const uint8_t *templates = cdisasm_hppa_templates();
    uint32_t id, count = cdisasm_hppa_form_count();
    uint64_t address = ctx->pc;
    const char *why = NULL;
    size_t n = 0;
    bool known = false, have_alias = false;
    uint32_t alias_word = 0;
    ctx->size = 0;
    if (xc_equal(word, ".level")) return xh_level_directive(ctx, text);
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "PA-RISC instruction at an address that is not a multiple of 4");
    if (strlen(word) + strlen(text) + 2 >= sizeof(line)) return xc_error(ctx, "PA-RISC statement too long");
    {
        char joined[XH_TEXT];
        size_t w = strlen(word), l = strlen(text); /* w + l + 2 <= sizeof(line) == sizeof(joined), checked above */
        memcpy(joined, word, w);
        joined[w] = ' ';
        memcpy(joined + w + 1, text, l + 1);
        xh_compact(line, sizeof(line), joined);
    }
    while (isalnum((unsigned char)word[n]) && n + 1 < sizeof(base)) {
        base[n] = (char)xh_lower(word[n]);
        ++n;
    }
    base[n] = 0;
    ctx->catalog_verified = true;
    for (id = 0; id < count; ++id) {
        const cdisasm_hppa_form *form = &forms[id];
        xh_match m;
        uint32_t w = 0;
        int built;
        const char *bad = NULL;
        if (strcmp(cdisasm_hppa_name(form->name_id), base)) continue;
        known = true;
        if (form->form_flags & CDISASM_HPPA_FORM_QUIRK) continue; /* a placeholder text: no meaning to assemble */
        memset(&m, 0, sizeof(m));
        m.ctx = ctx;
        m.tokens = cdisasm_hppa_tokens();
        m.implied_tail = !strcmp(base, "addil");
        {
            const uint8_t *t = templates + form->text;
            /* "L%" before a token: left 21 bits (ldil/addil) */
            const uint8_t *l = t;
            for (; *l; ++l) {
                if (*l == CDISASM_HPPA_TEMPLATE_TOKEN) {
                    ++l;
                    continue;
                }
                if (l[0] == 'L' && l[1] == '%' && l[2] == CDISASM_HPPA_TEMPLATE_TOKEN) break;
            }
            if (!xh_run(&m, t, line)) continue;
            if (*l) {
                uint32_t k = 0;
                const uint8_t *q;
                for (q = t; q < l; ++q)
                    if (*q == CDISASM_HPPA_TEMPLATE_TOKEN) ++k, ++q;
                if (k < m.count && !m.unresolved[k]) m.value[k] = (int64_t)((uint64_t)m.value[k] & ~(uint64_t)0x7FFu);
            }
        }
        built = xh_build(ctx, id, &m, &w, &bad);
        if (!built) {
            if (!why) why = bad;
            continue;
        }
        if (built == 1) {
            int verified = xh_verify(ctx, id, &w, address, &bad);
            if (!verified) {
                if (!why) why = bad;
                continue;
            }
            if (verified == 2) {
                if (!have_alias) have_alias = true, alias_word = w;
                continue;
            }
        }
        ctx->bytes[0] = (uint8_t)(w >> 24), ctx->bytes[1] = (uint8_t)(w >> 16), ctx->bytes[2] = (uint8_t)(w >> 8), ctx->bytes[3] = (uint8_t)w;
        ctx->size = 4;
        return 1;
    }
    if (have_alias) {
        ctx->bytes[0] = (uint8_t)(alias_word >> 24), ctx->bytes[1] = (uint8_t)(alias_word >> 16), ctx->bytes[2] = (uint8_t)(alias_word >> 8),
        ctx->bytes[3] = (uint8_t)alias_word;
        ctx->size = 4;
        return 1;
    }
    if (!known) return xc_error(ctx, "unknown PA-RISC mnemonic '%s'", word);
    if (why) return xc_error(ctx, "%s: %s", word, why);
    return xc_error(ctx, "%s: invalid operands", word);
}

int xc_hppa_processor_valid(xc_context *ctx)
{
    if (!cdisasm_hppa_cpu_name(ctx->processor)) return xc_error(ctx, "unknown PA-RISC processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_hppa(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "PA-RISC support is disabled in this xxasm build");
}

int xc_hppa_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "PA-RISC support is disabled in this xxasm build");
}

#endif
