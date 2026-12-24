/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Renesas RL78 (G10 / G13 / G14) encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_rl78_forms()), each operand is matched against the form's
 * operand kind (the text objdump prints for it) and written into the
 * form's bytes, and an encoding is accepted only when cdisasm decodes the
 * bytes again as the same form. Of the forms that fit, the shortest wins
 * (an ES: form only when an operand says "es:"); see xr_rank for the order
 * of equally long ones (addresses 0xfff00-0xfff1f are both saddr and sfr).
 *
 * Syntax, as objdump prints it: "mov a, [hl+4]", "movw ax, es:!0x1234",
 * "btclr 0xffe20.3, $label", "br $!label", "call !!0x12345", "callt [0x84]",
 * "sel rb1". Branch operands ($, $!) are absolute targets; after the "$"
 * marker, "$" is the location counter as elsewhere in xxasm ("bz $$+5"). Processors
 * rl78 / rl78-g10 / rl78-g13 accept what rl78-elf-as -mg13 / -mg10 accept;
 * rl78-g14 adds mulhu, mulh, divhu, divwu, machu, mach (CE FB nn). */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_RL78

#include <cdisasm/cdisasm_rl78.h>

#define XR_TEXT 160

typedef struct xr_state {
    bool unresolved; /* an operand value is not known yet */
    bool undefined;  /* final pass: a symbol is still unknown */
} xr_state;

static int xr_prefix(const char **p, const char *word)
{
    size_t n = strlen(word), i;
    for (i = 0; i < n; ++i)
        if (tolower((unsigned char)(*p)[i]) != word[i]) return 0;
    *p += n;
    return 1;
}

static int xr_iequal(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static int xr_inequal(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]) || !a[i]) return 0;
    return 1;
}

/* Expression value: 1, 0 when the text is not a (known) expression. */
static int xr_value(xc_context *ctx, const char *text, int64_t *value, xr_state *st)
{
    xc_context trial = *ctx;
    uint64_t v = 0;
    uint32_t r;
    if (!*text) return 0;
    for (r = 0; r < CDISASM_RL78_REG_COUNT; ++r)
        if (xr_iequal(text, cdisasm_rl78_register_name(r))) return 0;
    trial.error = NULL;
    trial.unresolved = false;
    if (!xc_eval(&trial, text, &v)) {
        if (trial.unresolved && ctx->final) st->undefined = true;
        return 0;
    }
    if (trial.unresolved) {
        st->unresolved = true;
        ctx->unresolved = true;
        v = 0;
    }
    *value = (int64_t)v;
    return 1;
}

/* Value in [lo, hi] (unresolved values fit). */
static int xr_range(xc_context *ctx, const char *text, int64_t lo, int64_t hi, int64_t *value, xr_state *st)
{
    xr_state s = {false, false};
    if (!xr_value(ctx, text, value, &s)) {
        st->undefined |= s.undefined;
        return 0;
    }
    if (s.unresolved) {
        st->unresolved = true;
        *value = lo > 0 ? lo : 0;
        return 1;
    }
    return *value >= lo && *value <= hi;
}

/* "[reg+expr]" -> expr text, or NULL. */
static const char *xr_indexed(const char *t, const char *reg, char *buffer, size_t capacity)
{
    size_t n = strlen(t), r = strlen(reg);
    if (n < r + 4 || t[0] != '[' || t[n - 1] != ']') return NULL;
    if (!xr_inequal(t + 1, reg, r) || t[1 + r] != '+') return NULL;
    if (n - r - 3 >= capacity) return NULL;
    memcpy(buffer, t + 2 + r, n - r - 3);
    buffer[n - r - 3] = 0;
    return buffer;
}

/* "expr[reg]" -> expr text, or NULL. */
static const char *xr_based(const char *t, const char *reg, char *buffer, size_t capacity)
{
    size_t n = strlen(t), r = strlen(reg);
    if (n < r + 3 || t[n - 1] != ']' || t[n - r - 2] != '[' || !xr_inequal(t + n - r - 1, reg, r)) return NULL;
    if (n - r - 2 >= capacity) return NULL;
    memcpy(buffer, t, n - r - 2);
    buffer[n - r - 2] = 0;
    return buffer;
}

static void xr_put16(uint8_t *b, int64_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)((uint64_t)v >> 8);
}

/* One operand into the instruction bytes (ops: the bytes after the opcode).
 * text: blanks removed. 1 matched, 0 not. */
