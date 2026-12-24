/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Zilog Z8000 encoder (Z8001 segmented, Z8002 non-segmented).
 *
 * No catalog of its own: the encoder looks the mnemonic up in cdisasm's
 * Z8000 form table (cdisasm_z8000_forms()), fills the fields and the
 * address and immediate words of every form of that name whose operand
 * kinds fit the operands, and keeps an encoding only when cdisasm decodes
 * it again as the same form with the same length: so only what objdump
 * decodes is produced. Of the forms that fit, the shortest wins (the
 * first in table order on a tie): "ldb rh0,#0x34" is the one-word C034.
 *
 * Syntax is what GNU objdump prints (and z8k-coff-as reads):
 *   rh0-rh7 rl0-rl7, r0-r15, rr0-rr15, rq0-rq15 (any field, as objdump
 *   prints it), @rN / @rrN, #imm, addr, addr(rN), rN(#disp) / rrN(#disp),
 *   rN(rM) / rrN(rM); conditions f lt le ule ov/pe mi eq c/ult t ge gt ugt
 *   nov/po pl ne nc/uge (each half of a pair and z, nz, nc, c alone too);
 *   setflg/resflg/comflg c,z,s,p (also v); di/ei vi,nvi; ldctl
 *   flags/fcw/refresh/psapseg/psapoff/nspseg/nspoff; ldctlb flags.
 * Relative operands (jr, djnz, dbjnz, calr, ldr, ldar, ldrb, ldrl) are
 * target addresses. jp, jr, ret and tcc without a condition use "t".
 * Byte immediates are stored in both bytes of the word, as Zilog's
 * assemblers and gas do.
 * Z8001 addresses are written as objdump prints them, segment << 24 |
 * offset: the short (one-word) form is used when the offset fits in 8 bits
 * and the expression has no symbol, else the long form; bit 31 set (gas's
 * notation, 0x82005678) forces the long form, |addr| the short one. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_Z8000

#include <cdisasm/cdisasm_z8000.h>

#define XZ_TEXT 160

enum { XZ_NONE, XZ_R8, XZ_R16, XZ_R32, XZ_R64, XZ_IR, XZ_IMM, XZ_ADDR, XZ_X, XZ_BA, XZ_BX, XZ_NAME };

typedef struct xz_operand {
    int kind;
    uint8_t reg;     /* register; IR/BA/BX base */
    uint8_t index;   /* X, BX index */
    bool pair;       /* IR/BA/BX base written rrN */
    int64_t value;
    bool unresolved;
    bool symbolic;   /* the expression names a symbol */
    int force;       /* addresses: 0 auto, 1 short (|addr|), 2 long (bit 31) */
    char name[24];   /* XZ_NAME: lower-case word */
} xz_operand;

static void xz_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static void xz_lower(char *out, size_t capacity, const char *text)
{
    size_t i;
    for (i = 0; text[i] && i + 1 < capacity; ++i) out[i] = (char)tolower((unsigned char)text[i]);
    out[i] = 0;
}

/* "rh3" -> R8 3, "rl2" -> R8 10, "r5" -> R16, "rr4" -> R32, "rq8" -> R64 */
static int xz_register(const char *s, int *kind, uint8_t *reg)
{
    char t[8];
    const char *p;
    char *end;
    long v;
    int k;
    if (strlen(s) >= sizeof(t)) return 0;
    xz_lower(t, sizeof(t), s);
    if (t[0] != 'r') return 0;
    if (t[1] == 'h' || t[1] == 'l') k = XZ_R8, p = t + 2;
    else if (t[1] == 'r') k = XZ_R32, p = t + 2;
    else if (t[1] == 'q') k = XZ_R64, p = t + 2;
    else k = XZ_R16, p = t + 1;
    if (!isdigit((unsigned char)*p) || (p[0] == '0' && p[1])) return 0;
    v = strtol(p, &end, 10);
    if (*end || v < 0 || v > (k == XZ_R8 ? 7 : 15)) return 0;
    *kind = k;
    *reg = (uint8_t)(k == XZ_R8 && t[1] == 'l' ? v + 8 : v);
    return 1;
}

static bool xz_symbolic(const char *t)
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

