/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* AVR encoder.
 *
 * No catalog of its own: the encoder looks the mnemonic up in cdisasm's
 * AVR form table (cdisasm_avr_forms()), writes each operand into the
 * form's bit segments, and accepts an encoding only when the segments hold
 * the value exactly (register ranges, immediate ranges, even byte
 * addresses and offsets) and cdisasm decodes the words again, as the same
 * form, on the selected processor (avr2 has no MUL or JMP, avrtiny only
 * the 16-bit LDS/STS, ...).
 *
 * Syntax is what llvm-objdump prints and llvm-mc accepts: "ldi r16, 0xff",
 * "std Y+5, r24", "ld r0, -X", "lpm r0, Z+", "out 0x3f, r31",
 * "movw r30, r28" (also "movw r31:r30, r29:r28"), "adiw r24, 1".
 * Branch operands of RJMP/RCALL/BRxx: ".+N" / ".-N" and a plain number
 * are the byte offset from the next instruction, as disassemblers print
 * them; an expression with a symbol or '$' is the target address. JMP and
 * CALL take the byte address. Also accepted: the aliases the disassembler
 * prints (lsl, rol, tst, clr) and the usual assembler aliases ser, sbr,
 * cbr, brcs, brcc, brbs, brbc, bset, bclr; "ld Rd, Y|Z" and
 * "st Y|Z, Rr" are LDD/STD with displacement 0, as llvm-mc encodes them. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_AVR

#include <cdisasm/cdisasm_avr.h>

#define XA_TEXT 160

enum { XA_NONE, XA_REG, XA_PTR, XA_DISP, XA_NUM };

typedef struct xa_operand {
    int kind;
    uint8_t reg;
    uint8_t pair_high; /* "r25:r24": 25 (0 when not a pair) */
    uint8_t ptr;
    int64_t value;
    bool unresolved;
    bool symbolic; /* names a symbol or '$' */
    bool dot;      /* ".+N" / ".-N": N is the offset */
} xa_operand;

static void xa_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static int xa_regnum(const char *s, uint8_t *reg)
{
    char *end;
    long v;
    if ((s[0] != 'r' && s[0] != 'R') || !isdigit((unsigned char)s[1])) return 0;
    v = strtol(s + 1, &end, 10);
    if (*end || v < 0 || v > 31 || (s[1] == '0' && s[2])) return 0;
    *reg = (uint8_t)v;
    return 1;
}

static bool xa_symbolic(const char *t)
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

static int xa_eval(xc_context *ctx, const char *text, xa_operand *op)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    op->unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    op->value = (int64_t)v;
    return 1;
}

static int xa_parse(xc_context *ctx, const char *source, xa_operand *op)
{
    static const char *const ptrs[10] = {NULL, "x", "x+", "-x", "y", "y+", "-y", "z", "z+", "-z"};
    char t[XA_TEXT], lower[XA_TEXT];
    size_t i;
    memset(op, 0, sizeof(*op));
    if (strlen(source) >= sizeof(t)) return xc_error(ctx, "AVR operand too long"); /* not silently truncated */
    xa_copy(t, sizeof(t), source);
    xc_trim(t);
    if (!t[0]) return xc_error(ctx, "empty AVR operand");
    for (i = 0; t[i]; ++i) lower[i] = (char)tolower((unsigned char)t[i]);
    lower[i] = 0;
    {
        /* registers and register pairs: "r24", "r25:r24" */
        char *colon = strchr(lower, ':');
        uint8_t a, b;
        if (colon) {
            *colon = 0;
            if (xa_regnum(lower, &a) && xa_regnum(colon + 1, &b)) {
                *colon = ':';
                if (a != b + 1) return xc_error(ctx, "invalid AVR register pair '%s'", t);
                op->kind = XA_REG, op->reg = b, op->pair_high = a;
                return 1;
            }
            *colon = ':';
        } else if (xa_regnum(lower, &a)) {
            op->kind = XA_REG, op->reg = a;
            return 1;
        }
    }
    {
        char *p = lower;
        for (i = 1; i < 10; ++i) {
            char compact[8];
            size_t n = 0, k;
            for (k = 0; p[k] && n < sizeof(compact) - 1; ++k)
                if (!isspace((unsigned char)p[k])) compact[n++] = p[k];
            compact[n] = 0;
            if (!strcmp(compact, ptrs[i])) {
                op->kind = XA_PTR, op->ptr = (uint8_t)i;
                return 1;
            }
        }
    }
    if ((lower[0] == 'y' || lower[0] == 'z') && !isalnum((unsigned char)lower[1]) && lower[1] != '_') {
        /* Y+q / Z+q */
        const char *rest = t + 1;
        while (isspace((unsigned char)*rest)) ++rest;
        if (*rest == '+') {
            op->kind = XA_DISP;
            op->ptr = lower[0] == 'y' ? CDISASM_AVR_PTR_Y : CDISASM_AVR_PTR_Z;
            return xa_eval(ctx, rest + 1, op);
        }
    }
    op->kind = XA_NUM;
    if (t[0] == '.' && !isalnum((unsigned char)t[1]) && t[1] != '_' && t[1] != '.') {
        /* ".+N": offset N from the next instruction (llvm-mc's and the disassemblers' reading) */
        const char *rest = t + 1;
        while (isspace((unsigned char)*rest)) ++rest;
        op->dot = true;
        if (!*rest) return 1;
        if (*rest != '+' && *rest != '-') return xc_error(ctx, "invalid AVR location expression '%s'", t);
        return xa_eval(ctx, rest, op);
    }
    op->symbolic = xa_symbolic(t);
    return xa_eval(ctx, t, op);
}

