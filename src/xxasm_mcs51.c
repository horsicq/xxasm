/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Intel MCS-51 (8051/8052) encoder.
 *
 * No catalog of its own: the encoder looks the mnemonic up in cdisasm's
 * MCS-51 form table (cdisasm_mcs51_forms()), matches the operand classes,
 * writes the opcode fields (Rn, Ri, the addr11 page) and the operand bytes
 * (MOV direct, direct: source byte first; 16-bit operands high byte first),
 * and accepts the encoding only when cdisasm decodes the bytes again as the
 * same form, with the same length and the same operand values.
 *
 * Syntax is what cdisasm prints (Intel/Keil style), in any case:
 *   a, c, ab, dptr, r0-r7, @r0, @r1, @dptr, @a+dptr, @a+pc;
 *   #data (8-bit: -128..255, MOV DPTR: -32768..65535);
 *   direct: a number 0..255 or an SFR name of the processor (acc, psw, b, ...);
 *   bit: a bit address 0..255, a bit name (cy, ea, ri, ...), or BYTE.N with
 *        BYTE 0x20-0x2F or a bit-addressable SFR (number or name): 0x20.3, acc.7;
 *   /bit for ANL/ORL C;
 *   rel, addr11, addr16: the target address ("$" is the instruction address,
 *        so "sjmp $+5" is 5 bytes from the SJMP, as cdisasm prints with
 *        CDISASM_MCS51_FORMAT_RELATIVE); addr11 must be in the 2 KB page of
 *        the next instruction.
 * Also: "jmp ADDR" is LJMP and "call ADDR" is LCALL (always 3 bytes). SFR,
 * bit and register names are reserved words: they are not looked up as
 * symbols. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_MCS51

#include <cdisasm/cdisasm_mcs51.h>

#define XS_TEXT 160

/* operand classes */
enum { XS_A = 1, XS_C, XS_AB, XS_DPTR, XS_RN, XS_ATRI, XS_ATDPTR, XS_ATADPTR, XS_ATAPC, XS_IMM, XS_NBIT, XS_EXPR };

typedef struct xs_operand {
    int cls;
    uint8_t reg;
    char text[XS_TEXT]; /* IMM, NBIT: without '#' or '/'; EXPR */
} xs_operand;

static void xs_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

/* lower-cased, without blanks */
static void xs_squeeze(char *out, size_t capacity, const char *text)
{
    size_t n = 0;
    for (; *text && n + 1 < capacity; ++text)
        if (!isspace((unsigned char)*text)) out[n++] = (char)tolower((unsigned char)*text);
    out[n] = 0;
}

static int xs_parse(xc_context *ctx, const char *source, xs_operand *op)
{
    static const struct {
        const char *name;
        int cls;
    } fixed[] = {{"a", XS_A}, {"c", XS_C}, {"ab", XS_AB}, {"dptr", XS_DPTR}, {"@dptr", XS_ATDPTR}, {"@a+dptr", XS_ATADPTR}, {"@a+pc", XS_ATAPC}};
    char t[XS_TEXT], s[XS_TEXT];
    size_t i;
    memset(op, 0, sizeof(*op));
    if (strlen(source) >= sizeof(t)) return xc_error(ctx, "MCS-51 operand too long");
    xs_copy(t, sizeof(t), source);
    xc_trim(t);
    if (!*t) return xc_error(ctx, "empty MCS-51 operand");
    xs_squeeze(s, sizeof(s), t);
    for (i = 0; i < sizeof(fixed) / sizeof(fixed[0]); ++i)
        if (!strcmp(s, fixed[i].name)) return op->cls = fixed[i].cls, 1;
    if (s[0] == 'r' && s[1] >= '0' && s[1] <= '7' && !s[2]) return op->cls = XS_RN, op->reg = (uint8_t)(s[1] - '0'), 1;
    if (s[0] == '@') {
        if (s[1] == 'r' && (s[2] == '0' || s[2] == '1') && !s[3]) return op->cls = XS_ATRI, op->reg = (uint8_t)(s[2] - '0'), 1;
        return xc_error(ctx, "invalid MCS-51 indirect operand '%s' (@r0, @r1, @dptr, @a+dptr, @a+pc)", source);
    }
    if (t[0] == '#' || t[0] == '/') {
        char *rest = t + 1;
        op->cls = t[0] == '#' ? XS_IMM : XS_NBIT;
        xc_trim(rest);
        if (!*rest) return xc_error(ctx, "missing value in '%s'", source);
        xs_copy(op->text, sizeof(op->text), rest);
        return 1;
    }
    op->cls = XS_EXPR;
    xs_copy(op->text, sizeof(op->text), t);
    return 1;
}