static int xz_eval(xc_context *ctx, const char *text, xz_operand *op)
{
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    ctx->unresolved = false;
    op->symbolic = xz_symbolic(text);
    if (!xc_eval(ctx, text, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    op->unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    op->value = (int64_t)v;
    return 1;
}

/* "rN" / "rrN" as an address (IR, BA, BX) base */
static int xz_base(const char *s, uint8_t *reg, bool *pair)
{
    int kind;
    if (!xz_register(s, &kind, reg) || (kind != XZ_R16 && kind != XZ_R32)) return 0;
    *pair = kind == XZ_R32;
    return 1;
}

static int xz_parse(xc_context *ctx, const char *source, xz_operand *op)
{
    char t[XZ_TEXT];
    size_t n;
    int kind;
    memset(op, 0, sizeof(*op));
    xz_copy(t, sizeof(t), source);
    xc_trim(t);
    n = strlen(t);
    if (!n) return xc_error(ctx, "empty Z8000 operand");
    if (xz_register(t, &kind, &op->reg)) return op->kind = kind, 1;
    if (t[0] == '@') {
        char *r = t + 1;
        xc_trim(r);
        if (!xz_base(r, &op->reg, &op->pair)) return xc_error(ctx, "invalid Z8000 register in '%s'", source);
        op->kind = XZ_IR;
        return 1;
    }
    if (t[0] == '#') {
        op->kind = XZ_IMM;
        return xz_eval(ctx, t + 1, op);
    }
    if (t[n - 1] == ')') {
        char *open = strrchr(t, '(');
        if (open && open != t) {
            char inner[XZ_TEXT], outer[XZ_TEXT];
            xz_copy(inner, sizeof(inner), open + 1);
            inner[strlen(inner) - 1] = 0;
            xc_trim(inner);
            *open = 0;
            xz_copy(outer, sizeof(outer), t);
            xc_trim(outer);
            if (inner[0] == '#' && xz_base(outer, &op->reg, &op->pair)) {
                op->kind = XZ_BA;
                return xz_eval(ctx, inner + 1, op);
            }
            if (xz_register(inner, &kind, &op->index) && kind == XZ_R16) {
                if (xz_base(outer, &op->reg, &op->pair)) return op->kind = XZ_BX, 1;
                op->kind = XZ_X;
                n = strlen(outer);
                if (n > 1 && outer[0] == '|' && outer[n - 1] == '|') {
                    outer[n - 1] = 0;
                    op->force = 1;
                    return xz_eval(ctx, outer + 1, op);
                }
                return xz_eval(ctx, outer, op);
            }
            *open = '(';
        }
    }
    if (n > 1 && t[0] == '|' && t[n - 1] == '|') {
        t[n - 1] = 0;
        op->kind = XZ_ADDR;
        op->force = 1;
        return xz_eval(ctx, t + 1, op);
    }
    {
        /* reserved words: conditions, flags, interrupts, control registers */
        static const char *const words[] = {"f", "lt", "le", "ule", "ov/pe", "mi", "eq", "c/ult", "t", "ge", "gt", "ugt", "nov/po", "pl",
                                            "ne", "nc/uge", "ov", "pe", "z", "c", "ult", "nov", "po", "nz", "nc", "uge", "s", "p", "v",
                                            "vi", "nvi", "flags", "<invld>", "fcw", "refresh", "psapseg", "psapoff", "nspseg", "nspoff"};
        char lower[XZ_TEXT];
        size_t i;
        xz_lower(lower, sizeof(lower), t);
        for (i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
            if (!strcmp(lower, words[i])) {
                xz_copy(op->name, sizeof(op->name), lower);
                op->kind = XZ_NAME;
                return 1;
            }
    }
    op->kind = XZ_ADDR;
    return xz_eval(ctx, t, op);
}

static const char *const xz_cc_names[16] = {"f", "lt", "le", "ule", "ov/pe", "mi", "eq", "c/ult", "t", "ge", "gt", "ugt", "nov/po", "pl", "ne", "nc/uge"};

static int xz_condition(const char *name)
{
    static const struct {
        const char *name;
        int cc;
    } extra[] = {{"ov", 4}, {"pe", 4}, {"z", 6}, {"c", 7}, {"ult", 7}, {"nov", 12}, {"po", 12}, {"nz", 14}, {"nc", 15}, {"uge", 15}};
    int i;
    for (i = 0; i < 16; ++i)
        if (!strcmp(name, xz_cc_names[i])) return i;
    for (i = 0; i < (int)(sizeof(extra) / sizeof(extra[0])); ++i)
        if (!strcmp(name, extra[i].name)) return extra[i].cc;
    return -1;
}

static int xz_control(const char *name)
{
    static const char *const names[8] = {"<invld>", "flags", "fcw", "refresh", "psapseg", "psapoff", "nspseg", "nspoff"};
    int i;
    for (i = 0; i < 8; ++i)
        if (!strcmp(name, names[i])) return i;
    return -1;
}

typedef struct xz_encoding {
    uint16_t word[CDISASM_Z8000_MAX_WORDS];
    uint32_t count; /* words */
    uint16_t addr[2];
    uint32_t addr_words;
    uint16_t imm[2];
    uint32_t imm_words;
    bool unresolved;
} xz_encoding;

static void xz_put(xz_encoding *e, const cdisasm_z8000_field *f, uint32_t value)
{
    uint16_t mask = (uint16_t)(((1u << f->width) - 1u) << f->pos);
    e->word[f->word] = (uint16_t)((e->word[f->word] & ~mask) | ((value << f->pos) & mask));
}

static int xz_fits(int64_t v, unsigned width)
{
    return v >= 0 && v < ((int64_t)1 << width);
}

/* address words of a DA/X operand */
static int xz_address(xc_context *ctx, xz_encoding *e, const xz_operand *op, const char **why)
{
    uint64_t v = (uint64_t)op->value;
    if (op->unresolved) {
        e->unresolved = true;
        v = 0;
    }
    if (!cdisasm_z8000_cpu_is_segmented(ctx->processor)) {
        if (!op->unresolved && op->value > 0xFFFF) {
            *why = "address out of range (0..0xffff)";
            return 0;
        }
        e->addr[0] = (uint16_t)v;
        e->addr_words = 1;
        return 1;
    }
    if (!op->unresolved && (v > 0xFFFFFFFFu || ((v >> 16) & 0x00FFu) || (!(v & 0x80000000u) && (v >> 24) > 0x7F))) {
        *why = "segmented address out of range (segment << 24 | 16-bit offset, segment 0..0x7f)";
        return 0;
    }
    if (op->force == 1 || (op->force == 0 && !(v & 0x80000000u) && !op->symbolic && (v & 0xFFFFu) <= 0xFFu)) {
        if (!op->unresolved && (v & 0xFFFFu) > 0xFFu) {
            *why = "short segmented address needs an offset 0..0xff";
            return 0;
        }
        e->addr[0] = (uint16_t)(((v >> 16) & 0x7F00u) | (v & 0xFFu));
        e->addr_words = 1;
        return 1;
    }
    e->addr[0] = (uint16_t)(0x8000u | ((v >> 16) & 0x7F00u));
    e->addr[1] = (uint16_t)v;
    e->addr_words = 2;
    return 1;
}

static int xz_relative(xc_context *ctx, xz_encoding *e, uint32_t kind, const cdisasm_z8000_field *f, const xz_operand *op, const char **why)
{
    int64_t d;
    if (op->kind != XZ_ADDR) {
        *why = "relative target expected";
        return 0;
    }
    if (op->unresolved) {
        e->unresolved = true;
        if (kind == CDISASM_Z8000_OP_REL16) e->addr[0] = 0, e->addr_words = 1;
        return 1;
    }
    if (kind == CDISASM_Z8000_OP_REL16) {
        d = (int64_t)((uint64_t)op->value - (ctx->pc + 4u)); /* no signed overflow on huge values */
        if (d < -32768 || d > 32767) {
            *why = "relative target out of range";
            return 0;
        }
        e->addr[0] = (uint16_t)d;
        e->addr_words = 1;
        return 1;
    }
    d = (int64_t)((uint64_t)op->value - (ctx->pc + 2u));
    if (d & 1) {
        *why = "relative target is odd";
        return 0;
    }
    d /= 2;
    if (kind == CDISASM_Z8000_OP_REL8) {
        if (d < -128 || d > 127) {
            *why = "jr target out of range";
            return 0;
        }
        xz_put(e, f, (uint32_t)d & 0xFFu);
    } else if (kind == CDISASM_Z8000_OP_REL7) {
        if (-d < 0 || -d > 127) {
            *why = "djnz target out of range (0..127 words back)";
            return 0;
        }
        xz_put(e, f, (uint32_t)-d);
    } else {
        if (-d < -2048 || -d > 2047) {
            *why = "calr target out of range";
            return 0;
        }
        xz_put(e, f, (uint32_t)-d & 0xFFFu);
    }
    return 1;
}

/* Encodes one form; 1 with the bytes in out/size when cdisasm reads them back as that form. */
static int xz_try(xc_context *ctx, uint32_t id, xz_operand *ops, size_t count, uint8_t *out, size_t *size, const char **why)
{
    const cdisasm_z8000_form *form = &cdisasm_z8000_forms()[id];
    const cdisasm_z8000_form_operand *specs = cdisasm_z8000_form_operands();
    int seg = cdisasm_z8000_cpu_is_segmented(ctx->processor);
    xz_encoding e;
    cdisasm_z8000_instruction back;
    uint8_t bytes[2 * CDISASM_Z8000_MAX_WORDS];
    uint32_t i, k, n;
    if (count != form->operand_count) return 0;
    memset(&e, 0, sizeof(e));
    e.word[0] = form->match0;
    e.word[1] = form->match1;
    for (i = 0; i < count; ++i) {
        const cdisasm_z8000_form_operand *s = &specs[form->operand_id[i]];
        const xz_operand *op = &ops[i];
        int64_t v = op->value;
        switch (s->kind) {
            case CDISASM_Z8000_OP_R8:
                if (op->kind != XZ_R8) return 0;
                xz_put(&e, &s->field, op->reg);
                break;
            case CDISASM_Z8000_OP_R16:
            case CDISASM_Z8000_OP_R32:
            case CDISASM_Z8000_OP_R64:
                if (op->kind != (int)(XZ_R16 + (s->kind - CDISASM_Z8000_OP_R16))) return 0;
                xz_put(&e, &s->field, op->reg);
                break;
            case CDISASM_Z8000_OP_RA:
                if (op->kind != (seg ? XZ_R32 : XZ_R16)) return 0;
                xz_put(&e, &s->field, op->reg);
                break;
            case CDISASM_Z8000_OP_IR:
                if (op->kind != XZ_IR || op->pair != (seg != 0)) return 0;
                xz_put(&e, &s->field, op->reg);
                break;
            case CDISASM_Z8000_OP_IO:
                if (op->kind != XZ_IR || op->pair) return 0;
                xz_put(&e, &s->field, op->reg);
                break;
            case CDISASM_Z8000_OP_DA:
                if (op->kind != XZ_ADDR || !xz_address(ctx, &e, op, why)) return 0;
                break;
            case CDISASM_Z8000_OP_X:
                if (op->kind != XZ_X || !xz_address(ctx, &e, op, why)) return 0;
                xz_put(&e, &s->field, op->index);
                break;
            case CDISASM_Z8000_OP_BA:
                if (op->kind != XZ_BA || op->pair != (seg != 0)) return 0;
                if (op->unresolved) e.unresolved = true, v = 0;
                if (v < -32768 || v > 65535) {
                    *why = "displacement out of range";
                    return 0;
                }
                xz_put(&e, &s->field, op->reg);
                e.addr[0] = (uint16_t)v;
                e.addr_words = 1;
                break;
            case CDISASM_Z8000_OP_BX:
                if (op->kind != XZ_BX || op->pair != (seg != 0)) return 0;
                xz_put(&e, &s->field, op->reg);
                xz_put(&e, &s->field2, op->index);
                break;
            case CDISASM_Z8000_OP_IM8:
            case CDISASM_Z8000_OP_IM16:
            case CDISASM_Z8000_OP_IM32:
                if (op->kind != XZ_IMM) return 0;
                if (op->unresolved) e.unresolved = true, v = 0;
                if (s->kind == CDISASM_Z8000_OP_IM8) {
                    if (v < -128 || v > 255) {
                        *why = "byte immediate out of range";
                        return 0;
                    }
                    e.imm[0] = (uint16_t)((v & 0xFF) * 0x101);
                    e.imm_words = 1;
                } else if (s->kind == CDISASM_Z8000_OP_IM16) {
                    if (v < -32768 || v > 65535) {
                        *why = "word immediate out of range";
                        return 0;
                    }
                    e.imm[0] = (uint16_t)v;
                    e.imm_words = 1;
                } else {
                    if (v < -(int64_t)0x80000000 || v > (int64_t)0xFFFFFFFF) {
                        *why = "long immediate out of range";
                        return 0;
                    }
                    e.imm[0] = (uint16_t)((uint64_t)v >> 16);
                    e.imm[1] = (uint16_t)v;
                    e.imm_words = 2;
                }
                break;
            case CDISASM_Z8000_OP_IMF:
            case CDISASM_Z8000_OP_IMF1:
            case CDISASM_Z8000_OP_SHL:
            case CDISASM_Z8000_OP_SHR: {
                uint32_t width = s->field.width;
                if (op->kind != XZ_IMM) return 0;
                if (op->unresolved) e.unresolved = true, v = s->kind == CDISASM_Z8000_OP_IMF1 ? 1 : 0;
                if (s->kind == CDISASM_Z8000_OP_IMF1) v = v < 1 ? -1 : v - 1; /* -1: out of range, no signed overflow */
                if (s->kind == CDISASM_Z8000_OP_SHR) {
                    if (!xz_fits(v, width)) {
                        *why = "shift count out of range";
                        return 0;
                    }
                    v = (int64_t)((0u - (uint32_t)v) & ((1u << width) - 1u));
                }
                if (width == 8 && v < 0 && v >= -128) v &= 0xFF;
                if (!xz_fits(v, width)) {
                    *why = "immediate out of range for its field";
                    return 0;
                }
                xz_put(&e, &s->field, (uint32_t)v);
                break;
            }
            case CDISASM_Z8000_OP_CC: {
                int cc = op->kind == XZ_NAME ? xz_condition(op->name) : -1;
                if (cc < 0) return 0;
                xz_put(&e, &s->field, (uint32_t)cc);
                break;
            }
            case CDISASM_Z8000_OP_FLAGS:
            case CDISASM_Z8000_OP_INT:
                if (op->kind != XZ_IMM || op->symbolic) return 0; /* folded by xc_encode_z8000 */
                xz_put(&e, &s->field, (uint32_t)v);
                break;
            case CDISASM_Z8000_OP_CTL: {
                int c = op->kind == XZ_NAME ? xz_control(op->name) : -1;
                if (c < 0) return 0;
                xz_put(&e, &s->field, (uint32_t)c);
                break;
            }
            case CDISASM_Z8000_OP_CTLB:
                if (op->kind != XZ_NAME || strcmp(op->name, "flags")) return 0;
                break;
            case CDISASM_Z8000_OP_REL7:
            case CDISASM_Z8000_OP_REL8:
            case CDISASM_Z8000_OP_REL12:
            case CDISASM_Z8000_OP_REL16:
                if (!xz_relative(ctx, &e, s->kind, &s->field, op, why)) return 0;
                break;
            default: return 0;
        }
    }
    n = form->has_word1 ? 2u : 1u;
    for (k = 0; k < e.addr_words; ++k) e.word[n++] = e.addr[k];
    for (k = 0; k < e.imm_words; ++k) e.word[n++] = e.imm[k];
    for (k = 0; k < n; ++k) bytes[2 * k] = (uint8_t)(e.word[k] >> 8), bytes[2 * k + 1] = (uint8_t)e.word[k];
    if (!e.unresolved || ctx->final) {
        if (cdisasm_z8000_decode(ctx->processor, 0, bytes, 2u * n, ctx->pc, NULL, &back) != 2u * n || back.form_id != id) {
            /* a reserved opcode (rsvd36, ...) whose free bits, left 0, make
             * another form: set the bits no operand uses */
            uint16_t used = form->mask0;
            for (i = 0; i < count; ++i) {
                const cdisasm_z8000_form_operand *s = &specs[form->operand_id[i]];
                if (s->field.width && s->field.word == 0) used |= (uint16_t)(((1u << s->field.width) - 1u) << s->field.pos);
                if (s->field2.width && s->field2.word == 0) used |= (uint16_t)(((1u << s->field2.width) - 1u) << s->field2.pos);
            }
            bytes[0] |= (uint8_t)(~used >> 8);
            bytes[1] |= (uint8_t)~used;
            if ((uint16_t)~used == 0 || cdisasm_z8000_decode(ctx->processor, 0, bytes, 2u * n, ctx->pc, NULL, &back) != 2u * n || back.form_id != id) {
                *why = "operands not available in this form (objdump does not decode this encoding)";
                return 0;
            }
        }
    }
    memcpy(out, bytes, 2u * n);
    *size = 2u * n;
    return 1;
}

/* "c,z,s,p" / "vi,nvi" are split into operands by xc_split: fold them into one. */
static int xz_fold_list(xc_context *ctx, const char *name, xz_operand *ops, size_t *count)
{
    bool flags = !strcmp(name, "setflg") || !strcmp(name, "resflg") || !strcmp(name, "comflg");
    bool ints = !strcmp(name, "di") || !strcmp(name, "ei");
    uint32_t v = ints ? 3u : 0u;
    size_t i;
    if (!flags && !ints) return 1;
    for (i = 0; i < *count; ++i) {
        const char *w = ops[i].name;
        if (flags && (!strcmp(w, "c"))) v |= 8u;
        else if (flags && !strcmp(w, "z")) v |= 4u;
        else if (flags && !strcmp(w, "s")) v |= 2u;
        else if (flags && (!strcmp(w, "p") || !strcmp(w, "v"))) v |= 1u;
        else if (ints && !strcmp(w, "vi")) v &= ~2u;
        else if (ints && !strcmp(w, "nvi")) v &= ~1u;
        else return xc_error(ctx, "%s: unknown %s '%s'", name, flags ? "flag" : "interrupt", w[0] ? w : "?");
    }
    memset(&ops[0], 0, sizeof(ops[0]));
    ops[0].kind = XZ_IMM;
    ops[0].value = v;
    *count = 1;
    return 1;
}

int xc_encode_z8000(xc_context *ctx, const xc_instruction *instruction)
{
    const cdisasm_z8000_form *forms = cdisasm_z8000_forms();
    xz_operand ops[8];
    char name[24];
    uint8_t best[2 * CDISASM_Z8000_MAX_WORDS];
    size_t i, count = instruction->count, best_size = 0, n;
    const char *why = "no form";
    uint32_t id;
    bool known = false;
    ctx->size = 0;
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "Z8000 instruction at an odd address");
    n = strlen(instruction->mnemonic);
    if (n >= sizeof(name)) return xc_error(ctx, "unknown Z8000 mnemonic '%s'", instruction->mnemonic);
    xz_lower(name, sizeof(name), instruction->mnemonic);
    if (count > 7) return xc_error(ctx, "too many operands");
    for (i = 0; i < count; ++i)
        if (!xz_parse(ctx, instruction->operands[i], &ops[i + 1])) return 0;
    /* flag/interrupt lists */
    if (!xz_fold_list(ctx, name, ops + 1, &count)) return 0;
    /* jp/jr/ret/tcc/tccb without a condition: "t" */
    if ((!strcmp(name, "jp") || !strcmp(name, "jr") || !strcmp(name, "tcc") || !strcmp(name, "tccb")) && count == 1) {
        memset(&ops[0], 0, sizeof(ops[0]));
        ops[0].kind = XZ_NAME;
        strcpy(ops[0].name, "t");
        ++count;
    } else if (!strcmp(name, "ret") && count == 0) {
        memset(&ops[0], 0, sizeof(ops[0]));
        ops[0].kind = XZ_NAME;
        strcpy(ops[0].name, "t");
        ++count;
    } else {
        memmove(&ops[0], &ops[1], sizeof(ops[0]) * count);
    }
    ctx->catalog_verified = true;
    for (id = 0; id < cdisasm_z8000_form_count(); ++id) {
        uint8_t bytes[2 * CDISASM_Z8000_MAX_WORDS];
        size_t size = 0;
        if (strcmp(cdisasm_z8000_name(forms[id].name_id), name)) continue;
        known = true;
        if (!xz_try(ctx, id, ops, count, bytes, &size, &why)) continue;
        if (!best_size || size < best_size) {
            memcpy(best, bytes, size);
            best_size = size;
        }
    }
    if (best_size) {
        memcpy(ctx->bytes, best, best_size);
        ctx->size = best_size;
        return 1;
    }
    if (!known) return xc_error(ctx, "unknown Z8000 mnemonic '%s'", instruction->mnemonic);
    if (strcmp(why, "no form")) return xc_error(ctx, "%s: %s", instruction->mnemonic, why);
    return xc_error(ctx, "%s: operands do not fit any form", instruction->mnemonic);
}

int xc_z8000_processor_valid(xc_context *ctx)
{
    if (!cdisasm_z8000_cpu_name(ctx->processor)) return xc_error(ctx, "unknown Z8000 processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_z8000(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "Z8000 support is disabled in this xxasm build");
}

int xc_z8000_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Z8000 support is disabled in this xxasm build");
}

#endif
