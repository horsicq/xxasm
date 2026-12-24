/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* IBM z/Architecture (s390x) encoder.
 *
 * No catalog of its own: the encoder looks the mnemonic up in cdisasm's
 * form table (cdisasm_s390x_forms()), writes each operand into the form's
 * bit segments, and accepts an encoding only when the segments hold the
 * value exactly (so %f6 is no FP register pair, a displacement must fit 12
 * or 20 bits, a length 1-256), the form is available at the selected CPU
 * level and cdisasm decodes the bytes again.
 *
 * Syntax is what cdisasm and GNU objdump print: "agr %r1,%r2",
 * "lg %r1,8(%r2,%r15)", "mvc 0(8,%r1),0(%r2)", "vl %v1,0(%r1)",
 * "jne label" (relative operands are target addresses), the extended
 * mnemonics ("locgre", "crje", "vstrcb", ...), and "brc", "brcl", "bc",
 * "bcr" with an explicit mask. Registers may be written as plain numbers.
 * Trailing operands that are zero may be left out where the disassembler
 * leaves them out ("ipte %r1,%r2", "nop"). `.machine z13` (or any CPU
 * name, "default" to go back) limits the instructions to a CPU. With an
 * s390x processor, "dd" is the DIVIDE (long HFP) instruction, not the
 * data directive (use .long / .quad for data). */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_S390X

#include <cdisasm/cdisasm_s390x.h>

#define XS_TEXT 160

enum { XS_NONE, XS_REG, XS_NUM, XS_MEM };

typedef struct xs_part {
    int kind;      /* XS_NONE (absent), XS_REG, XS_NUM */
    char cls;      /* register class: r f v a c */
    int64_t value; /* register number or value */
    bool unresolved;
} xs_part;

typedef struct xs_operand {
    int kind;
    xs_part main; /* REG / NUM: the operand; MEM: displacement */
    xs_part part[2];
    size_t parts;
} xs_operand;

static const struct {
    const char *name;
    uint32_t key; /* opcode bucket of the extended mnemonics */
} xs_mask_families[] = {{"bcr", 0x0700u}, {"bc", 0x4700u}, {"brc", 0xA704u}, {"brcl", 0xC004u}};

static void xs_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static int xs_eval(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    int ok;
    ctx->unresolved = false;
    ok = xc_eval(ctx, text, &v);
    *unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return ok;
}

/* %r1, %f2, %v31, %a0, %c15 */
static int xs_register(const char *t, xs_part *p)
{
    char *end;
    long n;
    char c;
    if (t[0] != '%') return 0;
    c = (char)tolower((unsigned char)t[1]);
    if (c != 'r' && c != 'f' && c != 'v' && c != 'a' && c != 'c') return 0;
    if (!isdigit((unsigned char)t[2])) return 0;
    n = strtol(t + 2, &end, 10);
    if (*end || n < 0 || n > (c == 'v' ? 31 : 15)) return 0;
    p->kind = XS_REG;
    p->cls = c;
    p->value = n;
    return 1;
}

static int xs_part_parse(xc_context *ctx, const char *text, xs_part *p)
{
    char t[XS_TEXT];
    memset(p, 0, sizeof(*p));
    if (strlen(text) >= sizeof(t)) return xc_error(ctx, "s390x operand too long");
    xs_copy(t, sizeof(t), text);
    xc_trim(t);
    if (!t[0]) return 1;
    if (t[0] == '%') return xs_register(t, p) ? 1 : xc_error(ctx, "invalid s390x register '%s'", t);
    p->kind = XS_NUM;
    return xs_eval(ctx, t, &p->value, &p->unresolved);
}

