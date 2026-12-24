/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* NEC SX-Aurora VE encoder.
 *
 * No catalog of its own: the forms of the mnemonic in cdisasm's table
 * (cdisasm_ve_forms(), tools/data/ve/ve_forms.txt) are tried in table
 * order. Each form lists the operand printers llvm-objdump uses; the
 * operands are matched to them (a vector mask "%vm0" and a zero sy may be
 * left out where llvm-objdump leaves them out), each is parsed back into
 * its field, and the word is accepted only when cdisasm decodes it again
 * as that form. Words are stored little-endian (8 bytes).
 *
 * Syntax is what llvm-objdump prints: "ld %s1, 8(%s2, %s3)",
 * "lea %s0, -8(, %s9)", "adds.l %s1, %s2, (63)0", "cmov.l.eq %s40, %s36, %s39",
 * "vadds.l %v1, %s2, %v3, %vm4", "lsv %v29(%s18), %s57", "smir %s0, %psw",
 * "brlt.l 36, 63, -301439136" (the displacement, not a target).
 * Registers: %s0-%s63, %v0-%v63, %vix, %vm0-%vm15 and the miscellaneous
 * registers %usrcc %psw %sar %pmmr %pmcr0-3 %pmc0-14. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_VE

#include <cdisasm/cdisasm_ve.h>

#define XV_TEXT 160
#define XV_OPS 8

typedef struct xv_state {
    xc_context *ctx;
    uint64_t word, set; /* bits given by operands so far */
    bool unresolved;
} xv_state;

/* lower case, no white space */
static void xv_squeeze(char *out, size_t capacity, const char *text)
{
    size_t n = 0;
    for (; *text && n + 1 < capacity; ++text)
        if (!isspace((unsigned char)*text)) out[n++] = (char)tolower((unsigned char)*text);
    out[n] = 0;
}

/* splits at top-level commas; 0 when too many */
static int xv_split(char *text, char *ops[XV_OPS], uint32_t *count)
{
    int depth = 0;
    char *p = text;
    *count = 0;
    if (!*text) return 1;
    ops[(*count)++] = text;
    for (; *p; ++p) {
        if (*p == '(') ++depth;
        else if (*p == ')') --depth;
        else if (*p == ',' && depth == 0) {
            if (*count >= XV_OPS) return 0;
            *p = 0;
            ops[(*count)++] = p + 1;
        }
    }
    return 1;
}

/* Word w decodes as an earlier form than f: same mnemonic and operands
 * (printers aside), so the same text. */
static int xv_same_text(uint64_t w, uint32_t f, uint64_t pc)
{
    cdisasm_ve_instruction a, b;
    uint32_t i;
    if (!cdisasm_ve_decode_word(w, pc, &a) || !cdisasm_ve_decode_as(w, f, pc, &b)) return 0;
    if (a.name_id != b.name_id || a.operand_count != b.operand_count) return 0;
    for (i = 0; i < a.operand_count; i++) {
        const cdisasm_ve_operand *x = &a.operand[i], *y = &b.operand[i];
        if (x->type != y->type || x->reg != y->reg || x->index_kind != y->index_kind || x->base_kind != y->base_kind || x->value != y->value ||
            x->index != y->index)
            return 0;
    }
    return 1;
}

static int xv_put(xv_state *s, uint32_t pos, uint32_t bits, uint64_t value)
{
    uint64_t m = (((uint64_t)1 << bits) - 1u) << pos, v = (value << pos) & m;
    if ((s->set & m) && (s->word & m & s->set) != (v & s->set)) return 0;
    s->word = (s->word & ~m) | v;
    s->set |= m;
    return 1;
}

