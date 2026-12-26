/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* NXP XGATE encoder.
 *
 * No catalog of its own: the encoder walks cdisasm's XGATE form table
 * (cdisasm_xgate_forms()), fills the fields of the first form whose operand
 * tokens accept the operands, and checks that cdisasm decodes the word as
 * the same form with the same operands.
 *
 * Syntax is what cdisasm prints (GNU objdump's), in any case:
 *   registers R0-R7, CCR, PC; immediates "#n";
 *   memory "(R2, #5)", "(R2, R3)", "(R2, R3+)", "(R2, -R3)";
 *   branch operands "*N" / "*+N" / "*-N" from the instruction's address, or
 *   the target address.
 * Also accepted:
 *   the manual's register aliases: MOV RD,RS; COM RD[,RS]; NEG RD[,RS];
 *   TST RS; CMP RS1,RS2; CPC RS1,RS2; BHS (BCC); BLO (BCS);
 *   16-bit immediates, two words (low then high): LDW RD,#n (LDL, LDH);
 *   ADD, AND, BIT, OR, SUB, XNOR RD,#n (the xxxL and xxxH instructions);
 *   CMP RS,#n (CMPL, CPCH). gas knows LDW, ADD, AND, SUB and CMP of these. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_XGATE

#include <cdisasm/cdisasm_xgate.h>

#define XG_TEXT 96
#define XG_KIND_EXPR 100u /* a bare expression: a branch target */
#define XG_KIND_STAR 101u /* "*N": value = N */

typedef struct xg_operand {
    uint8_t kind; /* CDISASM_XGATE_KIND_* or XG_KIND_* */
    uint8_t reg;
    uint8_t index;
    bool unresolved;
    int64_t value;
} xg_operand;

static int xg_register(const char *text)
{
    if ((text[0] == 'r' || text[0] == 'R') && text[1] >= '0' && text[1] <= '7' && !text[2]) return text[1] - '0';
    return -1;
}

static bool xg_equal(const char *text, const char *lower)
{
    for (; *text && *lower; ++text, ++lower)
        if (tolower((unsigned char)*text) != *lower) return false;
    return *text == *lower;
}

static int xg_eval(xc_context *ctx, const char *text, xg_operand *out)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    out->unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    out->value = (int64_t)v;
    return 1;
}

static int xg_parse(xc_context *ctx, const char *source, xg_operand *out)
{
    char buffer[XG_TEXT], *t, *p, *comma, *second;
    size_t n;
    int reg;
    memset(out, 0, sizeof(*out));
    n = strlen(source);
    if (n >= sizeof(buffer)) return xc_error(ctx, "XGATE operand too long");
    memcpy(buffer, source, n + 1);
    t = xc_trim(buffer);
    n = strlen(t);
    if (!n) return xc_error(ctx, "empty XGATE operand");
    if ((reg = xg_register(t)) >= 0) {
        out->kind = CDISASM_XGATE_KIND_REG;
        out->reg = (uint8_t)reg;
        return 1;
    }
    if (xg_equal(t, "ccr")) {
        out->kind = CDISASM_XGATE_KIND_CCR;
        return 1;
    }
    if (xg_equal(t, "pc")) {
        out->kind = CDISASM_XGATE_KIND_PC;
        return 1;
    }
    if (t[0] == '#') {
        out->kind = CDISASM_XGATE_KIND_IMM;
        p = xc_trim(t + 1);
        if (!*p) return xc_error(ctx, "empty XGATE immediate");
        return xg_eval(ctx, p, out);
    }
    if (t[0] == '*' && (!t[1] || t[1] == '+' || t[1] == '-' || isdigit((unsigned char)t[1]) || t[1] == ' ')) {
        out->kind = XG_KIND_STAR;
        p = xc_trim(t + 1);
        if (!*p) return 1;
        return xg_eval(ctx, p, out);
    }
    comma = t[0] == '(' && t[n - 1] == ')' ? strchr(t, ',') : NULL;
    if (comma && !strchr(comma + 1, ',')) {
        /* (Rb, #n) (Rb, Ri) (Rb, Ri+) (Rb, -Ri); anything else in parentheses is an expression */
        t[n - 1] = 0;
        *comma = 0;
        p = xc_trim(t + 1);
        second = xc_trim(comma + 1);
        if ((reg = xg_register(p)) >= 0) {
            size_t m = strlen(second);
            out->reg = (uint8_t)reg;
            if (second[0] == '#') {
                out->kind = CDISASM_XGATE_KIND_MEM_OFF;
                second = xc_trim(second + 1);
                if (!*second) return xc_error(ctx, "empty XGATE offset");
                return xg_eval(ctx, second, out);
            }
            out->kind = CDISASM_XGATE_KIND_MEM_IDX;
            if (second[0] == '-') {
                out->kind = CDISASM_XGATE_KIND_MEM_DEC;
                second = xc_trim(second + 1);
            } else if (m && second[m - 1] == '+') {
                out->kind = CDISASM_XGATE_KIND_MEM_INC;
                second[m - 1] = 0;
                second = xc_trim(second);
            }
            if ((reg = xg_register(second)) < 0) return xc_error(ctx, "invalid XGATE memory operand '%s' ((Rb, #n), (Rb, Ri), (Rb, Ri+), (Rb, -Ri))", source);
            out->index = (uint8_t)reg;
            return 1;
        }
        memcpy(buffer, source, strlen(source) + 1);
        t = xc_trim(buffer);
    }
    out->kind = XG_KIND_EXPR;
    return xg_eval(ctx, t, out);
}

