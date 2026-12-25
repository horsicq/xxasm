/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Renesas RX (RXv1, RXv2, RXv3) encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_rx_forms()); each operand is parsed by the kind the form gives
 * it and written into the form's fields, and an encoding is accepted only
 * when cdisasm decodes the bytes again as the same mnemonic with the same
 * operands. Of the forms that take the operands, the shortest is used; on
 * a tie a dedicated form wins over an alternative one (a memory-operand
 * form used with a register, an li-sized immediate form), as rx-elf-as
 * chooses, else the first in table order.
 *
 * The syntax is what objdump prints, which rx-elf-as also takes:
 *   "mov.l #0x12345678, r1", "add 16[r2].l, r3", "mov.b [r1, r2], r3",
 *   "bra.a 0x8070c" (targets are absolute: numbers or labels).
 * A mnemonic without its size takes .l ("mov", "push"); a branch without
 * its size (bra, bsr, beq, bgt, ...) takes the shortest of .s .b .w .a.
 * Memory without a suffix ("[r1]") is the .l memex form or a mov-class
 * operand; ".ub" ".b" ".w" ".uw" ".l" select the others. Registers r0-r15
 * (sp = r0). objdump's "nop ; INSN" texts are written as INSN alone (';'
 * starts a comment).
 *
 * Instructions are a little-endian byte stream on every RX; the processor
 * mode bit 0 (the ...-be processors) only makes data (dw, dd) big-endian,
 * as rx-elf-as --mbig-endian-data. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_RX

#include <cdisasm/cdisasm_rx.h>

#define XR_TEXT 200

static void xr_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static void xr_lower(char *t)
{
    for (; *t; ++t) *t = (char)tolower((unsigned char)*t);
}

/* Whole-text name, case-insensitive. */
static int xr_is(const char *text, const char *name)
{
    for (; *text && *name; ++text, ++name)
        if (tolower((unsigned char)*text) != *name) return 0;
    return !*text && !*name;
}

/* "<prefix>N", N decimal below limit. */
static int xr_numbered(const char *text, const char *prefix, uint32_t limit, uint32_t *reg)
{
    size_t n = strlen(prefix), i;
    char *end;
    unsigned long v;
    for (i = 0; i < n; ++i)
        if (tolower((unsigned char)text[i]) != prefix[i]) return 0;
    if (!isdigit((unsigned char)text[n]) || (text[n] == '0' && text[n + 1])) return 0;
    v = strtoul(text + n, &end, 10);
    if (*end || v >= limit) return 0;
    *reg = (uint32_t)v;
    return 1;
}

static int xr_register(const char *text, uint32_t *reg)
{
    if (xr_is(text, "sp")) return *reg = 0, 1;
    return xr_numbered(text, "r", 16, reg);
}

static int xr_named(const char *text, const char *(CDISASM_CALL *name)(uint32_t), uint32_t limit, uint32_t *reg)
{
    uint32_t i;
    for (i = 0; i < limit; ++i)
        if (name(i) && xr_is(text, name(i))) return *reg = i, 1;
    return 0;
}

/* A text that names a register of any kind (so it is not an expression). */
static int xr_any_register(const char *text)
{
    uint32_t r;
    return xr_register(text, &r) || xr_numbered(text, "a", 2, &r) || xr_numbered(text, "dr", 16, &r) || xr_numbered(text, "drh", 16, &r) ||
           xr_numbered(text, "drl", 16, &r) || xr_named(text, cdisasm_rx_creg_name, 16, &r) || xr_named(text, cdisasm_rx_dcreg_name, 4, &r);
}

/* Expression: 1 done, 0 not an expression (a register), -1 error reported. */
static int xr_value(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    char t[XR_TEXT];
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    xr_copy(t, sizeof(t), text);
    xc_trim(t);
    if (!t[0] || strchr(t, '[') || xr_any_register(t)) return 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, t, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return -1;
    }
    if (ctx->unresolved) *unresolved = true;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

/* "#expr" */
static int xr_immediate(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    while (isspace((unsigned char)*text)) ++text;
    if (*text != '#') return 0;
    return xr_value(ctx, text + 1, value, unresolved);
}

