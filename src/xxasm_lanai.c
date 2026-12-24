/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Lanai encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_lanai_forms()), each operand is parsed by its kind and written
 * into the form's fields, and an encoding is accepted only when the fields
 * hold every value exactly and cdisasm decodes the word again as an
 * instance of the form. The words are stored big-endian.
 *
 * Syntax is what llvm-objdump prints: "add %r1, 0x10000, %r3",
 * "add.f.ugt %r6, %r7, %r3", "ld -4[*%r6], %r3", "ld [%r6++], %r3",
 * "st.b %r3, [%r6 add %r7]", "ld [0x61234], %r3", "beq 0xc3f338",
 * "bf.r 0x1230", "bt %r22 add %rr2", "sne %r20", "popc %r14, %rr1",
 * "mov 0x12340000, %r3", "nop", "log_0". Registers: %r0-%r31 and %pc, %sp,
 * %fp, %rv, %rr1, %rr2, %rca. The BR target is an absolute address (a
 * number or a label); BRR takes the printed offset. Where two encodings
 * print the same, the one llvm-mc 21 chooses is used (offset 0 and
 * "[%rN op %r0]" without update use P=0 Q=0; and/mov 0xffffffff use the
 * high half). */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_LANAI

#include <cdisasm/cdisasm_lanai.h>

#define XN_TEXT 160

static void xn_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static char *xn_skip(char *p)
{
    while (isspace((unsigned char)*p)) ++p;
    return p;
}

/* Register at p ("%r6", "%pc", ...); returns the characters used, 0 when none. */
static size_t xn_register(const char *p, uint32_t *reg)
{
    static const struct {
        const char *name;
        uint32_t reg;
    } names[] = {{"pc", 2}, {"sp", 4}, {"fp", 5}, {"rv", 8}, {"rr1", 10}, {"rr2", 11}, {"rca", 15}};
    size_t i, n;
    if (*p != '%') return 0;
    ++p;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        n = strlen(names[i].name);
        if (!strncmp(p, names[i].name, n) && !isalnum((unsigned char)p[n]) && p[n] != '_') {
            *reg = names[i].reg;
            return n + 1;
        }
    }
    if (p[0] == 'r' && isdigit((unsigned char)p[1])) {
        uint32_t v = 0;
        n = 1;
        while (isdigit((unsigned char)p[n]) && n < 4) v = v * 10u + (uint32_t)(p[n++] - '0');
        if (isalnum((unsigned char)p[n]) || p[n] == '_' || v > 31u || (p[1] == '0' && n > 2)) return 0;
        *reg = v;
        return n + 1;
    }
    return 0;
}

static int xn_whole_register(const char *text, uint32_t *reg)
{
    char t[XN_TEXT];
    size_t n;
    xn_copy(t, sizeof(t), text);
    xc_trim(t);
    for (n = 0; t[n]; ++n) t[n] = (char)tolower((unsigned char)t[n]);
    n = xn_register(t, reg);
    return n && !t[n];
}

/* Number or expression; *unresolved set when it names an undefined symbol. */
static int xn_value(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    char t[XN_TEXT];
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    xn_copy(t, sizeof(t), text);
    xc_trim(t);
    if (!t[0] || strchr(t, '%') || strchr(t, '[')) return 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, t, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return -1;
    }
    *unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

typedef struct xn_mem {
    int rrm;          /* 1: "[base op index]" */
    uint32_t base, index, alu, mode;
    int64_t offset;
    bool unresolved;
    bool has_offset;  /* an explicit number before '[' */
} xn_mem;

static int xn_alu(const char *p, size_t *used, uint32_t *alu)
{
    uint32_t i;
    for (i = 9; i-- > 0;) { /* sha before sh, addc before add, subb before sub */
        const char *name = cdisasm_lanai_alu_name(i);
        size_t n = strlen(name);
        if (!strncmp(p, name, n) && isspace((unsigned char)p[n])) {
            *alu = i;
            *used = n;
            return 1;
        }
    }
    return 0;
}

/* Memory operand: "off[%rN]", "off[*%rN]", "off[%rN*]", "[%rN++]", "[--%rN]", "[%rN]",
 * "[%rN op %rM]", "[%rN* op %rM]", "[*%rN op %rM]". size: the access size. */
