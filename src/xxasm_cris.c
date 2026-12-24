/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Axis CRIS encoder (v0..v10, the common v10/v32 subset, CRISv32).
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_cris_forms()), each operand is parsed by its kind and written
 * into the form's fields (which must hold every value exactly), and the
 * bytes are accepted only when cdisasm decodes them again as one
 * instruction of the same size. Of the forms that fit, the shortest wins.
 *
 * The syntax is what objdump prints (and cris-elf-as takes); registers with
 * or without "$". One statement is what cdisasm decodes as one instruction,
 * so on v0..v10 an address prefix is written inside the memory operand:
 *   [$r1]  [$r1+]                    plain modes
 *   [$r1+4]  [$r1-200]  [$r1+0x10]   bdap: a decimal offset takes the
 *                                    shortest prefix (quick, .w, .d), a
 *                                    hexadecimal one the 32-bit prefix
 *                                    (objdump prints 32-bit offsets in hex)
 *   [$r1+$r2.b]                      biap.b $r1,$r2
 *   [$r1+[$r2].w]  [$r1+[$r2+].d]    bdap.w [$r2],$r1 / bdap.d [$r2+],$r1
 *   [[$r2]]  [[$r2+]]  [0x1000]      dip
 *   [$r3=...]                        the instruction's own mode is [$r3+]
 *   add.d [$r1+4],$r3,$r2            three operands: $r2 is the [Rs] register
 * Immediates are the words objdump prints (b/w: 16 bits, d: 32 bits).
 * Branch operands are absolute targets; "." is the current address. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_CRIS

#include <cdisasm/cdisasm_cris.h>

#define XR_TEXT 200

static void xr_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static void xr_lower(char *t)
{
    for (; *t; ++t) *t = (char)tolower((unsigned char)*t);
}

static int xr_cpu(const xc_context *ctx)
{
    return (int)(ctx->processor & 0xFFFFu);
}

/* A whole-text name, without "$", in lower case; 0 when too long. */
static int xr_name(const char *text, char *t, size_t capacity)
{
    if (*text == '$') ++text;
    if (strlen(text) >= capacity) return 0;
    xr_copy(t, capacity, text);
    xr_lower(t);
    return 1;
}

static int xr_number_name(const char *t, const char *prefix, uint32_t *n)
{
    size_t k = strlen(prefix);
    char *end;
    unsigned long v;
    if (strncmp(t, prefix, k) || !isdigit((unsigned char)t[k]) || (t[k] == '0' && t[k + 1])) return 0;
    v = strtoul(t + k, &end, 10);
    if (*end || v > 15u) return 0;
    *n = (uint32_t)v;
    return 1;
}

static int xr_reg(const xc_context *ctx, const char *text, uint32_t *reg)
{
    char t[16];
    if (!xr_name(text, t, sizeof(t))) return 0;
    if (xr_number_name(t, "r", reg)) return 1;
    if (!strcmp(t, "sp")) return *reg = 14, 1;
    if (!strcmp(t, xr_cpu(ctx) == 2 ? "acr" : "pc")) return *reg = 15, 1;
    return 0;
}

static int xr_sreg(const xc_context *ctx, const char *text, uint32_t *reg)
{
    char t[24];
    uint32_t i;
    if (!xr_name(text, t, sizeof(t))) return 0;
    if (xr_number_name(t, "p", reg)) return 1;
    for (i = 0; i < 16u; ++i) {
        const char *name = cdisasm_cris_special_register_name(ctx->processor, i), *slash = strchr(name, '/');
        if (!strcmp(t, name)) return *reg = i, 1;
        if (slash && ((strlen(t) == (size_t)(slash - name) && !strncmp(t, name, (size_t)(slash - name))) || !strcmp(t, slash + 1))) return *reg = i, 1;
    }
    return 0;
}

static int xr_supreg(const xc_context *ctx, const char *text, uint32_t *reg)
{
    char t[16];
    return xr_cpu(ctx) == 2 && xr_name(text, t, sizeof(t)) && xr_number_name(t, "s", reg);
}

static int xr_any_register(const xc_context *ctx, const char *text)
{
    uint32_t r;
    return xr_reg(ctx, text, &r) || xr_sreg(ctx, text, &r) || xr_supreg(ctx, text, &r);
}

