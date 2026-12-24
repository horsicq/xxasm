/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Renesas M32R / M32RX / M32R2 encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_m32r_forms()), each operand is parsed by its kind and written
 * into the form's fields, and an encoding is accepted only when the fields
 * hold every value exactly and cdisasm decodes the instruction again.
 *
 * One statement is one 32-bit word, the unit objdump (and cdisasm) prints:
 *   "ld24 r3,0x123456"          a 32-bit instruction; a mnemonic with both
 *                               sizes (ldi, bra, bl, bc, bnc, bcl, bncl)
 *                               takes the 32-bit form, as cdisasm prints
 *                               a 32-bit word without "->" or "||";
 *   "add r1,r2"                 a 16-bit instruction alone: "add r1,r2 || nop"
 *                               (the nop m32r-elf-as also pads with);
 *   "add r1,r2 -> ld r3,@r4"    two 16-bit instructions, sequential;
 *   "add r1,r2 || ld r3,@r4"    ... parallel (bit 15 of the second).
 * Suffixes .s / .l (bra.s, bl.l, ...) and ldi8 / ldi16 select the size as in
 * m32r-elf-as. Branch operands are absolute targets (numbers or labels).
 * Defaults may be written out: "mulhi r1,r2,a0", "rach a0,a1,#1".
 * Words are stored big-endian ("m32r", "m32rx", "m32r2") or little-endian
 * (the "...le" processors: the whole word byte-reversed, as objdump -EL).
 * The processor allows the forms its m32r-elf-as accepts (the cpus column
 * of the cdisasm table); on "m32r", as there, only a nop may be parallel. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_M32R

#include <cdisasm/cdisasm_m32r.h>

#define XM_TEXT 200

static void xm_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static void xm_lower(char *t)
{
    for (; *t; ++t) *t = (char)tolower((unsigned char)*t);
}

/* Whole-text register name from a table of 16 (cdisasm's names) plus aliases. */
static int xm_register(const char *text, uint32_t *reg)
{
    char t[16];
    uint32_t i;
    if (strlen(text) >= sizeof(t)) return 0;
    xm_copy(t, sizeof(t), text);
    xm_lower(t);
    for (i = 0; i < 16u; ++i)
        if (!strcmp(t, cdisasm_m32r_register_name(i))) return *reg = i, 1;
    if (!strcmp(t, "r13")) return *reg = 13, 1;
    if (!strcmp(t, "r14")) return *reg = 14, 1;
    if (!strcmp(t, "r15")) return *reg = 15, 1;
    return 0;
}

static int xm_control(const char *text, uint32_t *reg)
{
    char t[16];
    uint32_t i;
    if (strlen(text) >= sizeof(t)) return 0;
    xm_copy(t, sizeof(t), text);
    xm_lower(t);
    for (i = 0; i < 16u; ++i)
        if (!strcmp(t, cdisasm_m32r_control_register_name(i))) return *reg = i, 1;
    if (t[0] == 'c' && t[1] == 'r' && isdigit((unsigned char)t[2])) {
        char *end;
        unsigned long v = strtoul(t + 2, &end, 10);
        if (!*end && v < 16u && !(t[2] == '0' && t[3])) return *reg = (uint32_t)v, 1;
    }
    return 0;
}

static int xm_accumulator(const char *text, uint32_t *acc)
{
    char t[8];
    if (strlen(text) >= sizeof(t)) return 0;
    xm_copy(t, sizeof(t), text);
    xm_lower(t);
    if (!strcmp(t, "a0")) return *acc = 0, 1;
    if (!strcmp(t, "a1")) return *acc = 1, 1;
    return 0;
}

