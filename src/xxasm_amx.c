/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/*
 * Pawn AMX P-code (xxbyte family AMX): the assembler side of the xxbyte
 * AMX text (see docs/amx.md). Processors amx7 .. amx11 with -16/-64
 * suffixes select the file version and the cell size; the mode is
 * XXBYTE_AMX_MODE(version, cell bytes), the low 12 bits of the processor.
 *
 * Syntax, exactly as xxbyte prints it:
 *   load.pri 0x10             data address
 *   load.s.pri -12            frame offset
 *   const.pri -5              constant
 *   jump 0x44 / call label    absolute code addresses (labels); in file
 *                             versions 10 and 11 the cell holds the
 *                             distance from the instruction
 *   sysreq.n 3, 8             native index, argument bytes
 *   push.p.c 5                packed opcode: the value in the upper half
 *                             of the opcode cell (versions 10, 11)
 *   pushm.c 1, 2, 3           list instructions (count implied)
 *   casetbl 0x108, [1, 0xA0], [2, 0xC8]   default target, [key, target]
 *   casetbl.ovl 2, [1, 3]     default overlay, [key, overlay]
 *   symbol 0x10, 0x0, ...     debug blobs (version 7-9): the cells
 * Every instruction is checked by decoding it back with xxbyte.
 */

#include "xxasm_internal.h"

#if XXASM_USE_AMX
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_amx.h>
#include <xxfclib/memory/xx_memory.h>

#include <ctype.h>
#include <string.h>

#define AMX_MAX_PARTS 4096

typedef struct amx_out {
    uint8_t *p;
    size_t n, cap;
    int oom;
} amx_out;

static void out_cell(amx_out *o, uint64_t v, uint32_t c)
{
    uint32_t i;
    if (o->oom) return;
    if (o->n + c > o->cap) {
        size_t cap = o->cap ? o->cap * 2u : 64u;
        uint8_t *q;
        while (cap < o->n + c) cap *= 2u;
        q = (uint8_t *)xx_mem_realloc(o->p, cap);
        if (!q) {
            o->oom = 1;
            return;
        }
        o->p = q;
        o->cap = cap;
    }
    for (i = 0; i < c; ++i) o->p[o->n++] = (uint8_t)(v >> (8u * i));
}

static uint64_t cell_mask(uint32_t c)
{
    return c >= 8 ? ~(uint64_t)0 : (((uint64_t)1 << (8u * c)) - 1u);
}

static int64_t sext(uint64_t v, uint32_t bits)
{
    if (bits >= 64) return (int64_t)v;
    v &= ((uint64_t)1 << bits) - 1u;
    if (v & ((uint64_t)1 << (bits - 1u))) v |= ~(uint64_t)0 << bits;
    return (int64_t)v;
}

/* v fits a field of bits bits, signed or unsigned */
static int fits(uint64_t v, uint32_t bits)
{
    int64_t s = (int64_t)v;
    if (bits >= 64) return 1;
    if (s < 0) return s >= -((int64_t)1 << (bits - 1u));
    return v < ((uint64_t)1 << bits);
}

/* v fits a signed field of bits bits */
static int fits_signed(int64_t v, uint32_t bits)
{
    if (bits >= 64) return 1;
    return v >= -((int64_t)1 << (bits - 1u)) && v < ((int64_t)1 << (bits - 1u));
}

typedef struct amx_asm {
    xc_context *ctx;
    uint32_t mode, c, version;
    const char *name;
} amx_asm;

static int value(amx_asm *a, const char *text, uint64_t *v)
{
    if (!*text) return xc_error(a->ctx, "%s: missing operand", a->name);
    if (!xc_eval(a->ctx, text, v)) return 0;
    return 1;
}

