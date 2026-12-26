/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* C-SKY encoder (V1: CK510/CK610; V2: CK801 ... CK860).
 *
 * No catalog of its own: the statement is matched against the operand
 * templates of cdisasm's C-SKY table (cdisasm_csky_forms()), the operand
 * values are written into the fields of the cell (the inverse of the
 * decoder's "add + sum of fields"), and an encoding is accepted only when
 * cdisasm decodes it again to the same mnemonic, template and operands.
 *
 * The syntax is the text cdisasm (and objdump) prints:
 *   addu r0, r1, r2        ld.w r5, (r1, 0x5c)      ldr.w r0, (r1, r2 << 2)
 *   push r4-r11, r15       fmovis fr1, 1.5          vmfvr.u8 r1, vr2[3]
 * with these additions:
 *   - "sp" and "lr" name r14 and r15 (V1: r0 and r15);
 *   - a register the instruction prints twice may be written once, as
 *     csky-elf-as takes it: "addu r1, r2" for V1's "addu r1, r1, r2";
 *   - a V2 control register "crN" is "cr<N, 0>";
 *   - "nop" is "mov r0, r0", "rts" is "jmp r15", and a V2 "mov" that has no
 *     16-bit form is "lsli rz, rx, 0" (what csky-elf-as assembles);
 *   - a branch operand is the absolute target (number or label);
 *   - the literal of lrw, jmpi, jsri and flrw* is "[pc, N]" (as cdisasm
 *     prints it without the literal) or "[label]", the literal's address;
 *   - a V2 mnemonic with both sizes takes the 16-bit form when the operands
 *     fit it and the 32-bit form otherwise; the suffixes 16 and 32 force
 *     one ("addu32 r0, r0, r1", "bt16 label"; csky-elf-as has these names
 *     too, but may still pick the short form). With an
 *     operand that is not known yet the 32-bit size is assumed.
 *
 * Mode bit 0 (the "...be" processors) stores big-endian halfwords; a 32-bit
 * instruction is two halfwords, the high one first, in either order. Mode
 * bit 1 restricts the instructions to the ISA flags of the CPU
 * (csky-elf-as -march=<cpu>); without it every instruction of the CPU's
 * instruction set version (also the FPU, DSP and vector ones) is accepted.
 * Registers the CPU does not have (CK801, CK802) are rejected. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_CSKY

#include <cdisasm/cdisasm_csky.h>

#define XK_TEXT 240
#define XK_CAPTURE 96
#define XK_MAX_ISA 67

typedef struct xk_operand {
    int has_offset; /* POOL/LIT/FPOOL written as [pc, N] */
    int is_float;
    int64_t value;
    double real;
    uint8_t reg_class;
} xk_operand;

/* text without white space; lower case outside of nothing: labels keep their case */
static size_t xk_squeeze(char *out, size_t capacity, const char *text)
{
    size_t n = 0;
    for (; *text; ++text) {
        if (isspace((unsigned char)*text)) continue;
        if (n + 1 >= capacity) return 0;
        out[n++] = *text;
    }
    out[n] = 0;
    return n;
}

static int xk_same_char(char a, char b)
{
    return tolower((unsigned char)a) == tolower((unsigned char)b);
}

/* Matches the squeezed operand text against the squeezed template; each %
 * takes the text up to the template's next character at bracket depth 0. */
static int xk_match(const char *tpl, const char *text, char capture[][XK_CAPTURE], uint32_t *count)
{
    *count = 0;
    while (*tpl) {
        if (*tpl != '%') {
            if (!xk_same_char(*tpl, *text)) return 0;
            ++tpl, ++text;
            continue;
        }
        {
            char stop = tpl[1];
            int depth = 0;
            size_t n = 0;
            if (*count >= CDISASM_CSKY_MAX_OPERANDS) return 0;
            for (; *text; ++text) {
                if (depth == 0 && stop && *text == stop && n) {
                    /* "<<" inside a template: both characters must follow */
                    if (stop != '<' || tpl[2] != '<' || text[1] == '<') break;
                }
                if (depth == 0 && *text == ',') return 0; /* an operand has no top-level comma */
                if (*text == '(' || *text == '[') ++depth;
                else if ((*text == ')' || *text == ']') && depth > 0) --depth;
                if (n + 1 >= XK_CAPTURE) return 0;
                capture[*count][n++] = *text;
            }
            if (!n || depth) return 0;
            capture[*count][n] = 0;
            ++*count;
            ++tpl;
        }
    }
    return !*text;
}

/* A register that the cell prints twice ("addu r1, r1, r2", the V1 two-operand
 * instructions) may be written once ("addu r1, r2", as csky-elf-as takes it). */
static int xk_match_short(const cdisasm_csky_form *form, const char *tpl, const char *text, char capture[][XK_CAPTURE], uint32_t *count)
{
    const cdisasm_csky_spec *specs = cdisasm_csky_specs();
    uint32_t i, operand = 0;
    for (i = 0; i + 1 < form->spec_count; ++i, ++operand) {
        char reduced[80];
        const char *p = tpl;
        size_t n = 0;
        uint32_t seen = 0, k;
        if (specs[form->spec[i]].kind != CDISASM_CSKY_OPK_REG) return 0; /* only leading registers */
        if (form->spec[i] != form->spec[i + 1]) continue;
        /* the template without its (operand + 1)-th "%" and the comma before it */
        for (; *p; ++p) {
            if (*p == '%' && seen++ == operand + 1) {
                if (!n || reduced[n - 1] != ',') return 0;
                --n;
                continue;
            }
            reduced[n++] = *p;
        }
        reduced[n] = 0;
        if (!xk_match(reduced, text, capture, count) || *count + 1 > CDISASM_CSKY_MAX_OPERANDS) return 0;
        for (k = *count; k > operand + 1; --k) memcpy(capture[k], capture[k - 1], XK_CAPTURE);
        memcpy(capture[operand + 1], capture[operand], XK_CAPTURE);
        ++*count;
        return 1;
    }
    return 0;
}

static int xk_register(const char *text, const char *prefix, uint32_t version, int64_t *value)
{
    size_t n = strlen(prefix), i;
    if (!strcmp(prefix, "r")) {
        if (xc_equal(text, "sp")) return *value = version == 1 ? 0 : 14, 1;
        if (xc_equal(text, "lr")) return *value = 15, 1;
    }
    for (i = 0; i < n; ++i)
        if (!xk_same_char(text[i], prefix[i])) return 0;
    if (!isdigit((unsigned char)text[n]) || strlen(text + n) > 3) return 0;
    *value = 0;
    for (i = n; text[i]; ++i) {
        if (!isdigit((unsigned char)text[i])) return 0;
        *value = *value * 10 + (text[i] - '0');
    }
    return text[n] != '0' || !text[n + 1];
}

static int xk_value(xc_context *ctx, const char *text, int64_t *value, int *unresolved)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    char copy[XK_CAPTURE];
    snprintf(copy, sizeof(copy), "%s", text);
    ctx->unresolved = false;
    if (!xc_eval(ctx, copy, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    if (ctx->unresolved) *unresolved = 1;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

/* A number or address of the 32-bit machine: -2^31 ... 2^32 - 1. Larger values
 * are an error and never wrap into range. */
static int xk_fits32(xc_context *ctx, int64_t value)
{
    if (value >= -INT64_C(0x80000000) && value <= INT64_C(0xFFFFFFFF)) return 1;
    xc_error(ctx, "C-SKY operand does not fit in 32 bits");
    return 0;
}

static uint64_t xk_pc_part(const cdisasm_csky_spec *spec, uint64_t pc)
{
    if (spec->flags & CDISASM_CSKY_SPEC_PC) return pc;
    if (spec->flags & CDISASM_CSKY_SPEC_PC4) return pc & ~UINT64_C(3);
    if (spec->flags & CDISASM_CSKY_SPEC_PC2_4) return (pc + 2) & ~UINT64_C(3);
    return 0;
}

static uint32_t xk_piece_mask(const cdisasm_csky_piece *p)
{
    return (p->width >= 32 ? UINT32_C(0xFFFFFFFF) : (UINT32_C(1) << p->width) - 1u) << p->lsb;
}

/* Writes the fields of one table operand so that its value becomes target.
 * Fields that an earlier operand wrote keep their value (register ranges:
 * the second operand is "first + count"). */
static int xk_store(const cdisasm_csky_spec *spec, int64_t target, uint64_t pc, uint32_t *bits, uint32_t *written)
{
    int64_t t = target, sum;
    uint64_t raw;
    uint32_t done = 0, i;
    if (spec->flags & CDISASM_CSKY_SPEC_PCREL) t = (int64_t)(int32_t)((uint32_t)target - (uint32_t)xk_pc_part(spec, pc));
    sum = (spec->flags & CDISASM_CSKY_SPEC_NEGATE) ? (int64_t)spec->add - t : t - (int64_t)spec->add;
    if (spec->sign_bits) {
        int64_t limit = INT64_C(1) << (spec->sign_bits - 1u);
        if (sum < -limit || sum >= limit) return 0;
        raw = (uint64_t)sum & ((UINT64_C(1) << spec->sign_bits) - 1u);
    } else {
        if (sum < 0) return 0;
        raw = (uint64_t)sum;
    }
    for (i = 0; i < spec->piece_count; ++i) {
        const cdisasm_csky_piece *p = &spec->piece[i];
        uint32_t mask = xk_piece_mask(p);
        if ((*written & mask) == mask) {
            uint64_t have = (uint64_t)((*bits & mask) >> p->lsb) << p->shift;
            if (have > raw) return 0;
            raw -= have;
            done |= 1u << i;
        }
    }
    for (;;) {
        /* the unwritten piece with the largest shift next */
        const cdisasm_csky_piece *best = NULL;
        uint32_t at = 0, mask;
        uint64_t field, max;
        for (i = 0; i < spec->piece_count; ++i)
            if (!(done & (1u << i)) && (!best || spec->piece[i].shift > best->shift)) best = &spec->piece[i], at = i;
        if (!best) break;
        done |= 1u << at;
        mask = xk_piece_mask(best);
        max = mask >> best->lsb;
        field = raw >> best->shift;
        if (field > max) field = max;
        raw -= field << best->shift;
        *bits = (*bits & ~mask) | ((uint32_t)field << best->lsb);
        *written |= mask;
    }
    return raw == 0;
}

/* V2: "crN" is "cr<N, 0>" (csky-elf-as takes both, objdump prints the second). */
static void xk_control_alias(char *text, size_t capacity)
{
    char out[XK_TEXT];
    size_t n = 0;
    const char *p = text;
    while (*p && n + 12 < sizeof(out)) {
        if ((p == text || p[-1] == ',') && xk_same_char(p[0], 'c') && xk_same_char(p[1], 'r') && isdigit((unsigned char)p[2])) {
            const char *q = p + 2;
            while (isdigit((unsigned char)*q)) ++q;
            if ((!*q || *q == ',') && q - p <= 5) {
                n += (size_t)snprintf(out + n, sizeof(out) - n, "cr<%.*s,0>", (int)(q - p - 2), p + 2);
                p = q;
                continue;
            }
        }
        out[n++] = *p++;
    }
    out[n] = 0;
    if (!*p && n < capacity) memcpy(text, out, n + 1);
}

static int xk_enabled(const cdisasm_csky_form *form, uint64_t isa)
{
    return form->req ? (isa & form->req) == form->req : (isa & form->isa) != 0;
}

/* A decimal number with a '.' ([+-]digits[.digits][e[+-]digits]) in every
 * locale. strtod takes the decimal point of the process locale (a host may
 * have called setlocale(LC_ALL, "")), so the text is checked here and handed
 * to strtod with the decimal point that printf writes at this moment. No
 * locale is read through localeconv or changed. */
static int xk_real(const char *text, double *value)
{
    char probe[16], buffer[96];
    const char *p = text;
    char *end = NULL;
    size_t at = 0, sep, digits = 0;
    snprintf(probe, sizeof(probe), "%.1f", 0.5); /* "0", the decimal point, "5" */
    sep = strlen(probe);
    if (sep < 3 || probe[0] != '0' || probe[sep - 1] != '5') return 0;
    sep -= 2;
    if (strlen(text) + sep >= sizeof(buffer)) return 0;
    if (*p == '+' || *p == '-') buffer[at++] = *p++;
    for (; *p >= '0' && *p <= '9'; ++digits) buffer[at++] = *p++;
    if (*p == '.') {
        memcpy(buffer + at, probe + 1, sep);
        at += sep;
        for (++p; *p >= '0' && *p <= '9'; ++digits) buffer[at++] = *p++;
    }
    if (!digits) return 0;
    if (*p == 'e' || *p == 'E') {
        buffer[at++] = *p++;
        if (*p == '+' || *p == '-') buffer[at++] = *p++;
        if (*p < '0' || *p > '9') return 0;
        while (*p >= '0' && *p <= '9') buffer[at++] = *p++;
    }
    if (*p) return 0;
    buffer[at] = 0;
    *value = strtod(buffer, &end);
    return end == buffer + at;
}

/* Parses the captures by the cell's operand kinds: 1 ok, 0 no match, -1 error reported. */
static int xk_parse(xc_context *ctx, const cdisasm_csky_form *form, char capture[][XK_CAPTURE], uint32_t count, xk_operand *out, int *unresolved)
{
    const cdisasm_csky_spec *specs = cdisasm_csky_specs();
    uint32_t i, n = 0;
    for (i = 0; i < form->spec_count; ++i) {
        const cdisasm_csky_spec *spec = &specs[form->spec[i]];
        xk_operand *op;
        char *text;
        if (spec->kind == CDISASM_CSKY_OPK_FEXP || spec->kind == CDISASM_CSKY_OPK_FSIGN) continue;
        if (n >= count) return 0;
        op = &out[n];
        text = capture[n];
        memset(op, 0, sizeof(*op));
        switch (spec->kind) {
            case CDISASM_CSKY_OPK_REG:
                if (!xk_register(text, cdisasm_csky_register_class(spec->reg_class), form->version, &op->value)) return 0;
                op->reg_class = spec->reg_class;
                break;
            case CDISASM_CSKY_OPK_DEC:
            case CDISASM_CSKY_OPK_HEX:
                if (!xk_value(ctx, text, &op->value, unresolved) || !xk_fits32(ctx, op->value)) return -1;
                if (!(spec->flags & CDISASM_CSKY_SPEC_PCREL)) op->value = (int64_t)(int32_t)(uint32_t)op->value;
                else op->value = (int64_t)(uint32_t)op->value;
                break;
            case CDISASM_CSKY_OPK_POOL:
            case CDISASM_CSKY_OPK_LIT:
            case CDISASM_CSKY_OPK_FPOOL: {
                size_t len = strlen(text);
                if (len < 3 || text[0] != '[' || text[len - 1] != ']') {
                    xc_error(ctx, "the literal operand is \"[pc, N]\" or \"[label]\" (the address of the literal)");
                    return -1;
                }
                text[len - 1] = 0;
                if (xk_same_char(text[1], 'p') && xk_same_char(text[2], 'c') && text[3] == ',') {
                    if (!xk_value(ctx, text + 4, &op->value, unresolved) || !xk_fits32(ctx, op->value)) return -1;
                    op->has_offset = 1;
                } else {
                    if (!xk_value(ctx, text + 1, &op->value, unresolved) || !xk_fits32(ctx, op->value)) return -1;
                    op->value = (int64_t)(uint32_t)op->value;
                }
                break;
            }
            case CDISASM_CSKY_OPK_FMANT: {
                if (!xk_real(text, &op->real)) return 0;
                if (!(op->real >= -1e9 && op->real <= 1e9)) return 0; /* also NaN and infinity */
                op->is_float = 1;
                break;
            }
            default: return 0;
        }
        ++n;
    }
    return n == count;
}

/* "%.7g" of the C locale in every locale, as cdisasm's csky_real */
static int xk_real_text(char *text, size_t capacity, double value)
{
    char raw[48], out[48];
    const char *p = raw;
    char digit[7];
    int i, exponent, last = 6, at = 0;
    snprintf(raw, sizeof(raw), "%.6e", value);
    if (*p == '-') out[at++] = *p++;
    if (*p < '0' || *p > '9') return snprintf(text, capacity, "%s", raw); /* inf, nan: letters in every locale */
    digit[0] = *p++;
    while (*p && (*p < '0' || *p > '9')) ++p; /* the decimal point of the locale, one or more bytes */
    for (i = 1; i < 7; ++i) digit[i] = *p >= '0' && *p <= '9' ? *p++ : '0';
    exponent = *p == 'e' || *p == 'E' ? atoi(p + 1) : 0;
    while (last > 0 && digit[last] == '0') --last;
    if (exponent < -4 || exponent >= 7) {
        out[at++] = digit[0];
        if (last > 0) out[at++] = '.';
        for (i = 1; i <= last; ++i) out[at++] = digit[i];
        at += snprintf(out + at, sizeof(out) - (size_t)at, "e%c%02d", exponent < 0 ? '-' : '+', exponent < 0 ? -exponent : exponent);
    } else if (exponent >= 0) {
        for (i = 0; i <= exponent; ++i) out[at++] = digit[i];
        if (last > exponent) out[at++] = '.';
        for (i = exponent + 1; i <= last; ++i) out[at++] = digit[i];
    } else {
        out[at++] = '0';
        out[at++] = '.';
        for (i = -1; i > exponent; --i) out[at++] = '0';
        for (i = 0; i <= last; ++i) out[at++] = digit[i];
    }
    out[at] = 0;
    return snprintf(text, capacity, "%s", out);
}

/* Encodes the operands into the cell and checks that cdisasm decodes the
 * result to the same cell text under isa. */
static int xk_try(xc_context *ctx, uint32_t form_id, const xk_operand *ops, uint32_t count, uint64_t isa, uint32_t *result)
{
    const cdisasm_csky_form *form = &cdisasm_csky_forms()[form_id];
    const cdisasm_csky_spec *specs = cdisasm_csky_specs();
    uint32_t exponent, exponents = 1;
    uint32_t i;
    for (i = 0; i < form->spec_count; ++i)
        if (specs[form->spec[i]].kind == CDISASM_CSKY_OPK_FEXP) exponents = 32;
    for (exponent = 0; exponent < exponents; ++exponent) {
        uint32_t bits = form->match, written = form->mask, n = 0, pending = 0, operand_of[CDISASM_CSKY_MAX_SPECS];
        cdisasm_csky_instruction in;
        int ok = 1;
        for (i = 0; i < form->spec_count; ++i) {
            uint8_t kind = specs[form->spec[i]].kind;
            operand_of[i] = n;
            if (kind == CDISASM_CSKY_OPK_FEXP || kind == CDISASM_CSKY_OPK_FSIGN) continue;
            pending |= 1u << i;
            ++n;
        }
        while (pending && ok) {
            /* next: an operand with at most one field left to write (a sum of two fields
             * is solved after the operand that fixes one of them), else the first one */
            const cdisasm_csky_spec *spec;
            const xk_operand *op;
            uint32_t pick = 0xFFu, k;
            int64_t target;
            for (i = 0; i < form->spec_count && pick == 0xFFu; ++i) {
                uint32_t open = 0;
                if (!(pending & (1u << i))) continue;
                for (k = 0; k < specs[form->spec[i]].piece_count; ++k) {
                    uint32_t mask = xk_piece_mask(&specs[form->spec[i]].piece[k]);
                    if ((written & mask) != mask) ++open;
                }
                if (open <= 1) pick = i;
            }
            for (i = 0; i < form->spec_count && pick == 0xFFu; ++i)
                if (pending & (1u << i)) pick = i;
            i = pick;
            pending &= ~(1u << i);
            spec = &specs[form->spec[i]];
            op = &ops[operand_of[i]];
            if (spec->kind == CDISASM_CSKY_OPK_FMANT) {
                double a = op->real < 0 ? -op->real : op->real, scaled = a;
                for (k = 0; k < exponent; ++k) scaled *= 2.0;
                if (!(scaled <= 1e9)) {
                    ok = 0;
                    break;
                }
                ok = xk_store(spec, (int64_t)(scaled + 0.5), ctx->pc, &bits, &written);
                if (ok && i + 2 < form->spec_count)
                    ok = xk_store(&specs[form->spec[i + 1]], (int64_t)exponent, ctx->pc, &bits, &written) &&
                         xk_store(&specs[form->spec[i + 2]], op->real < 0 ? 1 : 0, ctx->pc, &bits, &written);
                continue;
            }
            target = op->value;
            if (op->has_offset) target = (int64_t)(uint32_t)((uint32_t)op->value + (uint32_t)xk_pc_part(spec, ctx->pc));
            ok = xk_store(spec, target, ctx->pc, &bits, &written);
        }
        if (!ok || n != count) continue;
        if (!cdisasm_csky_decode_bits(ctx->processor, isa, bits, form->size, ctx->pc, &in)) continue;
        if (in.name_id != form->name_id || in.operand_count != count ||
            cdisasm_csky_forms()[in.form_id].template_id != form->template_id)
            continue;
        for (i = 0; i < count && ok; ++i) {
            const cdisasm_csky_operand *d = &in.operand[i];
            if (ops[i].is_float) {
                char got[48];
                double seven = 0;
                if (d->type != CDISASM_CSKY_OP_FIMM) ok = 0;
                else {
                    /* the exact value, or the seven digits cdisasm prints for it */
                    double exact = (double)d->value / (double)(UINT64_C(1) << (d->exponent & 63u));
                    xk_real_text(got, sizeof(got), exact);
                    ok = ops[i].real == exact || (xk_real(got, &seven) && ops[i].real == seven);
                }
            } else if (d->type == CDISASM_CSKY_OP_REG) {
                ok = d->reg_class == ops[i].reg_class && d->value == ops[i].value;
                if (ok && (d->flags & CDISASM_CSKY_OPF_UNKNOWN_REGISTER)) {
                    xc_error(ctx, "the %s has no register %s%d", cdisasm_csky_cpu_name(ctx->processor), cdisasm_csky_register_class(d->reg_class),
                             (int)d->value);
                    return -1;
                }
            } else if (ops[i].has_offset) {
                ok = (int64_t)d->offset == ops[i].value;
            } else {
                ok = d->value == ops[i].value;
            }
        }
        if (!ok) continue;
        *result = bits;
        return 1;
    }
    return 0;
}

/* 1 encoded, 0 error reported, -1 no such instruction or operands (nothing reported when quiet) */
static int xk_encode(xc_context *ctx, const char *word, const char *text, int quiet)
{
    const cdisasm_csky_form *forms = cdisasm_csky_forms();
    uint32_t total = cdisasm_csky_form_count(), version = cdisasm_csky_cpu_version(ctx->processor);
    uint64_t cpu_isa = cdisasm_csky_cpu_isa(ctx->processor);
    uint64_t isas[XK_MAX_ISA];
    char name[40], operands[XK_TEXT], squeezed[XK_TEXT];
    uint32_t isa_count = 0, force = 0, pass, f, size, name_id = 0xFFFFFFFFu;
    int known = 0, shaped = 0, guess = 0, widest = 0;
    size_t n = strlen(word);
    ctx->size = 0;
    ctx->catalog_verified = true;
    if (n >= sizeof(name) || strlen(text) >= sizeof(operands)) return xc_error(ctx, "C-SKY statement too long");
    for (f = 0; f <= n; ++f) name[f] = (char)tolower((unsigned char)word[f]);
    snprintf(operands, sizeof(operands), "%s", text);
    xk_squeeze(squeezed, sizeof(squeezed), operands);
    if (version == 2) xk_control_alias(squeezed, sizeof(squeezed));
    /* the mnemonic; "name16" / "name32" force a size when no instruction has that name */
    for (pass = 0; pass < 2 && name_id == 0xFFFFFFFFu; ++pass) {
        if (pass) {
            if (n < 3 || (strcmp(name + n - 2, "16") && strcmp(name + n - 2, "32"))) break;
            force = name[n - 2] == '1' ? 2u : 4u;
            name[n - 2] = 0;
        }
        for (f = 0; f < cdisasm_csky_name_count(); ++f)
            if (!strcmp(cdisasm_csky_name(f), name)) {
                name_id = f;
                break;
            }
    }
    if (name_id == 0xFFFFFFFFu) return quiet ? -1 : xc_error(ctx, "unknown C-SKY instruction '%s'", word);
    /* ISA flag sets an encoding may decode under, in order of preference */
    if (ctx->mode & CDISASM_CSKY_MODE_CPU_ISA) {
        isas[isa_count++] = cpu_isa;
    } else {
        isas[isa_count++] = CDISASM_CSKY_ISA_DEFAULT;
        isas[isa_count++] = CDISASM_CSKY_ISA_ALL;
        for (f = 0; f < 64; ++f) isas[isa_count++] = UINT64_C(1) << f;
        isas[isa_count++] = 0; /* placeholder: the cell's own "all of" flags */
    }
    for (pass = 0; pass < isa_count; ++pass) {
        for (size = 2; size <= 4; size += 2) {
            if (force && force != size) continue;
            for (f = 0; f < total; ++f) {
                const cdisasm_csky_form *form = &forms[f];
                char capture[CDISASM_CSKY_MAX_OPERANDS][XK_CAPTURE], tpl[80];
                xk_operand ops[CDISASM_CSKY_MAX_OPERANDS];
                uint32_t count = 0, bits = 0;
                uint64_t isa = isas[pass] ? isas[pass] : form->req;
                int unresolved = 0, r;
                if (form->name_id != name_id || form->version != version || form->size != size) continue;
                known = 1;
                if (!isa || !xk_enabled(form, isa)) continue;
                xk_squeeze(tpl, sizeof(tpl), cdisasm_csky_template(form->template_id));
                if (!xk_match(tpl, squeezed, capture, &count) && !xk_match_short(form, tpl, squeezed, capture, &count)) continue;
                r = xk_parse(ctx, form, capture, count, ops, &unresolved);
                if (r < 0) return 0;
                if (!r) continue;
                shaped = 1;
                widest = (int)size > widest ? (int)size : widest;
                if (unresolved && !ctx->final) {
                    /* layout pass: the value is not known yet, take the largest size */
                    guess = (int)size > guess ? (int)size : guess;
                    continue;
                }
                r = xk_try(ctx, f, ops, count, isa, &bits);
                if (r < 0) return 0;
                if (!r) continue;
                if (size == 2) {
                    ctx->bytes[ctx->big_endian ? 0 : 1] = (uint8_t)(bits >> 8), ctx->bytes[ctx->big_endian ? 1 : 0] = (uint8_t)bits;
                } else {
                    ctx->bytes[ctx->big_endian ? 0 : 1] = (uint8_t)(bits >> 24), ctx->bytes[ctx->big_endian ? 1 : 0] = (uint8_t)(bits >> 16);
                    ctx->bytes[ctx->big_endian ? 2 : 3] = (uint8_t)(bits >> 8), ctx->bytes[ctx->big_endian ? 3 : 2] = (uint8_t)bits;
                }
                ctx->size = size;
                return 1;
            }
        }
        if (guess) {
            memset(ctx->bytes, 0, 4);
            ctx->size = (size_t)guess;
            return 1;
        }
    }
    if (!ctx->final && widest && !quiet) {
        /* layout pass: the operands do not fit at this address yet; the final pass reports it */
        memset(ctx->bytes, 0, 4);
        ctx->size = (size_t)widest;
        return 1;
    }
    if (quiet) return -1;
    if (!known) {
        if (force) return xc_error(ctx, "'%s' has no %u-bit form on the %s", name, (unsigned)force * 8u, cdisasm_csky_cpu_name(ctx->processor));
        return xc_error(ctx, "'%s' is not a C-SKY V%u instruction (%s)", name, (unsigned)version, cdisasm_csky_cpu_name(ctx->processor));
    }
    if (!shaped) return xc_error(ctx, "invalid operands for C-SKY '%s'%s", name, (ctx->mode & CDISASM_CSKY_MODE_CPU_ISA) ? " (or not in the CPU's ISA)" : "");
    return xc_error(ctx, "C-SKY '%s': an operand is out of range or cannot be encoded", name);
}

int xc_encode_csky(xc_context *ctx, const char *word, const char *text)
{
    char operands[XK_TEXT];
    int r;
    /* names csky-elf-as has and objdump never prints */
    if ((xc_equal(word, "nop") || xc_equal(word, "rts")) && !*text) {
        r = xk_encode(ctx, word, text, 1);
        if (r >= 0) return r;
        return xc_equal(word, "nop") ? xk_encode(ctx, "mov", "r0, r0", 0) : xk_encode(ctx, "jmp", "r15", 0);
    }
    if (xc_equal(word, "mov") && cdisasm_csky_cpu_version(ctx->processor) == 2 && strlen(text) + 4 < sizeof(operands)) {
        /* a move between high registers is "lsli rz, rx, 0" */
        r = xk_encode(ctx, word, text, 1);
        if (r >= 0) return r;
        snprintf(operands, sizeof(operands), "%s, 0", text);
        r = xk_encode(ctx, "lsli", operands, 1);
        if (r >= 0) return r;
    }
    return xk_encode(ctx, word, text, 0);
}

int xc_csky_processor_valid(xc_context *ctx)
{
    if (!cdisasm_csky_cpu_name(ctx->processor)) return xc_error(ctx, "unknown C-SKY processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode > 3u) return xc_error(ctx, "C-SKY mode is a combination of 1 (big-endian) and 2 (only the CPU's ISA flags)");
    return 1;
}

#else

int xc_encode_csky(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "C-SKY support is disabled in this xxasm build");
}

int xc_csky_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "C-SKY support is disabled in this xxasm build");
}

#endif