/* Number or expression ("." is the current address): 1, 0 when not one, -1 on an expression error. */
static int xr_value(xc_context *ctx, const char *text, int64_t *value, bool *unresolved)
{
    char t[XR_TEXT];
    bool saved = ctx->unresolved;
    uint64_t v = 0;
    if (strlen(text) >= sizeof(t)) return xc_error(ctx, "CRIS operand too long") - 1;
    xr_copy(t, sizeof(t), text);
    xc_trim(t);
    if (!t[0] || t[0] == '[' || xr_any_register(ctx, t)) return 0;
    if (t[0] == '.' && !(isalnum((unsigned char)t[1]) || t[1] == '_' || t[1] == '.')) t[0] = '$';
    ctx->unresolved = false;
    if (!xc_eval(ctx, t, &v)) {
        ctx->unresolved = saved || ctx->unresolved;
        return -1;
    }
    *unresolved = *unresolved || ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    *value = (int64_t)v;
    return 1;
}

static void xr_le16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8);
}

static void xr_le32(uint8_t *p, uint32_t v)
{
    xr_le16(p, v), xr_le16(p + 2, v >> 16);
}

/* "$r2.b": a register with a size suffix; size 1, 2, 4. */
static int xr_sized_reg(const xc_context *ctx, const char *text, uint32_t *reg, uint32_t *size)
{
    char t[24];
    size_t n = strlen(text);
    if (n < 3 || n >= sizeof(t) || text[n - 2] != '.') return 0;
    xr_copy(t, sizeof(t), text);
    switch (tolower((unsigned char)t[n - 1])) {
        case 'b': *size = 1; break;
        case 'w': *size = 2; break;
        case 'd': *size = 4; break;
        default: return 0;
    }
    t[n - 2] = 0;
    return xr_reg(ctx, xc_trim(t), reg);
}

#define XR_MEM_IND 1
#define XR_MEM_POSTINC 2
#define XR_MEM_PREFIX 3
#define XR_MEM_IMM 4

typedef struct xr_mem {
    int kind;
    uint32_t rs;
    int assign;
    uint8_t pre[6];
    uint32_t pre_size;
    int64_t value;
    bool unresolved;
} xr_mem;

static int xr_size_code(uint32_t size)
{
    return size == 1u ? 0 : size == 2u ? 1 : 2;
}

/* The prefix of an address expression (inside [...] or after "R="). 1, 0, -1. */
static int xr_prefix(xc_context *ctx, char *e, xr_mem *m)
{
    uint32_t base, x, size;
    size_t n = strlen(e), k;
    e = xc_trim(e);
    n = strlen(e);
    if (n >= 3 && e[0] == '[' && e[n - 1] == ']') { /* dip [X] / [X+] */
        int post = 0;
        e[n - 1] = 0;
        e = xc_trim(e + 1);
        n = strlen(e);
        if (n && e[n - 1] == '+') post = 1, e[n - 1] = 0;
        if (!xr_reg(ctx, xc_trim(e), &x)) return 0;
        xr_le16(m->pre, 0x0970u | (post ? 0x0400u : 0u) | x);
        m->pre_size = 2;
        return 1;
    }
    for (k = 0; k < n; ++k)
        if (e[k] == '+' || e[k] == '-') break;
    if (k < n) {
        char sign = e[k], *rest = xc_trim(e + k + 1), saved = e[k];
        e[k] = 0;
        if (xr_reg(ctx, xc_trim(e), &base)) {
            size_t rn = strlen(rest);
            if (sign == '+' && rest[0] == '[') { /* bdap.S [X] / [X+] */
                char *close = strchr(rest, ']');
                int post = 0;
                if (!close || close[1] != '.' || !close[2] || close[3]) return 0;
                switch (tolower((unsigned char)close[2])) {
                    case 'b': size = 1; break;
                    case 'w': size = 2; break;
                    case 'd': size = 4; break;
                    default: return 0;
                }
                *close = 0;
                rest = xc_trim(rest + 1);
                rn = strlen(rest);
                if (rn && rest[rn - 1] == '+') post = 1, rest[rn - 1] = 0;
                if (!xr_reg(ctx, xc_trim(rest), &x)) return 0;
                xr_le16(m->pre, 0x0940u | (post ? 0x0400u : 0u) | base << 12 | (uint32_t)xr_size_code(size) << 4 | x);
                m->pre_size = 2;
                return 1;
            }
            if (sign == '+' && xr_sized_reg(ctx, rest, &x, &size)) { /* biap.S base,X */
                xr_le16(m->pre, 0x0540u | x << 12 | (uint32_t)xr_size_code(size) << 4 | base);
                m->pre_size = 2;
                return 1;
            }
            {
                int64_t v = 0;
                bool unres = false;
                int r = xr_value(ctx, rest, &v, &unres), hex = rest[0] == '0' && (rest[1] == 'x' || rest[1] == 'X');
                if (r <= 0) return r;
                if (sign == '-') v = (int64_t)(0u - (uint64_t)v); /* INT64_MIN stays out of range */
                if (unres) m->unresolved = true, v = 0, hex = 1;
                if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX) return 0;
                if (!hex && v >= -128 && v <= 127) {
                    xr_le16(m->pre, 0x0100u | base << 12 | ((uint32_t)v & 0xFFu));
                    m->pre_size = 2;
                } else if (!hex && v >= -32768 && v <= 32767) {
                    xr_le16(m->pre, 0x0D5Fu | base << 12);
                    xr_le16(m->pre + 2, (uint32_t)v);
                    m->pre_size = 4;
                } else {
                    xr_le16(m->pre, 0x0D6Fu | base << 12);
                    xr_le32(m->pre + 2, (uint32_t)v);
                    m->pre_size = 6;
                }
                return 1;
            }
        }
        e[k] = saved;
    }
    { /* dip absolute */
        int64_t v = 0;
        bool unres = false;
        int r = xr_value(ctx, e, &v, &unres);
        if (r <= 0) return r;
        if (unres) m->unresolved = true, v = 0;
        if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX) return 0;
        xr_le16(m->pre, 0x0D7Fu);
        xr_le32(m->pre + 2, (uint32_t)v);
        m->pre_size = 6;
        return 1;
    }
}