/* Number or expression: 1, 0 when not one (a register or a memory operand), -1 on an expression error. */
static int xm_value(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    char t[XM_TEXT];
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    uint32_t reg;
    if (strlen(text) >= sizeof(t)) return xc_error(ctx, "M32R operand too long") - 1;
    xm_copy(t, sizeof(t), text);
    xc_trim(t);
    if (!t[0] || t[0] == '@' || xm_register(t[0] == '#' ? t + 1 : t, &reg) || xm_accumulator(t, &reg) || xm_control(t, &reg)) return 0;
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

static int64_t xm_sext32(int64_t v)
{
    return (int64_t)(int32_t)(uint32_t)v;
}

/* Field bits (in the 32-bit word; a 16-bit instruction in the high half) for
 * one operand of kind at address pc. 1 done, 0 does not fit, -1 error. */
static int xm_put(xc_context *ctx, uint32_t kind, const char *text, uint64_t pc, uint32_t *field, bool *unresolved)
{
    char t[XM_TEXT];
    uint32_t reg;
    int64_t v = 0;
    bool unres = false;
    int r;
    if (strlen(text) >= sizeof(t)) return xc_error(ctx, "M32R operand too long") - 1;
    xm_copy(t, sizeof(t), text);
    xc_trim(t);
    switch (kind) {
        case CDISASM_M32R_OPK_R1:
        case CDISASM_M32R_OPK_R2:
            if (!xm_register(t, &reg)) return 0;
            *field = kind == CDISASM_M32R_OPK_R1 ? reg << 24 : reg << 16;
            return 1;
        case CDISASM_M32R_OPK_C1:
        case CDISASM_M32R_OPK_C2:
            if (!xm_control(t, &reg)) return 0;
            *field = kind == CDISASM_M32R_OPK_C1 ? reg << 24 : reg << 16;
            return 1;
        case CDISASM_M32R_OPK_ACCD:
        case CDISASM_M32R_OPK_ACCS:
        case CDISASM_M32R_OPK_ACC7:
            if (!xm_accumulator(t, &reg)) return 0;
            *field = kind == CDISASM_M32R_OPK_ACCD ? reg << 26 : kind == CDISASM_M32R_OPK_ACCS ? reg << 18 : reg << 23;
            return 1;
        case CDISASM_M32R_OPK_AT2:
        case CDISASM_M32R_OPK_ATP2:
        case CDISASM_M32R_OPK_ATI2:
        case CDISASM_M32R_OPK_ATD2: {
            char *p = t;
            size_t n;
            if (*p++ != '@') return 0;
            if (kind == CDISASM_M32R_OPK_ATI2 || kind == CDISASM_M32R_OPK_ATD2) {
                if (*p++ != (kind == CDISASM_M32R_OPK_ATI2 ? '+' : '-')) return 0;
            }
            n = strlen(p);
            if (kind == CDISASM_M32R_OPK_ATP2) {
                if (!n || p[n - 1] != '+') return 0;
                p[--n] = 0;
            }
            if (!xm_register(xc_trim(p), &reg)) return 0;
            *field = reg << 16;
            return 1;
        }
        case CDISASM_M32R_OPK_DISP16: {
            char *parts[2];
            size_t n = strlen(t);
            if (n < 4 || t[0] != '@' || t[1] != '(' || t[n - 1] != ')') return 0;
            t[n - 1] = 0;
            if (xc_split(t + 2, parts, 2) != 2 || !xm_register(parts[1], &reg)) return 0;
            if ((r = xm_value(ctx, parts[0], &v, &unres)) <= 0) return r;
            if (unres) *unresolved = true, v = 0;
            if (v < -32768 || v > 32767) return 0;
            *field = reg << 16 | ((uint32_t)v & 0xFFFFu);
            return 1;
        }
        default: break;
    }
    if ((r = xm_value(ctx, t, &v, &unres)) <= 0) return r;
    if (unres) {
        *unresolved = true;
        *field = 0;
        return 1;
    }
    switch (kind) {
        case CDISASM_M32R_OPK_IMM1:
            if (v != 2) return 0;
            *field = 1u << 16;
            return 1;
        case CDISASM_M32R_OPK_BIT3:
            if (v < 0 || v > 7) return 0;
            *field = (uint32_t)v << 24;
            return 1;
        case CDISASM_M32R_OPK_IMM4:
            if (v < 0 || v > 15) return 0;
            *field = (uint32_t)v << 16;
            return 1;
        case CDISASM_M32R_OPK_UIMM5:
            if (v < 0 || v > 31) return 0;
            *field = (uint32_t)v << 16;
            return 1;
        case CDISASM_M32R_OPK_UIMM8:
            if (v < 0 || v > 255) return 0;
            *field = (uint32_t)v << 16;
            return 1;
        case CDISASM_M32R_OPK_SIMM8:
            if (v < -128 || v > 127) return 0;
            *field = ((uint32_t)v & 0xFFu) << 16;
            return 1;
        case CDISASM_M32R_OPK_SIMM16:
            if (v < -32768 || v > 32767) return 0;
            *field = (uint32_t)v & 0xFFFFu;
            return 1;
        case CDISASM_M32R_OPK_UIMM16:
            if (v < 0 || v > 0xFFFF) return 0;
            *field = (uint32_t)v;
            return 1;
        case CDISASM_M32R_OPK_UIMM24:
            if (v < 0 || v > 0xFFFFFF) return 0;
            *field = (uint32_t)v;
            return 1;
        case CDISASM_M32R_OPK_DISP8:
        case CDISASM_M32R_OPK_DISP16B:
        case CDISASM_M32R_OPK_DISP24: {
            uint64_t base = kind == CDISASM_M32R_OPK_DISP8 ? (pc & ~UINT64_C(3)) : pc;
            int64_t d = xm_sext32((int64_t)((uint64_t)v - (uint32_t)base));
            int bits = kind == CDISASM_M32R_OPK_DISP8 ? 8 : kind == CDISASM_M32R_OPK_DISP16B ? 16 : 24;
            if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX || (d & 3)) return 0;
            d /= 4;
            if (d < -(INT64_C(1) << (bits - 1)) || d >= (INT64_C(1) << (bits - 1))) return 0;
            *field = (uint32_t)d & ((UINT32_C(1) << bits) - 1u);
            if (kind == CDISASM_M32R_OPK_DISP8) *field <<= 16;
            return 1;
        }
        default: return 0;
    }
}

