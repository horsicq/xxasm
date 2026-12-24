/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* SuperH encoder (SH-1 .. SH-4A, SH-2A, SH-DSP; both byte orders).
 *
 * No catalog of its own: the encoder matches the source text against the
 * templates of cdisasm's SuperH form table (cdisasm_sh_forms(), the text
 * GNU objdump prints), writes each operand into the form's bit segments,
 * and accepts an encoding only when every field holds its operand exactly
 * and cdisasm decodes the bytes again, on the selected processor, to the
 * same form with the same text.
 *
 * Syntax is objdump's: "mov.l @(4,r5),r1", "mov.l @r15+,r14",
 * "fmov.d @(0,r0),dr0", "movi20 #86016,r1", "padd a1,m1,a0g movx.w @r4,x0
 * movy.w @r6,y0". Spaces around ',', '(', ')', '@', '+' and '-' are free;
 * mnemonics and register names are not case-sensitive. PC-relative
 * operands (bra, bsr, bt, bf, bt.s, bf.s, mov.w/mov.l from memory, mova,
 * ldrs, ldre) are the target address, as objdump prints it ("bra 0x1004",
 * "mov.l 0x108,r1"); an expression with a label, "$" or "." (the address
 * of the instruction) works the same way.
 * The " ! datum" comment objdump appends to PC-relative loads is a comment
 * ('!' starts one). 8-bit signed immediates also take their unsigned bit
 * pattern (mov #255,r1 is mov #-1,r1), as GNU as does. In X/Y data moves
 * "nopx" and "nopy" may be written or left out. Not supported: GNU as's
 * "@(disp,pc)" operands, its macros and its relaxation. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#if XXASM_ENABLE_SH

#include <cdisasm/cdisasm_sh.h>

#define XS_TEXT 256
#define XS_SKIP (CDISASM_SH_FORM_QUIRK | CDISASM_SH_FORM_PREFIX32 | CDISASM_SH_FORM_PARALLEL)

typedef struct xs_state {
    xc_context *ctx;
    const cdisasm_sh_form *form;
    uint32_t form_id;
    uint32_t value[CDISASM_SH_MAX_OPERANDS]; /* field values, per operand */
    bool unresolved;
    bool prefix; /* the template may match a prefix of the input (parallel ALU part) */
    const char *rest; /* prefix mode: the input after the match */
    int (*accept)(struct xs_state *);
    void *user;
    const char *why;
} xs_state;

static int xs_nicmp(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i) {
        int x = tolower((unsigned char)a[i]), y = tolower((unsigned char)b[i]);
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}

static uint32_t xs_cpu(const xc_context *ctx)
{
    return ctx->processor & 0xFFFFu;
}

static bool xs_ident(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

static const char *xs_space(const char *s)
{
    while (*s && isspace((unsigned char)*s)) ++s;
    return s;
}

static uint32_t xs_width(const cdisasm_sh_operand_spec *spec)
{
    uint32_t w = 0, i;
    for (i = 0; i < spec->segment_count && i < CDISASM_SH_MAX_SEGMENTS; ++i) w += spec->segment[i].width;
    return w;
}

/* writes value into the spec's segments (most significant segment first) */
static uint32_t xs_put(uint32_t word, const cdisasm_sh_operand_spec *spec, uint32_t value)
{
    uint32_t i = spec->segment_count < CDISASM_SH_MAX_SEGMENTS ? spec->segment_count : CDISASM_SH_MAX_SEGMENTS;
    while (i-- > 0) {
        const cdisasm_sh_segment *s = &spec->segment[i];
        uint32_t m = s->width >= 32 ? 0xFFFFFFFFu : (UINT32_C(1) << s->width) - 1u;
        word = (word & ~(m << s->pos)) | ((value & m) << s->pos);
        value = s->width >= 32 ? 0 : value >> s->width;
    }
    return word;
}

/* numeric operand value -> field value; 0 when the field cannot hold it */
static int xs_number(const xc_context *ctx, const cdisasm_sh_operand_spec *spec, int64_t v, uint32_t *field)
{
    uint32_t w = xs_width(spec), address = (uint32_t)ctx->pc;
    int64_t f, lo, hi;
    if (!w || w > 31) return 0;
    switch (spec->kind) {
        case CDISASM_SH_OPK_BRANCH:
            v = (int64_t)(int32_t)((uint32_t)v - (address + 4u));
            break;
        case CDISASM_SH_OPK_PCREL:
            v = (int64_t)(int32_t)((uint32_t)v - (address + 4u));
            break;
        case CDISASM_SH_OPK_PCREL4:
            v = (int64_t)(int32_t)((uint32_t)v - ((address & ~3u) + 4u));
            break;
        default:
            v -= spec->offset;
            break;
    }
    if (!spec->scale || v % spec->scale) return 0;
    f = v / spec->scale;
    if (spec->kind == CDISASM_SH_OPK_SIGNED || spec->kind == CDISASM_SH_OPK_BRANCH) {
        lo = -((int64_t)1 << (w - 1));
        hi = ((int64_t)1 << (w - 1)) - 1;
        /* GNU as takes the bit pattern of an 8-bit immediate (mov #255,r1) */
        if (spec->kind == CDISASM_SH_OPK_SIGNED && w == 8 && spec->scale == 1 && !spec->offset) hi = 255;
    } else {
        lo = 0;
        hi = ((int64_t)1 << w) - 1;
    }
    if (f < lo || f > hi) return 0;
    *field = (uint32_t)f & (((uint32_t)1 << w) - 1u);
    return 1;
}

/* end of a numeric operand: the next template literal at nesting depth 0 */
static const char *xs_operand_end(const char *in, const char *tp)
{
    char stop = *tp;
    int depth = 0;
    const char *p = in;
    if (!stop) return in + strlen(in);
    for (; *p; ++p) {
        if (stop == ' ' ? isspace((unsigned char)*p) && depth == 0 : (*p == stop && depth == 0)) return p;
        if (*p == '(') ++depth;
        else if (*p == ')' && depth > 0) --depth;
    }
    return NULL;
}

static int xs_match(xs_state *st, const char *tp, const char *in);

/* register names and addressing syntax are never numbers (nor labels) */
static bool xs_not_number(const char *text)
{
    static const char *const words[] = {"pc",  "gbr", "sr",    "vbr", "ssr", "spc", "sgr", "dbr",   "tbr", "mach", "macl",
                                        "pr",  "fpul", "fpscr", "dsr", "mod", "rs",  "re",  "xmtrx", "r0_bank"};
    uint32_t t, i;
    if (strchr(text, '@') || strchr(text, '#')) return true;
    for (i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        if (!xs_nicmp(text, words[i], strlen(words[i]) + 1)) return true;
    for (t = 0; t < cdisasm_sh_table_count(); ++t)
        for (i = 0; i < cdisasm_sh_table_size(t); ++i) {
            const char *e = cdisasm_sh_table_entry(t, i);
            if (e && !(e[0] == '0' && e[1] == 'x') && !xs_nicmp(text, e, strlen(e) + 1)) return true;
        }
    return false;
}

static int xs_slot(xs_state *st, unsigned slot, const char *tp, const char *in)
{
    const cdisasm_sh_operand_spec *spec = &cdisasm_sh_operand_specs()[st->form->first_operand + slot];
    in = xs_space(in);
    if (spec->kind == CDISASM_SH_OPK_TABLE) {
        uint32_t size = cdisasm_sh_table_size(spec->table), i;
        for (i = 0; i < size; ++i) {
            const char *e = cdisasm_sh_table_entry(spec->table, i);
            size_t n;
            if (!e) continue;
            n = strlen(e);
            if (xs_nicmp(in, e, n) || xs_ident(in[n])) continue;
            st->value[slot] = i;
            {
                int r = xs_match(st, tp, in + n);
                if (r) return r;
            }
        }
        return 0;
    } else {
        char text[XS_TEXT];
        const char *end = xs_operand_end(in, tp);
        size_t n;
        uint64_t v = 0;
        bool saved = st->ctx->unresolved;
        if (!end) return 0;
        n = (size_t)(end - in);
        if (!n || n >= sizeof(text)) return 0;
        memcpy(text, in, n);
        text[n] = 0;
        xc_trim(text);
        if (!text[0] || xs_not_number(text)) return 0;
        { /* GNU as's location counter '.' is xxasm's '$' */
            size_t k;
            for (k = 0; text[k]; ++k)
                if (text[k] == '.' && (!k || !(xs_ident(text[k - 1]) || text[k - 1] == '.')) && !(xs_ident(text[k + 1]) || text[k + 1] == '.'))
                    text[k] = '$';
        }
        st->ctx->unresolved = false;
        if (!xc_eval(st->ctx, text, &v)) { /* xc_eval has reported the error */
            st->ctx->unresolved = saved;
            st->why = "invalid expression";
            return -1;
        }
        if (st->ctx->unresolved) {
            st->unresolved = true;
            st->value[slot] = 0;
        } else if (!xs_number(st->ctx, spec, (int64_t)v, &st->value[slot])) {
            st->ctx->unresolved = saved;
            st->why = "operand out of range";
            return 0;
        }
        st->ctx->unresolved = saved || st->ctx->unresolved;
        return xs_match(st, tp, end);
    }
}

/* template tp against input in; operand slots are bytes 1..N */
static int xs_match(xs_state *st, const char *tp, const char *in)
{
    for (;;) {
        unsigned char c = (unsigned char)*tp;
        if (c >= 1 && c <= CDISASM_SH_MAX_OPERANDS) {
            if (c > st->form->operand_count) return 0;
            return xs_slot(st, c - 1u, tp + 1, in);
        }
        if (!c) {
            in = xs_space(in);
            if (*in) {
                if (!st->prefix || !isspace((unsigned char)in[-1])) return 0;
            }
            st->rest = in;
            return st->accept(st);
        }
        if (c == ' ') {
            if (!isspace((unsigned char)*in)) return 0;
            in = xs_space(in);
            ++tp;
            continue;
        }
        if (!xs_ident((char)c) || (tp > cdisasm_sh_template(st->form->template_id) && !xs_ident(tp[-1]))) in = xs_space(in);
        if (tolower((unsigned char)*in) != c) return 0;
        ++tp, ++in;
    }
}

static uint32_t xs_word(const xs_state *st)
{
    const cdisasm_sh_operand_spec *specs = cdisasm_sh_operand_specs();
    uint32_t word = st->form->match, i;
    for (i = 0; i < st->form->operand_count; ++i) word = xs_put(word, &specs[st->form->first_operand + i], st->value[i]);
    return word;
}

/* every field reads back its value (fields that share bits must agree) */
static bool xs_fields_hold(const xs_state *st, uint32_t word)
{
    const cdisasm_sh_operand_spec *specs = cdisasm_sh_operand_specs();
    uint32_t i;
    if ((word & st->form->mask) != st->form->match) return false;
    for (i = 0; i < st->form->operand_count; ++i)
        if (cdisasm_sh_field_value(&specs[st->form->first_operand + i], word) != st->value[i]) return false;
    return true;
}

static void xs_store(xc_context *ctx, const uint32_t *halves, uint32_t count)
{
    uint32_t i;
    for (i = 0; i < count; ++i) {
        ctx->bytes[2 * i] = (uint8_t)(ctx->big_endian ? halves[i] >> 8 : halves[i]);
        ctx->bytes[2 * i + 1] = (uint8_t)(ctx->big_endian ? halves[i] : halves[i] >> 8);
    }
    ctx->size = 2u * count;
}

static int xs_decode(xc_context *ctx, cdisasm_sh_instruction *in)
{
    return (int)cdisasm_sh_decode(ctx->processor, ctx->big_endian ? CDISASM_SH_MODE_BIG_ENDIAN : 0, ctx->bytes, ctx->size, ctx->pc, NULL, in);
}

/* the form's operand, as the decoder fills it, for word at address */
static int64_t xs_value(const cdisasm_sh_operand_spec *spec, uint32_t word, uint32_t address)
{
    uint32_t u = cdisasm_sh_field_value(spec, word), w = xs_width(spec);
    int64_t v = (int64_t)u;
    if ((spec->kind == CDISASM_SH_OPK_SIGNED || spec->kind == CDISASM_SH_OPK_BRANCH) && w && w < 32 && (u >> (w - 1)) & 1u) v -= (int64_t)1 << w;
    if (spec->kind == CDISASM_SH_OPK_BRANCH || spec->kind == CDISASM_SH_OPK_PCREL) return (int64_t)(uint32_t)(address + 4u + (uint32_t)(spec->scale * v));
    if (spec->kind == CDISASM_SH_OPK_PCREL4) return (int64_t)(uint32_t)((address & ~3u) + 4u + (uint32_t)(spec->scale * v));
    return spec->scale * v + spec->offset;
}

/* the decoded instruction prints what form_id prints for word: the same
   template, and operands with the same names and values (no formatting
   needed, so this works in cdisasm builds without USE_DISASM_FORMAT) */
static bool xs_same_text(const cdisasm_sh_instruction *in, uint32_t form_id, uint32_t word, uint32_t address)
{
    const cdisasm_sh_form *a = &cdisasm_sh_forms()[in->form_id], *b = &cdisasm_sh_forms()[form_id];
    const cdisasm_sh_operand_spec *specs = cdisasm_sh_operand_specs();
    uint32_t i;
    if (in->form_id == form_id) return true;
    if (strcmp(cdisasm_sh_template(a->template_id), cdisasm_sh_template(b->template_id)) || a->operand_count != b->operand_count ||
        in->operand_count != a->operand_count)
        return false;
    for (i = 0; i < a->operand_count; ++i) {
        const cdisasm_sh_operand_spec *sa = &specs[a->first_operand + i], *sb = &specs[b->first_operand + i];
        if ((sa->kind == CDISASM_SH_OPK_TABLE) != (sb->kind == CDISASM_SH_OPK_TABLE)) return false;
        if (sa->kind == CDISASM_SH_OPK_TABLE) {
            const char *x = cdisasm_sh_table_entry(sa->table, in->operand[i].index);
            const char *y = cdisasm_sh_table_entry(sb->table, cdisasm_sh_field_value(sb, word));
            if (!x || !y || strcmp(x, y)) return false;
        } else if (sa->hex != sb->hex || (sa->kind >= CDISASM_SH_OPK_BRANCH) != (sb->kind >= CDISASM_SH_OPK_BRANCH) ||
                   in->operand[i].value != xs_value(sb, word, address)) {
            return false;
        }
    }
    return true;
}

/* 16-bit and SH-2A 32-bit forms */
static int xs_accept_plain(xs_state *st)
{
    xc_context *ctx = st->ctx;
    cdisasm_sh_instruction in;
    uint32_t word = xs_word(st), halves[2];
    bool wide = st->form->space == CDISASM_SH_SPACE_32;
    if (wide) halves[0] = word >> 16, halves[1] = word & 0xFFFFu;
    else halves[0] = word & 0xFFFFu;
    if (st->unresolved && !ctx->final) {
        halves[0] = halves[1] = 0;
        xs_store(ctx, halves, wide ? 2u : 1u);
        return 1;
    }
    if (!xs_fields_hold(st, word)) {
        st->why = "operand out of range";
        return 0;
    }
    xs_store(ctx, halves, wide ? 2u : 1u);
    if (xs_decode(ctx, &in) != (int)ctx->size || in.parallel || in.form_id == CDISASM_SH_NO_FORM) {
        st->why = "not available on the selected processor";
        return 0;
    }
    if (!xs_same_text(&in, st->form_id, word, (uint32_t)ctx->pc)) {
        st->why = "encoding decodes as another instruction";
        return 0;
    }
    return 1;
}

/* SH-DSP parallel word: the ALU form matched, then the X/Y moves */
typedef struct xs_parallel {
    uint32_t alu_id, alu_word;
    bool alu_unresolved;
} xs_parallel;

static int xs_moves(xc_context *ctx, const char *text, uint32_t *move_id, uint32_t *move_word, bool *unresolved, const char **why);

static int xs_accept_alu(xs_state *st)
{
    xc_context *ctx = st->ctx;
    cdisasm_sh_instruction in;
    uint32_t word = xs_word(st), move_id = CDISASM_SH_NO_FORM, move_word = 0xF000u, halves[2];
    bool move_unresolved = false;
    if (!st->unresolved && !xs_fields_hold(st, word)) {
        st->why = "operand out of range";
        return 0;
    }
    if (!xs_moves(ctx, st->rest, &move_id, &move_word, &move_unresolved, &st->why)) return 0;
    halves[0] = 0xF800u | (move_word & 0x3FFu);
    halves[1] = word & 0xFFFFu;
    if ((st->unresolved || move_unresolved) && !ctx->final) {
        halves[0] = 0xF800u, halves[1] = 0;
        xs_store(ctx, halves, 2);
        return 1;
    }
    xs_store(ctx, halves, 2);
    if (xs_decode(ctx, &in) != 4 || !in.parallel || in.form_id != st->form_id || (in.flags & CDISASM_SH_FLAG_QUIRK) ||
        ((move_word & 0x3FFu) && in.move_form_id != move_id)) {
        st->why = "not available on the selected processor";
        return 0;
    }
    return 1;
}

typedef struct xs_move_result {
    uint32_t id, word;
    bool unresolved;
} xs_move_result;

static int xs_accept_move(xs_state *st)
{
    xs_move_result *r = (xs_move_result *)st->user;
    uint32_t word = xs_word(st);
    if (!st->unresolved && !xs_fields_hold(st, word)) {
        st->why = "operand out of range";
        return 0;
    }
    r->id = st->form_id;
    r->word = word;
    r->unresolved = st->unresolved;
    return 1;
}

/* "nopx"/"nopy" words left out; nothing left: "nopx nopy" */
static void xs_strip_nop(const char *text, char *out, size_t capacity)
{
    size_t n = 0;
    const char *p = xs_space(text);
    while (*p) {
        const char *s = p;
        while (*p && !isspace((unsigned char)*p)) ++p;
        if (!((p - s) == 4 && (!xs_nicmp(s, "nopx", 4) || !xs_nicmp(s, "nopy", 4)))) {
            if (n && n + 1 < capacity) out[n++] = ' ';
            while (s < p && n + 1 < capacity) out[n++] = *s++;
        }
        p = xs_space(p);
    }
    out[n] = 0;
    if (!n) snprintf(out, capacity, "nopx nopy");
}

static bool xs_name_is(const char *text, uint32_t name_id)
{
    const char *name = cdisasm_sh_name(name_id);
    size_t n = name ? strlen(name) : 0;
    return n && !xs_nicmp(text, name, n) && (!text[n] || isspace((unsigned char)text[n]));
}

static int xs_moves(xc_context *ctx, const char *text, uint32_t *move_id, uint32_t *move_word, bool *unresolved, const char **why)
{
    const cdisasm_sh_form *forms = cdisasm_sh_forms();
    char buffer[XS_TEXT];
    uint32_t i, cpu = xs_cpu(ctx);
    xs_move_result r;
    xs_strip_nop(text, buffer, sizeof(buffer));
    for (i = 0; i < cdisasm_sh_form_count(); ++i) {
        const cdisasm_sh_form *f = &forms[i];
        xs_state st;
        int ok;
        if (f->space != CDISASM_SH_SPACE_16 || !(f->flags & CDISASM_SH_FORM_DSP_MOVE) || (f->flags & XS_SKIP) || !(f->machines >> cpu & 1u)) continue;
        if (!xs_name_is(buffer, f->name_id)) continue;
        memset(&st, 0, sizeof(st));
        st.ctx = ctx, st.form = f, st.form_id = i, st.accept = xs_accept_move, st.user = &r;
        ok = xs_match(&st, cdisasm_sh_template(f->template_id), buffer);
        if (ok < 0) {
            *why = st.why;
            return 0;
        }
        if (ok) {
            *move_id = r.id, *move_word = r.word, *unresolved = r.unresolved;
            return 1;
        }
        if (st.why) *why = st.why;
    }
    if (!*why) *why = "invalid X/Y data move";
    return 0;
}

static bool xs_is_move_text(const char *text)
{
    return !xs_nicmp(text, "movx", 4) || !xs_nicmp(text, "movy", 4) || !xs_nicmp(text, "nopx", 4) || !xs_nicmp(text, "nopy", 4);
}

int xc_encode_sh(xc_context *ctx, const char *word, const char *text)
{
    const cdisasm_sh_form *forms = cdisasm_sh_forms();
    char line[XS_TEXT], moves[XS_TEXT];
    const char *source = line, *why = NULL;
    uint32_t cpu = xs_cpu(ctx), space, i;
    size_t n;
    ctx->size = 0;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "SuperH instruction at an odd address");
    n = (size_t)snprintf(line, sizeof(line), "%s%s%s", word, text && *text ? " " : "", text ? text : "");
    if (n >= sizeof(line)) return xc_error(ctx, "SuperH instruction text too long");
    xc_trim(line);
    if (xs_is_move_text(line)) {
        xs_strip_nop(line, moves, sizeof(moves));
        source = moves;
    }
    ctx->catalog_verified = true;
    /* 16-bit forms first, then SH-2A 32-bit forms (mov.l @(disp,rm),rn picks the short one when it fits) */
    for (space = CDISASM_SH_SPACE_16; space <= CDISASM_SH_SPACE_32; ++space) {
        for (i = 0; i < cdisasm_sh_form_count(); ++i) {
            const cdisasm_sh_form *f = &forms[i];
            xs_state st;
            int ok;
            if (f->space != space || (f->flags & XS_SKIP) || !(f->machines >> cpu & 1u) || !xs_name_is(source, f->name_id)) continue;
            memset(&st, 0, sizeof(st));
            st.ctx = ctx, st.form = f, st.form_id = i, st.accept = xs_accept_plain;
            ok = xs_match(&st, cdisasm_sh_template(f->template_id), source);
            if (ok < 0) return xc_error(ctx, "%s: %s", word, st.why);
            if (ok) return 1;
            if (st.why) why = st.why;
        }
    }
    /* SH-DSP parallel words; of the ALU forms that print the same text
       (prnd as 0x98xx or 0x99x0), the lowest ALU half, as GNU as picks */
    {
        uint8_t best[4];
        uint32_t best_alu = 0x10000u;
        for (i = 0; i < cdisasm_sh_form_count(); ++i) {
            const cdisasm_sh_form *f = &forms[i];
            xs_state st;
            int ok;
            uint32_t alu;
            if (f->space != CDISASM_SH_SPACE_DSP || (f->flags & XS_SKIP) || !(f->machines >> cpu & 1u) || !xs_name_is(line, f->name_id)) continue;
            memset(&st, 0, sizeof(st));
            st.ctx = ctx, st.form = f, st.form_id = i, st.accept = xs_accept_alu, st.prefix = true, st.rest = NULL;
            ok = xs_match(&st, cdisasm_sh_template(f->template_id), line);
            if (ok < 0) return xc_error(ctx, "%s: %s", word, st.why);
            if (!ok) {
                if (st.why) why = st.why;
                continue;
            }
            alu = ctx->big_endian ? (uint32_t)ctx->bytes[2] << 8 | ctx->bytes[3] : (uint32_t)ctx->bytes[3] << 8 | ctx->bytes[2];
            if (alu < best_alu) best_alu = alu, memcpy(best, ctx->bytes, 4);
        }
        if (best_alu < 0x10000u) {
            memcpy(ctx->bytes, best, 4);
            ctx->size = 4;
            return 1;
        }
    }
    ctx->size = 0;
    if (why) return xc_error(ctx, "%s: %s", word, why);
    for (i = 0; i < cdisasm_sh_form_count(); ++i)
        if (!(forms[i].flags & XS_SKIP) && xs_name_is(line, forms[i].name_id))
            return xc_error(ctx, "%s: invalid operands, or not available on the selected processor", word);
    return xc_error(ctx, "unknown SuperH mnemonic '%s'", word);
}

int xc_sh_processor_valid(xc_context *ctx)
{
    if (!cdisasm_sh_cpu_name(ctx->processor)) return xc_error(ctx, "unknown SuperH processor ID 0x%08x", (unsigned)ctx->processor);
    if ((ctx->mode & ~CDISASM_SH_MODE_BIG_ENDIAN) || ctx->revision || ctx->variant)
        return xc_error(ctx, "SuperH takes no mode other than 0x100 (big-endian), and no revision or encoding variant");
    return 1;
}

#else

int xc_encode_sh(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "SuperH support is disabled in this xxasm build");
}

int xc_sh_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "SuperH support is disabled in this xxasm build");
}

#endif