/* A memory operand or an immediate. 1, 0 (not one), -1 (error reported). */
static int xr_mem_parse(xc_context *ctx, const char *text, xr_mem *m)
{
    char t[XR_TEXT], *in, *eq;
    size_t n;
    int depth = 0;
    memset(m, 0, sizeof(*m));
    if (strlen(text) >= sizeof(t)) return xc_error(ctx, "CRIS operand too long") - 1;
    xr_copy(t, sizeof(t), text);
    in = xc_trim(t);
    n = strlen(in);
    if (in[0] != '[') {
        int r = xr_value(ctx, in, &m->value, &m->unresolved);
        if (r <= 0) return r;
        m->kind = XR_MEM_IMM;
        return 1;
    }
    if (n < 3 || in[n - 1] != ']') return 0;
    in[n - 1] = 0;
    in = xc_trim(in + 1);
    n = strlen(in);
    if (xr_reg(ctx, in, &m->rs)) return m->kind = XR_MEM_IND, 1;
    if (n > 1 && in[n - 1] == '+') {
        in[n - 1] = 0;
        if (xr_reg(ctx, xc_trim(in), &m->rs)) return m->kind = XR_MEM_POSTINC, 1;
        in[n - 1] = '+';
    }
    if (xr_cpu(ctx) == 2) return 0; /* no prefixes on v32 */
    for (eq = in; *eq; ++eq) {
        if (*eq == '[') ++depth;
        else if (*eq == ']') --depth;
        else if (*eq == '=' && !depth) break;
    }
    if (*eq) {
        *eq = 0;
        if (!xr_reg(ctx, xc_trim(in), &m->rs)) return 0;
        m->assign = 1;
        in = eq + 1;
    }
    m->kind = XR_MEM_PREFIX;
    return xr_prefix(ctx, in, m);
}

static int xr_flags(const xc_context *ctx, const char *text, uint32_t *value)
{
    const char *names = xr_cpu(ctx) == 2 ? "cvznxiup" : "cvznxibm";
    uint32_t v = 0;
    for (; *text; ++text) {
        const char *p = strchr(names, tolower((unsigned char)*text));
        if (!p || !*text) return 0;
        if (v & (1u << (p - names))) return 0;
        v |= 1u << (p - names);
    }
    *value = v;
    return 1;
}

typedef struct xr_enc {
    uint8_t bytes[16];
    uint32_t size;
    uint32_t prefix_size;
    uint16_t word;
    bool unresolved;
} xr_enc;