/* "A-B" with both names of one kind. */
static int xr_pair(const char *text, char *a, char *b, size_t capacity)
{
    const char *dash = strchr(text, '-');
    size_t n;
    if (!dash || dash == text) return 0;
    n = (size_t)(dash - text);
    if (n >= capacity) return 0;
    memcpy(a, text, n);
    a[n] = 0;
    xr_copy(b, capacity, dash + 1);
    xc_trim(a);
    xc_trim(b);
    return a[0] && b[0];
}

/* "dsp[inner]suffix": 1 parsed. */
static int xr_memory(const char *text, char *dsp, char *inner, char *suffix, size_t capacity)
{
    const char *open = strchr(text, '['), *close;
    size_t n;
    if (!open) return 0;
    close = strchr(open, ']');
    if (!close || strchr(close + 1, '[')) return 0;
    n = (size_t)(open - text);
    if (n >= capacity || (size_t)(close - open) >= capacity) return 0;
    memcpy(dsp, text, n);
    dsp[n] = 0;
    memcpy(inner, open + 1, (size_t)(close - open - 1));
    inner[close - open - 1] = 0;
    xr_copy(suffix, capacity, close + 1);
    xc_trim(dsp);
    xc_trim(inner);
    xc_trim(suffix);
    return 1;
}

static int xr_suffix(const char *text, uint32_t *suffix)
{
    static const char *const names[7] = {"", ".b", ".w", ".l", ".ub", ".uw", ".d"};
    uint32_t i;
    for (i = 0; i < 7u; ++i)
        if (xr_is(text, names[i])) return *suffix = i, 1;
    return 0;
}

typedef struct xr_try_state {
    bool unresolved;   /* some value of this try is not known yet */
    bool brute;        /* a bfmov/bfmovz immediate: search the 16-bit field */
    bool skip[CDISASM_RX_MAX_OPERANDS]; /* operand not compared (unresolved) */
} xr_try_state;

static void xr_put(const cdisasm_rx_form *form, uint32_t i, int which, uint8_t *bytes, uint32_t value)
{
    const cdisasm_rx_field *fields = cdisasm_rx_fields();
    cdisasm_rx_field_put(&fields[which ? form->field_b[i] : form->field_a[i]], bytes, value);
}

/* One operand: writes its fields, fills the operand cdisasm must decode.
 * 1 done, 0 does not fit, -1 error reported. */