/* Bits each operand kind writes (the decoder's fields). */
static uint32_t xm_uses(uint32_t kind)
{
    switch (kind) {
        case CDISASM_M32R_OPK_R1:
        case CDISASM_M32R_OPK_C1: return 0x0F000000u;
        case CDISASM_M32R_OPK_R2:
        case CDISASM_M32R_OPK_C2:
        case CDISASM_M32R_OPK_AT2:
        case CDISASM_M32R_OPK_ATP2:
        case CDISASM_M32R_OPK_ATI2:
        case CDISASM_M32R_OPK_ATD2:
        case CDISASM_M32R_OPK_IMM4: return 0x000F0000u;
        case CDISASM_M32R_OPK_DISP16: return 0x000FFFFFu;
        case CDISASM_M32R_OPK_ACCD: return 0x0C000000u;
        case CDISASM_M32R_OPK_ACCS: return 0x000C0000u;
        case CDISASM_M32R_OPK_ACC7: return 0x00800000u;
        case CDISASM_M32R_OPK_IMM1: return 0x00010000u;
        case CDISASM_M32R_OPK_BIT3: return 0x07000000u;
        case CDISASM_M32R_OPK_UIMM5: return 0x001F0000u;
        case CDISASM_M32R_OPK_UIMM8:
        case CDISASM_M32R_OPK_SIMM8:
        case CDISASM_M32R_OPK_DISP8: return 0x00FF0000u;
        case CDISASM_M32R_OPK_SIMM16:
        case CDISASM_M32R_OPK_UIMM16:
        case CDISASM_M32R_OPK_DISP16B: return 0x0000FFFFu;
        case CDISASM_M32R_OPK_UIMM24:
        case CDISASM_M32R_OPK_DISP24: return 0x00FFFFFFu;
        default: return 0;
    }
}