/* "%<prefix>N" with N < limit */
static int xv_reg(const char *t, const char *prefix, uint32_t limit, uint32_t *reg)
{
    size_t n = strlen(prefix);
    uint32_t v = 0, i;
    if (t[0] != '%' || strncmp(t + 1, prefix, n)) return 0;
    t += 1 + n;
    if (!isdigit((unsigned char)t[0]) || (t[0] == '0' && t[1])) return 0;
    for (i = 0; t[i]; ++i) {
        if (!isdigit((unsigned char)t[i]) || i > 2) return 0;
        v = v * 10u + (uint32_t)(t[i] - '0');
    }
    if (v >= limit) return 0;
    *reg = v;
    return 1;
}

static int xv_sreg(const char *t, uint32_t *reg)
{
    static const struct {
        const char *name;
        uint8_t reg;
    } alias[] = {{"%fp", 9}, {"%lr", 10}, {"%sp", 11}, {"%outer", 12}, {"%tp", 14}, {"%got", 15}, {"%plt", 16}, {"%info", 17}};
    size_t i;
    if (!strncmp(t, "%vm", 3) || !strncmp(t, "%v", 2)) return 0;
    for (i = 0; i < sizeof(alias) / sizeof(alias[0]); ++i)
        if (!strcmp(t, alias[i].name)) return *reg = alias[i].reg, 1;
    return xv_reg(t, "s", 64, reg);
}

static int xv_vreg(const char *t, uint32_t *reg)
{
    if (!strcmp(t, "%vix")) return *reg = 255u, 1;
    if (!strncmp(t, "%vm", 3)) return 0;
    return xv_reg(t, "v", 64, reg);
}

static int xv_vmreg(const char *t, uint32_t *reg)
{
    return xv_reg(t, "vm", 16, reg);
}

static int xv_misc(const char *t, uint32_t *reg)
{
    uint32_t r;
    if (t[0] != '%') return 0;
    for (r = 0; r < 31u; ++r) {
        const char *n = cdisasm_ve_misc_register_name(r);
        if (n && !strcmp(t + 1, n)) return *reg = r, 1;
    }
    return 0;
}

/* a numeric expression: 1 ok, 0 not one */
static int xv_num(xv_state *s, const char *t, int64_t lo, int64_t hi, int64_t *value)
{
    uint64_t v = 0;
    bool saved = s->ctx->unresolved;
    if (!t[0] || strchr(t, '%') || strchr(t, '(')) return 0;
    s->ctx->unresolved = false;
    if (!xc_eval(s->ctx, t, &v)) {
        s->ctx->unresolved = saved;
        return 0;
    }
    if (s->ctx->unresolved) {
        s->unresolved = true;
        s->ctx->unresolved = true;
        *value = 0;
        return 1;
    }
    s->ctx->unresolved = saved;
    if ((int64_t)v < lo || (int64_t)v > hi) {
        /* allow an unsigned 32-bit spelling of a negative imm32 */
        if (lo == INT32_MIN && hi == INT32_MAX && v <= 0xFFFFFFFFu) {
            *value = (int64_t)(int32_t)(uint32_t)v;
            return 1;
        }
        return 0;
    }
    *value = (int64_t)v;
    return 1;
}

/* "(m)b" */
static int xv_mimm(xv_state *s, const char *t, uint32_t *field)
{
    char tmp[XV_TEXT];
    const char *close = strrchr(t, ')');
    int64_t m;
    size_t n;
    if (t[0] != '(' || !close || (close[1] != '0' && close[1] != '1') || close[2]) return 0;
    n = (size_t)(close - t - 1);
    if (n >= sizeof(tmp)) return 0;
    memcpy(tmp, t + 1, n), tmp[n] = 0;
    if (!xv_num(s, tmp, 0, 63, &m)) return 0;
    *field = (uint32_t)m | (close[1] == '0' ? 64u : 0u);
    return 1;
}

/* "disp(index, base)" and its shorter spellings: disp, index, base texts
 * (empty when absent); 0 on a syntax error */
