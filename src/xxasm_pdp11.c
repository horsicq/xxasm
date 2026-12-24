/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* DEC PDP-11 encoder.
 *
 * No catalog of its own: the mnemonic selects a form of cdisasm's PDP-11
 * table (cdisasm_pdp11_forms(), plus the other names GNU as accepts), each
 * operand text becomes the form's field (and extension word), and the
 * encoding is accepted only when cdisasm decodes the words again as the
 * same form for the selected CPU (so an instruction outside the CPU's
 * extensions is an error).
 *
 * Two dialects (processor mode, or `.pdp11syntax gas|objdump`):
 *   mode 0, gas (default): GNU as syntax and numbers: 0x hexadecimal, a
 *     leading 0 octal ("$0377", "-02(r1)"), else decimal; '.' is the
 *     address of the instruction;
 *   mode 1, objdump: what cdisasm and objdump print: plain numbers are
 *     octal ("$1234", "sys 377"), and "$0x..." / "*$0x..." are PC-relative
 *     operands to that address (objdump's text for X(pc) / *X(pc)).
 * Operands (both):
 *   rN sp pc                register          (rN) @rN *rN    deferred
 *   (rN)+  -(rN)            autoincrement, autodecrement
 *   @(rN)+  *-(rN) ...      deferred forms ('@' or '*')
 *   X(rN)  *X(rN)  @X(rN)   index (deferred)
 *   $X  #X                  immediate (pc)+   *$X  @$X  @#X   absolute @(pc)+
 *   X  *X  @X               PC-relative to the address X (deferred)
 *   frN acN                 FP11 registers (fr0-fr3 as accumulators)
 * Branch and SOB operands are target addresses. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_PDP11

#include <cdisasm/cdisasm_pdp11.h>

#define XP_TEXT 256
#define XP_MODE_GAS 0u
#define XP_MODE_OBJDUMP 1u

/* other names GNU as 2.47 accepts (probed): DEC's double-precision and
 * conversion names of the FP11 instructions, TRAP, BHIS, BLO */
static const struct {
    const char *alias;
    const char *name;
} xp_aliases[] = {
    {"trap", "sys"},    {"bhis", "bcc"},    {"blo", "bcs"},     {"clrd", "clrf"},   {"tstd", "tstf"},   {"absd", "absf"},   {"negd", "negf"},
    {"muld", "mulf"},   {"modd", "modf"},   {"addd", "addf"},   {"ldd", "ldf"},     {"subd", "subf"},   {"cmpd", "cmpf"},   {"std", "stf"},
    {"divd", "divf"},   {"ldcdf", "ldcff"}, {"ldcfd", "ldcff"}, {"stcfd", "stcff"}, {"stcdf", "stcff"}, {"ldcid", "ldcif"}, {"ldclf", "ldcif"},
    {"ldcld", "ldcif"}, {"stcdi", "stcfi"}, {"stcfl", "stcfi"}, {"stcdl", "stcfi"},
};

typedef struct xp_encoding {
    uint16_t word[3];
    unsigned words;
    bool unresolved;
} xp_encoding;

static void xp_copy(char *out, size_t capacity, const char *text)
{
    size_t n = strlen(text);
    if (n >= capacity) n = capacity - 1;
    memcpy(out, text, n);
    out[n] = 0;
}

static bool xp_name_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '.' || c == '$';
}

/* r0-r7, sp, pc: 0-7; -1 when not a register */
static int xp_register(const char *text)
{
    char lower[8];
    size_t i;
    for (i = 0; text[i] && i + 1 < sizeof(lower); ++i) lower[i] = (char)tolower((unsigned char)text[i]);
    if (text[i]) return -1;
    lower[i] = 0;
    if (!strcmp(lower, "sp")) return 6;
    if (!strcmp(lower, "pc")) return 7;
    if (lower[0] == 'r' && lower[1] >= '0' && lower[1] <= '7' && !lower[2]) return lower[1] - '0';
    return -1;
}

/* fr0-fr7, ac0-ac7 */
static int xp_float_register(const char *text)
{
    char a = (char)tolower((unsigned char)text[0]), b = text[0] ? (char)tolower((unsigned char)text[1]) : 0;
    if (((a == 'f' && b == 'r') || (a == 'a' && b == 'c')) && text[2] >= '0' && text[2] <= '7' && !text[3]) return text[2] - '0';
    return -1;
}

/* "(reg)" of n bytes -> register, -1 */
static int xp_paren_register(const char *text, size_t n)
{
    char inner[16];
    if (n < 3 || text[0] != '(' || text[n - 1] != ')' || n - 2 >= sizeof(inner)) return -1;
    memcpy(inner, text + 1, n - 2);
    inner[n - 2] = 0;
    return xp_register(xc_trim(inner));
}