/* Encodes operands with form id at pc: 1 done (*bits), 0 does not fit, -1 error reported. */
static int xm_try(xc_context *ctx, uint32_t id, char **operands, size_t count, uint64_t pc, uint32_t *bits, bool *unresolved)
{
    const cdisasm_m32r_form *form = &cdisasm_m32r_forms()[id];
    cdisasm_m32r_slot slot;
    uint32_t word = form->match, i;
    bool unres = false;
    if (count != form->operand_count) return 0;
    for (i = 0; i < form->operand_count; ++i) {
        uint32_t field = 0, uses = xm_uses(form->operand_kind[i]);
        int r = xm_put(ctx, form->operand_kind[i], operands[i], pc, &field, &unres);
        if (r <= 0) return r;
        if (((field ^ form->match) & uses & form->mask) && !unres) return 0; /* a fixed bit of the form */
        word |= field & ~form->mask;
    }
    if (!unres) {
        uint32_t value = form->size == 2 ? word >> 16 : word;
        if (!cdisasm_m32r_decode_slot(CDISASM_M32R_CPU_M32R2, 0, value, pc, &slot)) return 0;
    } else {
        word = form->match;
        *unresolved = true;
    }
    *bits = form->size == 2 ? word >> 16 : word;
    return 1;
}

/* One instruction: size 2 (16-bit only), 4 (32-bit only) or 0 (32-bit if possible, else 16-bit).
 * Returns the size encoded (2 or 4), 0 on an error (reported). */
static uint32_t xm_instruction(xc_context *ctx, char *text, uint32_t size, uint64_t pc, uint32_t *bits, uint32_t *name_out)
{
    char name[24], *operands[8], *p = xc_trim(text), *suffix;
    size_t n = 0, count;
    int split, pass;
    uint32_t lo = 0, hi = cdisasm_m32r_name_count(), f, cpu_bit = cdisasm_m32r_cpu_bit(ctx->processor);
    const cdisasm_m32r_form *forms = cdisasm_m32r_forms();
    bool unresolved = false, cpu_rejected = false;
    while (p[n] && !isspace((unsigned char)p[n])) ++n;
    if (!n || n >= sizeof(name)) return (uint32_t)xc_error(ctx, "invalid M32R instruction '%s'", p);
    memcpy(name, p, n);
    name[n] = 0;
    xm_lower(name);
    p = xc_trim(p + n);
    split = xc_split(p, operands, 8);
    if (split < 0) return (uint32_t)xc_error(ctx, "invalid M32R operands (unbalanced syntax or too many operands)");
    count = (size_t)split;
    suffix = strrchr(name, '.');
    if (suffix && (!strcmp(suffix, ".s") || !strcmp(suffix, ".l"))) {
        uint32_t want = suffix[1] == 's' ? 2u : 4u;
        if (size && size != want) return (uint32_t)xc_error(ctx, "%s: this slot takes a %u-bit instruction", name, (unsigned)size * 8u);
        size = want;
        *suffix = 0;
    } else if (!strcmp(name, "ldi8") || !strcmp(name, "ldi16")) {
        uint32_t want = name[3] == '8' ? 2u : 4u;
        if (size && size != want) return (uint32_t)xc_error(ctx, "%s: this slot takes a %u-bit instruction", name, (unsigned)size * 8u);
        size = want;
        name[3] = 0;
    }
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_m32r_name(mid), name);
        if (!c) {
            lo = mid;
            break;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= cdisasm_m32r_name_count() || strcmp(cdisasm_m32r_name(lo), name)) return (uint32_t)xc_error(ctx, "unknown M32R mnemonic '%s'", name);
    /* pass 0: as written; pass 1: a trailing default operand left out ("a0" of mulhi..., "#1" of rac/rach) */
    for (pass = 0; pass < 2; ++pass) {
        uint32_t want;
        if (pass == 1) {
            int64_t v = 0;
            bool unres = false;
            uint32_t acc;
            if (!count) break;
            if (xm_accumulator(operands[count - 1], &acc) && acc == 0) --count;
            else if (count == 3 && xm_value(ctx, operands[count - 1], &v, &unres) > 0 && !unres && v == 1) --count;
            else break;
        }
        for (want = 4; want >= 2; want -= 2) {
            if (size && size != want) continue;
            for (f = 0; f < cdisasm_m32r_form_count(); ++f) {
                int r;
                if (forms[f].name_id != lo || forms[f].size != want) continue;
                r = xm_try(ctx, f, operands, count, pc, bits, &unresolved);
                if (r < 0) return 0;
                if (!r) continue;
                if (!(forms[f].cpus & cpu_bit)) {
                    cpu_rejected = true;
                    continue;
                }
                if (unresolved && ctx->final) return (uint32_t)xc_error(ctx, "undefined symbol in M32R operand");
                *name_out = lo;
                return want;
            }
        }
    }
    if (cpu_rejected) return (uint32_t)xc_error(ctx, "%s: not available on %s", name, cdisasm_m32r_cpu_name(ctx->processor));
    return (uint32_t)xc_error(ctx, "%s: invalid operands", name);
}

