/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Xtensa encoder.
 *
 * No catalog of its own: the encoder looks the mnemonic up in cdisasm's
 * form table (cdisasm_xtensa_forms()), writes each operand into the
 * form's bit segments, and accepts an encoding only when the segments hold
 * the value exactly (immediate ranges, scaled offsets, branch reach) and
 * cdisasm decodes the instruction again, as the same form, on the selected
 * processor (generic has no options; esp32s2 has no FP; narrow forms need
 * the density option).
 *
 * Syntax is what llvm-objdump prints: "l32i a2, a1, 8", "add.n a2, a3, a4",
 * "rsr a2, ps", "mula.dd.ll.lddec m0, a2, m1, m3", "beqz a2, 0x1040".
 * Registers a0-a15 (sp = a1), f0-f15, b0-b15, m0-m3; special and user
 * registers by name or number. PC-relative operands (branches, j, call,
 * loop, l32r) are target addresses: a number ("j 0x1040", as llvm-objdump
 * prints it), a label or an expression, or llvm-mc's ". +8" / ". -4"
 * (relative to the instruction). "mov" (or ar, as, as) is accepted as
 * llvm-mc accepts it. No relaxation: "add" is always the 24-bit form,
 * "add.n" the 16-bit one, as llvm-mc encodes them. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_XTENSA

#include <cdisasm/cdisasm_xtensa.h>

#define XT_TEXT 160

enum { XT_NONE, XT_REG, XT_NUM, XT_NAME };

typedef struct xt_operand {
    int kind;
    uint8_t reg_type; /* CDISASM_XTENSA_OP_AR/FR/BR/MR */
    int64_t value;
    bool unresolved;
    char name[24]; /* XT_NAME: a special/user register name */
} xt_operand;

static void xt_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static int xt_register(const char *token, xt_operand *op)
{
    char t[8];
    char *end;
    long v;
    uint32_t i, limit;
    uint8_t type;
    if (strlen(token) >= sizeof(t)) return 0;
    for (i = 0; token[i]; ++i) t[i] = (char)tolower((unsigned char)token[i]);
    t[i] = 0;
    if (!strcmp(t, "sp")) return op->kind = XT_REG, op->reg_type = CDISASM_XTENSA_OP_AR, op->value = 1, 1;
    switch (t[0]) {
        case 'a': type = CDISASM_XTENSA_OP_AR, limit = 16; break;
        case 'f': type = CDISASM_XTENSA_OP_FR, limit = 16; break;
        case 'b': type = CDISASM_XTENSA_OP_BR, limit = 16; break;
        case 'm': type = CDISASM_XTENSA_OP_MR, limit = 4; break;
        default: return 0;
    }
    if (!isdigit((unsigned char)t[1]) || (t[1] == '0' && t[2])) return 0;
    v = strtol(t + 1, &end, 10);
    if (*end || v < 0 || (uint32_t)v >= limit) return 0;
    op->kind = XT_REG;
    op->reg_type = type;
    op->value = v;
    return 1;
}