/* Encodes operands with form id at pc: 1 done, 0 does not fit, -1 error reported. */
static int xr_try(xc_context *ctx, uint32_t id, char **ops, size_t count, uint64_t pc, xr_enc *out)
{
    const cdisasm_cris_form *f = &cdisasm_cris_forms()[id];
    int cpu = xr_cpu(ctx);
    uint32_t word = f->match, i, imm_size = 0, rd = 0xFFu, third = 0xFFu, preg = 0xFFu;
    uint8_t imm[4] = {0, 0, 0, 0};
    xr_mem mem;
    bool unres = false, has_mem = false;
    int r;
    memset(&mem, 0, sizeof(mem));
    if (count == (size_t)f->operand_count + 1u && (f->form_flags & CDISASM_CRIS_FORM_THREE)) {
        if (!xr_reg(ctx, ops[count - 1], &third)) return 0;
        --count;
    } else if (count + 1u == f->operand_count && f->operand_kind[0] == CDISASM_CRIS_OPK_FLAGS) {
        /* "setf": no flags */
    } else if (count != f->operand_count)
        return 0;
    for (i = 0; i < f->operand_count; ++i) {
        uint32_t field = 0, uses = 0, reg = 0, size = 0;
        int64_t v = 0;
        const char *t = i < count ? ops[i] : "";
        switch (f->operand_kind[i]) {
            case CDISASM_CRIS_OPK_R0:
                if (!xr_reg(ctx, t, &reg)) return 0;
                field = reg, uses = 0x000Fu;
                break;
            case CDISASM_CRIS_OPK_R12:
                if (!xr_reg(ctx, t, &reg)) return 0;
                field = reg << 12, uses = 0xF000u, rd = reg;
                break;
            case CDISASM_CRIS_OPK_RS12:
                if (!xr_sized_reg(ctx, t, &reg, &size) || size != f->size) return 0;
                field = reg << 12, uses = 0xF000u;
                break;
            case CDISASM_CRIS_OPK_P12:
                if (!xr_sreg(ctx, t, &reg)) return 0;
                field = reg << 12, uses = 0xF000u, preg = reg;
                break;
            case CDISASM_CRIS_OPK_S12:
                if (!xr_supreg(ctx, t, &reg)) return 0;
                field = reg << 12, uses = 0xF000u;
                break;
            case CDISASM_CRIS_OPK_ACR:
                if (!xr_reg(ctx, t, &reg) || reg != 15u) return 0;
                break;
            case CDISASM_CRIS_OPK_MI:
                if ((r = xr_mem_parse(ctx, t, &mem)) <= 0) return r;
                if (mem.kind != XR_MEM_IND) return 0;
                field = mem.rs, uses = 0x000Fu;
                break;
            case CDISASM_CRIS_OPK_M:
                if ((r = xr_mem_parse(ctx, t, &mem)) <= 0) return r;
                has_mem = true;
                if (mem.unresolved) unres = true;
                uses = 0x040Fu;
                if (mem.kind == XR_MEM_IND) field = mem.rs;
                else if (mem.kind == XR_MEM_POSTINC) {
                    if (mem.rs == 15u) return 0;
                    field = 0x0400u | mem.rs;
                } else if (mem.kind == XR_MEM_IMM) {
                    uint32_t n = f->size == 0xFFu ? 0u : f->size;
                    if (f->form_flags & (CDISASM_CRIS_FORM_STORE | CDISASM_CRIS_FORM_BUG)) return 0; /* printed, not encoded */
                    field = 0x040Fu;
                    v = mem.value;
                    if (mem.unresolved) v = 0;
                    if (!n) {
                        if (preg == 0xFFu && i + 1u < f->operand_count && f->operand_kind[i + 1] == CDISASM_CRIS_OPK_P12) {
                            if (!xr_sreg(ctx, ops[i + 1], &reg)) return 0;
                            preg = reg;
                        }
                        if (preg == 0xFFu) return 0;
                        n = cdisasm_cris_special_register_size(ctx->processor, preg);
                    }
                    imm_size = n == 4u ? 4u : 2u;
                    if (imm_size == 2u) {
                        if (f->form_flags & CDISASM_CRIS_FORM_SIGNED ? (v < -32768 || v > 32767) : (v < -32768 || v > 0xFFFF)) return 0;
                        xr_le16(imm, (uint32_t)v);
                    } else {
                        if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX) return 0;
                        xr_le32(imm, (uint32_t)v);
                    }
                } else { /* prefix */
                    field = mem.assign ? 0x0400u | mem.rs : 0u;
                }
                break;
            case CDISASM_CRIS_OPK_FLAGS: {
                uint32_t fl = 0;
                if (i < count && !xr_flags(ctx, t, &fl)) return 0;
                field = (fl >> 4) << 12 | (fl & 15u), uses = 0xF00Fu;
                break;
            }
            default: {
                if ((r = xr_value(ctx, t, &v, &unres)) <= 0) return r;
                if (unres) v = f->operand_kind[i] >= CDISASM_CRIS_OPK_BR8 ? (int64_t)pc + (cpu == 2 ? 0 : 2) : 0;
                switch (f->operand_kind[i]) {
                    case CDISASM_CRIS_OPK_O8:
                        if (v < -128 || v > 127) return 0;
                        field = (uint32_t)v & 0xFFu, uses = 0x00FFu;
                        break;
                    case CDISASM_CRIS_OPK_U6:
                        if (v < 0 || v > 63) return 0;
                        field = (uint32_t)v, uses = 0x003Fu;
                        break;
                    case CDISASM_CRIS_OPK_S6:
                        if (v < -32 || v > 31) return 0;
                        field = (uint32_t)v & 63u, uses = 0x003Fu;
                        break;
                    case CDISASM_CRIS_OPK_U5:
                        if (v < 0 || v > 31) return 0;
                        field = (uint32_t)v, uses = 0x001Fu;
                        break;
                    case CDISASM_CRIS_OPK_U4:
                        if (v < 0 || v > 15) return 0;
                        field = (uint32_t)v, uses = 0x000Fu;
                        break;
                    case CDISASM_CRIS_OPK_BR8: {
                        int64_t d = (int64_t)(int32_t)(uint32_t)((uint64_t)v - pc - (cpu == 2 ? 0u : 2u));
                        if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX || (d & 1) || d < -256 || d > 254) return 0;
                        field = ((uint32_t)d & 0xFEu) | (d < 0 ? 1u : 0u), uses = 0x00FFu;
                        break;
                    }
                    case CDISASM_CRIS_OPK_BR16: {
                        int64_t d = (int64_t)(int32_t)(uint32_t)((uint64_t)v - pc - (cpu == 2 ? 0u : 4u));
                        if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX || d < -32768 || d > 32767) return 0;
                        xr_le16(imm, (uint32_t)d);
                        imm_size = 2;
                        break;
                    }
                    case CDISASM_CRIS_OPK_BR32:
                        if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX) return 0;
                        xr_le32(imm, (uint32_t)((uint64_t)v - pc));
                        imm_size = 4;
                        break;
                    case CDISASM_CRIS_OPK_LAPCQ: {
                        int64_t d = (int64_t)(int32_t)(uint32_t)((uint64_t)v - pc);
                        if (v < -(INT64_C(1) << 31) || v > (int64_t)UINT32_MAX || (d & 1) || d < 0 || d > 30) return 0;
                        field = (uint32_t)d / 2u, uses = 0x000Fu;
                        break;
                    }
                    default: return 0;
                }
            }
        }
        if (((field ^ f->match) & uses & f->mask) && !unres) return 0; /* a fixed bit of the form */
        word |= field & ~f->mask;
    }
    if (has_mem && mem.kind == XR_MEM_PREFIX) {
        if (!mem.assign) word = (word & ~0x000Fu) | (third != 0xFFu ? third : rd != 0xFFu ? rd : 0u);
        else if (third != 0xFFu) return 0;
    } else if (third != 0xFFu)
        return 0;
    memset(out, 0, sizeof(*out));
    if (has_mem && mem.kind == XR_MEM_PREFIX) memcpy(out->bytes, mem.pre, mem.pre_size), out->size = out->prefix_size = mem.pre_size;
    xr_le16(out->bytes + out->size, word);
    out->size += 2;
    memcpy(out->bytes + out->size, imm, imm_size);
    out->size += imm_size;
    out->word = (uint16_t)word;
    out->unresolved = unres;
    if (!unres) {
        cdisasm_cris_instruction in;
        if (cdisasm_cris_decode(ctx->processor, 0, out->bytes, out->size, pc, NULL, &in) != out->size || in.prefix_size != out->prefix_size ||
            in.opcode != out->word)
            return 0;
    }
    return 1;
}