static int xr_operand(xc_context *ctx, const cdisasm_rl78_form *form, const cdisasm_rl78_form_operand *fo, const char *text, uint8_t *ops,
                      uint64_t end, xr_state *st)
{
    char t[XR_TEXT], tmp[XR_TEXT];
    const char *p = text, *e;
    int64_t v = 0;
    size_t n;
    int es_text;
    snprintf(t, sizeof(t), "%s", text);
    n = strlen(t);
    if (fo->bit != CDISASM_RL78_NO_BIT) {
        if (n < 3 || t[n - 2] != '.' || t[n - 1] != (char)('0' + fo->bit)) return 0;
        t[n - 2] = 0;
    }
    p = t;
    es_text = xr_prefix(&p, "es:");
    switch (fo->kind) {
        case CDISASM_RL78_OPK_HLD:
        case CDISASM_RL78_OPK_DED:
        case CDISASM_RL78_OPK_SPD:
        case CDISASM_RL78_OPK_WB:
        case CDISASM_RL78_OPK_WC:
        case CDISASM_RL78_OPK_WBC:
        case CDISASM_RL78_OPK_ABS16:
        case CDISASM_RL78_OPK_ABS16W:
            if (es_text != (int)form->es) return 0;
            break;
        case CDISASM_RL78_OPK_MEM:
            if (es_text != (int)fo->es) return 0;
            break;
        default:
            if (es_text) return 0;
            break;
    }
    switch (fo->kind) {
        case CDISASM_RL78_OPK_REG: return xr_iequal(p, cdisasm_rl78_register_name(fo->value));
        case CDISASM_RL78_OPK_MEM: {
            static const char *const mems[4] = {"[hl]", "[de]", "[hl+b]", "[hl+c]"};
            return xr_iequal(p, mems[fo->value & 3u]);
        }
        case CDISASM_RL78_OPK_BANK: return tolower((unsigned char)p[0]) == 'r' && tolower((unsigned char)p[1]) == 'b' && p[2] == (char)('0' + fo->value) && !p[3];
        case CDISASM_RL78_OPK_SHIFT: return xr_range(ctx, p, fo->value, fo->value, &v, st);
        case CDISASM_RL78_OPK_CALLT:
            n = strlen(p);
            if (n < 3 || p[0] != '[' || p[n - 1] != ']' || n - 2 >= sizeof(tmp)) return 0;
            memcpy(tmp, p + 1, n - 2);
            tmp[n - 2] = 0;
            return xr_range(ctx, tmp, fo->value, fo->value, &v, st);
        case CDISASM_RL78_OPK_IMM8:
            if (*p++ != '#' || !xr_range(ctx, p, -128, 255, &v, st)) return 0;
            ops[fo->offset] = (uint8_t)v;
            return 1;
        case CDISASM_RL78_OPK_IMM16:
            if (*p++ != '#' || !xr_range(ctx, p, -32768, 65535, &v, st)) return 0;
            xr_put16(ops + fo->offset, v);
            return 1;
        case CDISASM_RL78_OPK_SADDR:
            if (!xr_range(ctx, p, 0xFFE20, 0xFFF1F, &v, st)) return 0;
            ops[fo->offset] = (uint8_t)v;
            return 1;
        case CDISASM_RL78_OPK_SFR:
        case CDISASM_RL78_OPK_SFRP: {
            uint32_t b;
            for (b = 0xF8; b <= 0xFF; ++b) {
                const char *name = fo->kind == CDISASM_RL78_OPK_SFR ? cdisasm_rl78_sfr_name(b) : cdisasm_rl78_sfrp_name(b);
                if (name && xr_iequal(p, name)) {
                    ops[fo->offset] = (uint8_t)b;
                    return 1;
                }
            }
        }
            /* fall through */
        case CDISASM_RL78_OPK_SFRX:
            if (!xr_range(ctx, p, 0xFFF00, 0xFFFFF, &v, st)) return 0;
            if (fo->kind == CDISASM_RL78_OPK_SFR && cdisasm_rl78_sfr_name((uint32_t)v & 0xFFu) && !st->unresolved) return 0; /* printed by name */
            if (fo->kind == CDISASM_RL78_OPK_SFRP && cdisasm_rl78_sfrp_name((uint32_t)v & 0xFFu) && !st->unresolved) return 0;
            ops[fo->offset] = (uint8_t)v;
            return 1;
        case CDISASM_RL78_OPK_ABS16W:
            if (xr_iequal(p, "sp")) {
                xr_put16(ops + fo->offset, 0xFFF8);
                return 1;
            }
            /* fall through */
        case CDISASM_RL78_OPK_ABS16:
        case CDISASM_RL78_OPK_ABS16N:
        case CDISASM_RL78_OPK_ABS16C:
            if (*p++ != '!' || *p == '!') return 0;
            if (fo->kind == CDISASM_RL78_OPK_ABS16C || form->es) {
                if (!xr_range(ctx, p, 0, 0xFFFF, &v, st)) return 0;
            } else {
                if (!xr_range(ctx, p, 0, 0xFFFFF, &v, st)) return 0;
                if (v > 0xFFFF && v < 0xF0000) return 0;
            }
            if (fo->kind == CDISASM_RL78_OPK_ABS16W && (v & 0xFFFF) == 0xFFF8 && !st->unresolved) return 0; /* printed "sp" */
            xr_put16(ops + fo->offset, v);
            return 1;
        case CDISASM_RL78_OPK_ABS20:
            if (p[0] != '!' || p[1] != '!' || !xr_range(ctx, p + 2, 0, 0xFFFFFF, &v, st)) return 0; /* objdump prints 24 bits */
            ops[fo->offset] = (uint8_t)v;
            ops[fo->offset + 1] = (uint8_t)(v >> 8);
            ops[fo->offset + 2] = (uint8_t)(v >> 16);
            return 1;
        case CDISASM_RL78_OPK_REL8:
        case CDISASM_RL78_OPK_REL16: {
            int64_t d;
            int wide = fo->kind == CDISASM_RL78_OPK_REL16;
            xr_state s = {false, false};
            if (*p++ != '$') return 0;
            if (wide && *p++ != '!') return 0;
            if (*p == '!') return 0;
            if (!xr_value(ctx, p, &v, &s)) {
                st->undefined |= s.undefined;
                return 0;
            }
            if (s.unresolved) {
                st->unresolved = true;
                return 1;
            }
            d = (int64_t)(int32_t)(uint32_t)((uint64_t)v - end);
            if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX) return 0;
            if (wide ? (d < -32768 || d > 32767) : (d < -128 || d > 127)) return 0;
            if (wide) xr_put16(ops + fo->offset, d);
            else ops[fo->offset] = (uint8_t)d;
            return 1;
        }
        case CDISASM_RL78_OPK_HLD:
        case CDISASM_RL78_OPK_DED:
        case CDISASM_RL78_OPK_SPD:
        case CDISASM_RL78_OPK_SPDN:
            e = xr_indexed(p, fo->kind == CDISASM_RL78_OPK_HLD ? "hl" : fo->kind == CDISASM_RL78_OPK_DED ? "de" : "sp", tmp, sizeof(tmp));
            if (!e || !xr_range(ctx, e, 0, 255, &v, st)) return 0;
            ops[fo->offset] = (uint8_t)v;
            return 1;
        case CDISASM_RL78_OPK_WB:
        case CDISASM_RL78_OPK_WC:
        case CDISASM_RL78_OPK_WBC:
            e = xr_based(p, fo->kind == CDISASM_RL78_OPK_WB ? "b" : fo->kind == CDISASM_RL78_OPK_WC ? "c" : "bc", tmp, sizeof(tmp));
            if (!e || !xr_range(ctx, e, -32768, 65535, &v, st)) return 0;
            xr_put16(ops + fo->offset, v);
            return 1;
        default: return 0;
    }
}