/* sr: the operand position takes a special or user register, which may be a name ("ps"). */
static int xt_parse(xc_context *ctx, const char *source, bool sr, xt_operand *op)
{
    char t[XT_TEXT];
    char *s;
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    size_t i;
    memset(op, 0, sizeof(*op));
    if (strlen(source) >= sizeof(t)) return xc_error(ctx, "Xtensa operand too long"); /* not silently truncated */
    xt_copy(t, sizeof(t), source);
    s = xc_trim(t);
    if (!s[0]) return xc_error(ctx, "empty Xtensa operand");
    /* where a special register goes, "m0" and "br" are register names, not MAC16/Boolean registers */
    if (!sr && xt_register(s, op)) return 1;
    if (sr && isalpha((unsigned char)s[0])) {
        for (i = 0; s[i] && (isalnum((unsigned char)s[i]) || s[i] == '_'); ++i) {}
        if (!s[i] && i < sizeof(op->name)) {
            for (i = 0; s[i]; ++i) op->name[i] = (char)tolower((unsigned char)s[i]);
            op->name[i] = 0;
            op->kind = XT_NAME;
            return 1;
        }
    }
    /* llvm-mc's ". +N" / ". -N" / ". 0": the location counter */
    if (s[0] == '.' && (!s[1] || isspace((unsigned char)s[1]) || s[1] == '+' || s[1] == '-')) {
        char *rest = xc_trim(s + 1);
        if (*rest && *rest != '+' && *rest != '-') {
            char u[XT_TEXT];
            snprintf(u, sizeof(u), "$+%s", rest);
            xt_copy(t, sizeof(t), u);
            s = t;
        } else {
            s[0] = '$';
        }
    }
    op->kind = XT_NUM;
    ctx->unresolved = false;
    if (!xc_eval(ctx, s, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    op->unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    op->value = (int64_t)v;
    return 1;
}

/* Writes the raw field value; 0 when the field cannot hold it exactly. */
static int xt_put(uint32_t *word, const cdisasm_xtensa_field *f, int64_t raw)
{
    uint64_t v = (uint64_t)raw, rebuilt = 0;
    unsigned i;
    if (!f->segment_count) return raw == 0;
    for (i = 0; i < f->segment_count; ++i) {
        const cdisasm_xtensa_segment *s = &f->segment[i];
        uint64_t part = (v >> s->shift) & ((UINT64_C(1) << s->width) - 1u);
        *word |= (uint32_t)(part << s->pos);
        rebuilt |= part << s->shift;
    }
    if (f->is_signed) {
        unsigned top = f->segment[0].shift + f->segment[0].width;
        if (top < 64 && (rebuilt >> (top - 1)) & 1u) rebuilt |= ~UINT64_C(0) << top;
    }
    return rebuilt == v;
}

static int xt_operand_put(uint32_t form_id, uint32_t *word, const cdisasm_xtensa_form_operand *spec, const xt_operand *op, uint64_t address,
                          bool *unresolved, const char **why)
{
    int64_t v, raw;
    uint32_t i;
    const int32_t *table;
    switch (spec->type) {
        case CDISASM_XTENSA_OP_AR:
        case CDISASM_XTENSA_OP_FR:
        case CDISASM_XTENSA_OP_BR:
        case CDISASM_XTENSA_OP_MR:
            if (op->kind != XT_REG || op->reg_type != spec->type) return *why = "register of the wrong kind", 0;
            if (!xt_put(word, &spec->field, op->value - spec->field.bias)) return *why = "register out of range", 0;
            return 1;
        case CDISASM_XTENSA_OP_SR:
        case CDISASM_XTENSA_OP_UR:
            if (op->kind == XT_NAME) {
                uint32_t n = cdisasm_xtensa_register_count();
                const cdisasm_xtensa_register *r = cdisasm_xtensa_registers();
                for (i = 0; i < n; ++i)
                    if (r[i].form_id == form_id && !strcmp(r[i].name, op->name)) break;
                if (i == n) return *why = "unknown special register for this instruction", 0;
                v = r[i].number;
            } else if (op->kind == XT_NUM && !op->unresolved) {
                v = op->value;
                if (v < 0 || v > 255 || !cdisasm_xtensa_find_register(form_id, (uint32_t)v)) return *why = "special register not accepted by this instruction", 0;
            } else {
                return *why = "special register expected", 0;
            }
            return xt_put(word, &spec->field, v);
        default: break;
    }
    if (op->kind != XT_NUM) return *why = "number expected", 0;
    if (op->unresolved) {
        *unresolved = true;
        return 1;
    }
    v = op->value;
    switch (spec->encoding) {
        /* unsigned: no signed overflow for values near INT64_MIN/MAX (xt_put rejects the wrapped value) */
        case CDISASM_XTENSA_ENC_IMM: raw = (int64_t)((uint64_t)v - (uint64_t)(int64_t)spec->field.bias); break;
        case CDISASM_XTENSA_ENC_NEG: raw = (int64_t)((uint64_t)(int64_t)spec->field.bias - (uint64_t)v); break;
        case CDISASM_XTENSA_ENC_B4CONST:
        case CDISASM_XTENSA_ENC_B4CONSTU:
            table = cdisasm_xtensa_b4const(spec->encoding == CDISASM_XTENSA_ENC_B4CONSTU);
            for (i = 0; i < 16; ++i)
                if (table[i] == v) break;
            if (i == 16) return *why = "constant not in the b4const table", 0;
            raw = i;
            break;
        case CDISASM_XTENSA_ENC_ADDIN:
            if (v == 0 || v < -1 || v > 15) return *why = "addi.n constant must be -1 or 1..15", 0;
            raw = v == -1 ? 0 : v;
            break;
        case CDISASM_XTENSA_ENC_MOVIN:
            if (v < -32 || v > 95) return *why = "movi.n constant must be -32..95", 0;
            raw = v < 0 ? v + 128 : v;
            break;
        case CDISASM_XTENSA_ENC_BRANCH:
            raw = (int64_t)(uint32_t)((uint64_t)v - address - 4u);
            raw = (int64_t)(int32_t)(uint32_t)raw;
            break;
        case CDISASM_XTENSA_ENC_CALL: raw = (int64_t)((uint64_t)v - ((address & ~UINT64_C(3)) + 4u)); break;
        case CDISASM_XTENSA_ENC_L32R: {
            int64_t d = (int64_t)((uint64_t)v - ((address + 3u) & ~UINT64_C(3)));
            if (d & 3) return *why = "l32r target not a multiple of 4", 0;
            raw = d / 4 + 0x10000;
            break;
        }
        default: return *why = "unsupported operand", 0;
    }
    if (!xt_put(word, &spec->field, raw)) return *why = "operand out of range", 0;
    return 1;
}

static int xt_find_name(const char *name, uint32_t *id)
{
    uint32_t lo = 0, hi = cdisasm_xtensa_form_count(); /* forms are sorted by name; name_id == form index */
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_xtensa_name(mid), name);
        if (!c) {
            *id = mid;
            return 1;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

static int xt_form(xc_context *ctx, const char *name, uint32_t id, char *const *texts, size_t count)
{
    const cdisasm_xtensa_form *form = &cdisasm_xtensa_forms()[id];
    const cdisasm_xtensa_form_operand *specs = cdisasm_xtensa_form_operands();
    xt_operand ops[CDISASM_XTENSA_MAX_OPERANDS];
    uint32_t word = 0, i;
    uint64_t address = ctx->pc;
    bool unresolved = false;
    const char *why = "operand out of range";
    cdisasm_xtensa_instruction decoded;
    uint8_t code[3];
    if (count != form->operand_count) return xc_error(ctx, "%s: %u operands expected", name, (unsigned)form->operand_count);
    for (i = 0; i < form->operand_count; ++i) {
        uint8_t type = specs[form->operand_id[i]].type;
        if (!xt_parse(ctx, texts[i], type == CDISASM_XTENSA_OP_SR || type == CDISASM_XTENSA_OP_UR, &ops[i])) return 0;
    }
    for (i = 0; i < form->operand_count; ++i)
        if (!xt_operand_put(id, &word, &specs[form->operand_id[i]], &ops[i], address, &unresolved, &why)) return xc_error(ctx, "%s: operand %u: %s", name, i + 1, why);
    if ((word & form->mask & ~form->match) != 0) return xc_error(ctx, "%s: operand does not fit the encoding", name);
    word |= form->match;
    code[0] = (uint8_t)word, code[1] = (uint8_t)(word >> 8), code[2] = (uint8_t)(word >> 16);
    if (unresolved && !ctx->final) {
        memset(ctx->bytes, 0, form->size);
        ctx->size = form->size;
        return 1;
    }
    if (unresolved) return xc_error(ctx, "%s: undefined symbol", name);
    if (cdisasm_xtensa_decode(ctx->processor, 0, code, form->size, address, NULL, &decoded) != form->size || decoded.form_id != id)
        return xc_error(ctx, "%s: not available on the selected processor", name);
    memcpy(ctx->bytes, code, form->size);
    ctx->size = form->size;
    return 1;
}

int xc_encode_xtensa(xc_context *ctx, const xc_instruction *instruction)
{
    char name[32];
    size_t i, n;
    uint32_t id;
    ctx->size = 0;
    if (instruction->count > 8) return xc_error(ctx, "too many operands");
    n = strlen(instruction->mnemonic);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown Xtensa mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    ctx->catalog_verified = true;
    if (xt_find_name(name, &id)) return xt_form(ctx, name, id, instruction->operands, instruction->count);
    if (!strcmp(name, "mov") && instruction->count == 2 && xt_find_name("or", &id)) {
        char *t[3] = {instruction->operands[0], instruction->operands[1], instruction->operands[1]};
        return xt_form(ctx, name, id, t, 3);
    }
    return xc_error(ctx, "unknown Xtensa mnemonic '%s'", instruction->mnemonic);
}

int xc_xtensa_processor_valid(xc_context *ctx)
{
    if (!cdisasm_xtensa_cpu_features(ctx->processor)) return xc_error(ctx, "unknown Xtensa processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_xtensa(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "Xtensa support is disabled in this xxasm build");
}

int xc_xtensa_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Xtensa support is disabled in this xxasm build");
}

#endif