/* The cell of a branch target at byte offset at of the instruction. */
static int branch_cell(amx_asm *a, uint8_t kind, uint64_t target, uint32_t at, uint64_t *cell)
{
    uint32_t bits = 8u * a->c;
    if (kind == XXBYTE_AMX_KIND_JREL) {
        int64_t d = (int64_t)(target - (a->ctx->pc + 2u * a->c));
        if (a->ctx->final && !a->ctx->unresolved && !fits_signed(d, bits)) return xc_error(a->ctx, "%s: target out of range", a->name);
        *cell = (uint64_t)d;
        return 1;
    }
    if (a->version >= 10) {
        int64_t d = (int64_t)(target - (a->ctx->pc + at - a->c));
        if (a->ctx->final && !a->ctx->unresolved && !fits_signed(d, bits)) return xc_error(a->ctx, "%s: target out of range", a->name);
        *cell = (uint64_t)d;
        return 1;
    }
    if (a->ctx->final && !a->ctx->unresolved && !fits(target, bits)) return xc_error(a->ctx, "%s: target out of range", a->name);
    *cell = target;
    return 1;
}

/* One parameter cell of kind. */
static int param_cell(amx_asm *a, uint8_t kind, const char *text, uint32_t at, uint64_t *cell)
{
    uint64_t v;
    if (!value(a, text, &v)) return 0;
    if (kind == XXBYTE_AMX_KIND_JUMP || kind == XXBYTE_AMX_KIND_CALL || kind == XXBYTE_AMX_KIND_JREL) return branch_cell(a, kind, v, at, cell);
    if (a->ctx->final && !a->ctx->unresolved && !fits(v, 8u * a->c)) return xc_error(a->ctx, "%s: value out of range for a %u-bit cell", a->name, (unsigned)(8u * a->c));
    *cell = v;
    return 1;
}

/* The upper half of a packed opcode cell. */
static int packed_half(amx_asm *a, uint64_t v, uint64_t *half)
{
    uint32_t bits = 4u * a->c;
    int64_t s = sext(v & cell_mask(a->c), 8u * a->c);
    if (a->ctx->final && !a->ctx->unresolved && (!fits(v, 8u * a->c) || !fits_signed(s, bits)))
        return xc_error(a->ctx, "%s: value does not fit the packed %u-bit field", a->name, (unsigned)bits);
    *half = (uint64_t)s & (((uint64_t)1 << bits) - 1u);
    return 1;
}

static char *strip_brackets(amx_asm *a, char *t)
{
    size_t n;
    t = xc_trim(t);
    n = strlen(t);
    if (n < 2 || t[0] != '[' || t[n - 1] != ']') {
        xc_error(a->ctx, "%s: expected [key, target]", a->name);
        return NULL;
    }
    t[n - 1] = 0;
    return xc_trim(t + 1);
}

