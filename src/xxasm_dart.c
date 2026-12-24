/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Dart bytecode assembler (processor "dart", mode 3: the DBC format 3
 * that dart2bytecode of Dart SDK 3.14 writes). The opcode table, formats and
 * operand kinds come from xxbyte (xxbyte_dart_opcode_from_name), and every
 * instruction is checked by decoding it again with xxbyte.
 *
 * Syntax: what xxbyte prints, one instruction per line:
 *   NAME[_Wide] operand, operand, ...
 * NAME is the opcode name as dart2bytecode spells it without the "k"
 * ("PushConstant", "DirectCall"). Without "_Wide" the narrow form is used
 * when every operand fits it, else the wide form (for opcodes that have
 * one); "_Wide" forces the wide form. Operands, all required:
 *   num, spe   unsigned decimal or 0x hexadecimal
 *   imm        signed decimal or 0x hexadecimal
 *   lit        CP#<n> (or a bare number), a constant-pool index
 *   reg        r<n> (n >= 0) or FP[<n>] (n < 0); the E field of A_E
 *              (CheckFunctionTypeArgs) is unsigned, the others signed
 *   tgt        an expression: the absolute target address (as xxbyte
 *              prints it, "0x18") or a label; the encoded offset is the
 *              target minus the jump's own address. The narrow form is
 *              used when the offset fits 8 bits (a target not known yet
 *              counts as wide until the layout passes resolve it); write
 *              "_Wide" to keep dart2bytecode's wide forward jumps.
 * A whole bytecode component (the file dart2bytecode writes) has no textual
 * form here: its object table and constant pools are data that xxbyte's
 * listing renders for reading, and assembling one would need a component
 * writer. This processor assembles the instruction stream of one function,
 * the unit the decoder works on.
 */
#include "xxasm_internal.h"
#if XXASM_USE_DART
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_dart.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

/* Decimal or 0x hexadecimal, '-' when allow_sign; the whole of s. */
static int parse_int(const char *s, int allow_sign, int64_t lo, int64_t hi, int64_t *out)
{
    int neg = 0, digits = 0;
    uint64_t v = 0, limit;
    s = skip_ws(s);
    if (*s == '-' || *s == '+') {
        if (!allow_sign && *s == '-') return 0;
        neg = *s == '-';
        ++s;
    }
    limit = neg ? (uint64_t)(-(lo + 1)) + 1u : (uint64_t)hi;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        while (isxdigit((unsigned char)*s)) {
            unsigned d = isdigit((unsigned char)*s) ? (unsigned)(*s - '0') : (unsigned)(tolower((unsigned char)*s) - 'a' + 10);
            if (d > limit || v > (limit - d) / 16u) return 0;
            v = v * 16u + d;
            ++s;
            ++digits;
        }
    } else {
        while (isdigit((unsigned char)*s)) {
            unsigned d = (unsigned)(*s - '0');
            if (d > limit || v > (limit - d) / 10u) return 0;
            v = v * 10u + d;
            ++s;
            ++digits;
        }
    }
    s = skip_ws(s);
    if (!digits || *s) return 0;
    *out = neg ? (int64_t)(0u - v) : (int64_t)v;
    return 1;
}

static int parse_register(const char *s, int64_t *value)
{
    size_t n = strlen(s);
    char inner[32];
    if (s[0] == 'r' && isdigit((unsigned char)s[1])) {
        if (s[1] == '0' && s[2]) return 0;
        return parse_int(s + 1, 0, 0, UINT32_MAX, value) && s[1] != '+';
    }
    if (n > 4 && strncmp(s, "FP[", 3) == 0 && s[n - 1] == ']' && s[3] == '-' && n - 4 < sizeof(inner)) {
        memcpy(inner, s + 3, n - 4);
        inner[n - 4] = 0;
        return parse_int(inner, 1, INT32_MIN, -1, value);
    }
    return 0;
}