static int xr_push(xc_context *ctx, char **ops, size_t count, xr_enc *out)
{
    uint32_t reg, n;
    if (xr_cpu(ctx) == 2 || count != 1) return 0;
    memset(out, 0, sizeof(*out));
    if (xr_reg(ctx, ops[0], &reg)) {
        xr_le16(out->bytes, 0xE1FCu);
        xr_le16(out->bytes + 2, 0x0FEEu | reg << 12);
    } else if (xr_sreg(ctx, ops[0], &reg)) {
        n = cdisasm_cris_special_register_size(ctx->processor, reg);
        xr_le16(out->bytes, 0xE100u | (256u - n));
        xr_le16(out->bytes + 2, 0x0E7Eu | reg << 12);
    } else
        return 0;
    out->size = 4, out->prefix_size = 2;
    return 1;
}

int xc_encode_cris(xc_context *ctx, const char *word, const char *text)
{
    char name[24], line[XR_TEXT * 2], *ops[8];
    uint32_t lo = 0, hi = cdisasm_cris_name_count(), f, cpu_bit = cdisasm_cris_cpu_bit(ctx->processor);
    const cdisasm_cris_form *forms = cdisasm_cris_forms();
    size_t count;
    int split, found = 0, cpu_rejected = 0;
    xr_enc best, cand;
    ctx->size = 0;
    ctx->catalog_verified = true;
    memset(&best, 0, sizeof(best));
    if ((ctx->pc & 1u) && ctx->final) return xc_error(ctx, "CRIS instruction at an odd address");
    if (strlen(word) >= sizeof(name) || strlen(text) >= sizeof(line)) return xc_error(ctx, "CRIS statement too long");
    xr_copy(name, sizeof(name), word);
    xr_lower(name);
    xr_copy(line, sizeof(line), text);
    split = xc_split(line, ops, 8);
    if (split < 0) return xc_error(ctx, "invalid CRIS operands (unbalanced syntax or too many operands)");
    count = (size_t)split;
    if (!strcmp(name, "push")) {
        if (!xr_push(ctx, ops, count, &best)) return xc_error(ctx, "push: invalid operands");
        found = 1;
    } else {
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            int c = strcmp(cdisasm_cris_name(mid), name);
            if (!c) {
                lo = mid;
                break;
            }
            if (c < 0) lo = mid + 1;
            else hi = mid;
        }
        if (lo >= cdisasm_cris_name_count() || strcmp(cdisasm_cris_name(lo), name)) return xc_error(ctx, "unknown CRIS mnemonic '%s'", name);
        for (f = 0; f < cdisasm_cris_form_count(); ++f) {
            int r;
            if (forms[f].name_id != lo || (forms[f].form_flags & CDISASM_CRIS_FORM_PAIR)) continue;
            if (!(forms[f].cpus & cpu_bit)) {
                cpu_rejected = 1;
                continue;
            }
            r = xr_try(ctx, f, ops, count, ctx->pc, &cand);
            if (r < 0) return 0;
            if (r && (!found || cand.size < best.size)) best = cand, found = 1;
        }
    }
    if (!found) {
        if (cpu_rejected) {
            for (f = 0; f < cdisasm_cris_form_count(); ++f)
                if (forms[f].name_id == lo && (forms[f].cpus & cpu_bit)) break;
            if (f == cdisasm_cris_form_count()) return xc_error(ctx, "%s: not available on %s", name, cdisasm_cris_cpu_name(ctx->processor));
        }
        return xc_error(ctx, "%s: invalid operands", name);
    }
    if (best.unresolved && ctx->final) return xc_error(ctx, "undefined symbol in CRIS operand");
    memcpy(ctx->bytes, best.bytes, best.size);
    ctx->size = best.size;
    return 1;
}

int xc_cris_processor_valid(xc_context *ctx)
{
    if (!cdisasm_cris_cpu_name(ctx->processor)) return xc_error(ctx, "unknown CRIS processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode) return xc_error(ctx, "CRIS mode is 0");
    return 1;
}

#else

int xc_encode_cris(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "CRIS support is disabled in this xxasm build");
}

int xc_cris_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "CRIS support is disabled in this xxasm build");
}

#endif
