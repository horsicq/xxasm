/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* DEC VAX encoder.
 *
 * No catalog of its own: the mnemonic selects a form of cdisasm's VAX
 * table (cdisasm_vax_forms(), with the alias names), each operand text
 * becomes a branch displacement or an operand specifier for the form's
 * access and data type, and the encoding is accepted only when cdisasm
 * decodes the bytes again as the same form with the same operand layout.
 *
 * Syntax: what cdisasm (objdump) prints, its explicit-size variant and
 * GNU as syntax:
 *   rN / %rN (r0-r15, ap, fp, sp, pc)    register
 *   (rN)  -(rN)  (rN)+                   deferred, autodecrement, autoincrement
 *   @(rN)+  *(rN)+                       autoincrement deferred
 *   $X  #X                               short literal when X is a plain number
 *                                        0-63, else immediate; a hexadecimal X
 *                                        written at the full width of the operand
 *                                        ("$0x00000005", objdump's immediate text)
 *                                        is an immediate; S^$X literal, I^$X immediate
 *   *X  *$X  @#X                         absolute (@(pc)+)
 *   d(rN)  *d(rN)  @d(rN)                displacement (deferred), the shortest of
 *                                        byte/word/long unless B^, W^ or L^ is given
 *                                        ("L^0x10(r0)", gas "*B`0x10(%r0)")
 *   X  B^X  *L^X                         PC-relative to the address X (deferred)
 *   ...[rX]                              index mode
 *   [invalid base][rX]                   objdump's text for index mode on a register,
 *                                        literal, index or immediate base: only the
 *                                        index byte (the next operand is the base)
 * '^' or '`' after the size letter; '@' for '*'; "[f-float]" ... "[h-float]"
 * tags are checked against the operand's data type and dropped. Branch
 * operands are target addresses ("brb 0x40", gas ".+0x12": '.' is the
 * address of the instruction). Floating-point immediates are their bits
 * ("movf $0x40400000,r0"). Mnemonics also include DEC's other names
 * (bnequ, beqlu, bgequ, bcs, clrq, clrl, movad, pushad, movaf, pushaf, clro,
 * movao, pushao). */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_VAX

#include <cdisasm/cdisasm_vax.h>

#define XV_TEXT 256
#define XV_MAX 192

typedef struct xv_encoding {
    uint8_t bytes[XV_MAX];
    size_t size;
    size_t offset[CDISASM_VAX_MAX_OPERANDS];
    bool unresolved;
} xv_encoding;

static void xv_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static int xv_register(const char *text, uint8_t *reg)
{
    static const char *const special[4] = {"ap", "fp", "sp", "pc"};
    char lower[8];
    const char *s = text;
    char *end;
    long v;
    size_t i;
    if (*s == '%') ++s;
    for (i = 0; s[i] && i + 1 < sizeof(lower); ++i) lower[i] = (char)tolower((unsigned char)s[i]);
    if (s[i]) return 0;
    lower[i] = 0;
    for (i = 0; i < 4; ++i)
        if (!strcmp(lower, special[i])) return *reg = (uint8_t)(12 + i), 1;
    if (lower[0] != 'r' || !isdigit((unsigned char)lower[1])) return 0;
    v = strtol(lower + 1, &end, 10);
    if (*end || v < 0 || v > 15 || (lower[1] == '0' && lower[2])) return 0;
    *reg = (uint8_t)v;
    return 1;
}

/* "(reg)" -> reg */
static int xv_paren_register(const char *text, size_t n, uint8_t *reg)
{
    char inner[16];
    if (n < 3 || text[0] != '(' || text[n - 1] != ')' || n - 2 >= sizeof(inner)) return 0;
    memcpy(inner, text + 1, n - 2);
    inner[n - 2] = 0;
    xc_trim(inner);
    return xv_register(inner, reg);
}

/* A name, or the location counter: not a plain number. */
static bool xv_symbolic(const char *t)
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

/* gas' location counter '.' (alone, not part of a name or number) becomes '$'. */
static void xv_dot(char *t)
{
    char *p;
    for (p = t; *p; ++p) {
        if (*p != '.') continue;
        if (p > t && (isalnum((unsigned char)p[-1]) || p[-1] == '_' || p[-1] == '.' || p[-1] == '$')) continue;
        if (isalnum((unsigned char)p[1]) || p[1] == '_' || p[1] == '.') continue;
        *p = '$';
    }
}

static int xv_eval(xc_context *ctx, char *text, uint64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    xc_trim(text);
    if (!*text) return xc_error(ctx, "VAX: missing expression");
    xv_dot(text);
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, value)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    *unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    return 1;
}