typedef struct dart_value {
    int64_t value;      /* the field value (jump: the offset) */
    bool unresolved;    /* a jump target not known in this pass */
} dart_value;

/* Does v fit the field of operand index in the narrow (wide = 0) or wide form? */
static int field_fits(const xxbyte_dart_opcode_info *op, uint32_t index, const dart_value *v, int wide)
{
    int64_t x = v->value;
    unsigned bytes = 1; /* the field width */
    int is_signed = 0;
    switch (op->format) {
        case XXBYTE_DART_FORMAT_D: bytes = wide ? 4u : 1u; break;
        case XXBYTE_DART_FORMAT_X: bytes = wide ? 4u : 1u, is_signed = 1; break;
        case XXBYTE_DART_FORMAT_T:
            if (v->unresolved && !wide) return 0;
            bytes = wide ? 3u : 1u, is_signed = 1;
            break;
        case XXBYTE_DART_FORMAT_A_E: bytes = index == 1 && wide ? 4u : 1u; break;
        case XXBYTE_DART_FORMAT_A_Y:
            bytes = index == 1 && wide ? 4u : 1u;
            is_signed = index == 1;
            break;
        case XXBYTE_DART_FORMAT_D_F: bytes = index == 0 && wide ? 4u : 1u; break;
        default: break;
    }
    if (is_signed) {
        int64_t hi = (INT64_C(1) << (8u * bytes - 1u)) - 1;
        return x >= -hi - 1 && x <= hi;
    }
    return x >= 0 && (uint64_t)x <= (bytes == 4 ? UINT64_C(0xFFFFFFFF) : (UINT64_C(1) << (8u * bytes)) - 1u);
}

static int parse_operand(xc_context *ctx, const xxbyte_dart_opcode_info *op, uint32_t index, char *text, dart_value *v)
{
    char *s = xc_trim(text);
    v->unresolved = false;
    switch (op->kinds[index]) {
        case XXBYTE_DART_ARG_REG:
            if (!parse_register(s, &v->value)) return xc_error(ctx, "invalid register '%s' (r<n> or FP[-<n>])", s);
            return 1;
        case XXBYTE_DART_ARG_LIT:
            if (strncmp(s, "CP#", 3) == 0) s += 3;
            if (!parse_int(s, 0, 0, UINT32_MAX, &v->value)) return xc_error(ctx, "invalid constant-pool index '%s'", text);
            return 1;
        case XXBYTE_DART_ARG_IMM:
            if (!parse_int(s, 1, INT32_MIN, INT32_MAX, &v->value)) return xc_error(ctx, "invalid immediate '%s'", s);
            return 1;
        case XXBYTE_DART_ARG_TGT: {
            uint64_t target = 0;
            bool saved = ctx->unresolved;
            ctx->unresolved = false;
            if (!xc_eval(ctx, s, &target)) return 0;
            if (ctx->unresolved) {
                v->unresolved = true;
                v->value = 0;
            } else {
                v->value = (int64_t)(target - ctx->pc);
            }
            ctx->unresolved = saved || ctx->unresolved;
            return 1;
        }
        default:
            if (!parse_int(s, 0, 0, UINT32_MAX, &v->value)) return xc_error(ctx, "invalid number '%s'", s);
            return 1;
    }
}

static void put_le(uint8_t *p, int64_t v, unsigned w)
{
    unsigned i;
    for (i = 0; i < w; ++i) p[i] = (uint8_t)((uint64_t)v >> (8u * i));
}

int xc_dart_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid Dart bytecode mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_DART, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid Dart bytecode mode (3 only)");
}