/* Writes value into a field; 0 when the field cannot hold it exactly. */
static int xa_put(uint32_t *code, const cdisasm_avr_field *f, int64_t value)
{
    uint64_t v = (uint64_t)(value - f->bias), rebuilt = 0;
    unsigned i;
    if (!f->segment_count) return value == f->bias;
    for (i = 0; i < f->segment_count; ++i) {
        const cdisasm_avr_segment *s = &f->segment[i];
        uint64_t part = (v >> s->shift) & ((UINT64_C(1) << s->width) - 1u);
        *code |= (uint32_t)(part << s->pos);
        rebuilt |= part << s->shift;
    }
    if (f->is_signed) {
        unsigned top = f->segment[0].shift + f->segment[0].width;
        if (top < 64 && (rebuilt >> (top - 1)) & 1u) rebuilt |= ~UINT64_C(0) << top;
    }
    return rebuilt == v;
}

static unsigned xa_field_bits(const cdisasm_avr_field *f)
{
    unsigned i, n = 0;
    for (i = 0; i < f->segment_count; ++i) n += f->segment[i].width;
    return n;
}

static int xa_operand_put(xc_context *ctx, uint32_t *code, const cdisasm_avr_form_operand *spec, const xa_operand *op, bool *unresolved)
{
    int64_t v;
    switch (spec->kind) {
        case CDISASM_AVR_OP_REG:
            if (op->kind != XA_REG) return 0;
            if (op->pair_high && !(spec->field.segment_count && spec->field.segment[0].shift == 1)) return 0; /* pairs only for MOVW/ADIW/SBIW */
            return xa_put(code, &spec->field, op->reg);
        case CDISASM_AVR_OP_PTR: return op->kind == XA_PTR && op->ptr == spec->ptr;
        case CDISASM_AVR_OP_DISP:
            if (op->kind != XA_DISP || op->ptr != spec->ptr) return 0;
            if (op->unresolved) return *unresolved = true, 1;
            return xa_put(code, &spec->field, op->value);
        default: break;
    }
    if (op->kind != XA_NUM) return 0;
    if (op->unresolved) return *unresolved = true, 1;
    v = op->value;
    if (spec->kind == CDISASM_AVR_OP_REL) {
        if (!op->dot && op->symbolic) v = (int64_t)((uint64_t)op->value - (ctx->pc + ctx->size + 2u));
        return xa_put(code, &spec->field, v);
    }
    if (op->dot) return 0;
    if (spec->kind == CDISASM_AVR_OP_IMM && xa_field_bits(&spec->field) == 8 && v < 0 && v >= -128) v += 256; /* ldi r16, -1 */
    return xa_put(code, &spec->field, v);
}