/* The word of form for the operands; 0 when the operands do not fit (out of
 * range values are reported in *range). */
static int xg_build(xc_context *ctx, const cdisasm_xgate_form *form, const xg_operand *operand, size_t count, uint32_t *word, const char **range)
{
    uint32_t w = form->match, i;
    if (count != form->token_count) return 0;
    for (i = 0; i < form->token_count; ++i) {
        const xg_operand *op = &operand[i];
        int64_t v = op->unresolved ? 0 : op->value;
        switch (form->token[i]) {
            case CDISASM_XGATE_TOKEN_RD:
            case CDISASM_XGATE_TOKEN_RS:
            case CDISASM_XGATE_TOKEN_RT:
                if (op->kind != CDISASM_XGATE_KIND_REG) return 0;
                w |= (uint32_t)op->reg << (form->token[i] == CDISASM_XGATE_TOKEN_RD ? 8 : form->token[i] == CDISASM_XGATE_TOKEN_RS ? 5 : 2);
                break;
            case CDISASM_XGATE_TOKEN_CCR:
                if (op->kind != CDISASM_XGATE_KIND_CCR) return 0;
                break;
            case CDISASM_XGATE_TOKEN_PC:
                if (op->kind != CDISASM_XGATE_KIND_PC) return 0;
                break;
            case CDISASM_XGATE_TOKEN_IMM3:
                if (op->kind != CDISASM_XGATE_KIND_IMM) return 0;
                if (v < 0 || v > 7) return *range = "semaphore number out of range (0..7)", 0;
                w |= (uint32_t)v << 8;
                break;
            case CDISASM_XGATE_TOKEN_IMM4:
                if (op->kind != CDISASM_XGATE_KIND_IMM) return 0;
                if (v < 0 || v > 15) return *range = "shift count out of range (0..15; 0 shifts by 16)", 0;
                w |= (uint32_t)v << 4;
                break;
            case CDISASM_XGATE_TOKEN_IMM8:
                if (op->kind != CDISASM_XGATE_KIND_IMM) return 0;
                if (v < -128 || v > 255) return *range = "8-bit immediate out of range (-128..255)", 0;
                w |= (uint32_t)v & 0xFFu;
                break;
            case CDISASM_XGATE_TOKEN_MEM_OFF:
                if (op->kind != CDISASM_XGATE_KIND_MEM_OFF) return 0;
                if (v < 0 || v > 31) return *range = "offset out of range (0..31)", 0;
                w |= (uint32_t)op->reg << 5 | (uint32_t)v;
                break;
            case CDISASM_XGATE_TOKEN_MEM_IDX:
            case CDISASM_XGATE_TOKEN_MEM_INC:
            case CDISASM_XGATE_TOKEN_MEM_DEC:
                if (op->kind != CDISASM_XGATE_KIND_MEM_IDX + (form->token[i] - CDISASM_XGATE_TOKEN_MEM_IDX)) return 0;
                w |= (uint32_t)op->reg << 5 | (uint32_t)op->index << 2;
                break;
            case CDISASM_XGATE_TOKEN_REL9:
            case CDISASM_XGATE_TOKEN_REL10: {
                int64_t limit = form->token[i] == CDISASM_XGATE_TOKEN_REL9 ? 256 : 512, d;
                if (op->kind != XG_KIND_EXPR && op->kind != XG_KIND_STAR) return 0;
                if (op->unresolved) break;
                /* addresses are 16-bit: the distance is taken modulo 64 KB */
                d = op->kind == XG_KIND_STAR ? v : (int64_t)(int16_t)(uint16_t)((uint64_t)v - ctx->pc);
                if (op->kind == XG_KIND_EXPR && (v < 0 || v > 0xFFFF)) return *range = "branch target is not a 16-bit address", 0;
                if (d & 1) return *range = "branch target is not word aligned", 0;
                /* checked before the arithmetic: "*-9223372036854775808" must not overflow */
                if (d < -4 * limit || d > 4 * limit) return *range = "branch target out of range", 0;
                d = (d - 2) / 2;
                if (d < -limit || d >= limit) return *range = "branch target out of range", 0;
                w |= (uint32_t)d & (uint32_t)(2 * limit - 1);
                break;
            }
            default: return 0;
        }
    }
    *word = w;
    return 1;
}