static int xv_mem_split(const char *t, char *disp, char *index, char *base, int *has_paren, int *has_comma)
{
    const char *open = strchr(t, '('), *comma;
    size_t n = strlen(t);
    *has_paren = 0, *has_comma = 0;
    disp[0] = index[0] = base[0] = 0;
    if (!open) {
        if (n >= XV_TEXT) return 0;
        memcpy(disp, t, n + 1);
        return 1;
    }
    /* every piece fits XV_TEXT: the squeezed operand text may be up to 2 * XV_TEXT long */
    if (t[n - 1] != ')' || strchr(open + 1, '(') || n >= XV_TEXT) return 0;
    memcpy(disp, t, (size_t)(open - t)), disp[open - t] = 0;
    *has_paren = 1;
    comma = strchr(open, ',');
    if (comma) {
        *has_comma = 1;
        memcpy(index, open + 1, (size_t)(comma - open - 1)), index[comma - open - 1] = 0;
        memcpy(base, comma + 1, (size_t)(t + n - 1 - comma - 1)), base[t + n - 1 - comma - 1] = 0;
    } else {
        memcpy(index, open + 1, (size_t)(t + n - 1 - open - 1)), index[t + n - 1 - open - 1] = 0;
    }
    return 1;
}

static int xv_disp(xv_state *s, const char *d)
{
    int64_t v = 0;
    if (d[0] && !xv_num(s, d, INT32_MIN, INT32_MAX, &v)) return 0;
    return xv_put(s, 0, 32, (uint64_t)(uint32_t)(int32_t)v);
}

/* the base: cz must match its presence */
static int xv_base(xv_state *s, uint64_t match, const char *b)
{
    uint32_t r;
    if ((match >> 39) & 1u) return b[0] && xv_sreg(b, &r) && xv_put(s, 32, 7, r);
    return !b[0];
}