/* The dialect's numbers in xxasm's syntax ("0o" octal), '.' (alone) as '$'. */
static int xp_rewrite(xc_context *ctx, const char *in, char *out, size_t capacity)
{
    size_t o = 0;
    const char *p = in;
    while (*p) {
        if (isdigit((unsigned char)*p) && (p == in || !xp_name_char(p[-1]))) {
            const char *s = p;
            size_t n;
            bool octal = false;
            while (isalnum((unsigned char)*p) || *p == '_') ++p;
            n = (size_t)(p - s);
            if (n >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X' || s[1] == 'b' || s[1] == 'B')) octal = false;
            else if (ctx->mode == XP_MODE_OBJDUMP) octal = true;
            else if (n >= 2 && s[0] == '0') {
                octal = true;
                ++s, --n;
            }
            if (o + n + 3 >= capacity) return xc_error(ctx, "PDP-11: expression too long");
            if (octal) out[o++] = '0', out[o++] = 'o';
            memcpy(out + o, s, n);
            o += n;
            continue;
        }
        if (o + 2 >= capacity) return xc_error(ctx, "PDP-11: expression too long");
        if (*p == '.' && (p == in || !xp_name_char(p[-1])) && !xp_name_char(p[1])) out[o++] = '$';
        else out[o++] = *p;
        ++p;
    }
    out[o] = 0;
    return 1;
}

static int xp_eval(xc_context *ctx, xp_encoding *e, const char *source, uint64_t *value)
{
    char text[XP_TEXT * 2], copy[XP_TEXT];
    bool saved = ctx->unresolved;
    xp_copy(copy, sizeof(copy), source);
    xc_trim(copy);
    if (!*copy) return xc_error(ctx, "PDP-11: missing expression");
    if (!xp_rewrite(ctx, copy, text, sizeof(text))) return 0;
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, value)) {
        ctx->unresolved = saved || ctx->unresolved;
        return 0;
    }
    if (ctx->unresolved) {
        e->unresolved = true;
        *value = 0;
    }
    ctx->unresolved = saved || ctx->unresolved;
    return 1;
}

/* a 16-bit word: -0x8000 ... 0xFFFF */
static int xp_word_value(xc_context *ctx, uint64_t v, uint16_t *word)
{
    if (v > 0xFFFFu && ((int64_t)v >= 0 || (int64_t)v < -0x8000)) return xc_error(ctx, "PDP-11: value out of range for a 16-bit word");
    *word = (uint16_t)v;
    return 1;
}

static int xp_extension(xc_context *ctx, xp_encoding *e, uint16_t value)
{
    if (e->words >= 3) return xc_error(ctx, "PDP-11: too many extension words");
    e->word[e->words++] = value;
    return 1;
}

/* PC-relative to target: the displacement from the end of this extension word */
static int xp_relative(xc_context *ctx, xp_encoding *e, uint64_t target, bool unresolved)
{
    int64_t d = (int64_t)(int32_t)(uint32_t)(target - (ctx->pc + 2u * (e->words + 1u)));
    if (unresolved) d = 0;
    else if (target > 0xFFFFFFFFu && ((int64_t)target >= 0 || (int64_t)target < -(int64_t)0x80000000)) return xc_error(ctx, "PDP-11: PC-relative target out of range");
    else if (d < -0x8000 || d > 0xFFFF) return xc_error(ctx, "PDP-11: PC-relative target out of range");
    return xp_extension(ctx, e, (uint16_t)d);
}