/* cdisasm decodes word as form_id with the operands the statement gave. */
static bool xg_verify(xc_context *ctx, uint32_t word, uint32_t form_id, const xg_operand *operand, size_t count)
{
    cdisasm_xgate_instruction in;
    uint8_t bytes[2];
    size_t i;
    bytes[0] = (uint8_t)(word >> 8);
    bytes[1] = (uint8_t)word;
    if (cdisasm_xgate_decode(ctx->processor, 0, bytes, 2, ctx->pc & 0xFFFFu, NULL, &in) != 2) return false;
    if (in.form_id != form_id || in.operand_count != count) return false;
    for (i = 0; i < count; ++i) {
        const cdisasm_xgate_operand *got = &in.operand[i];
        const xg_operand *op = &operand[i];
        if (op->unresolved) continue;
        switch (got->kind) {
            case CDISASM_XGATE_KIND_REG:
                if (op->kind != got->kind || op->reg != got->reg) return false;
                break;
            case CDISASM_XGATE_KIND_IMM:
                if (op->kind != got->kind || (op->value != got->value && op->value + 256 != got->value)) return false;
                break;
            case CDISASM_XGATE_KIND_MEM_OFF:
                if (op->kind != got->kind || op->reg != got->reg || op->value != got->value) return false;
                break;
            case CDISASM_XGATE_KIND_MEM_IDX:
            case CDISASM_XGATE_KIND_MEM_INC:
            case CDISASM_XGATE_KIND_MEM_DEC:
                if (op->kind != got->kind || op->reg != got->reg || op->index != got->index) return false;
                break;
            case CDISASM_XGATE_KIND_REL:
                if (op->kind == XG_KIND_STAR ? op->value != got->offset : (uint16_t)op->value != got->value) return false;
                break;
            default:
                if (op->kind != got->kind) return false;
                break;
        }
    }
    return true;
}

static void xg_put(xc_context *ctx, uint32_t word)
{
    ctx->bytes[ctx->size++] = (uint8_t)(word >> 8);
    ctx->bytes[ctx->size++] = (uint8_t)word;
}

/* One instruction of the form table. */
static int xg_encode(xc_context *ctx, const char *name, const xg_operand *operand, size_t count)
{
    uint32_t name_id = cdisasm_xgate_name_id(name), id, word = 0;
    const char *range = NULL;
    size_t i;
    if (name_id == 0xFFFFFFFFu) return xc_error(ctx, "unknown XGATE mnemonic '%s'", name);
    for (id = 0; id < cdisasm_xgate_form_count(); ++id) {
        const cdisasm_xgate_form *form = &cdisasm_xgate_forms()[id];
        if (form->name_id != name_id || !xg_build(ctx, form, operand, count, &word, &range)) continue;
        if (!xg_verify(ctx, word, id, operand, count)) return xc_error(ctx, "%s: internal error: the encoding does not decode back", name);
        for (i = 0; i < count; ++i)
            if (operand[i].unresolved && ctx->final) return xc_error(ctx, "unresolved XGATE operand");
        xg_put(ctx, word);
        return 1;
    }
    if (range) return xc_error(ctx, "%s: %s", name, range);
    return xc_error(ctx, "%s: invalid operands", name);
}

static void xg_reg(xg_operand *out, unsigned reg)
{
    memset(out, 0, sizeof(*out));
    out->kind = CDISASM_XGATE_KIND_REG;
    out->reg = (uint8_t)reg;
}