static int xn_memory(xc_context *ctx, const char *text, int64_t size, xn_mem *m)
{
    char t[XN_TEXT], *open, *close, *p;
    size_t n;
    int pre = 0, post = 0, inc = 0;
    memset(m, 0, sizeof(*m));
    xn_copy(t, sizeof(t), text);
    xc_trim(t);
    for (p = t; *p; ++p) *p = (char)tolower((unsigned char)*p);
    open = strchr(t, '[');
    close = strrchr(t, ']');
    if (!open || !close || close < open || *xn_skip(close + 1)) return 0;
    *close = 0;
    if (open != t) {
        int r;
        *open = 0;
        r = xn_value(ctx, t, &m->offset, &m->unresolved);
        if (r <= 0) return r;
        m->has_offset = true;
    }
    p = xn_skip(open + 1);
    if (!strncmp(p, "++", 2)) inc = 1, pre = 1, p = xn_skip(p + 2);
    else if (!strncmp(p, "--", 2)) inc = -1, pre = 1, p = xn_skip(p + 2);
    else if (*p == '*') pre = 1, p = xn_skip(p + 1);
    if (!(n = xn_register(p, &m->base))) return 0;
    p = xn_skip(p + n);
    if (!pre && !strncmp(p, "++", 2)) inc = 1, post = 1, p = xn_skip(p + 2);
    else if (!pre && !strncmp(p, "--", 2)) inc = -1, post = 1, p = xn_skip(p + 2);
    else if (!pre && *p == '*') post = 1, p = xn_skip(p + 1);
    if (*p) {
        if (inc || m->has_offset || !xn_alu(p, &n, &m->alu)) return 0;
        p = xn_skip(p + n);
        if (!(n = xn_register(p, &m->index)) || *xn_skip(p + n)) return 0;
        m->rrm = 1;
        m->mode = pre ? CDISASM_LANAI_MEM_PRE : post ? CDISASM_LANAI_MEM_POST : CDISASM_LANAI_MEM_OFFSET;
        if (m->mode == CDISASM_LANAI_MEM_OFFSET && m->index == 0) m->mode = CDISASM_LANAI_MEM_BASE;
        return 1;
    }
    if (inc) {
        if (m->has_offset) return 0;
        m->offset = inc * size;
        m->mode = pre ? CDISASM_LANAI_MEM_PRE : CDISASM_LANAI_MEM_POST;
        return 1;
    }
    m->mode = pre ? CDISASM_LANAI_MEM_PRE : post ? CDISASM_LANAI_MEM_POST : CDISASM_LANAI_MEM_OFFSET;
    if (m->mode == CDISASM_LANAI_MEM_OFFSET && !m->unresolved && m->offset == 0) m->mode = CDISASM_LANAI_MEM_BASE;
    return 1;
}

/* "[expression]" (an absolute address): 1, 0 when not of that shape, -1 on an expression error. */
static int xn_absolute(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    char t[XN_TEXT];
    size_t n;
    xn_copy(t, sizeof(t), text);
    xc_trim(t);
    n = strlen(t);
    if (n < 3 || t[0] != '[' || t[n - 1] != ']' || strchr(t, '%')) return 0;
    t[n - 1] = 0;
    return xn_value(ctx, t + 1, value, unresolved);
}