static int xv_put(xc_context *ctx, xv_encoding *e, uint64_t value, size_t n)
{
    size_t i;
    if (e->size + n > sizeof(e->bytes)) return xc_error(ctx, "VAX instruction too long");
    for (i = 0; i < n; ++i) e->bytes[e->size++] = (uint8_t)(i < 8 ? value >> (8 * i) : ((int64_t)value < 0 ? 0xFFu : 0u));
    return 1;
}

static bool xv_fits_signed(int64_t v, size_t n)
{
    return n >= 8 || (v >= -(INT64_C(1) << (8 * n - 1)) && v < (INT64_C(1) << (8 * n - 1)));
}

/* A value for n bytes: signed or unsigned range. */
static bool xv_fits(uint64_t v, size_t n)
{
    if (n >= 8) return true;
    return v < (UINT64_C(1) << (8 * n)) || xv_fits_signed((int64_t)v, n);
}

/* "0x" followed by hexadecimal digits only: the digits (count, text) */
static size_t xv_hex_digits(const char *t, const char **digits)
{
    size_t n = 0;
    if (t[0] != '0' || (t[1] != 'x' && t[1] != 'X')) return 0;
    t += 2;
    while (isxdigit((unsigned char)t[n])) ++n;
    if (t[n]) return 0;
    *digits = t;
    return n;
}

static int xv_digit(char c)
{
    return c <= '9' ? c - '0' : (tolower((unsigned char)c) - 'a' + 10);
}

/* Size prefix letter of "B^"/"W`"...: the letter (upper case), 0 when none; advances *t */
static char xv_size_prefix(char **t)
{
    char c = (char)toupper((unsigned char)(*t)[0]);
    if ((c == 'B' || c == 'W' || c == 'L' || c == 'S' || c == 'I') && ((*t)[1] == '^' || (*t)[1] == '`')) {
        *t += 2;
        return c;
    }
    return 0;
}

static size_t xv_disp_size(char prefix)
{
    return prefix == 'B' ? 1u : prefix == 'W' ? 2u : prefix == 'L' ? 4u : 0u;
}

/* Literal or immediate "$X" (X after the '$'). */
static int xv_immediate(xc_context *ctx, xv_encoding *e, char *t, char prefix, const cdisasm_vax_operand *slot)
{
    const char *digits = NULL;
    size_t nd = xv_hex_digits(t, &digits), size = slot->size, i;
    bool symbolic = xv_symbolic(t), unresolved = false;
    uint64_t v = 0;
    if (prefix && prefix != 'S' && prefix != 'I') return xc_error(ctx, "VAX: %c^ does not apply to an immediate", prefix);
    if (nd > 16) {
        /* wide immediate (octaword, H_floating): the digits as bytes */
        if (prefix == 'S' || nd > 2 * size) return xc_error(ctx, "VAX: immediate wider than the operand (%u bytes)", (unsigned)size);
        if (!xv_put(ctx, e, 0x8F, 1)) return 0;
        for (i = 0; i < size; ++i) {
            size_t lo = 2 * i, hi = 2 * i + 1;
            int b = 0;
            if (lo < nd) b |= xv_digit(digits[nd - 1 - lo]);
            if (hi < nd) b |= xv_digit(digits[nd - 1 - hi]) << 4;
            if (!xv_put(ctx, e, (uint64_t)b, 1)) return 0;
        }
        return 1;
    }
    if (!xv_eval(ctx, t, &v, &unresolved)) return 0;
    if (unresolved) e->unresolved = true;
    if (prefix == 'S' || (prefix != 'I' && !symbolic && !unresolved && v <= 63 &&
                          !(nd == 2 * size && (size > 1 || digits[0] == '0')))) {
        if (unresolved || symbolic) {
            if (!unresolved && v > 63) return xc_error(ctx, "VAX: short literal out of range (0-63)");
        } else if (v > 63) {
            return xc_error(ctx, "VAX: short literal out of range (0-63)");
        }
        return xv_put(ctx, e, v & 0x3Fu, 1);
    }
    if (!unresolved && !xv_fits(v, size)) return xc_error(ctx, "VAX: immediate out of range for a %u-byte operand", (unsigned)size);
    if (!xv_put(ctx, e, 0x8F, 1)) return 0;
    if (size > 8 && nd) {
        /* a plain hexadecimal number is positive: zero-extended, as gas does ("$0x8000000000000000") */
        return xv_put(ctx, e, v, 8) && xv_put(ctx, e, 0, size - 8);
    }
    return xv_put(ctx, e, v, size);
}

