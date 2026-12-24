/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* XCore (XMOS XS1) encoder.
 *
 * No catalog of its own: the forms of the mnemonic in cdisasm's table
 * (cdisasm_xcore_forms()) are tried in table order (16-bit forms before
 * PFIX-prefixed and long ones). The operand text is matched against the
 * form's printed template ("%0, %1[%2]", "t[%0]:pc, %1", "res[%0], r11"),
 * each operand is parsed by its kind, the register fields are packed in
 * the form's encoding (3R, 2R, 1R, RU6, ... and the long forms), and the
 * word is accepted only when cdisasm decodes it again as that form.
 * Halfwords are stored little-endian; a 32-bit instruction is its first
 * halfword, then the second.
 *
 * Syntax is what llvm-objdump prints: "add r1, r2, r3", "add r0, r0, 1",
 * "ldw r0, dp[5]", "ldw r1, r2[r3]", "init t[r2]:pc, r1", "outct res[r9], 6",
 * "shl r9, r2, 7" (a bit position: 1..8, 16, 24, 32), "bt r5, -5",
 * "bl 297989", "lmul r1, r0, r2, r3, r0, r0". Registers: r0-r11, cp, dp,
 * sp, lr. Branch and ldap immediates are the printed displacements in
 * halfwords (negative backward), not targets: llvm-objdump prints them so.
 * An immediate too large for 6 (10) bits takes the PFIX form. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_XCORE

#include <cdisasm/cdisasm_xcore.h>

#define XX_TEXT 200

/* lower case, no white space */
static void xx_squeeze(char *out, size_t capacity, const char *text)
{
    size_t n = 0;
    for (; *text && n + 1 < capacity; ++text)
        if (!isspace((unsigned char)*text)) out[n++] = (char)tolower((unsigned char)*text);
    out[n] = 0;
}

static int xx_register(const char *t, uint32_t *reg)
{
    static const char *const special[4] = {"cp", "dp", "sp", "lr"};
    uint32_t i, v = 0;
    for (i = 0; i < 4u; ++i)
        if (!strcmp(t, special[i])) return *reg = 12u + i, 1;
    if (t[0] != 'r' || !isdigit((unsigned char)t[1]) || (t[1] == '0' && t[2])) return 0;
    for (i = 1; t[i]; ++i) {
        if (!isdigit((unsigned char)t[i]) || i > 2) return 0;
        v = v * 10u + (uint32_t)(t[i] - '0');
    }
    if (v > 11u) return 0;
    *reg = v;
    return 1;
}