/* operand: register | expression | disp(part[,part]) */
static int xs_parse(xc_context *ctx, const char *source, xs_operand *op)
{
    char t[XS_TEXT];
    size_t n;
    memset(op, 0, sizeof(*op));
    if (strlen(source) >= sizeof(t)) return xc_error(ctx, "s390x operand too long");
    xs_copy(t, sizeof(t), source);
    xc_trim(t);
    n = strlen(t);
    if (!n) return xc_error(ctx, "empty s390x operand");
    if (t[0] == '%') {
        op->kind = XS_REG;
        return xs_register(t, &op->main) ? 1 : xc_error(ctx, "invalid s390x register '%s'", t);
    }
    if (t[n - 1] == ')') {
        /* find the '(' that matches the final ')' */
        int depth = 0;
        size_t i = n;
        while (i-- > 0) {
            if (t[i] == ')') ++depth;
            else if (t[i] == '(' && --depth == 0) break;
        }
        if (i < n && i > 0 && t[i] == '(') {
            char *inner = t + i + 1, *comma;
            t[n - 1] = 0;
            t[i] = 0;
            op->kind = XS_MEM;
            if (!xs_part_parse(ctx, t, &op->main)) return 0;
            if (op->main.kind != XS_NUM) return xc_error(ctx, "s390x displacement expected");
            comma = strchr(inner, ',');
            if (comma) {
                *comma = 0;
                if (strchr(comma + 1, ',')) return xc_error(ctx, "too many parts in an s390x storage operand");
                if (!xs_part_parse(ctx, inner, &op->part[0]) || !xs_part_parse(ctx, comma + 1, &op->part[1])) return 0;
                if (op->part[0].kind == XS_NONE || op->part[1].kind == XS_NONE) return xc_error(ctx, "empty part in an s390x storage operand");
                op->parts = 2;
            } else {
                if (!xs_part_parse(ctx, inner, &op->part[0])) return 0;
                if (op->part[0].kind == XS_NONE) return xc_error(ctx, "empty s390x storage operand");
                op->parts = 1;
            }
            return 1;
        }
    }
    op->kind = XS_NUM;
    op->main.kind = XS_NUM;
    return xs_eval(ctx, t, &op->main.value, &op->main.unresolved);
}

/* Writes value into a field; 0 when the field cannot hold it exactly. */
static int xs_put(uint64_t *bits, unsigned length, const cdisasm_s390x_field *f, int64_t value)
{
    uint64_t v = (uint64_t)value - (uint64_t)(int64_t)f->bias, rebuilt = 0; /* wrapping: no signed overflow */
    unsigned i, width = 8u * length;
    if (!f->segment_count) return value == f->bias;
    for (i = 0; i < f->segment_count; ++i) {
        const cdisasm_s390x_segment *s = &f->segment[i];
        uint64_t part = (v >> s->shift) & ((UINT64_C(1) << s->width) - 1u);
        *bits |= part << (width - s->pos - s->width);
        rebuilt |= part << s->shift;
    }
    if (f->is_signed) {
        unsigned top = f->segment[0].shift + f->segment[0].width;
        if (top < 64 && (rebuilt >> (top - 1)) & 1u) rebuilt |= ~UINT64_C(0) << top;
    }
    return rebuilt == v;
}

/* Register (or plain number) of class cls. */
static int xs_reg_value(const xs_part *p, char cls, bool allow_zero_number, int64_t *value)
{
    if (p->kind == XS_REG) {
        if (p->cls != cls) return 0;
        *value = p->value;
        return 1;
    }
    if (p->kind == XS_NUM && !p->unresolved) {
        (void)allow_zero_number;
        *value = p->value;
        return 1;
    }
    return 0;
}

static int xs_kind_class(uint8_t kind, char *cls)
{
    switch (kind) {
        case CDISASM_S390X_OP_GPR:
        case CDISASM_S390X_OP_GPR0: *cls = 'r'; return 1;
        case CDISASM_S390X_OP_FPR: *cls = 'f'; return 1;
        case CDISASM_S390X_OP_VR: *cls = 'v'; return 1;
        case CDISASM_S390X_OP_AR: *cls = 'a'; return 1;
        case CDISASM_S390X_OP_CR: *cls = 'c'; return 1;
        default: return 0;
    }
}

/* An optional part of a storage operand: register r (or a number); absent is 0. */
static int xs_mem_part(const xs_part *p, char cls, int64_t *value)
{
    if (p->kind == XS_NONE) {
        *value = 0;
        return 1;
    }
    return xs_reg_value(p, cls, true, value);
}