static int xr_operand(xc_context *ctx, const cdisasm_rx_form *form, uint32_t i, const char *text, uint64_t pc, uint8_t *bytes, cdisasm_rx_operand *op,
                      xr_try_state *st)
{
    char t[XR_TEXT], a[XR_TEXT], b[XR_TEXT], c[XR_TEXT];
    uint32_t r1 = 0, r2 = 0, sfx = 0, param = form->param[i];
    int64_t v = 0;
    bool unres = false;
    int r;
    xr_copy(t, sizeof(t), text);
    xc_trim(t);
    memset(op, 0, sizeof(*op));
    switch (form->kind[i]) {
        case CDISASM_RX_OPK_REG:
            if (!xr_register(t, &r1)) return 0;
            xr_put(form, i, 0, bytes, r1);
            op->type = CDISASM_RX_OP_REG, op->reg = (uint8_t)r1;
            return 1;
        case CDISASM_RX_OPK_MEMI:
        case CDISASM_RX_OPK_MEMD: {
            uint32_t want = param >> 4, scale = param & 15u;
            if (!xr_memory(t, a, b, c, sizeof(a)) || !xr_register(b, &r1) || !xr_suffix(c, &sfx)) return 0;
            if (sfx != want && !(sfx == CDISASM_RX_SUFFIX_NONE && want == CDISASM_RX_SUFFIX_L)) return 0;
            op->type = CDISASM_RX_OP_MEM, op->reg = (uint8_t)r1, op->size = (uint8_t)scale, op->suffix = (uint8_t)want;
            xr_put(form, i, 0, bytes, r1);
            if (form->kind[i] == CDISASM_RX_OPK_MEMI) return a[0] ? 0 : 1;
            if (!a[0]) return 0;
            if ((r = xr_value(ctx, a, &v, &unres)) <= 0) return r;
            if (unres) {
                st->unresolved = st->skip[i] = true;
                return 1;
            }
            if (!scale || v < 0 || v % (int64_t)scale) return 0;
            xr_put(form, i, 1, bytes, (uint32_t)(v / (int64_t)scale));
            op->has_disp = 1, op->value = v;
            return 1;
        }
        case CDISASM_RX_OPK_IMM:
        case CDISASM_RX_OPK_MVFACIMM:
        case CDISASM_RX_OPK_RACIMM:
        case CDISASM_RX_OPK_BFSUM:
        case CDISASM_RX_OPK_BFDIFF: {
            uint32_t scale = form->kind[i] == CDISASM_RX_OPK_IMM && param ? param : 1u;
            if ((r = xr_immediate(ctx, t, &v, &unres)) <= 0) return r;
            op->type = CDISASM_RX_OP_IMM, op->value = v;
            if (unres) {
                st->unresolved = st->skip[i] = true;
                return 1;
            }
            /* the encodings are compared in 32 bits: a value beyond them would wrap */
            if (v < -(int64_t)UINT32_MAX || v > (int64_t)UINT32_MAX) return 0;
            if (form->kind[i] == CDISASM_RX_OPK_BFSUM || form->kind[i] == CDISASM_RX_OPK_BFDIFF ||
                (form->operand_count > 0 && (form->kind[0] == CDISASM_RX_OPK_BFSUM))) {
                st->brute = true; /* bfmov: the three immediates share one field */
                return 1;
            }
            if (form->kind[i] == CDISASM_RX_OPK_MVFACIMM) xr_put(form, i, 0, bytes, (uint32_t)(v + 2) & 3u);
            else if (form->kind[i] == CDISASM_RX_OPK_RACIMM) xr_put(form, i, 0, bytes, (uint32_t)(v - 1));
            else {
                if (v % (int64_t)scale) return 0;
                xr_put(form, i, 0, bytes, (uint32_t)(v / (int64_t)scale));
            }
            return 1;
        }
        case CDISASM_RX_OPK_PCREL:
        case CDISASM_RX_OPK_PCREL3:
            if (t[0] == '#' || (r = xr_value(ctx, t, &v, &unres)) == 0) return 0;
            if (r < 0) return r;
            op->type = CDISASM_RX_OP_TARGET, op->value = (int64_t)(uint32_t)v;
            if (unres) {
                st->unresolved = st->skip[i] = true;
                return 1;
            }
            /* a 32-bit address (or one pc reaches without a wrap); others would wrap silently */
            if ((v < INT32_MIN || v > (int64_t)UINT32_MAX) && (int64_t)((uint64_t)v - pc) != (int64_t)(int32_t)(uint32_t)((uint64_t)v - pc)) return 0;
            v = (int64_t)(int32_t)(uint32_t)((uint64_t)v - pc);
            if (form->kind[i] == CDISASM_RX_OPK_PCREL3) {
                if (v < 3 || v > 10) return 0;
                v = v >= 8 ? v - 8 : v;
            }
            xr_put(form, i, 0, bytes, (uint32_t)v);
            return 1;
        case CDISASM_RX_OPK_RANGE:
        case CDISASM_RX_OPK_DRANGE:
        case CDISASM_RX_OPK_DCRANGE: {
            int ok;
            if (!xr_pair(t, a, b, sizeof(a))) return 0;
            if (form->kind[i] == CDISASM_RX_OPK_RANGE) ok = xr_register(a, &r1) && xr_register(b, &r2);
            else if (form->kind[i] == CDISASM_RX_OPK_DRANGE) ok = xr_numbered(a, "dr", 16, &r1) && xr_numbered(b, "dr", 16, &r2);
            else ok = xr_named(a, cdisasm_rx_dcreg_name, 4, &r1) && xr_named(b, cdisasm_rx_dcreg_name, 4, &r2);
            if (!ok) return 0;
            op->type = form->kind[i] == CDISASM_RX_OPK_RANGE ? CDISASM_RX_OP_RANGE : form->kind[i] == CDISASM_RX_OPK_DRANGE ? CDISASM_RX_OP_DRANGE : CDISASM_RX_OP_DCRANGE;
            op->reg = (uint8_t)r1, op->reg2 = (uint8_t)r2;
            xr_put(form, i, 0, bytes, r1);
            xr_put(form, i, 1, bytes, form->kind[i] == CDISASM_RX_OPK_RANGE ? r2 : r2 - r1);
            return form->kind[i] == CDISASM_RX_OPK_RANGE || r2 >= r1;
        }
        case CDISASM_RX_OPK_CREG:
        case CDISASM_RX_OPK_CREGD:
            if (!xr_named(t, cdisasm_rx_creg_name, 16, &r1)) return 0;
            op->type = CDISASM_RX_OP_CREG;
            break;
        case CDISASM_RX_OPK_PSW:
            if (!xr_named(t, cdisasm_rx_psw_name, 16, &r1)) return 0;
            op->type = CDISASM_RX_OP_PSW;
            break;
        case CDISASM_RX_OPK_ACC:
            if (!xr_numbered(t, "a", 2, &r1)) return 0;
            op->type = CDISASM_RX_OP_ACC;
            break;
        case CDISASM_RX_OPK_INDEX: {
            char *parts[2];
            if (!xr_memory(t, a, b, c, sizeof(a)) || a[0] || c[0] || xc_split(b, parts, 2) != 2 || !xr_register(parts[0], &r2) ||
                !xr_register(parts[1], &r1))
                return 0;
            op->type = CDISASM_RX_OP_INDEX, op->reg = (uint8_t)r1, op->reg2 = (uint8_t)r2;
            xr_put(form, i, 0, bytes, r2);
            xr_put(form, i, 1, bytes, r1);
            return 1;
        }
        case CDISASM_RX_OPK_POSTINC:
        case CDISASM_RX_OPK_PREDEC:
        case CDISASM_RX_OPK_IND: {
            size_t n;
            char *p = b;
            if (!xr_memory(t, a, b, c, sizeof(a)) || a[0] || c[0]) return 0;
            n = strlen(p);
            if (form->kind[i] == CDISASM_RX_OPK_POSTINC) {
                if (!n || p[n - 1] != '+') return 0;
                p[n - 1] = 0;
            } else if (form->kind[i] == CDISASM_RX_OPK_PREDEC) {
                if (*p != '-') return 0;
                ++p;
            }
            if (!xr_register(xc_trim(p), &r1)) return 0;
            op->type = form->kind[i] == CDISASM_RX_OPK_POSTINC ? CDISASM_RX_OP_POSTINC : form->kind[i] == CDISASM_RX_OPK_PREDEC ? CDISASM_RX_OP_PREDEC : CDISASM_RX_OP_IND;
            break;
        }
        case CDISASM_RX_OPK_DREG:
            if (!xr_numbered(t, "dr", 16, &r1)) return 0;
            op->type = CDISASM_RX_OP_DREG;
            break;
        case CDISASM_RX_OPK_DREGH:
            if (!xr_numbered(t, "drh", 16, &r1)) return 0;
            op->type = CDISASM_RX_OP_DREGH;
            break;
        case CDISASM_RX_OPK_DREGL:
            if (!xr_numbered(t, "drl", 16, &r1)) return 0;
            op->type = CDISASM_RX_OP_DREGL;
            break;
        case CDISASM_RX_OPK_DCREG:
            if (!xr_named(t, cdisasm_rx_dcreg_name, 4, &r1)) return 0;
            op->type = CDISASM_RX_OP_DCREG;
            break;
        default: return 0;
    }
    op->reg = (uint8_t)r1;
    xr_put(form, i, 0, bytes, r1);
    return 1;
}