/* Writes one operand of kind into *word; 0 when it does not fit, -1 on an expression error. */
static int xn_put(xc_context *ctx, uint32_t kind, uint32_t form_word, const char *text, uint32_t *word, bool *unresolved)
{
    uint32_t reg;
    int64_t v = 0;
    bool unres = false;
    int r;
    xn_mem m;
    switch (kind) {
        case CDISASM_LANAI_OPK_RD:
        case CDISASM_LANAI_OPK_RS1:
        case CDISASM_LANAI_OPK_RS2:
            if (!xn_whole_register(text, &reg)) return 0;
            *word |= reg << (kind == CDISASM_LANAI_OPK_RD ? 23 : kind == CDISASM_LANAI_OPK_RS1 ? 18 : 11);
            return 1;
        case CDISASM_LANAI_OPK_JR: {
            char t[XN_TEXT], *p;
            uint32_t a, b;
            size_t n;
            xn_copy(t, sizeof(t), text);
            xc_trim(t);
            for (p = t; *p; ++p) *p = (char)tolower((unsigned char)*p);
            if (!(n = xn_register(t, &a))) return 0;
            p = xn_skip(t + n);
            if (strncmp(p, "add", 3) || !isspace((unsigned char)p[3])) return 0;
            p = xn_skip(p + 3);
            if (!(n = xn_register(p, &b)) || *xn_skip(p + n)) return 0;
            *word |= a << 18 | b << 11;
            return 1;
        }
        case CDISASM_LANAI_OPK_MEMRM:
        case CDISASM_LANAI_OPK_MEMSPLS2:
        case CDISASM_LANAI_OPK_MEMSPLS1: {
            int64_t size = kind == CDISASM_LANAI_OPK_MEMRM ? 4 : kind == CDISASM_LANAI_OPK_MEMSPLS2 ? 2 : 1;
            int bits = kind == CDISASM_LANAI_OPK_MEMRM ? 16 : 10;
            if (kind == CDISASM_LANAI_OPK_MEMRM && xn_absolute(ctx, text, &v, &unres) && !unres && (v & 3) && v >= 0 && v <= 0x7FFF) {
                /* "ld [0x72f7]": llvm-mc takes an unaligned absolute address that fits as offset[%r0] */
                *word |= (uint32_t)CDISASM_LANAI_MEM_OFFSET << 16 | (uint32_t)v;
                return 1;
            }
            if ((r = xn_memory(ctx, text, size, &m)) <= 0) return r;
            if (m.rrm) return 0;
            if (m.unresolved) *unresolved = true, m.offset = 0;
            if (m.mode == CDISASM_LANAI_MEM_BASE) m.offset = 0;
            if (m.offset < -(INT64_C(1) << (bits - 1)) || m.offset >= (INT64_C(1) << (bits - 1))) return 0;
            *word |= m.base << 18 | ((uint32_t)m.offset & ((UINT32_C(1) << bits) - 1u));
            *word |= m.mode << (kind == CDISASM_LANAI_OPK_MEMRM ? 16 : 10);
            return 1;
        }
        case CDISASM_LANAI_OPK_MEMRRM: {
            uint32_t e = form_word & 7u, alu_bits;
            int64_t size = (e >> 1) == 0 ? 2 : (e >> 1) == 1 ? 4 : 1;
            if ((r = xn_memory(ctx, text, size, &m)) <= 0) return r;
            if (!m.rrm) return 0;
            alu_bits = m.alu >= CDISASM_LANAI_ALU_SH ? 7u : m.alu;
            if (alu_bits != ((form_word >> 8) & 7u)) return 0;
            *word |= m.base << 18 | m.mode << 16 | m.index << 11;
            if (m.alu >= CDISASM_LANAI_ALU_SH) *word |= 1u << 7; /* as llvm-mc (and RR) encode sh / sha; the decoder ignores bit 7 here */
            if (m.alu == CDISASM_LANAI_ALU_SHA) *word |= 1u << 6;
            return 1;
        }
        default: break;
    }
    if (kind == CDISASM_LANAI_OPK_ADDR) {
        if ((r = xn_absolute(ctx, text, &v, &unres)) <= 0) return r;
        if (!unres && (v & 3) && v >= 0 && v <= 0x7FFF && (form_word >> 28) == 0xF) return 0; /* the RM form (above) */
    } else if ((r = xn_value(ctx, text, &v, &unres)) <= 0) {
        return r;
    }
    if (unres) {
        *unresolved = true;
        return 1;
    }
    switch (kind) {
        case CDISASM_LANAI_OPK_IMM:
            if (v < 0 || v > 0xFFFF) return 0;
            *word |= (uint32_t)v;
            return 1;
        case CDISASM_LANAI_OPK_IMMHI:
            if (v <= 0 || v > 0xFFFFFFFFll || (v & 0xFFFF)) return 0; /* 0 takes the low-half form, as llvm-mc does */
            *word |= (uint32_t)v >> 16;
            return 1;
        case CDISASM_LANAI_OPK_ANDLO: /* 0xffffffff takes the high-half form, as llvm-mc does */
            if (v < 0xFFFF0000ll || v >= 0xFFFFFFFFll) return 0;
            *word |= (uint32_t)v & 0xFFFFu;
            return 1;
        case CDISASM_LANAI_OPK_ANDHI:
            if (v < 0 || v > 0xFFFFFFFFll || (v & 0xFFFF) != 0xFFFF) return 0;
            *word |= (uint32_t)v >> 16;
            return 1;
        case CDISASM_LANAI_OPK_SHIFT:
            if (v < -0x8000 || v > 0x7FFF) return 0;
            *word |= (uint32_t)v & 0xFFFFu;
            return 1;
        case CDISASM_LANAI_OPK_ADDR:
        case CDISASM_LANAI_OPK_CONST21:
            if (v < 0 || v > 0x1FFFFF) return 0;
            *word |= ((uint32_t)v >> 16) << 18 | ((uint32_t)v & 0xFFFFu);
            return 1;
        case CDISASM_LANAI_OPK_TARGET:
            if (v < 0 || v > 0x1FFFFFF || (v & 3)) return 0;
            *word |= (uint32_t)v;
            return 1;
        case CDISASM_LANAI_OPK_ROFF:
            if (v < 0 || v > 0xFFFF || (v & 3)) return 0;
            *word |= (uint32_t)v;
            return 1;
        default: return 0;
    }
}