int xc_encode_xgate(xc_context *ctx, const xc_instruction *instruction)
{
    /* 16-bit immediate pairs: name, low instruction, high instruction */
    static const char *const wide[][3] = {{"ldw", "ldl", "ldh"},    {"add", "addl", "addh"}, {"and", "andl", "andh"}, {"bit", "bitl", "bith"},
                                          {"or", "orl", "orh"},     {"sub", "subl", "subh"}, {"xnor", "xnorl", "xnorh"}, {"cmp", "cmpl", "cpch"}};
    xg_operand operand[CDISASM_XGATE_MAX_OPERANDS], alias[CDISASM_XGATE_MAX_OPERANDS];
    char name[12];
    size_t i, n = strlen(instruction->mnemonic), count = instruction->count;
    ctx->size = 0;
    if (n >= sizeof(name)) return xc_error(ctx, "unknown XGATE mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    if (count > CDISASM_XGATE_MAX_OPERANDS) return xc_error(ctx, "%s: too many operands", name);
    memset(operand, 0, sizeof(operand));
    for (i = 0; i < count; ++i)
        if (!xg_parse(ctx, instruction->operands[i], &operand[i])) return 0;
    ctx->catalog_verified = true;

    if (count == 2 && operand[0].kind == CDISASM_XGATE_KIND_REG && operand[1].kind == CDISASM_XGATE_KIND_IMM) {
        for (i = 0; i < sizeof(wide) / sizeof(wide[0]); ++i)
            if (!strcmp(name, wide[i][0])) {
                int64_t v = operand[1].unresolved ? 0 : operand[1].value;
                if (v < -32768 || v > 65535) return xc_error(ctx, "%s: 16-bit immediate out of range (-32768..65535)", name);
                alias[0] = operand[0];
                alias[1] = operand[1];
                alias[1].value = v & 0xFF;
                if (!xg_encode(ctx, wide[i][1], alias, 2)) return 0;
                alias[1].value = (v >> 8) & 0xFF;
                return xg_encode(ctx, wide[i][2], alias, 2);
            }
    }
    if (count && operand[0].kind == CDISASM_XGATE_KIND_REG && (count == 1 || operand[1].kind == CDISASM_XGATE_KIND_REG)) {
        bool two = count == 2;
        xg_reg(&alias[0], 0);
        xg_reg(&alias[1], 0);
        xg_reg(&alias[2], 0);
        if (!strcmp(name, "mov") && two) { /* OR RD, R0, RS */
            alias[0] = operand[0], alias[2] = operand[1];
            return xg_encode(ctx, "or", alias, 3);
        }
        if ((!strcmp(name, "com") || !strcmp(name, "neg")) && count <= 2) { /* XNOR / SUB RD, R0, RS */
            alias[0] = operand[0], alias[2] = operand[two ? 1 : 0];
            return xg_encode(ctx, name[0] == 'c' ? "xnor" : "sub", alias, 3);
        }
        if (!strcmp(name, "tst") && count == 1) { /* SUB R0, RS, R0 */
            alias[1] = operand[0];
            return xg_encode(ctx, "sub", alias, 3);
        }
        if ((!strcmp(name, "cmp") || !strcmp(name, "cpc")) && two) { /* SUB / SBC R0, RS1, RS2 */
            alias[1] = operand[0], alias[2] = operand[1];
            return xg_encode(ctx, name[1] == 'm' ? "sub" : "sbc", alias, 3);
        }
    }
    if (!strcmp(name, "bhs")) return xg_encode(ctx, "bcc", operand, count);
    if (!strcmp(name, "blo")) return xg_encode(ctx, "bcs", operand, count);
    if (!strcmp(name, "mov") || !strcmp(name, "com") || !strcmp(name, "neg") || !strcmp(name, "tst") || !strcmp(name, "cmp") || !strcmp(name, "cpc") ||
        !strcmp(name, "bit"))
        return xc_error(ctx, "%s: invalid operands", name);
    return xg_encode(ctx, name, operand, count);
}

int xc_xgate_processor_valid(xc_context *ctx)
{
    if (!cdisasm_xgate_cpu_name(ctx->processor)) return xc_error(ctx, "unknown XGATE processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_xgate(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "XGATE support is disabled in this xxasm build");
}

int xc_xgate_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "XGATE support is disabled in this xxasm build");
}

#endif