/* Evaluates an expression; *unresolved when a symbol is not known yet. */
static int xs_eval(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    *unresolved = *unresolved || ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

static int xs_range(xc_context *ctx, int64_t v, int64_t low, int64_t high, bool unresolved, const char *what, const char *text)
{
    if (unresolved || (v >= low && v <= high)) return 1;
    return xc_error(ctx, "MCS-51 %s out of range (%lld..%lld): '%s'", what, (long long)low, (long long)high, text);
}

static int xs_direct(xc_context *ctx, const char *text, uint32_t *out, bool *unresolved)
{
    int32_t sfr = cdisasm_mcs51_sfr_from_name(ctx->processor, text);
    int64_t v = 0;
    if (sfr >= 0) return *out = (uint32_t)sfr, 1;
    if (!xs_eval(ctx, text, &v, unresolved) || !xs_range(ctx, v, 0, 255, *unresolved, "direct address", text)) return 0;
    *out = (uint32_t)v & 0xFFu;
    return 1;
}

static int xs_bit(xc_context *ctx, const char *source, uint32_t *out, bool *unresolved)
{
    char t[XS_TEXT];
    char *dot;
    int32_t named = cdisasm_mcs51_bit_from_name(ctx->processor, source);
    int64_t v = 0;
    if (named >= 0) return *out = (uint32_t)named, 1;
    xs_copy(t, sizeof(t), source);
    xc_trim(t);
    dot = strrchr(t, '.');
    if (dot && dot != t) {
        char *n = dot + 1;
        xc_trim(n);
        if (n[0] >= '0' && n[0] <= '7' && !n[1]) {
            uint32_t byte = 0, bit = (uint32_t)(n[0] - '0');
            *dot = 0;
            xc_trim(t);
            if (!xs_direct(ctx, t, &byte, unresolved)) return 0;
            if (*unresolved) return *out = 0, 1;
            if (byte >= 0x20u && byte <= 0x2Fu) *out = (byte - 0x20u) * 8u + bit;
            else if (byte >= 0x80u && !(byte & 7u)) *out = byte + bit;
            else return xc_error(ctx, "MCS-51 byte 0x%02x is not bit-addressable in '%s'", (unsigned)byte, source);
            return 1;
        }
    }
    if (!xs_eval(ctx, t, &v, unresolved) || !xs_range(ctx, v, 0, 255, *unresolved, "bit address", source)) return 0;
    *out = (uint32_t)v & 0xFFu;
    return 1;
}

static int xs_class_fits(uint32_t kind, int cls)
{
    switch (kind) {
        case CDISASM_MCS51_KIND_A: return cls == XS_A;
        case CDISASM_MCS51_KIND_C: return cls == XS_C;
        case CDISASM_MCS51_KIND_AB: return cls == XS_AB;
        case CDISASM_MCS51_KIND_DPTR: return cls == XS_DPTR;
        case CDISASM_MCS51_KIND_RN: return cls == XS_RN;
        case CDISASM_MCS51_KIND_ATRI: return cls == XS_ATRI;
        case CDISASM_MCS51_KIND_ATDPTR: return cls == XS_ATDPTR;
        case CDISASM_MCS51_KIND_ATADPTR: return cls == XS_ATADPTR;
        case CDISASM_MCS51_KIND_ATAPC: return cls == XS_ATAPC;
        case CDISASM_MCS51_KIND_IMM8:
        case CDISASM_MCS51_KIND_IMM16: return cls == XS_IMM;
        case CDISASM_MCS51_KIND_NBIT: return cls == XS_NBIT;
        case CDISASM_MCS51_KIND_DIRECT:
        case CDISASM_MCS51_KIND_BIT:
        case CDISASM_MCS51_KIND_REL:
        case CDISASM_MCS51_KIND_ADDR11:
        case CDISASM_MCS51_KIND_ADDR16: return cls == XS_EXPR;
        default: return 0;
    }
}

/* Encodes form id with the operands; 1 done, 0 error reported. */
static int xs_encode(xc_context *ctx, uint32_t id, const xs_operand *ops)
{
    const cdisasm_mcs51_form *form = &cdisasm_mcs51_forms()[id];
    uint8_t bytes[3] = {form->match, 0, 0};
    uint32_t want[CDISASM_MCS51_MAX_OPERANDS] = {0, 0, 0};
    uint8_t order[CDISASM_MCS51_MAX_OPERANDS] = {0, 1, 2};
    uint32_t i, pos = 1, next = (uint32_t)((ctx->pc + form->length) & 0xFFFFu);
    bool unresolved = false;
    cdisasm_mcs51_instruction decoded;
    if (form->flags & CDISASM_MCS51_FORM_SWAP) order[0] = 1, order[1] = 0;
    for (i = 0; i < form->operand_count; ++i) {
        uint32_t k = order[i], kind = form->kind[k], v = 0;
        const xs_operand *op = &ops[k];
        int64_t value = 0;
        bool u = false;
        switch (kind) {
            case CDISASM_MCS51_KIND_RN: bytes[0] |= op->reg; want[k] = op->reg; break;
            case CDISASM_MCS51_KIND_ATRI: bytes[0] |= op->reg; want[k] = op->reg; break;
            case CDISASM_MCS51_KIND_DIRECT:
                if (!xs_direct(ctx, op->text, &v, &u)) return 0;
                bytes[pos++] = (uint8_t)v;
                want[k] = v;
                break;
            case CDISASM_MCS51_KIND_BIT:
            case CDISASM_MCS51_KIND_NBIT:
                if (!xs_bit(ctx, op->text, &v, &u)) return 0;
                bytes[pos++] = (uint8_t)v;
                want[k] = v;
                break;
            case CDISASM_MCS51_KIND_IMM8:
            case CDISASM_MCS51_KIND_IMM16: {
                bool wide = kind == CDISASM_MCS51_KIND_IMM16;
                if (!xs_eval(ctx, op->text, &value, &u) ||
                    !xs_range(ctx, value, wide ? -32768 : -128, wide ? 65535 : 255, u, wide ? "16-bit immediate" : "8-bit immediate", op->text))
                    return 0;
                v = (uint32_t)value & (wide ? 0xFFFFu : 0xFFu);
                if (wide) bytes[pos++] = (uint8_t)(v >> 8);
                bytes[pos++] = (uint8_t)v;
                want[k] = v;
                break;
            }
            case CDISASM_MCS51_KIND_REL: {
                int64_t d;
                if (!xs_eval(ctx, op->text, &value, &u)) return 0;
                v = (uint32_t)value & 0xFFFFu;
                d = (int64_t)(int16_t)(uint16_t)((v - next) & 0xFFFFu);
                if (!u && (d < -128 || d > 127))
                    return xc_error(ctx, "MCS-51 relative branch target 0x%04x out of range (%lld bytes from the next instruction)", (unsigned)v, (long long)d);
                bytes[pos++] = (uint8_t)d;
                want[k] = v;
                break;
            }
            case CDISASM_MCS51_KIND_ADDR11:
                if (!xs_eval(ctx, op->text, &value, &u)) return 0;
                v = (uint32_t)value & 0xFFFFu;
                if (!u && (value < 0 || value > 0xFFFF || (v & 0xF800u) != (next & 0xF800u)))
                    return xc_error(ctx, "MCS-51 %s target 0x%llx is not in the 2 KB page of the next instruction (0x%04x)",
                                    cdisasm_mcs51_name(form->name_id), (unsigned long long)value, (unsigned)(next & 0xF800u));
                bytes[0] |= (uint8_t)(((v >> 8) & 7u) << 5);
                bytes[pos++] = (uint8_t)v;
                want[k] = v;
                break;
            case CDISASM_MCS51_KIND_ADDR16:
                if (!xs_eval(ctx, op->text, &value, &u) || !xs_range(ctx, value, 0, 0xFFFF, u, "address", op->text)) return 0;
                v = (uint32_t)value & 0xFFFFu;
                bytes[pos++] = (uint8_t)(v >> 8);
                bytes[pos++] = (uint8_t)v;
                want[k] = v;
                break;
            default: break;
        }
        unresolved = unresolved || u;
    }
    if (unresolved && ctx->final) return xc_error(ctx, "unresolved MCS-51 operand");
    if (!unresolved) {
        if (cdisasm_mcs51_decode(ctx->processor, 0, bytes, form->length, ctx->pc, NULL, &decoded) != form->length || decoded.form_id != id)
            return xc_error(ctx, "MCS-51 encoding of '%s' does not decode back", cdisasm_mcs51_name(form->name_id));
        for (i = 0; i < form->operand_count; ++i) {
            uint32_t kind = form->kind[i];
            uint32_t got = kind == CDISASM_MCS51_KIND_RN || kind == CDISASM_MCS51_KIND_ATRI ? decoded.operand[i].reg : decoded.operand[i].value;
            if (decoded.operand[i].kind != kind || got != want[i])
                return xc_error(ctx, "MCS-51 encoding of '%s' decodes to other operands", cdisasm_mcs51_name(form->name_id));
        }
    }
    memcpy(ctx->bytes, bytes, form->length);
    ctx->size = form->length;
    return 1;
}

int xc_encode_mcs51(xc_context *ctx, const xc_instruction *instruction)
{
    const cdisasm_mcs51_form *forms = cdisasm_mcs51_forms();
    xs_operand ops[CDISASM_MCS51_MAX_OPERANDS];
    char name[16];
    size_t i, n = strlen(instruction->mnemonic), count = instruction->count;
    uint32_t id;
    bool named = false, counted = false;
    ctx->size = 0;
    if (count > CDISASM_MCS51_MAX_OPERANDS) return xc_error(ctx, "too many MCS-51 operands");
    if (n >= sizeof(name)) return xc_error(ctx, "unknown MCS-51 mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    for (i = 0; i < count; ++i)
        if (!xs_parse(ctx, instruction->operands[i], &ops[i])) return 0;
    /* ASM51's generic jumps, as their long forms */
    if (count == 1 && ops[0].cls == XS_EXPR && (!strcmp(name, "jmp") || !strcmp(name, "call"))) strcpy(name, name[0] == 'j' ? "ljmp" : "lcall");
    ctx->catalog_verified = true;
    for (id = 0; id < cdisasm_mcs51_form_count(); ++id) {
        const cdisasm_mcs51_form *f = &forms[id];
        if (strcmp(cdisasm_mcs51_name(f->name_id), name)) continue;
        named = true;
        if (f->operand_count != count) continue;
        counted = true;
        for (i = 0; i < count; ++i)
            if (!xs_class_fits(f->kind[i], ops[i].cls)) break;
        if (i == count) return xs_encode(ctx, id, ops);
    }
    if (!named) return xc_error(ctx, "unknown MCS-51 mnemonic '%s'", instruction->mnemonic);
    if (!counted) return xc_error(ctx, "%s: wrong number of operands", instruction->mnemonic);
    return xc_error(ctx, "%s: invalid operand combination", instruction->mnemonic);
}

int xc_mcs51_processor_valid(xc_context *ctx)
{
    if (!cdisasm_mcs51_cpu_name(ctx->processor)) return xc_error(ctx, "unknown MCS-51 processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_mcs51(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "MCS-51 support is disabled in this xxasm build");
}

int xc_mcs51_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "MCS-51 support is disabled in this xxasm build");
}

#endif
