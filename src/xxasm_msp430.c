/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* MSP430 encoder.
 *
 * No catalog of its own: the encoder looks the mnemonic up in cdisasm's
 * MSP430 form table (cdisasm_msp430_forms()), writes the addressing mode
 * of each operand (As/Ad bits, register, extension word) into the first
 * word, and accepts the encoding only when cdisasm decodes the words again
 * as the same form with the same length: so only what LLVM 21 decodes is
 * produced (no MSP430X instructions, no PUSH X(Rn), no MOV @Rn+ to memory).
 *
 * Syntax is what llvm-objdump prints and llvm-mc accepts:
 *   rN (also pc, sp, sr, cg), X(rN), &X, @rN, @rN+, #X, and a bare X:
 *   the symbolic mode X(PC). A bare number is the raw offset word, as the
 *   disassembler prints it ("mov 4369, r15"); an expression with a symbol
 *   or '$' is the target address, and the offset is computed from the
 *   address of the extension word, as llvm-mc does for labels.
 * #N with N one of 0, 1, 2, 4, 8, -1 (a literal number) uses the constant
 * generators r2/r3, as llvm-mc does (not in BR and CALL); other immediates, and any immediate
 * with a symbol, take an extension word (range -32768..65535).
 * Jump operands are target addresses: "jmp $+N" is N bytes from the jump,
 * as llvm-objdump prints it (llvm-mc reads "$+N" and a bare number as the
 * raw word offset instead: there, use labels).
 * Mnemonic suffix .w is accepted; .b selects byte operations. Also
 * accepted: the emulated instructions llvm-objdump prints (ret, pop, br,
 * nop, clr, inc, incd, dec, decd, adc, sbc, dadc, tst, inv, clrc, setc,
 * clrn, setn, clrz, setz, dint, eint), rla/rlc (add/addc src, src), and
 * jz/jnz/jc/jnc. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_MSP430

#include <cdisasm/cdisasm_msp430.h>

#define XM_TEXT 160

enum { XM_NONE, XM_REG, XM_INDEXED, XM_SYMBOLIC, XM_ABSOLUTE, XM_INDIRECT, XM_POSTINC, XM_IMMEDIATE };

typedef struct xm_operand {
    int kind;
    uint8_t reg;
    int64_t value;   /* as evaluated (two's complement 64-bit) */
    bool unresolved;
    bool symbolic;   /* names a symbol or '$' */
} xm_operand;

static void xm_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static int xm_regnum(const char *s, uint8_t *reg)
{
    static const char *const special[4] = {"pc", "sp", "sr", "cg"};
    char lower[8];
    char *end;
    long v;
    size_t i;
    for (i = 0; s[i] && i + 1 < sizeof(lower); ++i) lower[i] = (char)tolower((unsigned char)s[i]);
    if (s[i]) return 0;
    lower[i] = 0;
    for (i = 0; i < 4; ++i)
        if (!strcmp(lower, special[i])) return *reg = (uint8_t)i, 1;
    if (lower[0] != 'r' || !isdigit((unsigned char)lower[1])) return 0;
    v = strtol(lower + 1, &end, 10);
    if (*end || v < 0 || v > 15 || (lower[1] == '0' && lower[2])) return 0;
    *reg = (uint8_t)v;
    return 1;
}

static bool xm_symbolic(const char *t)
{
    const char *p = t;
    while (*p) {
        if (isdigit((unsigned char)*p)) {
            while (isalnum((unsigned char)*p) || *p == '_') ++p;
            continue;
        }
        if (isalpha((unsigned char)*p) || *p == '_' || *p == '.' || *p == '$' || *p == '@') return true;
        ++p;
    }
    return false;
}