/* 1 value, 0 not a number (a register name), -1 expression error */
static int xx_value(xc_context *ctx, const char *t, int64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    uint32_t reg;
    if (!t[0] || xx_register(t, &reg) || strchr(t, '[') || strchr(t, ']') || strchr(t, ':')) return 0;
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

/* Splits text by the template: captures[k] receives operand %k. */
static int xx_match(const char *tmpl, const char *text, char captures[6][XX_TEXT])
{
    char t[XX_TEXT];
    const char *p;
    xx_squeeze(t, sizeof(t), tmpl);
    p = text;
    for (tmpl = t; *tmpl;) {
        if (tmpl[0] == '%' && tmpl[1] >= '0' && tmpl[1] <= '5') {
            char stop = tmpl[2];
            int depth = 0;
            size_t n = 0;
            uint32_t k = (uint32_t)(tmpl[1] - '0');
            while (*p && !(depth == 0 && *p == stop && stop)) {
                if (*p == '(') ++depth;
                else if (*p == ')') --depth;
                if (n + 1 >= XX_TEXT) return 0;
                captures[k][n++] = *p++;
            }
            captures[k][n] = 0;
            if (!n) return 0;
            tmpl += 2;
        } else {
            if (*p != *tmpl) return 0;
            ++p, ++tmpl;
        }
    }
    return *p == 0;
}

static void xx_r3(uint32_t a, uint32_t b, uint32_t c, uint32_t *h)
{
    *h |= ((a >> 2) + 3u * (b >> 2) + 9u * (c >> 2)) << 6 | (a & 3u) << 4 | (b & 3u) << 2 | (c & 3u);
}

static void xx_r2(uint32_t a, uint32_t b, uint32_t *h)
{
    uint32_t c = (a >> 2) + 3u * (b >> 2);
    if (c < 5u) *h |= (27u + c) << 6;
    else *h |= (27u + c - 5u) << 6 | 1u << 5;
    *h |= (a & 3u) << 2 | (b & 3u);
}

/* Encodes with form id; 1 done, 0 does not fit, -1 error reported. */
static int xx_try(xc_context *ctx, uint32_t id, const char *text)
{
    const cdisasm_xcore_form *form = &cdisasm_xcore_forms()[id];
    char cap[6][XX_TEXT];
    uint32_t f[6] = {0}, have = 0, i, word = 0, lo = 0, hi = 0;
    int64_t imm = 0;
    bool unresolved = false, has_imm = false;
    cdisasm_xcore_instruction decoded;
    uint32_t imm_bits, fmt = form->format;
    if (!xx_match(cdisasm_xcore_form_template(id), text, cap)) return 0;
    for (i = 0; i < form->operand_count; ++i) {
        uint32_t k = form->operand_kind[i], reg;
        int64_t v = 0;
        bool unres = false;
        int r;
        if (k >= CDISASM_XCORE_OPK_A && k <= CDISASM_XCORE_OPK_F) {
            uint32_t slot = k - CDISASM_XCORE_OPK_A;
            if (!xx_register(cap[i], &reg)) return 0;
            if ((have >> slot) & 1u && f[slot] != reg) return 0;
            f[slot] = reg, have |= 1u << slot;
            continue;
        }
        if (cap[i][0] == '-' && k != CDISASM_XCORE_OPK_N) return 0; /* "[-0]" is the negated form */
        r = xx_value(ctx, cap[i], &v, &unres);
        if (r <= 0) return r;
        if (k == CDISASM_XCORE_OPK_BU || k == CDISASM_XCORE_OPK_CU || k == CDISASM_XCORE_OPK_BB || k == CDISASM_XCORE_OPK_CB) {
            uint32_t slot = k == CDISASM_XCORE_OPK_BU || k == CDISASM_XCORE_OPK_BB ? 1u : 2u, field = 0;
            if (unres) return ctx->final ? xc_error(ctx, "undefined symbol in XCore operand") : 0;
            if (k == CDISASM_XCORE_OPK_BU || k == CDISASM_XCORE_OPK_CU) {
                if (v < 0 || v > 11) return 0;
                field = (uint32_t)v;
            } else {
                for (field = 1; field < 12u && cdisasm_xcore_bitp(field) != (uint64_t)v; ++field) {
                }
                if (field >= 12u) return 0; /* 32 is field 11 (field 0 also prints 32) */
            }
            f[slot] = field, have |= 1u << slot;
            continue;
        }
        if (unres) unresolved = true, v = 0;
        if (k == CDISASM_XCORE_OPK_N) {
            if (v > 0 || v == INT64_MIN) return 0;
            v = -v;
        } else if (v < 0) {
            return 0;
        }
        imm = v, has_imm = true;
    }
    imm_bits = fmt == CDISASM_XCORE_FMT_U10 ? 10u : fmt == CDISASM_XCORE_FMT_PU10 ? 20u : fmt == CDISASM_XCORE_FMT_PRU6 || fmt == CDISASM_XCORE_FMT_PRU6L || fmt == CDISASM_XCORE_FMT_PU6 ? 16u : 6u;
    if (has_imm && imm >= (INT64_C(1) << imm_bits)) return 0;
    for (i = 0; i < 6u; ++i)
        if (f[i] > 15u) return 0;
    switch (fmt) {
        case CDISASM_XCORE_FMT_R3:
        case CDISASM_XCORE_FMT_L3R:
        case CDISASM_XCORE_FMT_L4R:
        case CDISASM_XCORE_FMT_L5R:
        case CDISASM_XCORE_FMT_L6R:
            if (f[0] > 11u || f[1] > 11u || f[2] > 11u) return 0;
            xx_r3(f[0], f[1], f[2], &lo);
            if (fmt == CDISASM_XCORE_FMT_L4R) {
                if (f[3] > 11u) return 0;
                hi = f[3];
            } else if (fmt == CDISASM_XCORE_FMT_L5R) {
                if (f[3] > 11u || f[4] > 11u) return 0;
                xx_r2(f[3], f[4], &hi);
            } else if (fmt == CDISASM_XCORE_FMT_L6R) {
                if (f[3] > 11u || f[4] > 11u || f[5] > 11u) return 0;
                xx_r3(f[3], f[4], f[5], &hi);
            }
            break;
        case CDISASM_XCORE_FMT_R2:
        case CDISASM_XCORE_FMT_L2R:
            if (f[0] > 11u || f[1] > 11u) return 0;
            xx_r2(f[0], f[1], &lo);
            break;
        case CDISASM_XCORE_FMT_R1: lo = f[0]; break;
        case CDISASM_XCORE_FMT_R0: break;
        case CDISASM_XCORE_FMT_RU6:
        case CDISASM_XCORE_FMT_RU6L: lo = f[0] << 6 | (uint32_t)imm; break;
        case CDISASM_XCORE_FMT_U6:
        case CDISASM_XCORE_FMT_U10: lo = (uint32_t)imm; break;
        case CDISASM_XCORE_FMT_PRU6:
        case CDISASM_XCORE_FMT_PRU6L: lo = (uint32_t)imm >> 6, hi = f[0] << 6 | ((uint32_t)imm & 63u); break;
        case CDISASM_XCORE_FMT_PU6: lo = (uint32_t)imm >> 6, hi = (uint32_t)imm & 63u; break;
        case CDISASM_XCORE_FMT_PU10: lo = (uint32_t)imm >> 10, hi = (uint32_t)imm & 0x3FFu; break;
        default: return 0;
    }
    word = (lo | hi << 16);
    if (word & form->mask) return 0;
    word |= form->match;
    if (unresolved && ctx->final) return xc_error(ctx, "undefined symbol in XCore operand");
    if (!unresolved && (!cdisasm_xcore_decode_word(word, form->size, ctx->pc, &decoded) || decoded.form_id != id)) return 0;
    ctx->bytes[0] = (uint8_t)word, ctx->bytes[1] = (uint8_t)(word >> 8);
    if (form->size == 4u) ctx->bytes[2] = (uint8_t)(word >> 16), ctx->bytes[3] = (uint8_t)(word >> 24);
    ctx->size = form->size;
    return 1;
}

int xc_encode_xcore(xc_context *ctx, const char *mnemonic, const char *operands)
{
    char name[32], text[XX_TEXT];
    size_t i, n;
    uint32_t f, name_id = 0xFFFFFFFFu;
    const cdisasm_xcore_form *forms = cdisasm_xcore_forms();
    int seen = 0;
    ctx->size = 0;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "XCore instruction at an odd address");
    n = strlen(mnemonic);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown XCore mnemonic '%s'", mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)mnemonic[i]);
    for (f = 0; f < cdisasm_xcore_name_count(); ++f)
        if (!strcmp(cdisasm_xcore_name(f), name)) name_id = f;
    if (name_id == 0xFFFFFFFFu) return xc_error(ctx, "unknown XCore mnemonic '%s'", mnemonic);
    xx_squeeze(text, sizeof(text), operands ? operands : "");
    ctx->catalog_verified = true;
    for (f = 0; f < cdisasm_xcore_form_count(); ++f) {
        int r;
        if (forms[f].name_id != name_id) {
            if (seen) break;
            continue;
        }
        seen = 1;
        r = xx_try(ctx, f, text);
        if (r < 0) return 0;
        if (r > 0) return 1;
    }
    return xc_error(ctx, "%s: invalid operands", name);
}

int xc_xcore_processor_valid(xc_context *ctx)
{
    if (!cdisasm_xcore_cpu_name(ctx->processor)) return xc_error(ctx, "unknown XCore processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_xcore(xc_context *ctx, const char *mnemonic, const char *operands)
{
    (void)mnemonic;
    (void)operands;
    return xc_error(ctx, "XCore support is disabled in this xxasm build");
}

int xc_xcore_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "XCore support is disabled in this xxasm build");
}

#endif