static int xs_operand_put(xc_context *ctx, uint64_t *bits, const cdisasm_s390x_form *form, const cdisasm_s390x_form_operand *spec, const xs_operand *op,
                          uint64_t address, bool *unresolved)
{
    int64_t v, a = 0, b = 0;
    char cls;
    xs_operand zero;
    (void)ctx;
    if (!op) {
        /* a left-out trailing operand is zero */
        memset(&zero, 0, sizeof(zero));
        zero.kind = spec->kind >= CDISASM_S390X_OP_MEM_X ? XS_MEM : XS_NUM;
        zero.main.kind = XS_NUM;
        op = &zero;
    }
    if (xs_kind_class(spec->kind, &cls)) {
        if (op->kind != XS_REG && op->kind != XS_NUM) return 0;
        if (!xs_reg_value(&op->main, cls, spec->kind == CDISASM_S390X_OP_GPR0, &v)) return 0;
        return xs_put(bits, form->length, &spec->field[0], v);
    }
    switch (spec->kind) {
        case CDISASM_S390X_OP_FVR:
            if (op->kind == XS_REG) {
                if (op->main.cls != 'v' && !(op->main.cls == 'f' && op->main.value < 16)) return 0;
                v = op->main.value;
            } else if (op->kind == XS_NUM && !op->main.unresolved) {
                v = op->main.value;
            } else {
                return 0;
            }
            return xs_put(bits, form->length, &spec->field[0], v);
        case CDISASM_S390X_OP_UIMM:
        case CDISASM_S390X_OP_SIMM:
            if (op->kind != XS_NUM) return 0;
            if (op->main.unresolved) {
                *unresolved = true;
                return 1;
            }
            v = op->main.value;
            if (spec->kind == CDISASM_S390X_OP_UIMM && v < 0 && spec->field[0].segment_count == 1 && spec->field[0].segment[0].width >= 8) {
                /* a negative value for an unsigned 8-bit or wider field is its two's complement */
                unsigned w = spec->field[0].segment[0].width;
                if (w < 64 && v >= -(INT64_C(1) << (w - 1))) v += INT64_C(1) << w;
            }
            return xs_put(bits, form->length, &spec->field[0], v);
        case CDISASM_S390X_OP_REL:
            if (op->kind != XS_NUM) return 0;
            if (op->main.unresolved) {
                *unresolved = true;
                return 1;
            }
            v = (int64_t)((uint64_t)op->main.value - address);
            if (v & 1) return 0;
            return xs_put(bits, form->length, &spec->field[0], v);
        default: break;
    }
    /* storage operands */
    if (op->kind == XS_NUM) {
        /* a bare displacement */
        if (op->main.unresolved) {
            *unresolved = true;
            return spec->kind != CDISASM_S390X_OP_MEM_L && spec->kind != CDISASM_S390X_OP_MEM_R && spec->kind != CDISASM_S390X_OP_MEM_V;
        }
        if (spec->kind == CDISASM_S390X_OP_MEM_L || spec->kind == CDISASM_S390X_OP_MEM_R || spec->kind == CDISASM_S390X_OP_MEM_V)
            return 0; /* the first part is always written */
        return xs_put(bits, form->length, &spec->field[0], op->main.value) && xs_put(bits, form->length, &spec->field[1], 0) &&
               xs_put(bits, form->length, &spec->field[2], 0);
    }
    if (op->kind != XS_MEM) return 0;
    if (op->main.unresolved || op->part[0].unresolved || op->part[1].unresolved) {
        *unresolved = true;
        v = 0;
    } else {
        v = op->main.value;
    }
    switch (spec->kind) {
        case CDISASM_S390X_OP_MEM_X:
            if (op->parts == 1) {
                if (!xs_mem_part(&op->part[0], 'r', &b)) return 0;
            } else if (!xs_mem_part(&op->part[0], 'r', &a) || !xs_mem_part(&op->part[1], 'r', &b)) {
                return 0;
            }
            break;
        case CDISASM_S390X_OP_MEM_B:
            if (op->parts != 1 || !xs_mem_part(&op->part[0], 'r', &b)) return 0;
            break;
        case CDISASM_S390X_OP_MEM_L:
            if (op->part[0].kind != XS_NUM) return 0;
            a = op->part[0].unresolved ? 1 : op->part[0].value;
            if (op->parts == 2 && !xs_mem_part(&op->part[1], 'r', &b)) return 0;
            break;
        case CDISASM_S390X_OP_MEM_R:
        case CDISASM_S390X_OP_MEM_V:
            if (!xs_mem_part(&op->part[0], spec->kind == CDISASM_S390X_OP_MEM_V ? 'v' : 'r', &a)) return 0;
            if (op->parts == 2 && !xs_mem_part(&op->part[1], 'r', &b)) return 0;
            break;
        default: return 0;
    }
    if (*unresolved) return 1;
    return xs_put(bits, form->length, &spec->field[0], v) && (spec->kind == CDISASM_S390X_OP_MEM_B || xs_put(bits, form->length, &spec->field[1], a)) &&
           xs_put(bits, form->length, &spec->field[2], b);
}