/* A general operand (6-bit mode/register field and extension word); float: mode 0 is an FP11 register. */
static int xp_general(xc_context *ctx, xp_encoding *e, const char *source, bool is_float, uint32_t *field)
{
    char buffer[XP_TEXT], *t = buffer;
    size_t n;
    int reg;
    bool deferred = false;
    xp_copy(buffer, sizeof(buffer), source);
    t = xc_trim(t);
    if (!*t) return xc_error(ctx, "empty PDP-11 operand");
    if ((reg = xp_float_register(t)) >= 0) {
        if (!is_float) return xc_error(ctx, "PDP-11: FP11 register '%s' not legal here", t);
        *field = (uint32_t)reg;
        return 1;
    }
    if (t[0] == '@' || t[0] == '*') {
        deferred = true;
        t = xc_trim(t + 1);
    }
    n = strlen(t);
    if ((reg = xp_register(t)) >= 0) {
        if (is_float && !deferred) return xc_error(ctx, "PDP-11: general register not legal as a float operand");
        *field = (deferred ? 010u : 0u) | (uint32_t)reg;
        return 1;
    }
    if ((reg = xp_paren_register(t, n)) >= 0) {
        if (!deferred) {
            *field = 010u | (uint32_t)reg;
            return 1;
        }
        *field = 070u | (uint32_t)reg; /* @(R): @0(R) */
        return xp_extension(ctx, e, 0);
    }
    if (n > 1 && t[n - 1] == '+' && (reg = xp_paren_register(t, n - 1)) >= 0) {
        *field = (deferred ? 030u : 020u) | (uint32_t)reg;
        return 1;
    }
    if (t[0] == '-' && (reg = xp_paren_register(t + 1, n - 1)) >= 0) {
        *field = (deferred ? 050u : 040u) | (uint32_t)reg;
        return 1;
    }
    if (t[0] == '$' || t[0] == '#') {
        uint64_t v = 0;
        uint16_t w = 0;
        bool before = e->unresolved;
        const char *x = xc_trim(t + 1);
        if (ctx->mode == XP_MODE_OBJDUMP && x[0] == '0' && (x[1] == 'x' || x[1] == 'X')) {
            /* objdump: X(pc) / *X(pc) printed as the target */
            if (!xp_eval(ctx, e, x, &v)) return 0;
            *field = deferred ? 077u : 067u;
            return xp_relative(ctx, e, v, e->unresolved && !before);
        }
        if (!xp_eval(ctx, e, x, &v) || !xp_word_value(ctx, v, &w)) return 0;
        *field = deferred ? 037u : 027u;
        return xp_extension(ctx, e, w);
    }
    if (t[n - 1] == ')') {
        char *open = strrchr(t, '(');
        if (open && open != t && (reg = xp_paren_register(open, strlen(open))) >= 0) {
            uint64_t v = 0;
            uint16_t w = 0;
            *open = 0;
            if (!xp_eval(ctx, e, t, &v) || !xp_word_value(ctx, v, &w)) return 0;
            *field = (deferred ? 070u : 060u) | (uint32_t)reg;
            return xp_extension(ctx, e, w);
        }
    }
    {
        uint64_t v = 0;
        bool before = e->unresolved;
        if (!xp_eval(ctx, e, t, &v)) return 0;
        *field = deferred ? 077u : 067u;
        return xp_relative(ctx, e, v, e->unresolved && !before);
    }
}

static int xp_find(const char *name)
{
    uint32_t i;
    const cdisasm_pdp11_form *forms = cdisasm_pdp11_forms();
    for (i = 0; i < sizeof(xp_aliases) / sizeof(xp_aliases[0]); ++i)
        if (!strcmp(xp_aliases[i].alias, name)) {
            name = xp_aliases[i].name;
            break;
        }
    for (i = 0; i < cdisasm_pdp11_form_count(); ++i)
        if (!strcmp(cdisasm_pdp11_name(forms[i].name_id), name)) return (int)i;
    return -1;
}

static int xp_syntax(xc_context *ctx, const xc_instruction *instruction)
{
    char option[16];
    if (instruction->count != 1) return xc_error(ctx, ".pdp11syntax requires gas or objdump");
    xp_copy(option, sizeof(option), instruction->operands[0]);
    xc_trim(option);
    if (xc_equal(option, "gas")) ctx->mode = XP_MODE_GAS;
    else if (xc_equal(option, "objdump")) ctx->mode = XP_MODE_OBJDUMP;
    else return xc_error(ctx, ".pdp11syntax requires gas or objdump");
    return 1;
}