/* Order of equally long fitting forms, lower first. Addresses
 * 0xfff00-0xfff1f are both saddr and sfr: rl78-elf-as takes the sfr form
 * of a byte operand and the saddr form of a word operand (saddrp). */
static int xr_rank(const cdisasm_rl78_form *form)
{
    uint32_t i;
    int rank = 0;
    for (i = 0; i < form->operand_count; ++i) {
        uint8_t k = form->operand[i].kind;
        if (k == CDISASM_RL78_OPK_SADDR) rank += 2;
        if (k == CDISASM_RL78_OPK_SFRX) rank += 1;
        if (k == CDISASM_RL78_OPK_SFRP) rank += 3;
    }
    return rank;
}

int xc_encode_rl78(xc_context *ctx, const char *word, const char *text)
{
    char name[40], copy[XR_TEXT * 2], *operands[8];
    const cdisasm_rl78_form *forms = cdisasm_rl78_forms();
    uint32_t name_id, f, count = 0, cpu_bit = cdisasm_rl78_cpu_bit(ctx->processor), best_length = 0;
    uint8_t best[16];
    int best_rank = 0, split, cpu_rejected = 0;
    xr_state st = {false, false};
    const char *rest = text;
    size_t i, j;
    ctx->size = 0;
    ctx->catalog_verified = true;
    if (strlen(word) >= sizeof(name) - 16 || strlen(text) >= sizeof(copy)) return xc_error(ctx, "RL78 statement too long");
    for (i = 0; word[i]; ++i) name[i] = (char)tolower((unsigned char)word[i]);
    name[i] = 0;
    while (isspace((unsigned char)*rest)) ++rest;
    if (!strcmp(name, "divwu") && xr_iequal(rest, "<old-encoding>")) {
        strcat(name, " <old-encoding>");
        rest = "";
    }
    for (name_id = 0; name_id < cdisasm_rl78_name_count(); ++name_id)
        if (!strcmp(cdisasm_rl78_name(name_id), name)) break;
    if (name_id == cdisasm_rl78_name_count()) return xc_error(ctx, "unknown RL78 mnemonic '%s'", word);
    /* operands without blanks; keywords match in any case, symbols keep theirs */
    for (i = j = 0; rest[i]; ++i)
        if (!isspace((unsigned char)rest[i])) copy[j++] = rest[i];
    copy[j] = 0;
    if (copy[0]) {
        split = xc_split(copy, operands, 8);
        if (split < 0) return xc_error(ctx, "invalid RL78 operands (unbalanced syntax or too many operands)");
        count = (uint32_t)split;
    }
    for (f = 0; f < cdisasm_rl78_form_count(); ++f) {
        const cdisasm_rl78_form *form = &forms[f];
        uint8_t bytes[16] = {0};
        uint32_t length = form->es + form->length, at = 0, k, ok = 1;
        xr_state s = {false, false};
        int rank;
        if (form->name_id != name_id || form->operand_count != count) continue;
        if (form->es) bytes[at++] = 0x11u;
        if (form->map == 4) bytes[at++] = 0xCEu, bytes[at++] = 0xFBu;
        else if (form->map) bytes[at++] = form->map == 1 ? 0x61u : form->map == 2 ? 0x71u : 0x31u;
        bytes[at++] = form->opcode;
        if (form->cond < 0x100u) bytes[at] = (uint8_t)form->cond;
        for (k = 0; k < count && ok; ++k)
            if (!xr_operand(ctx, form, &form->operand[k], operands[k], bytes + at, ctx->pc + length, &s)) ok = 0;
        st.undefined |= s.undefined;
        if (!ok) continue;
        if (!(form->strict & cpu_bit)) {
            cpu_rejected = 1;
            continue;
        }
        if (!s.unresolved) {
            cdisasm_rl78_instruction in;
            if (cdisasm_rl78_decode(ctx->processor, 0, bytes, length, ctx->pc, NULL, &in) != length) continue;
            if (in.form_id != f) {
                const cdisasm_rl78_form *g = &forms[in.form_id];
                /* an alias form for one operand byte (ei = set1 psw.7) is the same bytes */
                if (g->es != form->es || g->map != form->map || g->opcode != form->opcode || g->cond >= 0x100u) continue;
            }
        } else
            st.unresolved = true;
        rank = xr_rank(form);
        if (!best_length || length < best_length || (length == best_length && rank < best_rank)) {
            best_length = length;
            best_rank = rank;
            memcpy(best, bytes, sizeof(best));
        }
    }
    if (!best_length) {
        if (st.undefined) return xc_error(ctx, "undefined symbol in RL78 operand");
        if (cpu_rejected) return xc_error(ctx, "%s: not available on %s", name, cdisasm_rl78_cpu_name(ctx->processor));
        return xc_error(ctx, "%s: invalid operands", name);
    }
    memcpy(ctx->bytes, best, best_length);
    ctx->size = best_length;
    return 1;
}

int xc_rl78_processor_valid(xc_context *ctx)
{
    if (!cdisasm_rl78_cpu_name(ctx->processor)) return xc_error(ctx, "unknown RL78 processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode) return xc_error(ctx, "RL78 has no modes (mode must be 0)");
    return 1;
}

#else

int xc_encode_rl78(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "RL78 support is disabled in this xxasm build");
}

int xc_rl78_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "RL78 support is disabled in this xxasm build");
}

#endif
