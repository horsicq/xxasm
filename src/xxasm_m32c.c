/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Renesas M16C / M32C encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_m32c_forms()), each operand text is matched against the form's
 * operand kind (the text cdisasm prints for it, which is objdump's and what
 * m32c-elf-as takes) and written into the opcode fields and operand bytes,
 * and an encoding is accepted only when cdisasm decodes the bytes again as
 * the same form. Of the forms and addressing modes that fit, the shortest
 * encoding wins; of equally long ones the first of the table.
 *
 * Syntax: "mov.w:g #1234,0x10[a0]", "mov.b:s r0l,-2[fb]", "bclr:g 3,-4[fb]",
 * "jmp.w label", "sbjnz.b #1,r0l,label", "pushm r0,r1,fb", "ldc #0x1234,flg".
 * The size and format suffixes are required, as objdump prints them
 * ("mov.b:g", not "mov"). Branch operands are absolute targets. "adjnz" is
 * accepted for "sbjnz" with the negated immediate. M32C indirect addressing
 * is written as objdump prints it: the prefix instruction "src-indirect"
 * (0x41), "dest-indirect" (0x09) or "src-dest-indirect" (0x49) on a line of
 * its own before the instruction; "[[a0]]" is not accepted. Processors:
 * m16c, m32c (mode 0 only). */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_M32C

#include <cdisasm/cdisasm_m32c.h>

#define XM_TEXT 200
#define XM_MAXOPS CDISASM_M32C_MAX_OPERANDS

typedef struct xm_state {
    bool unresolved; /* an operand value is not known yet */
    bool undefined;  /* final pass: a symbol is still unknown */
} xm_state;

typedef struct xm_enc {
    uint32_t field;
    uint8_t bytes[4];
    uint8_t size;
    uint8_t label; /* bytes hold nothing yet: a pc-relative displacement of `size` bytes to `target` */
    uint8_t unresolved;
    int64_t target;
} xm_enc;