/* Encodes text with form id; 1 done, 0 does not fit, -1 error reported. */
static int xn_try(xc_context *ctx, uint32_t id, const xc_instruction *instruction)
{
    const cdisasm_lanai_form *form = &cdisasm_lanai_forms()[id];
    cdisasm_lanai_instruction decoded;
    uint32_t word = 0, i;
    bool unresolved = false;
    if (instruction->count != form->operand_count) return 0;
    for (i = 0; i < form->operand_count; ++i) {
        int r = xn_put(ctx, form->operand_kind[i], form->match, instruction->operands[i], &word, &unresolved);
        if (r <= 0) return r;
    }
    if (word & form->mask) return 0;
    word |= form->match;
    if (unresolved) {
        if (ctx->final) return xc_error(ctx, "undefined symbol in Lanai operand");
        word = form->match;
    } else if (!cdisasm_lanai_decode_word(word, ctx->pc, &decoded)) {
        return 0; /* decodes as this form or as one of its aliases (mov, nop, register branches) */
    }
    ctx->bytes[0] = (uint8_t)(word >> 24), ctx->bytes[1] = (uint8_t)(word >> 16), ctx->bytes[2] = (uint8_t)(word >> 8), ctx->bytes[3] = (uint8_t)word;
    ctx->size = 4;
    return 1;
}

int xc_encode_lanai(xc_context *ctx, const xc_instruction *instruction)
{
    char name[32];
    size_t i, n;
    uint32_t lo = 0, hi = cdisasm_lanai_name_count(), name_id, f;
    const cdisasm_lanai_form *forms = cdisasm_lanai_forms();
    int seen = 0;
    ctx->size = 0;
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "Lanai instruction at an address that is not a multiple of 4");
    n = strlen(instruction->mnemonic);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown Lanai mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_lanai_name(mid), name);
        if (!c) {
            lo = mid;
            break;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= cdisasm_lanai_name_count() || strcmp(cdisasm_lanai_name(lo), name)) return xc_error(ctx, "unknown Lanai mnemonic '%s'", instruction->mnemonic);
    name_id = lo;
    ctx->catalog_verified = true;
    for (f = 0; f < cdisasm_lanai_form_count(); ++f) {
        int r;
        if (forms[f].name_id != name_id) {
            if (seen) break;
            continue;
        }
        seen = 1;
        r = xn_try(ctx, f, instruction);
        if (r < 0) return 0;
        if (r > 0) return 1;
    }
    return xc_error(ctx, "%s: invalid operands", name);
}

int xc_lanai_processor_valid(xc_context *ctx)
{
    if (!cdisasm_lanai_cpu_name(ctx->processor)) return xc_error(ctx, "unknown Lanai processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_lanai(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "Lanai support is disabled in this xxasm build");
}

int xc_lanai_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Lanai support is disabled in this xxasm build");
}

#endif
