/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* OpenRISC 1000 (or1k / or1knd) encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_or1k_forms()), each operand is parsed by its kind and written
 * into the form's fields, and an encoding is accepted only when the fields
 * hold every value exactly and cdisasm decodes the word to the same form.
 *
 * The syntax is the one GNU objdump prints and or1k-elf-as accepts:
 *   l.addi r1,r1,-4           registers r0..r31, also sp (r1), fp (r2), lr (r9)
 *   l.sw -4(r1),r9            memory operand "displacement(register)"
 *   l.j 0x2000 / l.bf label   absolute target (a multiple of 4 away)
 *   l.adrp r3,0x4000          absolute address; its 8 KiB page is encoded
 *   lf.add.d r3,r4,r5,r6,r7,r9   64-bit FP register pairs "rN,rM" with
 *                             M = N + 1 or N + 2 (objdump prints r32/r33
 *                             past r31; they are accepted as it prints them)
 *   l.nop                     = l.nop 0
 *   hi(x) lo(x) ha(x)         the high / low / carry-adjusted high 16 bits
 * Immediates: 16-bit fields take -32768..65535 (the field holds the low 16
 * bits); a shift count is 0..63. Words are stored big-endian. Both
 * processors assemble the same instructions. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_OR1K

#include <cdisasm/cdisasm_or1k.h>

#define XO_TEXT 200
#define XO_PARTS 8

static void xo_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static void xo_lower(char *t)
{
    for (; *t; ++t) *t = (char)tolower((unsigned char)*t);
}

/* Whole-text register: r0..r(limit - 1), and the aliases sp, fp, lr. */
static int xo_register(const char *text, uint32_t limit, uint32_t *reg)
{
    char t[8], *end;
    unsigned long v;
    while (isspace((unsigned char)*text)) ++text;
    if (strlen(text) >= sizeof(t)) return 0;
    xo_copy(t, sizeof(t), text);
    xo_lower(t);
    xc_trim(t);
    if (!strcmp(t, "sp")) return *reg = 1, 1;
    if (!strcmp(t, "fp")) return *reg = 2, 1;
    if (!strcmp(t, "lr")) return *reg = 9, 1;
    if (t[0] != 'r' || !isdigit((unsigned char)t[1]) || (t[1] == '0' && t[2])) return 0;
    v = strtoul(t + 1, &end, 10);
    if (*end || v >= limit) return 0;
    *reg = (uint32_t)v;
    return 1;
}