static int xr_same(const cdisasm_rx_operand *want, const cdisasm_rx_operand *got)
{
    if (want->type != got->type) return 0;
    switch (want->type) {
        case CDISASM_RX_OP_IMM:
        case CDISASM_RX_OP_TARGET: return (uint32_t)want->value == (uint32_t)got->value;
        case CDISASM_RX_OP_MEM:
            return want->reg == got->reg && want->suffix == got->suffix && want->has_disp == got->has_disp && (!want->has_disp || want->value == got->value);
        case CDISASM_RX_OP_RANGE:
        case CDISASM_RX_OP_INDEX:
        case CDISASM_RX_OP_DRANGE:
        case CDISASM_RX_OP_DCRANGE: return want->reg == got->reg && want->reg2 == got->reg2;
        default: return want->reg == got->reg;
    }
}

/* The bytes decode as the form's mnemonic with the wanted operands. */
static int xr_check(const cdisasm_rx_form *form, const uint8_t *bytes, uint64_t pc, const cdisasm_rx_operand *want, const xr_try_state *st)
{
    cdisasm_rx_instruction in;
    uint32_t i;
    if (cdisasm_rx_decode(CDISASM_RX_CPU_RXV3_DFPU, 0, bytes, form->length, pc, NULL, &in) != form->length) return 0;
    if (in.name_id != form->name_id || in.operand_count != form->operand_count) return 0;
    for (i = 0; i < form->operand_count; ++i)
        if (!st->skip[i] && !xr_same(&want[i], &in.operand[i])) return 0;
    return 1;
}