static int xv_operand(xv_state *s, uint64_t match, uint32_t pk, const char *t)
{
    static const uint8_t pos7[3] = {48, 40, 32}, pos8[4] = {24, 16, 8, 0};
    uint32_t r, f;
    int64_t v;
    char d[XV_TEXT], ix[XV_TEXT], b[XV_TEXT];
    int paren, comma;
    if (pk >= CDISASM_VE_PK_SX && pk <= CDISASM_VE_PK_MZ) {
        uint32_t k = (pk - CDISASM_VE_PK_SX) / 3u, p = pos7[(pk - CDISASM_VE_PK_SX) % 3u];
        switch (k) {
            case 0: return xv_sreg(t, &r) && xv_put(s, p, 7, r);
            case 1: return xv_num(s, t, -64, 63, &v) && xv_put(s, p, 7, (uint64_t)v);
            case 2: return xv_num(s, t, 0, 127, &v) && xv_put(s, p, 7, (uint64_t)v);
            default: return xv_mimm(s, t, &f) && xv_put(s, p, 7, f);
        }
    }
    if (pk >= CDISASM_VE_PK_VVX && pk <= CDISASM_VE_PK_MVW) {
        uint32_t k = (pk - CDISASM_VE_PK_VVX) / 4u, p = pos8[(pk - CDISASM_VE_PK_VVX) % 4u];
        switch (k) {
            case 0: return xv_vreg(t, &r) && xv_put(s, p, 8, r);
            case 1: return xv_vmreg(t, &r) && xv_put(s, p, 8, r);
            case 2: return xv_num(s, t, 0, 255, &v) && xv_put(s, p, 8, (uint64_t)v);
            case 3: return xv_sreg(t, &r) && xv_put(s, p, 8, r);
            case 4: return xv_num(s, t, -64, 63, &v) && xv_put(s, p, 8, (uint64_t)v & 0x7Fu);
            default: return xv_mimm(s, t, &f) && xv_put(s, p, 8, f);
        }
    }
    switch (pk) {
        case CDISASM_VE_PK_RX:
        case CDISASM_VE_PK_RY:
        case CDISASM_VE_PK_RZ: return xv_misc(t, &r) && xv_put(s, pos7[pk - CDISASM_VE_PK_RX], 7, r);
        case CDISASM_VE_PK_OIY: return xv_num(s, t, -64, 63, &v) && v != 0 && xv_put(s, 40, 7, (uint64_t)v);
        case CDISASM_VE_PK_KVM:
        case CDISASM_VE_PK_OVM: return xv_vmreg(t, &r) && (pk == CDISASM_VE_PK_KVM || r) && xv_put(s, 48, 4, r);
        case CDISASM_VE_PK_I32: return xv_num(s, t, INT32_MIN, INT32_MAX, &v) && xv_put(s, 0, 32, (uint64_t)(uint32_t)(int32_t)v);
        case CDISASM_VE_PK_U32: return xv_num(s, t, 0, INT64_C(0xFFFFFFFF), &v) && xv_put(s, 0, 32, (uint64_t)v);
        case CDISASM_VE_PK_MASX:
            if (!xv_mem_split(t, d, ix, b, &paren, &comma) || !xv_disp(s, d) || !xv_base(s, match, b)) return 0;
            if (paren && !d[0] && !ix[0] && !comma) return 0;
            if ((match >> 47) & 1u) return ix[0] && xv_sreg(ix, &r) && xv_put(s, 40, 7, r);
            if (!ix[0]) return xv_put(s, 40, 7, 0);
            return xv_num(s, ix, -64, 63, &v) && xv_put(s, 40, 7, (uint64_t)v);
        case CDISASM_VE_PK_MAS:
        case CDISASM_VE_PK_MRRM:
        case CDISASM_VE_PK_MHM:
            if (!xv_mem_split(t, d, ix, b, &paren, &comma)) return 0;
            if (pk == CDISASM_VE_PK_MAS) {
                if (paren && (ix[0] || !comma)) return 0;
            } else {
                if (comma) return 0;
                memcpy(b, ix, strlen(ix) + 1);
                if (pk == CDISASM_VE_PK_MRRM && paren && !b[0]) return 0;
            }
            return xv_disp(s, d) && xv_base(s, match, b);
        case CDISASM_VE_PK_VIDX:
        case CDISASM_VE_PK_VIDXS: {
            const char *open = strchr(t, '(');
            size_t n = strlen(t);
            char vr[XV_TEXT];
            if (!open || t[n - 1] != ')' || n >= sizeof(vr) || n >= sizeof(ix)) return 0;
            memcpy(vr, t, (size_t)(open - t)), vr[open - t] = 0;
            memcpy(ix, open + 1, n - (size_t)(open - t) - 2), ix[n - (size_t)(open - t) - 2] = 0;
            if (!xv_vreg(vr, &r) || !xv_put(s, 24, 8, r)) return 0;
            if ((match >> 47) & 1u) return xv_sreg(ix, &r) && xv_put(s, 40, 7, r);
            if (pk == CDISASM_VE_PK_VIDX) return xv_num(s, ix, 0, 127, &v) && xv_put(s, 40, 7, (uint64_t)v);
            return xv_num(s, ix, -64, 63, &v) && xv_put(s, 40, 7, (uint64_t)v);
        }
        case CDISASM_VE_PK_VPYZ: {
            char *c;
            size_t n = strlen(t);
            if (t[0] != '(' || t[n - 1] != ')' || n >= sizeof(d)) return 0;
            memcpy(d, t + 1, n - 2), d[n - 2] = 0;
            c = strchr(d, ',');
            if (!c) return 0;
            *c = 0;
            return xv_vreg(d, &r) && xv_put(s, 16, 8, r) && xv_vreg(c + 1, &f) && xv_put(s, 8, 8, f);
        }
        default: return 0;
    }
}

static int xv_optional(uint32_t pk)
{
    return pk == CDISASM_VE_PK_OVM || pk == CDISASM_VE_PK_OIY;
}