/* Displacement of the shortest size (or the given one) for value v; PC-relative when pc_target. */
static int xv_displacement(xc_context *ctx, xv_encoding *e, uint8_t reg, bool deferred, char prefix, uint64_t v, bool unresolved, bool pc_target)
{
    static const size_t sizes[3] = {1, 2, 4};
    size_t want = xv_disp_size(prefix), k;
    if (prefix && !want) return xc_error(ctx, "VAX: %c^ does not apply to a displacement", prefix);
    if (pc_target && !unresolved && !xv_fits(v, 4)) return xc_error(ctx, "VAX: PC-relative target out of range (32-bit address)");
    for (k = 0; k < 3; ++k) {
        size_t n = sizes[k];
        int64_t d;
        uint32_t mode = (n == 1 ? 0xA : n == 2 ? 0xC : 0xE) + (deferred ? 1u : 0u);
        if (want && n != want) continue;
        /* displacements are 32-bit: 0xfffffff0 is -16 */
        if (pc_target) d = (int64_t)(int32_t)(uint32_t)(v - (ctx->pc + e->size + 1 + n));
        else d = v <= 0xFFFFFFFFu ? (int64_t)(int32_t)(uint32_t)v : (int64_t)v;
        if (unresolved) {
            if (!want && n != 4) continue;
            d = 0;
        } else if (!xv_fits_signed(d, n)) {
            if (want) return xc_error(ctx, "VAX: displacement does not fit in %u bytes", (unsigned)n);
            continue;
        }
        if (!xv_put(ctx, e, mode << 4 | reg, 1)) return 0;
        return xv_put(ctx, e, (uint64_t)d, n);
    }
    return xc_error(ctx, "VAX: displacement out of range");
}