/* Encodes the operands with form id at pc: 1 done, 0 does not fit, -1 error reported. */
static int xr_try(xc_context *ctx, uint32_t id, char **operands, size_t count, uint64_t pc, uint8_t *bytes, bool *unresolved)
{
    const cdisasm_rx_form *form = &cdisasm_rx_forms()[id];
    cdisasm_rx_operand want[CDISASM_RX_MAX_OPERANDS];
    xr_try_state st;
    uint32_t i;
    if (count != form->operand_count) return 0;
    memset(&st, 0, sizeof(st));
    memset(bytes, 0, CDISASM_RX_MAX_LENGTH);
    memcpy(bytes, form->match, form->length < 8u ? form->length : 8u);
    for (i = 0; i < form->operand_count; ++i) {
        int r = xr_operand(ctx, form, i, operands[i], pc, bytes, &want[i], &st);
        if (r <= 0) return r;
    }
    /* fixed bits the operands' fields overlap stay as the form has them */
    for (i = 0; i < form->length && i < 8u; ++i) bytes[i] = (uint8_t)((bytes[i] & ~form->mask[i]) | form->match[i]);
    if (st.unresolved) {
        *unresolved = true;
        return 1;
    }
    if (st.brute) {
        /* bfmov / bfmovz: try every value of the 16-bit immediate field */
        const cdisasm_rx_field *f = &cdisasm_rx_fields()[form->field_a[0]];
        uint32_t at = f->pos[0] / 8u, u;
        for (u = 0; u < 0x10000u; ++u) {
            bytes[at] = (uint8_t)u, bytes[at + 1] = (uint8_t)(u >> 8);
            if (xr_check(form, bytes, pc, want, &st)) return 1;
        }
        return 0;
    }
    return xr_check(form, bytes, pc, want, &st);
}

static int xr_find_name(const char *name)
{
    uint32_t lo = 0, hi = cdisasm_rx_name_count();
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_rx_name(mid), name);
        if (!c) return (int)mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