/* printers k.. of form f against operands j..: 1 when they all fit */
static int xv_fit(xv_state *s, const cdisasm_ve_form *f, uint32_t k, char **ops, uint32_t j, uint32_t count)
{
    xv_state saved;
    if (k == f->operand_count) return j == count;
    saved = *s;
    if (j < count && xv_operand(s, f->match, f->printer[k], ops[j]) && xv_fit(s, f, k + 1, ops, j + 1, count)) return 1;
    *s = saved;
    if (xv_optional(f->printer[k])) {
        /* left out: the field is 0 */
        if ((f->printer[k] == CDISASM_VE_PK_OVM ? xv_put(s, 48, 4, 0) : xv_put(s, 40, 7, 0)) && xv_fit(s, f, k + 1, ops, j, count)) return 1;
        *s = saved;
    }
    return 0;
}

static uint32_t xv_name_id(const char *name)
{
    uint32_t lo = 0, hi = cdisasm_ve_name_count();
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_ve_name(mid), name);
        if (!c) return mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return 0xFFFFFFFFu;
}

int xc_encode_ve(xc_context *ctx, const char *mnemonic, const char *operands)
{
    char name[48], text[XV_TEXT * 2], *ops[XV_OPS];
    size_t i, n;
    uint32_t k, name_id, count = 0, nforms = 0;
    const cdisasm_ve_form *forms = cdisasm_ve_forms();
    const uint32_t *ids;
    ctx->size = 0;
    if ((ctx->pc & 7u) && ctx->final) return xc_error(ctx, "VE instruction at an address that is not a multiple of 8");
    n = strlen(mnemonic);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown VE mnemonic '%s'", mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)mnemonic[i]);
    name_id = xv_name_id(name);
    if (name_id == 0xFFFFFFFFu) return xc_error(ctx, "unknown VE mnemonic '%s'", mnemonic);
    xv_squeeze(text, sizeof(text), operands ? operands : "");
    if (!xv_split(text, ops, &count)) return xc_error(ctx, "%s: too many operands", name);
    ctx->catalog_verified = true;
    ids = cdisasm_ve_name_forms(name_id, &nforms);
    for (k = 0; k < nforms; ++k) {
        xv_state s;
        uint64_t w;
        uint32_t f = ids[k];
        memset(&s, 0, sizeof(s));
        s.ctx = ctx;
        s.word = 0;
        if (!xv_fit(&s, &forms[f], 0, ops, 0, count)) continue;
        if ((s.word & forms[f].mask & s.set) != (forms[f].match & s.set)) {
            if (!s.unresolved) continue;
        }
        w = (s.word & ~forms[f].mask) | forms[f].match;
        if (s.unresolved) {
            if (ctx->final) return xc_error(ctx, "undefined symbol in VE operand");
        } else if (cdisasm_ve_find_form(w) != f && !xv_same_text(w, f, ctx->pc)) {
            /* the bits llvm-objdump does not print are 0 here and an earlier
             * form takes the word: try the free selector bits (bits 55..47
             * and 39 the form neither fixes nor prints) */
            uint64_t fr = ~forms[f].mask & (UINT64_C(0xFF) << 48 | UINT64_C(1) << 47 | UINT64_C(1) << 39), sub;
            for (i = 0; i < forms[f].operand_count; ++i) fr &= ~cdisasm_ve_printer_mask(forms[f].printer[i]);
            for (sub = fr; sub; sub = (sub - 1) & fr)
                if (cdisasm_ve_find_form(w | sub) == f || xv_same_text(w | sub, f, ctx->pc)) break;
            if (!sub) continue;
            w |= sub;
        }
        for (i = 0; i < 8u; ++i) ctx->bytes[i] = (uint8_t)(w >> (8u * i));
        ctx->size = 8;
        return 1;
    }
    return xc_error(ctx, "%s: invalid operands", name);
}

int xc_ve_processor_valid(xc_context *ctx)
{
    if (!cdisasm_ve_cpu_name(ctx->processor)) return xc_error(ctx, "unknown VE processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_ve(xc_context *ctx, const char *mnemonic, const char *operands)
{
    (void)mnemonic;
    (void)operands;
    return xc_error(ctx, "VE support is disabled in this xxasm build");
}

int xc_ve_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "VE support is disabled in this xxasm build");
}

#endif