/* Finds a top-level "||" or "->" (outside parentheses). */
static char *xm_separator(char *text, int *parallel)
{
    int depth = 0;
    for (; *text; ++text) {
        if (*text == '(') ++depth;
        else if (*text == ')') --depth;
        else if (!depth && ((text[0] == '|' && text[1] == '|') || (text[0] == '-' && text[1] == '>'))) {
            *parallel = text[0] == '|';
            return text;
        }
    }
    return NULL;
}

int xc_encode_m32r(xc_context *ctx, const char *word, const char *text)
{
    char line[XM_TEXT * 2], *sep;
    uint32_t value = 0, second = 0, size, name = 0, name2 = 0, out;
    int parallel = 0;
    ctx->size = 0;
    ctx->catalog_verified = true;
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "M32R instruction at an address that is not a multiple of 4");
    if (strlen(word) + strlen(text) + 2 >= sizeof(line)) return xc_error(ctx, "M32R statement too long");
    snprintf(line, sizeof(line), "%s %s", word, text);
    sep = xm_separator(line, &parallel);
    if (!sep) {
        size = xm_instruction(ctx, line, 0, ctx->pc, &value, &name);
        if (!size) return 0;
        out = size == 4 ? value : value << 16 | 0xF000u; /* "insn || nop", as m32r-elf-as pads */
    } else {
        int p2 = 0;
        *sep = 0;
        if (xm_separator(sep + 2, &p2)) return xc_error(ctx, "an M32R word holds at most two instructions");
        if (!*xc_trim(line) || !*xc_trim(sep + 2)) return xc_error(ctx, "missing instruction around '%s'", parallel ? "||" : "->");
        if (!xm_instruction(ctx, line, 2, ctx->pc, &value, &name)) return 0;
        if (!xm_instruction(ctx, sep + 2, 2, ctx->pc + 2, &second, &name2)) return 0;
        if (parallel && ctx->processor == CDISASM_M32R_CPU_M32R && strcmp(cdisasm_m32r_name(name), "nop") && strcmp(cdisasm_m32r_name(name2), "nop"))
            return xc_error(ctx, "only a nop can be parallel on the m32r");
        out = value << 16 | second | (parallel ? 0x8000u : 0u);
    }
    if (ctx->big_endian)
        ctx->bytes[0] = (uint8_t)(out >> 24), ctx->bytes[1] = (uint8_t)(out >> 16), ctx->bytes[2] = (uint8_t)(out >> 8), ctx->bytes[3] = (uint8_t)out;
    else
        ctx->bytes[3] = (uint8_t)(out >> 24), ctx->bytes[2] = (uint8_t)(out >> 16), ctx->bytes[1] = (uint8_t)(out >> 8), ctx->bytes[0] = (uint8_t)out;
    ctx->size = 4;
    return 1;
}

int xc_m32r_processor_valid(xc_context *ctx)
{
    if (!cdisasm_m32r_cpu_name(ctx->processor)) return xc_error(ctx, "unknown M32R processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode > 1u) return xc_error(ctx, "M32R mode is 0 (big-endian) or 1 (little-endian)");
    return 1;
}

#else

int xc_encode_m32r(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "M32R support is disabled in this xxasm build");
}

int xc_m32r_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "M32R support is disabled in this xxasm build");
}

#endif