static int xm_iequal(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

/* A word that is a register, control register, flag-less keyword: never an expression. */
static int xm_reserved(const char *text)
{
    uint32_t i, t;
    for (i = 0; i < CDISASM_M32C_REG_COUNT; ++i)
        if (xm_iequal(text, cdisasm_m32c_register_name(i))) return 1;
    for (t = 0; t < 4u; ++t)
        for (i = 0; i < 8u; ++i)
            if (cdisasm_m32c_creg_name(t, i) && xm_iequal(text, cdisasm_m32c_creg_name(t, i))) return 1;
    return xm_iequal(text, "pc");
}

/* Expression value: 1, 0 when the text is not a (known) expression. */
static int xm_value(xc_context *ctx, const char *text, int64_t *value, xm_state *st)
{
    xc_context trial = *ctx;
    uint64_t v = 0;
    if (!*text || xm_reserved(text) || text[0] == '#' || text[0] == '[') return 0;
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
static int xm_range(xc_context *ctx, const char *text, int64_t lo, int64_t hi, int64_t *value, xm_state *st)
{
    xm_state s = {false, false};
    if (!xm_value(ctx, text, value, &s)) {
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

/* "expr[reg]" -> expr text, or NULL. */
static const char *xm_based(const char *t, const char *reg, char *buffer, size_t capacity)
{
    size_t n = strlen(t), r = strlen(reg), i;
    if (n < r + 3 || t[n - 1] != ']' || t[n - r - 2] != '[') return NULL;
    for (i = 0; i < r; ++i)
        if (tolower((unsigned char)t[n - r - 1 + i]) != reg[i]) return NULL;
    if (n - r - 2 >= capacity) return NULL;
    memcpy(buffer, t, n - r - 2);
    buffer[n - r - 2] = 0;
    return buffer;
}

static void xm_put(xm_enc *e, int64_t v, uint32_t size)
{
    uint32_t i;
    for (i = 0; i < size && i < 4u; ++i) e->bytes[i] = (uint8_t)((uint64_t)v >> (8u * i));
    e->size = (uint8_t)size;
}

static int64_t xm_max(uint32_t size)
{
    return (INT64_C(1) << (8u * size)) - 1;
}

/* Highest address: M16C 20 bits, M32C 24 bits. */
static int64_t xm_space(uint32_t cpu)
{
    return cpu ? INT64_C(0xFFFFFF) : INT64_C(0xFFFFF);
}

/* Highest value of an unsigned displacement / address of `size` bytes: an M16C 3-byte field holds 20 bits
 * (abs20, dsp:20[a0]; gas refuses more), every other field all its bits. */
static int64_t xm_field_max(uint32_t cpu, uint32_t size)
{
    return !cpu && size == 3u ? xm_space(cpu) : xm_max(size);
}

/* An operand in addressing mode `probe` (mode, reg, size). */
static int xm_mode(xc_context *ctx, uint32_t cpu, const cdisasm_m32c_operand *probe, const char *text, xm_enc *e, xm_state *st)
{
    char tmp[XM_TEXT];
    const char *x, *reg = cdisasm_m32c_register_name(probe->reg);
    int64_t v = 0;
    size_t n = strlen(text);
    switch (probe->mode) {
        case CDISASM_M32C_AM_REG: return reg && xm_iequal(text, reg);
        case CDISASM_M32C_AM_AN:
            if (!reg || n != strlen(reg) + 2u || n >= sizeof(tmp) || text[0] != '[' || text[n - 1] != ']') return 0;
            memcpy(tmp, text + 1, n - 2u);
            tmp[n - 2u] = 0;
            return xm_iequal(tmp, reg);
        case CDISASM_M32C_AM_DSP_AN:
        case CDISASM_M32C_AM_DSP_SB:
            if (!reg || !(x = xm_based(text, reg, tmp, sizeof(tmp))) || !xm_range(ctx, x, 0, xm_field_max(cpu, probe->size), &v, st)) return 0;
            xm_put(e, v, probe->size);
            return 1;
        case CDISASM_M32C_AM_DSP_FB:
        case CDISASM_M32C_AM_DSP_SP:
            if (!reg || !(x = xm_based(text, reg, tmp, sizeof(tmp))) ||
                !xm_range(ctx, x, -(INT64_C(1) << (8u * probe->size - 1u)), (INT64_C(1) << (8u * probe->size - 1u)) - 1, &v, st))
                return 0;
            xm_put(e, v, probe->size);
            return 1;
        case CDISASM_M32C_AM_ABS:
            if (!xm_range(ctx, text, 0, xm_field_max(cpu, probe->size), &v, st)) return 0;
            xm_put(e, v, probe->size);
            return 1;
        default: return 0;
    }
}

/* Alternatives to try for an operand kind. */
static uint32_t xm_alternatives(uint32_t cpu, const cdisasm_m32c_form_operand *fo)
{
    switch (fo->kind) {
        case CDISASM_M32C_OPK_GEN: return cpu ? 20u : 16u;
        case CDISASM_M32C_OPK_SHORT: return 8u;
        case CDISASM_M32C_OPK_BIT: return 16u;
        default: return 1u;
    }
}

/* One operand text against a form operand, alternative `alt`. 1 matched, 0 not. */
static int xm_operand(xc_context *ctx, uint32_t cpu, const cdisasm_m32c_form_operand *fo, const char *text, uint32_t alt, int adjnz, xm_enc *e,
                      xm_state *st)
{
    cdisasm_m32c_operand probe;
    char tmp[XM_TEXT];
    const char *p = text, *x;
    int64_t v = 0, lo, hi;
    uint32_t width = (uint32_t)fo->width + fo->width2, i;
    memset(e, 0, sizeof(*e));
    memset(&probe, 0, sizeof(probe));
    switch (fo->kind) {
        case CDISASM_M32C_OPK_FIXED: return cdisasm_m32c_fixed_text(fo->arg) && xm_iequal(text, cdisasm_m32c_fixed_text(fo->arg));
        case CDISASM_M32C_OPK_GEN:
            if (alt > 31u || !(fo->arg >> alt & 1u) || !cdisasm_m32c_general_mode(cpu, fo->sub, alt, &probe)) return 0;
            e->field = alt;
            return xm_mode(ctx, cpu, &probe, text, e, st);
        case CDISASM_M32C_OPK_SHORT:
            if (!(fo->arg >> alt & 1u) || !cdisasm_m32c_short_mode(fo->sub, alt, &probe)) return 0;
            e->field = alt;
            return xm_mode(ctx, cpu, &probe, text, e, st);
        case CDISASM_M32C_OPK_BIT: {
            const char *comma = strchr(text, ',');
            if (!(fo->arg >> alt & 1u) || !cdisasm_m32c_bit_mode(fo->sub, alt, &probe)) return 0;
            e->field = alt;
            if (probe.bitstyle == 3) return !comma && xm_mode(ctx, cpu, &probe, text, e, st);
            if (probe.bitstyle == 2) return !comma && xm_mode(ctx, cpu, &probe, text, e, st);
            if (!comma || (size_t)(comma - text) >= sizeof(tmp)) return 0;
            memcpy(tmp, text, (size_t)(comma - text));
            tmp[comma - text] = 0;
            if (probe.bitstyle == 1) { /* bit,reg: the registers have 16 bits (gas refuses a bit number above 15) */
                if (!xm_iequal(comma + 1, cdisasm_m32c_register_name(probe.reg)) || !xm_range(ctx, tmp, 0, 15, &v, st)) return 0;
                xm_put(e, v, 1);
                return 1;
            }
            { /* bit,base: the base in bits above the bit number */
                int64_t bit = 0;
                xm_enc base;
                cdisasm_m32c_operand wide = probe;
                xm_state s = {false, false};
                if (!xm_range(ctx, tmp, 0, 7, &bit, st)) return 0;
                memset(&base, 0, sizeof(base));
                wide.size = 4; /* range checked below */
                if (!xm_mode(ctx, cpu, &wide, comma + 1, &base, &s)) {
                    st->undefined |= s.undefined;
                    return 0;
                }
                st->unresolved |= s.unresolved;
                v = (int64_t)(int32_t)((uint32_t)base.bytes[0] | (uint32_t)base.bytes[1] << 8 | (uint32_t)base.bytes[2] << 16 | (uint32_t)base.bytes[3] << 24);
                if (probe.mode == CDISASM_M32C_AM_DSP_FB) {
                    lo = -(INT64_C(1) << (8u * probe.size - 4u));
                    hi = -lo - 1;
                } else {
                    lo = 0;
                    hi = (INT64_C(1) << (8u * probe.size - 3u)) - 1;
                }
                if (!s.unresolved && (v < lo || v > hi)) return 0;
                xm_put(e, v * 8 + bit, probe.size);
                return 1;
            }
        }
        case CDISASM_M32C_OPK_IMM:
            if (*p++ != '#') return 0;
            lo = -(INT64_C(1) << (8u * fo->arg - 1u));
            hi = xm_max(fo->arg);
            if (!xm_range(ctx, p, lo, hi, &v, st)) return 0;
            xm_put(e, v, fo->arg);
            return 1;
        case CDISASM_M32C_OPK_FIMM:
            if (fo->sub != CDISASM_M32C_FIMM_PLAIN && fo->sub != CDISASM_M32C_FIMM_BITNO && fo->sub != CDISASM_M32C_FIMM_BTSTS) {
                if (*p++ != '#') return 0;
            }
            switch (fo->sub) {
                case CDISASM_M32C_FIMM_SIGNED:
                    if (!xm_range(ctx, p, -(INT64_C(1) << (width - 1u)), (INT64_C(1) << (width - 1u)) - 1, &v, st)) return 0;
                    break;
                case CDISASM_M32C_FIMM_NEGATED:
                    if (adjnz) {
                        if (!xm_range(ctx, p, -(INT64_C(1) << (width - 1u)), (INT64_C(1) << (width - 1u)) - 1, &v, st)) return 0;
                    } else {
                        if (!xm_range(ctx, p, -(INT64_C(1) << (width - 1u)) + 1, INT64_C(1) << (width - 1u), &v, st)) return 0;
                        v = -v;
                    }
                    break;
                case CDISASM_M32C_FIMM_SHIFT:
                    if (!xm_range(ctx, p, -8, 8, &v, st)) return 0;
                    if (v == 0 && !st->unresolved) return 0;
                    v = v > 0 ? v - 1 : v < 0 ? 7 - v : 0;
                    break;
                case CDISASM_M32C_FIMM_PLUS1:
                    if (!xm_range(ctx, p, 1, INT64_C(1) << width, &v, st)) return 0;
                    v -= 1;
                    break;
                case CDISASM_M32C_FIMM_BTSTS:
                    if (!xm_range(ctx, p, 0, 7, &v, st)) return 0;
                    v = (v + 7) & 7;
                    break;
                default:
                    if (!xm_range(ctx, p, 0, (INT64_C(1) << width) - 1, &v, st)) return 0;
                    break;
            }
            e->field = (uint32_t)v & ((1u << width) - 1u);
            return 1;
        case CDISASM_M32C_OPK_LABEL:
        case CDISASM_M32C_OPK_FLABEL: {
            xm_state s = {false, false};
            if (!xm_value(ctx, p, &v, &s)) {
                st->undefined |= s.undefined;
                return 0;
            }
            e->label = 1;
            e->unresolved = s.unresolved;
            st->unresolved |= s.unresolved;
            e->target = v;
            e->size = fo->kind == CDISASM_M32C_OPK_LABEL ? (uint8_t)fo->arg : 0;
            return 1;
        }
        case CDISASM_M32C_OPK_ALABEL: /* a target inside the address space */
            if (!xm_range(ctx, p, 0, xm_max(fo->arg) < xm_space(cpu) ? xm_max(fo->arg) : xm_space(cpu), &v, st)) return 0;
            xm_put(e, v, fo->arg);
            return 1;
        case CDISASM_M32C_OPK_DSPX:
            switch (fo->sub) {
                case CDISASM_M32C_DSPX_SP8: probe.mode = CDISASM_M32C_AM_DSP_SP, probe.reg = CDISASM_M32C_REG_SP, probe.size = 1; break;
                case CDISASM_M32C_DSPX_FB8: probe.mode = CDISASM_M32C_AM_DSP_FB, probe.reg = CDISASM_M32C_REG_FB, probe.size = 1; break;
                case CDISASM_M32C_DSPX_SB8: probe.mode = CDISASM_M32C_AM_DSP_SB, probe.reg = CDISASM_M32C_REG_SB, probe.size = 1; break;
                case CDISASM_M32C_DSPX_D20A0: probe.mode = CDISASM_M32C_AM_DSP_AN, probe.reg = CDISASM_M32C_REG_A0, probe.size = 3; break;
                case CDISASM_M32C_DSPX_ABS16: probe.mode = CDISASM_M32C_AM_ABS, probe.size = 2; break;
                default: probe.mode = CDISASM_M32C_AM_ABS, probe.size = 3; break;
            }
            return xm_mode(ctx, cpu, &probe, text, e, st);
        case CDISASM_M32C_OPK_FREG:
            for (i = 0; i < 8u; ++i) {
                uint32_t reg = cdisasm_m32c_freg(fo->sub, i);
                if (reg != CDISASM_M32C_REG_NONE && (fo->arg >> i & 1u) && xm_iequal(text, cdisasm_m32c_register_name(reg))) {
                    e->field = i;
                    return 1;
                }
            }
            return 0;
        case CDISASM_M32C_OPK_CREG:
            for (i = 0; i < 8u; ++i) {
                x = cdisasm_m32c_creg_name(fo->sub, i);
                if (x && xm_iequal(text, x)) {
                    e->field = i;
                    return 1;
                }
            }
            return 0;
        case CDISASM_M32C_OPK_FLAG:
            if (!text[0] || text[1]) return 0;
            x = strchr("cdzsboiu", tolower((unsigned char)text[0]));
            if (!x) return 0;
            e->field = (uint32_t)(x - "cdzsboiu");
            return 1;
        case CDISASM_M32C_OPK_REGLIST: {
            uint32_t list = 0;
            const char *q = text;
            while (*q) {
                const char *end = strchr(q, ',');
                size_t n = end ? (size_t)(end - q) : strlen(q);
                if (!n || n >= sizeof(tmp)) return 0;
                memcpy(tmp, q, n);
                tmp[n] = 0;
                for (i = 0; i < 8u; ++i)
                    if (xm_iequal(tmp, cdisasm_m32c_reglist_name(fo->sub, i))) break;
                if (i == 8u || (list >> i & 1u)) return 0;
                list |= 1u << i;
                q += n + (end ? 1u : 0u);
                if (end && !*q) return 0;
            }
            xm_put(e, (int64_t)list, 1);
            return 1;
        }
        default: return 0;
    }
}

static uint32_t xm_insert(uint32_t word, const cdisasm_m32c_form_operand *fo, uint32_t field)
{
    if (!fo->width) return word;
    if (fo->width2) {
        word |= ((field >> fo->width2) & ((1u << fo->width) - 1u)) << fo->shift;
        word |= (field & ((1u << fo->width2) - 1u)) << fo->shift2;
    } else
        word |= (field & ((1u << fo->width) - 1u)) << fo->shift;
    return word;
}

int xc_encode_m32c(xc_context *ctx, const char *word, const char *text)
{
    char name[40], copy[XM_TEXT * 2], joined[XM_TEXT * 2], *operands[12];
    const cdisasm_m32c_form *forms = cdisasm_m32c_forms();
    uint32_t cpu = ctx->processor & 0xFFFFu, name_id, f, count = 0, best_length = 0;
    uint8_t best[16];
    int split, adjnz = 0;
    xm_state st = {false, false};
    const char *rest = text;
    size_t i, j;
    ctx->size = 0;
    ctx->catalog_verified = true;
    if (strlen(word) >= sizeof(name) || strlen(text) >= sizeof(copy)) return xc_error(ctx, "M32C statement too long");
    for (i = 0; word[i]; ++i) name[i] = (char)tolower((unsigned char)word[i]);
    name[i] = 0;
    if (!strncmp(name, "adjnz.", 6)) {
        memcpy(name, "sbjnz", 5);
        adjnz = 1;
    }
    for (name_id = 0; name_id < cdisasm_m32c_name_count(); ++name_id)
        if (!strcmp(cdisasm_m32c_name(name_id), name)) break;
    if (name_id == cdisasm_m32c_name_count()) return xc_error(ctx, "unknown %s mnemonic '%s'", cpu ? "M32C" : "M16C", word);
    /* operands without blanks; keywords match in any case, symbols keep theirs */
    for (i = j = 0; rest[i]; ++i)
        if (!isspace((unsigned char)rest[i])) copy[j++] = rest[i];
    copy[j] = 0;
    if (copy[0]) {
        split = xc_split(copy, operands, 12);
        if (split < 0) return xc_error(ctx, "invalid M32C operands (unbalanced syntax or too many operands)");
        count = (uint32_t)split;
    }
    for (f = 0; f < cdisasm_m32c_form_count(); ++f) {
        const cdisasm_m32c_form *form = &forms[f];
        const char *texts[XM_MAXOPS] = {NULL, NULL, NULL, NULL};
        uint32_t alts[XM_MAXOPS] = {1, 1, 1, 1}, at[XM_MAXOPS] = {0, 0, 0, 0}, k, used = 0, ok = 1;
        if (form->name_id != name_id || form->cpu != cpu) continue;
        /* the text operands of the form: a register list takes all that is left, an M16C bit operand may take two */
        for (k = 0; k < form->operand_count && ok; ++k) {
            const cdisasm_m32c_form_operand *fo = &form->operand[k];
            if (fo->kind == CDISASM_M32C_OPK_KEY) continue;
            if (fo->kind == CDISASM_M32C_OPK_REGLIST) {
                size_t n = 0;
                joined[0] = 0;
                for (; used < count; ++used) n += (size_t)snprintf(joined + n, sizeof(joined) - n, "%s%s", n ? "," : "", operands[used]);
                texts[k] = joined;
            } else if (fo->kind == CDISASM_M32C_OPK_BIT) {
                uint32_t left = 0, m;
                for (m = k + 1u; m < form->operand_count; ++m)
                    if (form->operand[m].kind != CDISASM_M32C_OPK_KEY) ++left;
                if (used >= count) ok = 0;
                else if (count - used == left + 2u) {
                    snprintf(joined, sizeof(joined), "%s,%s", operands[used], operands[used + 1u]);
                    texts[k] = joined;
                    used += 2u;
                } else texts[k] = operands[used++];
            } else if (used < count) texts[k] = operands[used++];
            else ok = 0;
        }
        if (!ok || used != count) continue;
        for (k = 0; k < form->operand_count; ++k) alts[k] = xm_alternatives(cpu, &form->operand[k]);
        for (;;) {
            xm_enc enc[XM_MAXOPS];
            xm_state s = {false, false};
            uint8_t bytes[20] = {0};
            uint32_t opword = form->value, length = 0, start, order;
            ok = 1;
            for (k = 0; k < form->operand_count && ok; ++k) {
                const cdisasm_m32c_form_operand *fo = &form->operand[k];
                if (fo->kind == CDISASM_M32C_OPK_KEY) {
                    memset(&enc[k], 0, sizeof(enc[k]));
                    enc[k].bytes[0] = (uint8_t)fo->arg;
                    enc[k].size = 1;
                } else if (!xm_operand(ctx, cpu, fo, texts[k], at[k], adjnz, &enc[k], &s)) ok = 0;
            }
            st.undefined |= s.undefined;
            if (ok) {
                start = length;
                for (k = 0; k < form->operand_count; ++k) opword = xm_insert(opword, &form->operand[k], enc[k].field);
                for (k = 0; k < form->head; ++k) bytes[length++] = (uint8_t)(opword >> (24u - 8u * k));
                for (order = 0; order < form->operand_count && ok; ++order) {
                    for (k = 0; k < form->operand_count; ++k)
                        if (form->operand[k].order == order) break;
                    if (k == form->operand_count || length + enc[k].size > 16u) {
                        ok = 0;
                        break;
                    }
                    if (enc[k].label && !enc[k].unresolved) {
                        const cdisasm_m32c_form_operand *fo = &form->operand[k];
                        /* The target must be an address of the CPU (20 bits M16C, 24 bits M32C); the distance is
                         * taken modulo the address space, as the program counter wraps there. */
                        uint64_t base = ctx->pc + start, space = (uint64_t)xm_space(cpu);
                        int64_t d;
                        if (enc[k].target < 0 || enc[k].target > xm_space(cpu)) ok = 0;
                        if (fo->kind == CDISASM_M32C_OPK_FLABEL) {
                            d = (int64_t)(((uint64_t)enc[k].target - base - fo->arg) & space);
                            if (d < 0 || d >= (INT64_C(1) << (fo->width + fo->width2))) ok = 0;
                            else {
                                /* the field is in the opcode bytes already written */
                                uint32_t w = xm_insert(0, fo, (uint32_t)d), m;
                                for (m = 0; m < form->head; ++m) bytes[start + m] |= (uint8_t)(w >> (24u - 8u * m));
                            }
                        } else {
                            base += fo->sub ? fo->sub - 1u : length - start;
                            d = (int64_t)(((uint64_t)enc[k].target - base) & space);
                            if ((uint64_t)d > space >> 1) d -= (int64_t)space + 1;
                            if (d < -(INT64_C(1) << (8u * fo->arg - 1u)) || d >= (INT64_C(1) << (8u * fo->arg - 1u))) ok = 0;
                            xm_put(&enc[k], d, fo->arg);
                        }
                    }
                    memcpy(bytes + length, enc[k].bytes, enc[k].size);
                    length += enc[k].size;
                }
            }
            if (ok && !s.unresolved) {
                cdisasm_m32c_instruction in;
                if (cdisasm_m32c_decode(ctx->processor, 0, bytes, length, ctx->pc, NULL, &in) != length || in.form_id != f) ok = 0;
                else
                    for (k = 0; k < form->operand_count; ++k) /* the decoder prints targets modulo 2^32, as objdump */
                        if (enc[k].label && ((in.operand[k].value ^ enc[k].target) & xm_space(cpu))) ok = 0;
            }
            if (ok) {
                if (s.unresolved) st.unresolved = true;
                if (!best_length || length < best_length) {
                    best_length = length;
                    memcpy(best, bytes, sizeof(best));
                }
            }
            /* next combination of alternatives */
            for (k = 0; k < form->operand_count; ++k) {
                if (++at[k] < alts[k]) break;
                at[k] = 0;
            }
            if (k == form->operand_count) break;
        }
    }
    if (!best_length) {
        if (st.undefined) return xc_error(ctx, "undefined symbol in M32C operand");
        return xc_error(ctx, "%s: invalid operands", name);
    }
    memcpy(ctx->bytes, best, best_length);
    ctx->size = best_length;
    return 1;
}

int xc_m32c_processor_valid(xc_context *ctx)
{
    if (!cdisasm_m32c_cpu_name(ctx->processor)) return xc_error(ctx, "unknown M32C processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode) return xc_error(ctx, "M32C has no modes (mode must be 0)");
    return 1;
}

#else

int xc_encode_m32c(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "M32C support is disabled in this xxasm build");
}

int xc_m32c_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "M32C support is disabled in this xxasm build");
}

#endif