int xc_encode_rx(xc_context *ctx, const char *word, const char *text)
{
    static const char *const branch_sizes[] = {".s", ".b", ".w", ".a", ".l"};
    char name[24], candidate[32], line[XR_TEXT], *operands[8];
    int names[8], name_count = 0, split, k;
    size_t count;
    uint32_t f, features = cdisasm_rx_cpu_features(ctx->processor), best_length = 0xFFu;
    uint8_t bytes[CDISASM_RX_MAX_LENGTH], best[CDISASM_RX_MAX_LENGTH];
    bool cpu_rejected = false, best_unresolved = false, best_alternative = false;
    const cdisasm_rx_form *forms = cdisasm_rx_forms();
    ctx->size = 0;
    ctx->catalog_verified = true;
    if (strlen(word) >= sizeof(name) || strlen(text) >= sizeof(line)) return xc_error(ctx, "RX statement too long");
    xr_copy(name, sizeof(name), word);
    xr_lower(name);
    xr_copy(line, sizeof(line), text);
    split = xc_split(line, operands, 8);
    if (split < 0) return xc_error(ctx, "invalid RX operands (unbalanced syntax or too many operands)");
    count = (size_t)split;
    if ((k = xr_find_name(name)) >= 0) names[name_count++] = k;
    if (!name_count && !strchr(name, '.')) {
        /* a branch without its size: the shortest that reaches; others: .l */
        int is_branch = 0;
        for (k = 0; k < 5; ++k) {
            snprintf(candidate, sizeof(candidate), "%s%s", name, branch_sizes[k]);
            if (name[0] == 'b' && strcmp(name, "bset") && strcmp(name, "bclr") && strcmp(name, "btst") && strcmp(name, "bnot") && xr_find_name(candidate) >= 0 &&
                (k != 4 || is_branch))
                names[name_count++] = xr_find_name(candidate), is_branch = 1;
        }
        if (!name_count) {
            snprintf(candidate, sizeof(candidate), "%s.l", name);
            if ((k = xr_find_name(candidate)) >= 0) names[name_count++] = k;
        }
    }
    if (!name_count) return xc_error(ctx, "unknown RX mnemonic '%s'", name);
    for (f = 0; f < cdisasm_rx_form_count(); ++f) {
        bool unresolved = false;
        int r, n, hit = 0;
        for (n = 0; n < name_count; ++n) hit |= forms[f].name_id == (uint16_t)names[n];
        /* the shortest form; on a tie a dedicated form over an alternative one (as rx-elf-as), else the first */
        if (!hit || forms[f].length > best_length) continue;
        if (forms[f].length == best_length && (!best_alternative || (forms[f].form_flags & CDISASM_RX_FORM_ALTERNATIVE))) continue;
        r = xr_try(ctx, f, operands, count, ctx->pc, bytes, &unresolved);
        if (r < 0) return 0;
        if (!r) continue;
        if (forms[f].features & ~features) {
            cpu_rejected = true;
            continue;
        }
        best_length = forms[f].length;
        best_alternative = (forms[f].form_flags & CDISASM_RX_FORM_ALTERNATIVE) != 0;
        best_unresolved = unresolved;
        memcpy(best, bytes, sizeof(best));
    }
    if (best_length == 0xFFu && count == 2 && (!strcmp(name, "add") || !strcmp(name, "sub")) && *xc_trim(operands[0]) == '#' &&
        strlen(operands[0]) + 8 < XR_TEXT && strlen(operands[1]) < XR_TEXT) {
        /* rx-elf-as: "add #imm, rd" is "add #imm, rd, rd", "sub #imm, rd" is "add #-imm, rd, rd" */
        char imm[XR_TEXT + 8], reg[XR_TEXT], *three[3];
        if (name[0] == 's') snprintf(imm, sizeof(imm), "#-(%s)", xc_trim(operands[0]) + 1);
        else snprintf(imm, sizeof(imm), "%s", xc_trim(operands[0]));
        xr_copy(reg, sizeof(reg), operands[1]);
        three[0] = imm, three[1] = reg, three[2] = reg;
        k = xr_find_name("add");
        for (f = 0; k >= 0 && f < cdisasm_rx_form_count(); ++f) {
            bool unresolved = false;
            int r;
            if (forms[f].name_id != (uint16_t)k || forms[f].operand_count != 3 || forms[f].length > best_length) continue;
            r = xr_try(ctx, f, three, 3, ctx->pc, bytes, &unresolved);
            if (r < 0) return 0;
            if (!r || (forms[f].features & ~features)) continue;
            best_length = forms[f].length;
            best_unresolved = unresolved;
            memcpy(best, bytes, sizeof(best));
        }
    }
    if (best_length == 0xFFu) {
        if (cpu_rejected) return xc_error(ctx, "%s: not available on %s", name, cdisasm_rx_cpu_name(ctx->processor));
        return xc_error(ctx, "%s: invalid operands", name);
    }
    if (best_unresolved && ctx->final) return xc_error(ctx, "undefined symbol in RX operand");
    memcpy(ctx->bytes, best, best_length);
    ctx->size = best_length;
    return 1;
}

int xc_rx_processor_valid(xc_context *ctx)
{
    if (!cdisasm_rx_cpu_name(ctx->processor)) return xc_error(ctx, "unknown RX processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode > 1u) return xc_error(ctx, "RX mode is 0 (little-endian data) or 1 (big-endian data)");
    return 1;
}

#else

int xc_encode_rx(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "RX support is disabled in this xxasm build");
}

int xc_rx_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "RX support is disabled in this xxasm build");
}

#endif