static uint32_t xs_level(xc_context *ctx)
{
    int level = ctx->s390x_machine ? (int)ctx->s390x_machine - 1 : cdisasm_s390x_cpu_level(ctx->processor);
    return level < 0 ? CDISASM_S390X_LEVEL_Z17 : (uint32_t)level;
}

/* Tries one form; 1 when it encoded, with the bytes in ctx. */
static int xs_try(xc_context *ctx, uint32_t id, const xs_operand *ops, size_t count, uint64_t prefix_bits, const char **why)
{
    const cdisasm_s390x_form *form = &cdisasm_s390x_forms()[id];
    const cdisasm_s390x_form_operand *specs = cdisasm_s390x_form_operands();
    uint64_t bits = prefix_bits, address = ctx->pc + ctx->size;
    bool unresolved = false;
    size_t i;
    cdisasm_s390x_instruction decoded;
    uint8_t code[6];
    if (count > form->operand_count || count < form->min_operands) {
        *why = "wrong number of operands";
        return 0;
    }
    for (i = 0; i < form->operand_count; ++i) {
        if (!xs_operand_put(ctx, &bits, form, &specs[form->operand_id[i]], i < count ? &ops[i] : NULL, address, &unresolved)) {
            *why = "operand out of range or of the wrong kind";
            return 0;
        }
    }
    bits = (bits & ~form->mask) | form->match;
    if (unresolved && !ctx->final) {
        /* size only: the form's length */
        memset(ctx->bytes, 0, form->length);
        ctx->size = form->length;
        return 1;
    }
    if (cdisasm_s390x_form_level(id, bits) > xs_level(ctx)) {
        *why = "not available on the selected CPU (.machine)";
        return 0;
    }
    for (i = 0; i < form->length; ++i) code[i] = (uint8_t)(bits >> (8 * (form->length - 1 - i)));
    if (cdisasm_s390x_decode_level(xs_level(ctx), code, form->length, address, &decoded) != form->length) {
        *why = "the encoding does not decode";
        return 0;
    }
    memcpy(ctx->bytes, code, form->length);
    ctx->size = form->length;
    return 1;
}