/* One operand specifier (or branch displacement) into e. */
static int xv_operand(xc_context *ctx, xv_encoding *e, const char *source, const cdisasm_vax_operand *slot)
{
    char buffer[XV_TEXT], *t = buffer;
    size_t n;
    int index = -1;
    bool deferred = false;
    char prefix;
    uint8_t reg;
    xv_copy(buffer, sizeof(buffer), source);
    xc_trim(t);
    n = strlen(t);
    if (!n) return xc_error(ctx, "empty VAX operand");
    /* objdump's floating-point tag */
    if (n > 10 && !strcmp(t + n - 7, "-float]")) {
        char *open = strrchr(t, '[');
        static const char tags[10] = {0, 0, 0, 0, 0, 0, 'f', 'd', 'g', 'h'};
        if (!open || open + 9 != t + n || (slot->type < 10 && tolower((unsigned char)open[1]) != tags[slot->type]))
            return xc_error(ctx, "VAX: '%s' does not match the operand's data type", open ? open : t);
        *open = 0;
        xc_trim(t);
        n = strlen(t);
    }
    if (slot->access == CDISASM_VAX_ACCESS_BRANCH) {
        uint64_t v = 0;
        bool unresolved = false;
        size_t size = slot->type == CDISASM_VAX_TYPE_BYTE ? 1u : 2u;
        int64_t d;
        if (!xv_eval(ctx, t, &v, &unresolved)) return 0;
        if (!unresolved && !xv_fits(v, 4)) return xc_error(ctx, "VAX: branch target out of range (32-bit address)");
        d = (int64_t)(int32_t)(uint32_t)(v - (ctx->pc + e->size + size));
        if (unresolved) {
            e->unresolved = true;
            d = 0;
        } else if (!xv_fits_signed(d, size)) {
            if (ctx->final) return xc_error(ctx, "VAX: branch target out of range (%s displacement)", size == 1 ? "byte" : "word");
            d = 0;
        }
        return xv_put(ctx, e, (uint64_t)d, size);
    }
    /* index suffix */
    if (t[n - 1] == ']') {
        char *open = strrchr(t, '[');
        uint8_t x;
        if (!open) return xc_error(ctx, "VAX: unbalanced '['");
        t[n - 1] = 0;
        if (!xv_register(xc_trim(open + 1), &x)) return xc_error(ctx, "VAX: invalid index register in '%s'", source);
        *open = 0;
        xc_trim(t);
        n = strlen(t);
        if (!n) return xc_error(ctx, "VAX: index mode needs a base operand");
        index = x;
        if (!strcmp(t, "[invalid base]")) return xv_put(ctx, e, 0x40u | x, 1);
        if (!xv_put(ctx, e, 0x40u | x, 1)) return 0;
    }
    if (xv_register(t, &reg)) return index >= 0 ? xc_error(ctx, "VAX: index mode on a register") : xv_put(ctx, e, 0x50u | reg, 1);
    if (t[0] == '-' && xv_paren_register(t + 1, n - 1, &reg)) return xv_put(ctx, e, 0x70u | reg, 1);
    if (xv_paren_register(t, n, &reg)) return xv_put(ctx, e, 0x60u | reg, 1);
    if (n > 1 && t[n - 1] == '+' && xv_paren_register(t, n - 1, &reg)) return xv_put(ctx, e, 0x80u | reg, 1);
    if (t[0] == '*' || t[0] == '@') {
        deferred = true;
        ++t;
        while (isspace((unsigned char)*t)) ++t;
        n = strlen(t);
        if (n > 1 && t[n - 1] == '+' && xv_paren_register(t, n - 1, &reg)) return xv_put(ctx, e, 0x90u | reg, 1);
    }
    prefix = xv_size_prefix(&t);
    n = strlen(t);
    if (t[0] == '$' || t[0] == '#') {
        uint64_t v = 0;
        bool unresolved = false;
        if (!deferred) {
            if (index >= 0 && (prefix == 'S' || prefix == 'I')) return xc_error(ctx, "VAX: index mode on a literal or immediate");
            return xv_immediate(ctx, e, t + 1, prefix, slot);
        }
        /* *$X, @#X: absolute */
        if (prefix) return xc_error(ctx, "VAX: size prefix on an absolute address");
        if (!xv_eval(ctx, t + 1, &v, &unresolved)) return 0;
        if (unresolved) e->unresolved = true;
        if (!unresolved && !xv_fits(v, 4)) return xc_error(ctx, "VAX: absolute address out of range");
        if (!xv_put(ctx, e, 0x9F, 1)) return 0;
        return xv_put(ctx, e, v, 4);
    }
    if (prefix == 'S' || prefix == 'I') return xc_error(ctx, "VAX: %c^ applies to '$' operands", prefix);
    if (t[n - 1] == ')') {
        /* d(rN): the last parenthesis group, when it names a register */
        char *open = strrchr(t, '(');
        if (open && open != t && xv_paren_register(open, strlen(open), &reg)) {
            uint64_t v = 0;
            bool unresolved = false;
            *open = 0;
            if (!xv_eval(ctx, t, &v, &unresolved)) return 0;
            if (unresolved) e->unresolved = true;
            return xv_displacement(ctx, e, reg, deferred, prefix, v, unresolved, false);
        }
    }
    {
        uint64_t v = 0;
        bool unresolved = false;
        if (!xv_eval(ctx, t, &v, &unresolved)) return 0;
        if (unresolved) e->unresolved = true;
        if (deferred && !prefix) {
            /* *X: absolute, as gas reads it */
            if (!unresolved && !xv_fits(v, 4)) return xc_error(ctx, "VAX: absolute address out of range");
            if (!xv_put(ctx, e, 0x9F, 1)) return 0;
            return xv_put(ctx, e, v, 4);
        }
        return xv_displacement(ctx, e, 15, deferred, prefix, v, unresolved, true);
    }
}

