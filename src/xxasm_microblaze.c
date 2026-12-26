/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Xilinx MicroBlaze encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_microblaze_forms()), each operand is parsed by its kind and
 * written into the form's fields, and an encoding is accepted only when the
 * fields hold every value exactly and cdisasm decodes the word again under
 * the same name.
 *
 * The syntax is what cdisasm and objdump print, which is also what
 * microblaze-elf-as reads:
 *   "addik r1, r2, 6144"   "lwi r3, r1, -4"   "get r1, rfsl4"
 *   "mfs r3, rmsr"   "mts rtlbx, r3"   "bsefi r1, r2, 5, 5"
 * A "// ..." tail (objdump's branch target comment) is ignored.
 *
 * Immediates and the imm prefix. A 16-bit immediate written as a plain
 * number is a 32-bit value (0xffffffff is -1); one that does not fit
 * -32768..32767 is assembled as gas does: an "imm HIGH" word first, then
 * the instruction with the low 16 bits (8 bytes). "imm N" may also be written out as a statement of its own, as the
 * disassembler prints it (gas does not accept that).
 *
 * Branch operands. A plain number is the displacement, as printed and as
 * gas takes it ("bri 16", "beqi r2, -4"). Any other expression (a label,
 * "$ + 8") is the target address: PC-relative branches (bri, brid, brlid,
 * beqi...) take target - address, absolute ones (brai, braid, bralid, brki)
 * the address itself. Such an expression must fit 16 bits; reach further
 * with an explicit "imm" statement and the low half.
 *
 * Pseudo-instructions of gas: "nop" (or r0, r0, r0), "not rd, ra"
 * (xori rd, ra, -1), "sub rd, ra, rb" (rsub rd, rb, ra) and "neg rd, ra"
 * (rsub rd, ra, r0). bsrai and bslli are assembled under their own names
 * (objdump prints them as bsrli).
 * Words are stored big-endian ("microblaze") or little-endian
 * ("microblazeel"). */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_MICROBLAZE

#include <cdisasm/cdisasm_microblaze.h>

#define XB_TEXT 200

static void xb_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static void xb_lower(char *t)
{
    for (; *t; ++t) *t = (char)tolower((unsigned char)*t);
}

/* "PREFIXn" with a decimal n below limit and no leading zero. */
static int xb_numbered(const char *text, const char *prefix, uint32_t limit, uint32_t *number)
{
    char t[16], *end;
    size_t n = strlen(prefix);
    unsigned long v;
    if (strlen(text) >= sizeof(t)) return 0;
    xb_copy(t, sizeof(t), text);
    xb_lower(t);
    if (strncmp(t, prefix, n) || !isdigit((unsigned char)t[n]) || (t[n] == '0' && t[n + 1])) return 0;
    v = strtoul(t + n, &end, 10);
    if (*end || v >= limit) return 0;
    *number = (uint32_t)v;
    return 1;
}

static int xb_register(const char *text, uint32_t *reg)
{
    return xb_numbered(text, "r", 32, reg);
}

/* A plain number: [+-] decimal or 0x hexadecimal, nothing else. */
static int xb_literal(const char *t)
{
    if (*t == '+' || *t == '-') ++t;
    if (t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) {
        t += 2;
        if (!isxdigit((unsigned char)*t)) return 0;
        while (isxdigit((unsigned char)*t)) ++t;
    } else {
        if (!isdigit((unsigned char)*t)) return 0;
        while (isdigit((unsigned char)*t)) ++t;
    }
    return !*t;
}

/* Expression value: 1, 0 when the text is a register name, -1 on an expression error. */
static int xb_value(xc_context *ctx, const char *t, int64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    uint32_t reg;
    if (!t[0] || xb_register(t, &reg) || xb_numbered(t, "rfsl", 16, &reg) || cdisasm_microblaze_special_register_number(t) != 0xFFFFFFFFu) return 0;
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

typedef struct xb_encoded {
    uint32_t word;
    uint32_t prefix; /* the imm word, when has_prefix */
    bool has_prefix;
    bool unresolved;
} xb_encoded;

/* Encodes operands with form id at pc: 1 done, 0 does not fit, -1 error reported. */
static int xb_try(xc_context *ctx, uint32_t id, char **operands, size_t count, uint64_t pc, xb_encoded *out)
{
    const cdisasm_microblaze_form *form = &cdisasm_microblaze_forms()[id];
    cdisasm_microblaze_instruction in;
    uint32_t word = form->match, i, shift = 0;
    bool unres = false, have_shift = false;
    memset(out, 0, sizeof(*out));
    if (count != form->operand_count) return 0;
    /* the shift of bsifi comes after its width, which is stored relative to it */
    for (i = 0; i < form->operand_count; ++i) {
        if (form->operand_kind[i] == CDISASM_MICROBLAZE_OPK_IMM5) {
            int64_t v = 0;
            bool u = false;
            char t[XB_TEXT];
            if (strlen(operands[i]) >= sizeof(t)) return 0;
            xb_copy(t, sizeof(t), operands[i]);
            if (xb_value(ctx, xc_trim(t), &v, &u) == 1 && !u && v >= 0 && v <= 31) shift = (uint32_t)v, have_shift = true;
        }
    }
    for (i = 0; i < form->operand_count; ++i) {
        char t[XB_TEXT], *p;
        uint32_t kind = form->operand_kind[i], bits = cdisasm_microblaze_operand_bits(kind), field = 0, reg = 0;
        int64_t v = 0;
        bool u = false;
        int r;
        if (strlen(operands[i]) >= sizeof(t)) return xc_error(ctx, "MicroBlaze operand too long") - 1;
        xb_copy(t, sizeof(t), operands[i]);
        p = xc_trim(t);
        switch (kind) {
            case CDISASM_MICROBLAZE_OPK_RD:
            case CDISASM_MICROBLAZE_OPK_RA:
            case CDISASM_MICROBLAZE_OPK_RB:
                if (!xb_register(p, &reg)) return 0;
                field = reg << (kind == CDISASM_MICROBLAZE_OPK_RD ? 21 : kind == CDISASM_MICROBLAZE_OPK_RA ? 16 : 11);
                break;
            case CDISASM_MICROBLAZE_OPK_FSL:
                if (!xb_numbered(p, "rfsl", 16, &reg)) return 0;
                field = reg;
                break;
            case CDISASM_MICROBLAZE_OPK_SPRF:
            case CDISASM_MICROBLAZE_OPK_SPRT:
                reg = cdisasm_microblaze_special_register_number(p);
                if (reg == 0xFFFFFFFFu || !cdisasm_microblaze_special_register_name(reg, kind == CDISASM_MICROBLAZE_OPK_SPRT, NULL, 0, NULL)) return 0;
                field = reg;
                break;
            default:
                if ((r = xb_value(ctx, p, &v, &u)) <= 0) return r;
                if (u) {
                    unres = true;
                    break;
                }
                switch (kind) {
                    case CDISASM_MICROBLAZE_OPK_IMM:
                    case CDISASM_MICROBLAZE_OPK_REL:
                        if (!xb_literal(p)) {
                            /* an address: PC-relative branches take the distance */
                            if ((form->form_flags & CDISASM_MICROBLAZE_FORM_BRANCH) &&
                                !(form->form_flags & (CDISASM_MICROBLAZE_FORM_ABSOLUTE | CDISASM_MICROBLAZE_FORM_INDIRECT))) {
                                /* The address space is 32 bits wide and wraps. A target is either a
                                 * 32-bit address or within 16 bits of this instruction (code placed
                                 * above 4 GiB); any other target would lose its high bits. */
                                int64_t distance = (int64_t)((uint64_t)v - pc);
                                if ((v < -(INT64_C(1) << 31) || v > INT64_C(0xFFFFFFFF)) && (distance < -32768 || distance > 32767))
                                    return xc_error(ctx, "MicroBlaze: the branch target is not a 32-bit address") - 1;
                                v = (int64_t)(int32_t)((uint32_t)v - (uint32_t)pc);
                            } else if (v > INT64_C(0x7FFFFFFF) && v <= INT64_C(0xFFFFFFFF))
                                v = (int64_t)(int32_t)(uint32_t)v;
                            if (v < -32768 || v > 32767)
                                return xc_error(ctx, "MicroBlaze: the value does not fit 16 bits; write the high half as an imm statement") - 1;
                        } else {
                            /* a 32-bit value, as gas takes it: 0xffffffff is -1 and needs no prefix.
                             * Only a number written with a minus sign is negative: 0xffffffff80000000
                             * is above 32 bits, not -2147483648. */
                            if (*p == '-' ? v > 0 || v < -(INT64_C(1) << 31) : v < 0 || v > INT64_C(0xFFFFFFFF)) return 0;
                            v = (int64_t)(int32_t)(uint32_t)v;
                        }
                        if (xb_literal(p) && (v < -32768 || v > 32767)) {
                            out->has_prefix = true;
                            out->prefix = UINT32_C(0xB0000000) | (((uint32_t)v >> 16) & 0xFFFFu);
                        }
                        field = (uint32_t)v & 0xFFFFu;
                        break;
                    case CDISASM_MICROBLAZE_OPK_IMMHI:
                        if (v < -32768 || v > 65535) return 0;
                        field = (uint32_t)v & 0xFFFFu;
                        break;
                    case CDISASM_MICROBLAZE_OPK_UIMM15:
                        if (v < 0 || v > 0x7FFF) return 0;
                        field = (uint32_t)v;
                        break;
                    case CDISASM_MICROBLAZE_OPK_IMM5:
                        if (v < 0 || v > 31) return 0;
                        field = (uint32_t)v;
                        break;
                    case CDISASM_MICROBLAZE_OPK_WIDTH:
                        if (v < 0 || v > 31) return 0;
                        field = (uint32_t)v << 6;
                        break;
                    case CDISASM_MICROBLAZE_OPK_IWIDTH:
                        /* printed: field - shift + 1 */
                        if (!have_shift) return 0;
                        v += (int64_t)shift - 1;
                        if (v < 0 || v > 31) return 0;
                        field = (uint32_t)v << 6;
                        bits = UINT32_C(0x7C0);
                        break;
                    case CDISASM_MICROBLAZE_OPK_MBAR:
                        if (v < 0 || v > 31) return 0;
                        field = (uint32_t)v << 21;
                        break;
                    default: return 0;
                }
                break;
        }
        if (kind == CDISASM_MICROBLAZE_OPK_IWIDTH) bits = UINT32_C(0x7C0);
        if ((field ^ form->match) & bits & form->mask) return 0; /* a fixed bit of the form */
        word |= field & ~form->mask;
    }
    if (unres) {
        out->word = form->match;
        out->has_prefix = false;
        out->unresolved = true;
        return 1;
    }
    /* decode again: the same form, in the mode the form belongs to */
    if (!cdisasm_microblaze_decode_word(CDISASM_MICROBLAZE_CPU_MICROBLAZE, (form->form_flags & CDISASM_MICROBLAZE_FORM_STRICT) ? CDISASM_MICROBLAZE_MODE_STRICT : 0u,
                                        word, pc, 0, 0, &in) ||
        in.form_id != id)
        return 0;
    out->word = word;
    return 1;
}

static void xb_store(xc_context *ctx, uint32_t word)
{
    uint8_t *b = ctx->bytes + ctx->size;
    if (ctx->big_endian) b[0] = (uint8_t)(word >> 24), b[1] = (uint8_t)(word >> 16), b[2] = (uint8_t)(word >> 8), b[3] = (uint8_t)word;
    else b[3] = (uint8_t)(word >> 24), b[2] = (uint8_t)(word >> 16), b[1] = (uint8_t)(word >> 8), b[0] = (uint8_t)word;
    ctx->size += 4;
}

int xc_encode_microblaze(xc_context *ctx, const char *word, const char *text)
{
    char line[XB_TEXT * 2], name[24], *operands[8], *p, *comment, r0[] = "r0", minus1[] = "-1";
    size_t n = 0, count;
    int split;
    uint32_t lo = 0, hi = cdisasm_microblaze_name_count(), f;
    const cdisasm_microblaze_form *forms = cdisasm_microblaze_forms();
    xb_encoded enc;
    ctx->size = 0;
    ctx->catalog_verified = true;
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "MicroBlaze instruction at an address that is not a multiple of 4");
    if (strlen(word) + strlen(text) + 2 >= sizeof(line)) return xc_error(ctx, "MicroBlaze statement too long");
    n = strlen(word);
    memcpy(line, word, n);
    line[n] = ' ';
    memcpy(line + n + 1, text, strlen(text) + 1);
    n = 0;
    if ((comment = strstr(line, "//")) != NULL) *comment = 0; /* objdump's "// target" */
    p = xc_trim(line);
    while (p[n] && !isspace((unsigned char)p[n])) ++n;
    if (!n || n >= sizeof(name)) return xc_error(ctx, "invalid MicroBlaze instruction '%s'", p);
    memcpy(name, p, n);
    name[n] = 0;
    xb_lower(name);
    p = xc_trim(p + n);
    split = xc_split(p, operands, 8);
    if (split < 0) return xc_error(ctx, "invalid MicroBlaze operands (unbalanced syntax or too many operands)");
    count = (size_t)split;
    /* the pseudo-instructions of gas */
    if (!strcmp(name, "nop") && count == 0) {
        strcpy(name, "or");
        operands[0] = operands[1] = operands[2] = r0;
        count = 3;
    } else if (!strcmp(name, "not") && count == 2) {
        strcpy(name, "xori");
        operands[2] = minus1;
        count = 3;
    } else if (!strcmp(name, "sub") && count == 3) {
        char *ra = operands[1];
        strcpy(name, "rsub");
        operands[1] = operands[2];
        operands[2] = ra;
    } else if (!strcmp(name, "neg") && count == 2) {
        strcpy(name, "rsub");
        operands[2] = r0;
        count = 3;
    }
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_microblaze_name(mid), name);
        if (!c) {
            lo = mid;
            break;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= cdisasm_microblaze_name_count() || strcmp(cdisasm_microblaze_name(lo), name)) return xc_error(ctx, "unknown MicroBlaze mnemonic '%s'", name);
    for (f = 0; f < cdisasm_microblaze_form_count(); ++f) {
        int r;
        /* objdump-only forms have no syntax of their own: neg is the pseudo above, bsrli has its UG984 form */
        if (forms[f].name_id != lo || (forms[f].form_flags & CDISASM_MICROBLAZE_FORM_OBJDUMP)) continue;
        r = xb_try(ctx, f, operands, count, ctx->pc, &enc);
        if (r < 0) return 0;
        if (!r) continue;
        if (enc.unresolved && ctx->final) return xc_error(ctx, "undefined symbol in MicroBlaze operand");
        if (ctx->final) {
            /* an explicit "imm" directly before an instruction that brings its own prefix is dead:
             * the processor uses the second one */
            if (enc.has_prefix && ctx->microblaze_imm_pending && ctx->microblaze_imm_end == ctx->pc && ctx->diagnostic) {
                xxasm_diagnostic message;
                memset(&message, 0, sizeof(message));
                message.line = ctx->line;
                message.severity = XXASM_DIAGNOSTIC_WARNING;
                snprintf(message.message, sizeof(message.message),
                         "MicroBlaze: the imm statement before '%s' has no effect: the immediate does not fit 16 bits and gets its own imm prefix", name);
                ctx->diagnostic(&message, ctx->diagnostic_user);
            }
            ctx->microblaze_imm_pending = (forms[f].form_flags & CDISASM_MICROBLAZE_FORM_PREFIX) != 0;
            ctx->microblaze_imm_end = ctx->pc + 4u;
        }
        if (enc.has_prefix) xb_store(ctx, enc.prefix);
        xb_store(ctx, enc.word);
        return 1;
    }
    return xc_error(ctx, "%s: invalid operands", name);
}

int xc_microblaze_processor_valid(xc_context *ctx)
{
    if (!cdisasm_microblaze_cpu_name(ctx->processor)) return xc_error(ctx, "unknown MicroBlaze processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode > 1u) return xc_error(ctx, "MicroBlaze mode is 0 (big-endian) or 1 (little-endian)");
    return 1;
}

#else

int xc_encode_microblaze(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "MicroBlaze support is disabled in this xxasm build");
}

int xc_microblaze_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "MicroBlaze support is disabled in this xxasm build");
}

#endif