static int xs_find_name(const char *name, uint32_t *id)
{
    uint32_t lo = 0, hi = cdisasm_s390x_name_count();
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = strcmp(cdisasm_s390x_name(mid), name);
        if (!c) {
            *id = mid;
            return 1;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return 0;
}

int xc_encode_s390x(xc_context *ctx, const xc_instruction *instruction)
{
    xs_operand ops[8];
    char name[32];
    size_t i, n;
    uint32_t name_id, f;
    const cdisasm_s390x_form *forms = cdisasm_s390x_forms();
    const char *why = "no form";
    ctx->size = 0;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "s390x instruction at an odd address");
    if (instruction->count > 8) return xc_error(ctx, "too many operands");
    n = strlen(instruction->mnemonic);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown s390x mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    for (i = 0; i < instruction->count; ++i)
        if (!xs_parse(ctx, instruction->operands[i], &ops[i])) return 0;
    ctx->catalog_verified = true;
    if (xs_find_name(name, &name_id)) {
        for (f = 0; f < cdisasm_s390x_form_count(); ++f)
            if (forms[f].name_id == name_id && xs_try(ctx, f, ops, instruction->count, 0, &why)) return 1;
        return xc_error(ctx, "%s: %s", name, why);
    }
    /* bc/bcr/brc/brcl M,...: the extended mnemonic with that mask */
    for (i = 0; i < sizeof(xs_mask_families) / sizeof(xs_mask_families[0]); ++i) {
        if (strcmp(name, xs_mask_families[i].name)) continue;
        if (instruction->count < 1 || ops[0].kind != XS_NUM || ops[0].main.unresolved || ops[0].main.value < 0 || ops[0].main.value > 15)
            return xc_error(ctx, "%s: a mask 0-15 expected", name);
        for (f = 0; f < cdisasm_s390x_form_count(); ++f) {
            const cdisasm_s390x_form *form = &forms[f];
            uint32_t key, width = 8u * form->length;
            uint64_t mfield = UINT64_C(0xF) << (width - 12);
            uint8_t b0 = (uint8_t)(form->match >> (width - 8)), b1 = (uint8_t)(form->match >> (width - 16));
            key = (uint32_t)b0 << 8 | (b0 == 0xA7 || b0 == 0xC0 ? (b1 & 0x0Fu) : 0u);
            if (key != xs_mask_families[i].key || (form->mask & mfield) != mfield) continue;
            if (((form->match >> (width - 12)) & 0xFu) != (uint64_t)ops[0].main.value) continue;
            if (xs_try(ctx, f, ops + 1, instruction->count - 1, 0, &why)) return 1;
        }
        return xc_error(ctx, "%s: %s", name, why);
    }
    return xc_error(ctx, "unknown s390x mnemonic '%s'", instruction->mnemonic);
}

/* One instruction statement: split, encode, append. */
int xc_s390x_statement(xc_context *ctx, char *word, char *text)
{
    xc_instruction instruction;
    int count;
    memset(&instruction, 0, sizeof(instruction));
    count = xc_split(text, instruction.operands, 8);
    if (count < 0) return xc_error(ctx, "invalid s390x operands (unbalanced syntax or too many operands)");
    instruction.mnemonic = word;
    instruction.count = (size_t)count;
    if (!xc_s390x_processor_valid(ctx) || !xc_encode_s390x(ctx, &instruction)) return 0;
    return xc_append(ctx, ctx->bytes, ctx->size);
}

int xc_s390x_processor_valid(xc_context *ctx)
{
    if (cdisasm_s390x_cpu_level(ctx->processor) < 0) return xc_error(ctx, "unknown s390x processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

/* .machine z13 | default | push/pop are not kept */
int xc_s390x_machine(xc_context *ctx, char *text)
{
    char *t = xc_trim(text);
    cdisasm_s390x_cpu_id cpu;
    char *plus = strchr(t, '+');
    if (plus) *plus = 0; /* "z13+vx": facility suffixes are implied by the CPU */
    t = xc_trim(t);
    if (xc_equal(t, "default") || xc_equal(t, "all")) {
        ctx->s390x_machine = 0;
        return 1;
    }
    cpu = cdisasm_s390x_cpu_from_name(t);
    if (!cpu) return xc_error(ctx, "unknown s390x machine '%s'", t);
    ctx->s390x_machine = (uint8_t)(cdisasm_s390x_cpu_level(cpu) + 1);
    return 1;
}

#else

int xc_s390x_statement(xc_context *ctx, char *word, char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "s390x support is disabled in this xxasm build");
}

int xc_encode_s390x(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "s390x support is disabled in this xxasm build");
}

int xc_s390x_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "s390x support is disabled in this xxasm build");
}

int xc_s390x_machine(xc_context *ctx, char *text)
{
    (void)text;
    return xc_error(ctx, "s390x support is disabled in this xxasm build");
}

#endif