static int xv_find(const char *name)
{
    uint32_t i;
    const cdisasm_vax_form *forms = cdisasm_vax_forms();
    for (i = 0; i < cdisasm_vax_form_count(); ++i)
        if (!strcmp(cdisasm_vax_name(forms[i].name_id), name)) return (int)i;
    for (i = 0; i < cdisasm_vax_alias_count(); ++i)
        if (!strcmp(cdisasm_vax_name(cdisasm_vax_aliases()[i].name_id), name)) return cdisasm_vax_aliases()[i].form_id;
    return -1;
}

int xc_encode_vax(xc_context *ctx, const xc_instruction *instruction)
{
    char name[32];
    size_t i, n = strlen(instruction->mnemonic);
    int id;
    const cdisasm_vax_form *form;
    xv_encoding e;
    cdisasm_vax_instruction decoded;
    ctx->size = 0;
    if (n >= sizeof(name)) return xc_error(ctx, "unknown VAX mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    id = xv_find(name);
    if (id < 0) return xc_error(ctx, "unknown VAX mnemonic '%s'", instruction->mnemonic);
    form = &cdisasm_vax_forms()[id];
    if (instruction->count != form->operand_count)
        return xc_error(ctx, "%s: %u operand%s expected", name, (unsigned)form->operand_count, form->operand_count == 1 ? "" : "s");
    memset(&e, 0, sizeof(e));
    if (form->opcode > 0xFFu) e.bytes[e.size++] = (uint8_t)(form->opcode >> 8);
    e.bytes[e.size++] = (uint8_t)form->opcode;
    ctx->catalog_verified = true;
    for (i = 0; i < form->operand_count; ++i) {
        cdisasm_vax_operand slot;
        memset(&slot, 0, sizeof(slot));
        slot.access = (uint8_t)(form->operand[i] >> 4);
        slot.type = (uint8_t)(form->operand[i] & 15u);
        slot.size = (uint8_t)cdisasm_vax_type_size(slot.type);
        e.offset[i] = e.size;
        if (!xv_operand(ctx, &e, instruction->operands[i], &slot)) return 0;
    }
    /* every encoding must decode again as the same form, operand by operand; the
     * decoder looks at one byte after "[invalid base][rX]" as the last operand
     * (objdump's text: index mode whose base would be the next byte), so a
     * register specifier follows the encoding there */
    if (e.size >= sizeof(e.bytes)) return xc_error(ctx, "VAX instruction too long");
    e.bytes[e.size] = 0x50;
    if (cdisasm_vax_decode(ctx->processor, 0, e.bytes, e.size + 1, ctx->pc, NULL, &decoded) != e.size || decoded.form_id != (uint16_t)id) {
        if (e.unresolved && !ctx->final) return xc_append(ctx, e.bytes, e.size);
        return xc_error(ctx, "%s: operands do not form a valid VAX encoding", name);
    }
    for (i = 0; i < form->operand_count; ++i)
        if (decoded.operand[i].offset != e.offset[i])
            return xc_error(ctx, "%s: operand %u is read as part of another operand (index mode on this base)", name, (unsigned)(i + 1));
    return xc_append(ctx, e.bytes, e.size);
}

int xc_vax_processor_valid(xc_context *ctx)
{
    if (!cdisasm_vax_cpu_name(ctx->processor)) return xc_error(ctx, "unknown VAX processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_vax(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "VAX support is disabled in this xxasm build");
}

int xc_vax_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "VAX support is disabled in this xxasm build");
}

#endif