/* Encodes form id with the operands in form order. */
static int xa_try(xc_context *ctx, uint32_t id, const xa_operand *const *ops, const char **why)
{
    const cdisasm_avr_form *form = &cdisasm_avr_forms()[id];
    const cdisasm_avr_form_operand *specs = cdisasm_avr_form_operands();
    uint32_t code = 0, i, features = cdisasm_avr_cpu_features(ctx->processor);
    bool unresolved = false;
    cdisasm_avr_instruction decoded;
    uint8_t bytes[4];
    if (!((features >> form->feature) & 1u)) {
        *why = "not available on the selected processor";
        return 0;
    }
    for (i = 0; i < form->operand_count; ++i) {
        if (!xa_operand_put(ctx, &code, &specs[form->operand_id[i]], ops[i], &unresolved)) {
            *why = "operand out of range or of the wrong kind";
            return 0;
        }
    }
    code = (code & ~(uint32_t)form->mask) | form->match;
    if (form->length == 2) code &= 0xFFFFu;
    for (i = 0; i < 4; ++i) bytes[i] = (uint8_t)(code >> (8 * i));
    if (unresolved && !ctx->final) {
        memset(ctx->bytes, 0, form->length);
        ctx->size = form->length;
        return 1;
    }
    if (cdisasm_avr_decode(ctx->processor, 0, bytes, form->length, 0, NULL, &decoded) != form->length || decoded.form_id != id) {
        *why = "not available on the selected processor";
        return 0;
    }
    memcpy(ctx->bytes, bytes, form->length);
    ctx->size = form->length;
    return 1;
}

/* Tries every form of the name, in table order. */
static int xa_named(xc_context *ctx, const char *name, const xa_operand *ops, size_t count, const char **why)
{
    const cdisasm_avr_form *forms = cdisasm_avr_forms();
    uint32_t id;
    for (id = 0; id < cdisasm_avr_form_count(); ++id) {
        const xa_operand *order[CDISASM_AVR_MAX_OPERANDS] = {0};
        size_t i;
        if (strcmp(cdisasm_avr_name(forms[id].name_id), name)) continue;
        if (count != forms[id].operand_count) {
            if (!strcmp(*why, "no form")) *why = "wrong number of operands";
            continue;
        }
        for (i = 0; i < count; ++i) order[i] = &ops[i];
        if (xa_try(ctx, id, order, why)) return 1;
    }
    return 0;
}

static int xa_lower(const char *in, char *out, size_t capacity)
{
    size_t i, n = strlen(in);
    if (n >= capacity) return 0;
    for (i = 0; i <= n; ++i) out[i] = (char)tolower((unsigned char)in[i]);
    return 1;
}