static int encode(amx_asm *a, uint32_t opcode, const xxbyte_amx_opcode_info *info, char *text, amx_out *o)
{
    char **parts;
    int n, i, ok = 0;
    uint32_t c = a->c;
    uint64_t v = 0, half = 0;
    parts = (char **)xx_mem_alloc(sizeof(char *) * AMX_MAX_PARTS);
    if (!parts) return xc_error(a->ctx, "out of memory");
    text = xc_trim(text);
    if (!*text) n = 0;
    else n = xc_split(text, parts, AMX_MAX_PARTS);
    if (n < 0) {
        xc_error(a->ctx, "%s: unbalanced operands", a->name);
        goto done;
    }
    for (i = 0; i < n; ++i) parts[i] = xc_trim(parts[i]);
    switch (info->form) {
        case XXBYTE_AMX_FORM_FIXED:
            if ((uint32_t)n != info->operand_count) {
                xc_error(a->ctx, "%s takes %u operand%s", a->name, (unsigned)info->operand_count, info->operand_count == 1 ? "" : "s");
                goto done;
            }
            if (info->packed) {
                if (!value(a, parts[0], &v) || !packed_half(a, v, &half)) goto done;
                out_cell(o, opcode | (half << (4u * c)), c);
            } else {
                out_cell(o, opcode, c);
                for (i = 0; i < n; ++i) {
                    if (!param_cell(a, info->kinds[i], parts[i], c * (1u + (uint32_t)i), &v)) goto done;
                    out_cell(o, v, c);
                }
            }
            break;
        case XXBYTE_AMX_FORM_LIST:
            if (info->packed) {
                if (a->ctx->final && !fits_signed(n, 4u * c)) {
                    xc_error(a->ctx, "%s: too many values for the packed count", a->name);
                    goto done;
                }
                out_cell(o, opcode | ((uint64_t)n << (4u * c)), c);
            } else {
                out_cell(o, opcode, c);
                out_cell(o, (uint64_t)n, c);
            }
            for (i = 0; i < n; ++i) {
                if (!param_cell(a, info->kinds[0], parts[i], 0, &v)) goto done;
                out_cell(o, v, c);
            }
            break;
        case XXBYTE_AMX_FORM_BLOB:
            out_cell(o, opcode, c);
            out_cell(o, (uint64_t)n * c, c);
            for (i = 0; i < n; ++i) {
                if (!param_cell(a, XXBYTE_AMX_KIND_DATA, parts[i], 0, &v)) goto done;
                out_cell(o, v, c);
            }
            break;
        case XXBYTE_AMX_FORM_CASETBL:
        case XXBYTE_AMX_FORM_CASETBL_OVL: {
            int ovl = info->form == XXBYTE_AMX_FORM_CASETBL_OVL;
            uint8_t kind = ovl ? XXBYTE_AMX_KIND_OVERLAY : XXBYTE_AMX_KIND_JUMP;
            if (n < 1) {
                xc_error(a->ctx, "%s: expected the default %s", a->name, ovl ? "overlay" : "target");
                goto done;
            }
            out_cell(o, opcode, c);
            out_cell(o, (uint64_t)(n - 1), c);
            if (!param_cell(a, kind, parts[0], 2u * c, &v)) goto done;
            out_cell(o, v, c);
            for (i = 1; i < n; ++i) {
                char *rec = strip_brackets(a, parts[i]), *kv[3];
                uint32_t at = 3u * c + 2u * c * (uint32_t)(i - 1);
                if (!rec) goto done;
                if (xc_split(rec, kv, 3) != 2) {
                    xc_error(a->ctx, "%s: expected [key, %s]", a->name, ovl ? "overlay" : "target");
                    goto done;
                }
                if (!param_cell(a, XXBYTE_AMX_KIND_CONST, xc_trim(kv[0]), at, &v)) goto done;
                out_cell(o, v, c);
                if (!param_cell(a, kind, xc_trim(kv[1]), at + c, &v)) goto done;
                out_cell(o, v, c);
            }
            break;
        }
        default: xc_error(a->ctx, "%s: unsupported form", a->name); goto done;
    }
    ok = 1;
done:
    xx_mem_free(parts);
    return ok;
}

int xc_amx_processor_valid(xc_context *ctx)
{
    uint32_t mode = (uint32_t)(ctx->processor & 0xFFFu);
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid AMX mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_AMX, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid AMX mode");
}

int xc_encode_amx(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    amx_asm a;
    uint32_t opcode = 0;
    xxbyte_amx_opcode_info info;
    xxbyte_instruction insn;
    amx_out o;
    memset(&a, 0, sizeof(a));
    memset(&o, 0, sizeof(o));
    a.ctx = ctx;
    a.mode = (uint32_t)(ctx->processor & 0xFFFu);
    a.c = XXBYTE_AMX_MODE_CELL(a.mode);
    a.version = XXBYTE_AMX_MODE_VERSION(a.mode);
    a.name = name;
    if (xxbyte_amx_find_opcode(a.mode, name, &opcode) != XXBYTE_STATUS_OK || xxbyte_amx_opcode_info_get(a.mode, opcode, &info) != XXBYTE_STATUS_OK)
        return xc_error(ctx, "unknown AMX instruction '%s' for %s", name, xxbyte_amx_mode_name(a.mode) ? xxbyte_amx_mode_name(a.mode) : "this mode");
    if (!encode(&a, opcode, &info, text, &o)) {
        xx_mem_free(o.p);
        return 0;
    }
    if (o.oom) {
        xx_mem_free(o.p);
        return xc_error(ctx, "out of memory");
    }
    /* the bytes must decode back as this instruction, exactly */
    if (xxbyte_decode(XXBYTE_FAMILY_AMX, a.mode, o.p, o.n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != o.n || insn.opcode != opcode) {
        xx_mem_free(o.p);
        return xc_error(ctx, "%s: operands do not form a valid instruction", name);
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}

#else
int xc_amx_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "AMX support is disabled");
}

int xc_encode_amx(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "AMX support is disabled");
}
#endif