/* Number or expression, with hi()/lo()/ha(): 1, 0 when empty or a register, -1 on an expression error. */
static int xo_value(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    char t[XO_TEXT], *p;
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    uint32_t reg;
    int part = 0;
    size_t n;
    if (strlen(text) >= sizeof(t)) return xc_error(ctx, "OpenRISC operand too long") - 1;
    xo_copy(t, sizeof(t), text);
    p = xc_trim(t);
    if (!p[0] || xo_register(p, 34, &reg)) return 0;
    n = strlen(p);
    if (n > 4 && p[n - 1] == ')' && (p[0] == 'h' || p[0] == 'l' || p[0] == 'H' || p[0] == 'L')) {
        char a = (char)tolower((unsigned char)p[0]), b = (char)tolower((unsigned char)p[1]);
        size_t open = p[2] == '(' ? 2 : 0, i;
        int depth = 0;
        if (open && ((a == 'h' && (b == 'i' || b == 'a')) || (a == 'l' && b == 'o'))) {
            /* the opening parenthesis must close at the end */
            for (i = open; i < n; ++i) {
                if (p[i] == '(') ++depth;
                else if (p[i] == ')' && !--depth) break;
            }
            if (i == n - 1) {
                part = a == 'l' ? 1 : b == 'i' ? 2 : 3;
                p[n - 1] = 0;
                p += 3;
            }
        }
    }
    ctx->unresolved = false;
    if (!xc_eval(ctx, p, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return -1;
    }
    *unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    if (part == 1) v &= 0xFFFFu;
    else if (part == 2) v = (v >> 16) & 0xFFFFu;
    else if (part == 3) v = ((v + 0x8000u) >> 16) & 0xFFFFu;
    *value = (int64_t)v;
    return 1;
}

/* "displacement(register)": 1, 0 not one, -1 error. */
static int xo_memory(xc_context *ctx, const char *text, uint32_t *reg, int64_t *value, bool *unresolved)
{
    char t[XO_TEXT], *p, *open = NULL, *q;
    size_t n;
    int depth = 0, r;
    if (strlen(text) >= sizeof(t)) return xc_error(ctx, "OpenRISC operand too long") - 1;
    xo_copy(t, sizeof(t), text);
    p = xc_trim(t);
    n = strlen(p);
    if (n < 4 || p[n - 1] != ')') return 0;
    for (q = p + n - 1; q >= p; --q) {
        if (*q == ')') ++depth;
        else if (*q == '(' && !--depth) {
            open = q;
            break;
        }
    }
    if (!open || open == p) return 0;
    p[n - 1] = 0;
    if (!xo_register(open + 1, 32, reg)) return 0;
    *open = 0;
    r = xo_value(ctx, p, value, unresolved);
    return r;
}

static int64_t xo_sext32(int64_t v)
{
    return (int64_t)(int32_t)(uint32_t)v;
}

/* Number of text operands an operand kind takes. */
static size_t xo_parts(uint32_t kind)
{
    return kind == CDISASM_OR1K_OPK_RDP || kind == CDISASM_OR1K_OPK_RAP || kind == CDISASM_OR1K_OPK_RBP ? 2u : 1u;
}

/* Field bits for one operand of kind at address pc. 1 done, 0 does not fit, -1 error. */
static int xo_put(xc_context *ctx, uint32_t kind, char **text, uint64_t pc, uint32_t *field, bool *unresolved)
{
    uint32_t reg = 0, reg2 = 0;
    int64_t v = 0;
    bool unres = false;
    int r;
    switch (kind) {
        case CDISASM_OR1K_OPK_RD:
        case CDISASM_OR1K_OPK_RA:
        case CDISASM_OR1K_OPK_RB:
            if (!xo_register(text[0], 32, &reg)) return 0;
            *field = reg << (kind == CDISASM_OR1K_OPK_RD ? 21 : kind == CDISASM_OR1K_OPK_RA ? 16 : 11);
            return 1;
        case CDISASM_OR1K_OPK_RDP:
        case CDISASM_OR1K_OPK_RAP:
        case CDISASM_OR1K_OPK_RBP:
            if (!xo_register(text[0], 32, &reg) || !xo_register(text[1], 34, &reg2)) return 0;
            if (reg2 != reg + 1u && reg2 != reg + 2u) return xc_error(ctx, "invalid register pair r%u,r%u: the second is the first + 1 or + 2", reg, reg2) - 1;
            *field = kind == CDISASM_OR1K_OPK_RDP ? reg << 21 | (reg2 - reg - 1u) << 10
                   : kind == CDISASM_OR1K_OPK_RAP ? reg << 16 | (reg2 - reg - 1u) << 9
                                                  : reg << 11 | (reg2 - reg - 1u) << 8;
            return 1;
        case CDISASM_OR1K_OPK_MEM:
        case CDISASM_OR1K_OPK_MEMS:
            if ((r = xo_memory(ctx, text[0], &reg, &v, &unres)) <= 0) return r;
            if (unres) *unresolved = true, v = 0;
            if (v < -32768 || v > 65535) return 0;
            if (kind == CDISASM_OR1K_OPK_MEM) *field = reg << 16 | ((uint32_t)v & 0xFFFFu);
            else *field = reg << 16 | (((uint32_t)v >> 11) & 31u) << 21 | ((uint32_t)v & 0x7FFu);
            return 1;
        default: break;
    }
    if ((r = xo_value(ctx, text[0], &v, &unres)) <= 0) return r;
    if (unres) {
        *unresolved = true;
        *field = 0;
        return 1;
    }
    switch (kind) {
        case CDISASM_OR1K_OPK_UIMM16:
        case CDISASM_OR1K_OPK_SIMM16:
            if (v < -32768 || v > 65535) return 0;
            *field = (uint32_t)v & 0xFFFFu;
            return 1;
        case CDISASM_OR1K_OPK_UIMM16S:
            if (v < -32768 || v > 65535) return 0;
            *field = (((uint32_t)v >> 11) & 31u) << 21 | ((uint32_t)v & 0x7FFu);
            return 1;
        case CDISASM_OR1K_OPK_UIMM6:
            if (v < 0 || v > 63) return 0;
            *field = (uint32_t)v;
            return 1;
        case CDISASM_OR1K_OPK_DISP26: {
            /* The address space is 32 bits wide and wraps. A target is either a 32-bit
             * address or within the field's reach of this instruction (code placed above
             * 4 GiB reaches its own labels); any other target would lose its high bits. */
            int64_t d = xo_sext32((int64_t)((uint64_t)v - (uint32_t)pc)), distance = (int64_t)((uint64_t)v - pc);
            if ((v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX) && (distance < -(INT64_C(1) << 27) || distance >= (INT64_C(1) << 27))) return 0;
            if (d & 3) return 0;
            d /= 4;
            if (d < -(INT64_C(1) << 25) || d >= (INT64_C(1) << 25)) return 0;
            *field = (uint32_t)d & UINT32_C(0x03FFFFFF);
            return 1;
        }
        case CDISASM_OR1K_OPK_ADRP: {
            /* Pages are 8 KiB: a 32-bit address has 19 page bits, the field 21. The signed
             * 19-bit page difference is sign-extended into the field; the decoder drops
             * the two extra bits again, so every page of the 32-bit space is reachable. */
            uint32_t delta = ((((uint32_t)v & ~UINT32_C(0x1FFF)) - ((uint32_t)pc & ~UINT32_C(0x1FFF))) >> 13) & UINT32_C(0x7FFFF);
            if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX) return 0;
            if (delta & UINT32_C(0x40000)) delta |= UINT32_C(0x180000);
            *field = delta;
            return 1;
        }
        default: return 0;
    }
}