int xc_encode_avr(xc_context *ctx, const xc_instruction *instruction)
{
    static const char *const brbs[8] = {"brlo", "breq", "brmi", "brvs", "brlt", "brhs", "brts", "brie"};
    static const char *const brbc[8] = {"brsh", "brne", "brpl", "brvc", "brge", "brhc", "brtc", "brid"};
    static const char *const bset[8] = {"sec", "sez", "sen", "sev", "ses", "seh", "set", "sei"};
    static const char *const bclr[8] = {"clc", "clz", "cln", "clv", "cls", "clh", "clt", "cli"};
    xa_operand ops[8];
    char name[32];
    size_t i, count = instruction->count;
    uint32_t a;
    const char *why = "no form";
    ctx->size = 0;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "AVR instruction at an odd address");
    if (count > 2) return xc_error(ctx, "too many operands");
    if (!xa_lower(instruction->mnemonic, name, sizeof(name))) return xc_error(ctx, "unknown AVR mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i < count; ++i)
        if (!xa_parse(ctx, instruction->operands[i], &ops[i])) return 0;
    ctx->catalog_verified = true;
    /* assembler aliases */
    if (!strcmp(name, "brcs")) strcpy(name, "brlo");
    else if (!strcmp(name, "brcc")) strcpy(name, "brsh");
    if ((!strcmp(name, "brbs") || !strcmp(name, "brbc") || !strcmp(name, "bset") || !strcmp(name, "bclr")) && count >= 1) {
        bool branch = name[1] == 'r';
        if (count != (branch ? 2u : 1u)) return xc_error(ctx, "%s: %u operands expected", name, branch ? 2u : 1u);
        /* a forward-referenced bit is unknown only in the layout pass (every choice is 2 bytes) */
        if (ops[0].kind != XA_NUM || (!ops[0].unresolved && (ops[0].value < 0 || ops[0].value > 7))) return xc_error(ctx, "%s: SREG bit 0-7 expected", name);
        strcpy(name, (!strcmp(name, "brbs") ? brbs : !strcmp(name, "brbc") ? brbc : !strcmp(name, "bset") ? bset : bclr)[ops[0].unresolved ? 0 : ops[0].value]);
        if (branch) ops[0] = ops[1];
        count -= 1;
    }
    if (!strcmp(name, "ser")) {
        if (count != 1) return xc_error(ctx, "ser: 1 operand expected");
        strcpy(name, "ldi");
        memset(&ops[1], 0, sizeof(ops[1]));
        ops[1].kind = XA_NUM, ops[1].value = 0xFF;
        count = 2;
    } else if (!strcmp(name, "sbr") || !strcmp(name, "cbr")) {
        if (count != 2) return xc_error(ctx, "%s: 2 operands expected", name);
        if (name[0] == 'c' && ops[1].kind == XA_NUM && !ops[1].unresolved) {
            if (ops[1].value < -128 || ops[1].value > 255) return xc_error(ctx, "cbr: operand out of range");
            ops[1].value = ~ops[1].value & 0xFF;
        }
        strcpy(name, name[0] == 's' ? "ori" : "andi");
    } else if ((!strcmp(name, "ld") && count == 2 && ops[1].kind == XA_PTR && (ops[1].ptr == CDISASM_AVR_PTR_Y || ops[1].ptr == CDISASM_AVR_PTR_Z)) ||
               (!strcmp(name, "st") && count == 2 && ops[0].kind == XA_PTR && (ops[0].ptr == CDISASM_AVR_PTR_Y || ops[0].ptr == CDISASM_AVR_PTR_Z))) {
        /* LDD/STD with q = 0 (the 0x9008/0x9208 words LLVM also decodes as "ld r, Y" are reserved) */
        xa_operand *p = &ops[name[0] == 'l' ? 1 : 0];
        p->kind = XA_DISP;
        p->value = 0;
        strcpy(name, name[0] == 'l' ? "ldd" : "std");
    }
    if (xa_named(ctx, name, ops, count, &why)) return 1;
    /* disassembler aliases: the alias operands in their form positions, the equal operand repeated */
    for (a = 0; a < cdisasm_avr_alias_count(); ++a) {
        const cdisasm_avr_alias *al = &cdisasm_avr_aliases()[a];
        const cdisasm_avr_form *form = &cdisasm_avr_forms()[al->form_id];
        const xa_operand *order[CDISASM_AVR_MAX_OPERANDS] = {NULL, NULL};
        uint32_t k;
        if (strcmp(cdisasm_avr_name(al->name_id), name)) continue;
        if (count != al->operand_count) {
            why = "wrong number of operands";
            continue;
        }
        for (k = 0; k < al->operand_count; ++k) order[al->operand[k]] = &ops[k];
        if (!order[al->equal_a]) order[al->equal_a] = order[al->equal_b];
        if (!order[al->equal_b]) order[al->equal_b] = order[al->equal_a];
        for (k = 0; k < form->operand_count; ++k)
            if (!order[k]) break;
        if (k != form->operand_count) continue;
        if (xa_try(ctx, al->form_id, order, &why)) return 1;
    }
    if (strcmp(why, "no form")) return xc_error(ctx, "%s: %s", name, why);
    return xc_error(ctx, "unknown AVR mnemonic '%s'", instruction->mnemonic);
}

int xc_avr_processor_valid(xc_context *ctx)
{
    if (!cdisasm_avr_cpu_features(ctx->processor)) return xc_error(ctx, "unknown AVR processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_avr(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "AVR support is disabled in this xxasm build");
}

int xc_avr_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "AVR support is disabled in this xxasm build");
}

#endif