int xc_encode_pdp11(xc_context *ctx, const xc_instruction *instruction)
{
    char name[32];
    size_t i, n = strlen(instruction->mnemonic);
    int id;
    const cdisasm_pdp11_form *form;
    xp_encoding e;
    uint32_t word;
    cdisasm_pdp11_instruction decoded;
    uint8_t bytes[6];
    ctx->size = 0;
    if (n >= sizeof(name)) return xc_error(ctx, "unknown PDP-11 mnemonic '%s'", instruction->mnemonic);
    for (i = 0; i <= n; ++i) name[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    if (!strcmp(name, ".pdp11syntax")) return xp_syntax(ctx, instruction);
    id = xp_find(name);
    if (id < 0) return xc_error(ctx, "unknown PDP-11 mnemonic '%s'", instruction->mnemonic);
    form = &cdisasm_pdp11_forms()[id];
    if (instruction->count != form->operand_count)
        return xc_error(ctx, "%s: %u operand%s expected", name, (unsigned)form->operand_count, form->operand_count == 1 ? "" : "s");
    memset(&e, 0, sizeof(e));
    e.words = 1;
    word = form->match;
    ctx->catalog_verified = true;
    for (i = 0; i < form->operand_count; ++i) {
        const char *text = instruction->operands[i];
        uint32_t kind = form->kind[i], field = 0;
        char buffer[XP_TEXT];
        int reg;
        uint64_t v = 0;
        bool before = e.unresolved;
        xp_copy(buffer, sizeof(buffer), text);
        xc_trim(buffer);
        switch (kind) {
            case CDISASM_PDP11_KIND_SRC:
            case CDISASM_PDP11_KIND_DST:
            case CDISASM_PDP11_KIND_JUMP:
            case CDISASM_PDP11_KIND_FLOAT:
                if (!xp_general(ctx, &e, buffer, kind == CDISASM_PDP11_KIND_FLOAT, &field)) return 0;
                word |= kind == CDISASM_PDP11_KIND_SRC ? field << 6 : field;
                break;
            case CDISASM_PDP11_KIND_FAC:
                reg = xp_float_register(buffer);
                if (reg < 0 || reg > 3) return xc_error(ctx, "%s: FP11 accumulator fr0-fr3 expected, not '%s'", name, buffer);
                word |= (uint32_t)reg << 6;
                break;
            case CDISASM_PDP11_KIND_REG:
            case CDISASM_PDP11_KIND_REGLOW:
                reg = xp_register(buffer);
                if (reg < 0) return xc_error(ctx, "%s: register expected, not '%s'", name, buffer);
                word |= kind == CDISASM_PDP11_KIND_REG ? (uint32_t)reg << 6 : (uint32_t)reg;
                break;
            case CDISASM_PDP11_KIND_BRANCH:
            case CDISASM_PDP11_KIND_SOB: {
                int64_t d;
                if (!xp_eval(ctx, &e, buffer, &v)) return 0;
                d = (int64_t)(int32_t)(uint32_t)(v - (ctx->pc + 2u));
                if (kind == CDISASM_PDP11_KIND_SOB) d = -d;
                if (e.unresolved && !before) d = 0;
                else if (v > 0xFFFFFFFFu && ((int64_t)v >= 0 || (int64_t)v < -(int64_t)0x80000000)) d = 1; /* beyond 32 bits: out of range, not wrapped */
                if ((d & 1) || (kind == CDISASM_PDP11_KIND_BRANCH ? (d < -256 || d > 254) : (d < 0 || d > 126))) {
                    if (ctx->final) return xc_error(ctx, "%s: branch target out of range", name);
                    d = 0;
                }
                word |= kind == CDISASM_PDP11_KIND_BRANCH ? (uint32_t)(d / 2) & 0xFFu : (uint32_t)(d / 2);
                break;
            }
            case CDISASM_PDP11_KIND_NUMBER:
                if (buffer[0] == '$' || buffer[0] == '#') memmove(buffer, buffer + 1, strlen(buffer));
                if (!xp_eval(ctx, &e, buffer, &v)) return 0;
                if (v > form->number_mask) return xc_error(ctx, "%s: number out of range (0-0%o)", name, (unsigned)form->number_mask);
                word |= (uint32_t)v;
                break;
            default: return xc_error(ctx, "%s: unsupported operand", name);
        }
    }
    e.word[0] = (uint16_t)word;
    for (i = 0; i < e.words; ++i) bytes[2 * i] = (uint8_t)e.word[i], bytes[2 * i + 1] = (uint8_t)(e.word[i] >> 8);
    if (cdisasm_pdp11_decode(ctx->processor, 0, bytes, 2u * e.words, ctx->pc, NULL, &decoded) != 2u * e.words || decoded.form_id != (uint16_t)id) {
        if (cdisasm_pdp11_decode(CDISASM_PDP11_CPU_PDP11, 0, bytes, 2u * e.words, ctx->pc, NULL, &decoded) == 2u * e.words)
            return xc_error(ctx, "%s is not available on the PDP-11 CPU %s", name, cdisasm_pdp11_cpu_name(ctx->processor));
        return xc_error(ctx, "%s: operands do not form a valid PDP-11 encoding", name);
    }
    return xc_append(ctx, bytes, 2u * e.words);
}

int xc_pdp11_processor_valid(xc_context *ctx)
{
    if (!cdisasm_pdp11_cpu_name(ctx->processor)) return xc_error(ctx, "unknown PDP-11 processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode > XP_MODE_OBJDUMP) return xc_error(ctx, "PDP-11 mode is 0 (gas syntax) or 1 (objdump syntax)");
    return 1;
}

#else

int xc_encode_pdp11(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "PDP-11 support is disabled in this xxasm build");
}

int xc_pdp11_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "PDP-11 support is disabled in this xxasm build");
}

#endif