int xc_encode_dart(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu, i;
    const xxbyte_dart_opcode_info *op, *narrow;
    char *parts[XXBYTE_MAX_OPERANDS + 1];
    dart_value values[3];
    int count, forced = 0, wide;
    uint8_t *out, *p;
    xxbyte_instruction insn;

    op = xxbyte_dart_opcode_from_name(mode, name);
    if (!op) return xc_error(ctx, "unknown Dart bytecode opcode '%s'", name);
    if (op->wide) {
        forced = 1;
        narrow = xxbyte_dart_opcode(mode, op->opcode - 1u);
        if (!narrow) return xc_error(ctx, "internal: no narrow form of %s", name);
    } else {
        narrow = op;
    }

    count = *xc_trim(text) ? xc_split(text, parts, XXBYTE_MAX_OPERANDS + 1) : 0;
    if (count < 0) return xc_error(ctx, "invalid operands");
    if ((uint32_t)count != op->operand_count) return xc_error(ctx, "%s takes %u operand(s)", op->name, (unsigned)op->operand_count);
    for (i = 0; i < op->operand_count; ++i)
        if (!parse_operand(ctx, op, i, parts[i], &values[i])) return 0;

    wide = forced;
    if (!wide) {
        for (i = 0; i < op->operand_count; ++i)
            if (!field_fits(narrow, i, &values[i], 0)) break;
        if (i < op->operand_count) {
            if (!narrow->has_wide) return xc_error(ctx, "operand %u of %s does not fit (no wide form)", (unsigned)i + 1, name);
            wide = 1;
        }
    }
    if (wide) {
        op = xxbyte_dart_opcode(mode, narrow->opcode + 1u);
        if (!op || !op->wide) return xc_error(ctx, "internal: no wide form of %s", name);
        for (i = 0; i < op->operand_count; ++i)
            if (!field_fits(op, i, &values[i], 1)) return xc_error(ctx, "operand %u of %s does not fit", (unsigned)i + 1, op->name);
    } else {
        op = narrow;
    }

    out = (uint8_t *)xx_mem_alloc(op->size);
    if (!out) return xc_error(ctx, "out of memory");
    out[0] = op->opcode;
    p = out + 1;
    {
        unsigned w = wide ? 4u : 1u;
        switch (op->format) {
            case XXBYTE_DART_FORMAT_A: p[0] = (uint8_t)values[0].value; break;
            case XXBYTE_DART_FORMAT_D:
            case XXBYTE_DART_FORMAT_X: put_le(p, values[0].value, w); break;
            case XXBYTE_DART_FORMAT_T: put_le(p, values[0].value, wide ? 3u : 1u); break;
            case XXBYTE_DART_FORMAT_A_E:
            case XXBYTE_DART_FORMAT_A_Y:
                p[0] = (uint8_t)values[0].value;
                put_le(p + 1, values[1].value, w);
                break;
            case XXBYTE_DART_FORMAT_D_F:
                put_le(p, values[0].value, w);
                p[w] = (uint8_t)values[1].value;
                break;
            case XXBYTE_DART_FORMAT_A_B_C:
                p[0] = (uint8_t)values[0].value;
                p[1] = (uint8_t)values[1].value;
                p[2] = (uint8_t)values[2].value;
                break;
            default: break;
        }
    }

    if (xxbyte_decode(XXBYTE_FAMILY_DART, mode, out, op->size, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != op->size || insn.opcode != op->opcode) {
        xx_mem_free(out);
        return xc_error(ctx, "internal: %s does not decode", op->name);
    }
    for (i = 0; i < op->operand_count; ++i) {
        const xxbyte_operand *o = &insn.operands[i];
        int64_t got = (int64_t)o->extra;
        if (op->kinds[i] != XXBYTE_DART_ARG_TGT && op->kinds[i] != XXBYTE_DART_ARG_IMM && op->kinds[i] != XXBYTE_DART_ARG_REG)
            got = (int64_t)(uint64_t)o->value;
        if (!values[i].unresolved && got != values[i].value) {
            xx_mem_free(out);
            return xc_error(ctx, "internal: %s operand %u decodes differently", op->name, (unsigned)i + 1);
        }
    }
    *bytes = out;
    *size = op->size;
    return 1;
}

#else
int xc_dart_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Dart bytecode support is disabled");
}

int xc_encode_dart(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Dart bytecode support is disabled");
}
#endif