/* Encodes operands with form id at pc: 1 done (*bits), 0 does not fit, -1 error reported. */
static int xo_try(xc_context *ctx, uint32_t id, char **operands, size_t count, uint64_t pc, uint32_t *bits, bool *unresolved)
{
    const cdisasm_or1k_form *form = &cdisasm_or1k_forms()[id];
    cdisasm_or1k_instruction in;
    uint32_t word = form->match, i;
    size_t at = 0, need = 0;
    bool unres = false;
    for (i = 0; i < form->operand_count; ++i) need += xo_parts(form->operand_kind[i]);
    if (count != need) return 0;
    for (i = 0; i < form->operand_count; ++i) {
        uint32_t field = 0, uses = cdisasm_or1k_operand_kind_bits(form->operand_kind[i]);
        int r = xo_put(ctx, form->operand_kind[i], operands + at, pc, &field, &unres);
        if (r <= 0) return r;
        if (field & ~uses) return 0;
        word |= field;
        at += xo_parts(form->operand_kind[i]);
    }
    if (unres) *unresolved = true;
    else if (cdisasm_or1k_decode_word(CDISASM_OR1K_CPU_OR1K, word, pc, &in) != 4 || in.form_id != id) return 0;
    *bits = word;
    return 1;
}

int xc_encode_or1k(xc_context *ctx, const char *word, const char *text)
{
    char name[24], line[XO_TEXT], *operands[XO_PARTS];
    uint32_t lo = 0, hi = cdisasm_or1k_name_count(), f, out = 0;
    const cdisasm_or1k_form *forms = cdisasm_or1k_forms();
    size_t count;
    int split;
    bool unresolved = false;
    ctx->size = 0;
    ctx->catalog_verified = true;
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "OpenRISC instruction at an address that is not a multiple of 4");
    if (strlen(word) >= sizeof(name)) return xc_error(ctx, "unknown OpenRISC mnemonic '%s'", word);
    if (strlen(text) >= sizeof(line)) return xc_error(ctx, "OpenRISC statement too long");
    xo_copy(name, sizeof(name), word);
    xo_lower(name);
    xo_copy(line, sizeof(line), text);
    split = xc_split(xc_trim(line), operands, XO_PARTS);
    if (split < 0) return xc_error(ctx, "invalid OpenRISC operands (unbalanced syntax or too many operands)");
    count = (size_t)split;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_or1k_name(mid), name);
        if (!c) {
            lo = mid;
            break;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= cdisasm_or1k_name_count() || strcmp(cdisasm_or1k_name(lo), name)) return xc_error(ctx, "unknown OpenRISC mnemonic '%s'", name);
    for (f = 0; f < cdisasm_or1k_form_count(); ++f) {
        int r;
        if (forms[f].name_id != lo) continue;
        r = xo_try(ctx, f, operands, count, ctx->pc, &out, &unresolved);
        if (r < 0) return 0;
        if (!r && !count && forms[f].operand_count == 1 && forms[f].operand_kind[0] == CDISASM_OR1K_OPK_UIMM16 && !strcmp(name, "l.nop")) {
            out = forms[f].match; /* "l.nop" is "l.nop 0" */
            r = 1;
        }
        if (!r) continue;
        if (unresolved && ctx->final) return xc_error(ctx, "undefined symbol in OpenRISC operand");
        ctx->bytes[0] = (uint8_t)(out >> 24), ctx->bytes[1] = (uint8_t)(out >> 16), ctx->bytes[2] = (uint8_t)(out >> 8), ctx->bytes[3] = (uint8_t)out;
        ctx->size = 4;
        return 1;
    }
    return xc_error(ctx, "%s: invalid operands", name);
}

int xc_or1k_processor_valid(xc_context *ctx)
{
    if (!cdisasm_or1k_cpu_name(ctx->processor)) return xc_error(ctx, "unknown OpenRISC processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode) return xc_error(ctx, "OpenRISC has no modes (mode must be 0)");
    return 1;
}

#else

int xc_encode_or1k(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "OpenRISC support is disabled in this xxasm build");
}

int xc_or1k_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "OpenRISC support is disabled in this xxasm build");
}

#endif