static int xm_eval(xc_context *ctx, const char *text, xm_operand *op)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    ctx->unresolved = false;
    op->symbolic = xm_symbolic(text);
    if (!xc_eval(ctx, text, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    op->unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    op->value = (int64_t)v;
    return 1;
}

static int xm_parse(xc_context *ctx, const char *source, xm_operand *op)
{
    char t[XM_TEXT];
    size_t n;
    memset(op, 0, sizeof(*op));
    if (strlen(source) >= sizeof(t)) return xc_error(ctx, "MSP430 operand too long"); /* not silently truncated */
    xm_copy(t, sizeof(t), source);
    xc_trim(t);
    n = strlen(t);
    if (!n) return xc_error(ctx, "empty MSP430 operand");
    if (xm_regnum(t, &op->reg)) return op->kind = XM_REG, 1;
    if (t[0] == '@') {
        char *r = t + 1;
        bool inc = n > 1 && t[n - 1] == '+';
        if (inc) t[n - 1] = 0;
        xc_trim(r);
        if (!xm_regnum(r, &op->reg)) return xc_error(ctx, "invalid MSP430 register in '%s'", source);
        op->kind = inc ? XM_POSTINC : XM_INDIRECT;
        return 1;
    }
    if (t[0] == '#') {
        op->kind = XM_IMMEDIATE;
        return xm_eval(ctx, t + 1, op);
    }
    if (t[0] == '&') {
        op->kind = XM_ABSOLUTE;
        return xm_eval(ctx, t + 1, op);
    }
    if (t[n - 1] == ')') {
        /* X(rN): the last parenthesis group, when it names a register */
        char *open = strrchr(t, '(');
        if (open && open != t) {
            uint8_t reg;
            t[n - 1] = 0;
            *open = 0;
            {
                char *r = open + 1;
                xc_trim(r);
                if (xm_regnum(r, &reg)) {
                    xc_trim(t);
                    op->kind = XM_INDEXED;
                    op->reg = reg;
                    return xm_eval(ctx, t, op);
                }
            }
            *open = '(';
            t[n - 1] = ')';
        }
    }
    op->kind = XM_SYMBOLIC;
    return xm_eval(ctx, t, op);
}

/* 16-bit word of a value: -32768..65535. */
static int xm_word(int64_t v, uint16_t *w)
{
    if (v < -32768 || v > 65535) return 0;
    *w = (uint16_t)v;
    return 1;
}

typedef struct xm_encoding {
    uint16_t word[3];
    uint32_t length; /* bytes */
    uint16_t field_mask; /* first-word bits the operands set */
    bool unresolved;
} xm_encoding;

static int xm_constant(int64_t v, uint32_t *as, uint32_t *reg)
{
    switch (v) {
        case 0: *as = 0, *reg = 3; return 1;
        case 1: *as = 1, *reg = 3; return 1;
        case 2: *as = 2, *reg = 3; return 1;
        case -1: *as = 3, *reg = 3; return 1;
        case 4: *as = 2, *reg = 2; return 1;
        case 8: *as = 3, *reg = 2; return 1;
        default: return 0;
    }
}

/* Encodes an operand of the kind into e; 0 when the syntax does not fit the kind. */
static int xm_operand_put(xc_context *ctx, xm_encoding *e, uint32_t kind, const xm_operand *op, bool no_cg, const char **why)
{
    uint32_t as = 0, reg = op->reg, ext = 0;
    bool has_ext = false;
    uint16_t w = 0;
    int64_t v = op->value;
    bool dst = kind == CDISASM_MSP430_KIND_DST;
    switch (op->kind) {
        case XM_REG: as = 0; break;
        case XM_INDEXED: as = 1, has_ext = true; break;
        case XM_SYMBOLIC:
            as = 1, reg = 0, has_ext = true;
            /* a target address: the offset is taken from the extension word's address */
            if (op->symbolic && !op->unresolved) v = (int64_t)(((uint64_t)op->value - (ctx->pc + e->length)) & 0xFFFFu);
            break;
        case XM_ABSOLUTE: as = 1, reg = 2, has_ext = true; break;
        case XM_INDIRECT: as = 2; break;
        case XM_POSTINC: as = 3; break;
        case XM_IMMEDIATE:
            if (kind != CDISASM_MSP430_KIND_SRC && kind != CDISASM_MSP430_KIND_PUSH && kind != CDISASM_MSP430_KIND_CALL) {
                *why = "immediate operand not allowed here";
                return 0;
            }
            if (kind != CDISASM_MSP430_KIND_CALL && !no_cg && !op->symbolic && !op->unresolved && xm_constant(v, &as, &reg)) break;
            as = 3, reg = 0, has_ext = true;
            break;
        default: return 0;
    }
    if (dst && (as > 1)) {
        *why = "destination must be a register, X(rN), &X or a symbolic address";
        return 0;
    }
    if (has_ext) {
        if (op->unresolved) {
            e->unresolved = true;
            w = 0;
        } else if (!xm_word(v, &w)) {
            *why = "value out of range (-32768..65535)";
            return 0;
        }
        ext = w;
        e->word[e->length / 2] = (uint16_t)ext;
        e->length += 2;
    }
    if (kind == CDISASM_MSP430_KIND_SRC) {
        e->word[0] |= (uint16_t)(reg << 8 | as << 4);
        e->field_mask |= 0x0F30u;
    } else if (dst) {
        e->word[0] |= (uint16_t)(reg | as << 7);
        e->field_mask |= 0x008Fu;
    } else {
        e->word[0] |= (uint16_t)(reg | as << 4);
        e->field_mask |= 0x003Fu;
    }
    return 1;
}

/* Jump: the target address into the 10-bit word offset. */
static int xm_jump_put(xc_context *ctx, xm_encoding *e, const xm_operand *op, const char **why)
{
    int64_t d;
    if (op->kind != XM_SYMBOLIC) {
        *why = "jump target expected";
        return 0;
    }
    e->field_mask |= 0x03FFu;
    if (op->unresolved) return e->unresolved = true, 1;
    d = (int64_t)((uint64_t)op->value - (ctx->pc + 2u));
    if (d & 1) {
        *why = "jump target is odd";
        return 0;
    }
    d /= 2;
    if (d < -512 || d > 511) {
        *why = "jump target out of range";
        return 0;
    }
    e->word[0] |= (uint16_t)(d & 0x3FF);
    return 1;
}

/* Encodes form id, operands in slot order (NULL = fixed by alias), with alias fixed bits. */
static int xm_try(xc_context *ctx, uint32_t id, const xm_operand *const *ops, bool byte, const cdisasm_msp430_alias *alias, bool no_cg,
                  const char **why)
{
    const cdisasm_msp430_form *form = &cdisasm_msp430_forms()[id];
    xm_encoding e;
    cdisasm_msp430_instruction decoded;
    uint8_t bytes[6];
    uint32_t i;
    memset(&e, 0, sizeof(e));
    e.word[0] = form->match;
    e.length = 2;
    if (byte) {
        if (!form->has_byte) {
            *why = "no byte form";
            return 0;
        }
        e.word[0] |= 0x40u;
    }
    for (i = 0; i < form->operand_count; ++i) {
        if (!ops[i]) continue;
        if (form->kind[i] == CDISASM_MSP430_KIND_JUMP) {
            if (!xm_jump_put(ctx, &e, ops[i], why)) return 0;
        } else if (!xm_operand_put(ctx, &e, form->kind[i], ops[i], no_cg, why)) {
            return 0;
        }
    }
    if (alias) {
        if ((e.word[0] ^ alias->match) & alias->mask & e.field_mask) {
            *why = "operand not allowed by this emulated instruction";
            return 0;
        }
        e.word[0] = (uint16_t)((e.word[0] & ~alias->mask) | alias->match);
    }
    for (i = 0; i < e.length / 2; ++i) bytes[2 * i] = (uint8_t)e.word[i], bytes[2 * i + 1] = (uint8_t)(e.word[i] >> 8);
    if (e.unresolved && !ctx->final) {
        /* layout pass: the size only depends on the syntax */
        bytes[0] = (uint8_t)e.word[0], bytes[1] = (uint8_t)(e.word[0] >> 8);
        memcpy(ctx->bytes, bytes, e.length);
        ctx->size = e.length;
        return 1;
    }
    if (cdisasm_msp430_decode(ctx->processor, 0, bytes, e.length, ctx->pc, NULL, &decoded) != e.length || decoded.form_id != id) {
        *why = "addressing mode not available (LLVM does not decode this encoding)";
        return 0;
    }
    memcpy(ctx->bytes, bytes, e.length);
    ctx->size = e.length;
    return 1;
}

static int xm_named(xc_context *ctx, const char *name, bool byte, const xm_operand *ops, size_t count, const char **why)
{
    const cdisasm_msp430_form *forms = cdisasm_msp430_forms();
    uint32_t id, a;
    for (id = 0; id < cdisasm_msp430_form_count(); ++id) {
        const xm_operand *order[CDISASM_MSP430_MAX_OPERANDS] = {NULL, NULL};
        size_t i;
        if (strcmp(cdisasm_msp430_name(forms[id].name_id), name)) continue;
        if (count != forms[id].operand_count) {
            *why = "wrong number of operands";
            return 0;
        }
        for (i = 0; i < count; ++i) order[i] = &ops[i];
        return xm_try(ctx, id, order, byte, NULL, false, why);
    }
    /* emulated instructions: the alias table's names (with their .b) */
    for (a = 0; a < cdisasm_msp430_alias_count(); ++a) {
        const cdisasm_msp430_alias *al = &cdisasm_msp430_aliases()[a];
        const xm_operand *order[CDISASM_MSP430_MAX_OPERANDS] = {NULL, NULL};
        const char *an;
        char full[24];
        uint32_t k;
        if (al->name_id == 0xFFFFu) continue;
        an = cdisasm_msp430_name(al->name_id);
        snprintf(full, sizeof(full), "%s%s", name, byte ? ".b" : "");
        if (strcmp(an, full)) continue;
        if (count != al->operand_count) {
            *why = "wrong number of operands";
            continue;
        }
        for (k = 0; k < al->operand_count; ++k) order[al->operand[k]] = &ops[k];
        /* "br #N" always takes an extension word, as llvm-mc writes it */
        if (xm_try(ctx, al->form_id, order, false, al, true, why)) return 1;
    }
    return 0;
}

int xc_encode_msp430(xc_context *ctx, const xc_instruction *instruction)
{
    static const char *const jumps[][2] = {{"jz", "jeq"}, {"jnz", "jne"}, {"jc", "jhs"}, {"jnc", "jlo"}};
    xm_operand ops[3];
    char name[32];
    size_t i, count = instruction->count, n;
    bool byte = false;
    const char *why = "no form";
    ctx->size = 0;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "MSP430 instruction at an odd address");
    if (count > 2) return xc_error(ctx, "too many operands");
    n = strlen(instruction->mnemonic);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown MSP430 mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    if (n > 2 && name[n - 2] == '.' && (name[n - 1] == 'b' || name[n - 1] == 'w')) {
        byte = name[n - 1] == 'b';
        name[n - 2] = 0;
    }
    for (i = 0; i < count; ++i)
        if (!xm_parse(ctx, instruction->operands[i], &ops[i])) return 0;
    ctx->catalog_verified = true;
    for (i = 0; i < sizeof(jumps) / sizeof(jumps[0]); ++i)
        if (!strcmp(name, jumps[i][0])) strcpy(name, jumps[i][1]);
    if (!strcmp(name, "rla") || !strcmp(name, "rlc")) {
        /* add/addc src, src */
        if (count != 1) return xc_error(ctx, "%s: 1 operand expected", name);
        strcpy(name, name[2] == 'a' ? "add" : "addc");
        ops[1] = ops[0];
        count = 2;
    }
    if (xm_named(ctx, name, byte, ops, count, &why)) return 1;
    if (strcmp(why, "no form")) return xc_error(ctx, "%s: %s", instruction->mnemonic, why);
    return xc_error(ctx, "unknown MSP430 mnemonic '%s'", instruction->mnemonic);
}

int xc_msp430_processor_valid(xc_context *ctx)
{
    if (!cdisasm_msp430_cpu_name(ctx->processor)) return xc_error(ctx, "unknown MSP430 processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_msp430(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "MSP430 support is disabled in this xxasm build");
}

int xc_msp430_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "MSP430 support is disabled in this xxasm build");
}

#endif
