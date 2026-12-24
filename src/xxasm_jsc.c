/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. JavaScriptCore bytecode assembler (processor "jsc", mode 2.48). The
 * opcode list, operand names and kinds come from xxbyte's tables
 * (xxbyte_jsc_opcode_from_name), and every instruction is checked by
 * decoding it again with xxbyte.
 *
 * Syntax: what xxbyte prints, one instruction per line:
 *   MNEMONIC[.wide16|.wide32] [name:]value, [name:]value, ...
 * The operands are positional and all of them are required, the
 * metadataID last; a "name:" prefix is optional and, when present, must be
 * the operand's name. A mnemonic without a width suffix takes the
 * narrowest width that holds every operand; .wide16 and .wide32 force the
 * width. "op_" before the mnemonic is accepted.
 *   registers  loc<n>, this, arg<n>, const<n>, callerFrame, returnPC,
 *              codeBlock, callee, argumentCountIncludingThis
 *   jumps      N (a signed offset from the instruction; 0 is the
 *              out-of-line marker), N(->T) as xxbyte prints it (T must be
 *              the instruction's address + N; for N = 0 T is not checked),
 *              or ->EXPR, a target address or label (the offset may not be
 *              0)
 *   int        signed decimal or 0x hexadecimal
 *   unsigned   decimal or 0x hexadecimal (every unsigned type, indexes and
 *              the metadataID)
 *   bool       true, false or a number
 */
#include "xxasm_internal.h"
#if XXASM_USE_JSC
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_jsc.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define JSC_FIRST_CONSTANT XXBYTE_JSC_FIRST_CONSTANT_REGISTER
#define JSC_MAX_SLOTS 16u

static const char *const jsc_header[5] = {"callerFrame", "returnPC", "codeBlock", "callee", "argumentCountIncludingThis"};

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

/* Decimal or 0x hexadecimal, optional '-' when allow_sign; the whole of s. */
static int parse_int(const char *s, int allow_sign, int64_t lo, int64_t hi, int64_t *out)
{
    int neg = 0, digits = 0;
    uint64_t v = 0, limit;
    s = skip_ws(s);
    if (*s == '-' || *s == '+') {
        if (!allow_sign && *s == '-') return 0;
        neg = *s == '-';
        ++s;
    }
    limit = neg ? (uint64_t)(-(lo + 1)) + 1u : (uint64_t)hi;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        while (isxdigit((unsigned char)*s)) {
            unsigned d = isdigit((unsigned char)*s) ? (unsigned)(*s - '0') : (unsigned)(tolower((unsigned char)*s) - 'a' + 10);
            if (d > limit || v > (limit - d) / 16u) return 0;
            v = v * 16u + d;
            ++s;
            ++digits;
        }
    } else {
        while (isdigit((unsigned char)*s)) {
            unsigned d = (unsigned)(*s - '0');
            if (d > limit || v > (limit - d) / 10u) return 0;
            v = v * 10u + d;
            ++s;
            ++digits;
        }
    }
    s = skip_ws(s);
    if (!digits || *s) return 0;
    *out = neg ? (int64_t)(0u - v) : (int64_t)v;
    return 1;
}

static int parse_suffix_number(const char *s, const char *prefix, uint64_t max, uint64_t *out)
{
    size_t n = strlen(prefix);
    uint64_t v = 0;
    if (strncmp(s, prefix, n) != 0 || !isdigit((unsigned char)s[n])) return 0;
    s += n;
    if (s[0] == '0' && s[1]) return 0;
    for (; *s; ++s) {
        if (!isdigit((unsigned char)*s)) return 0;
        v = v * 10u + (uint64_t)(*s - '0');
        if (v > max) return 0;
    }
    *out = v;
    return 1;
}

/* Register offset of a register name. */
static int parse_register(const char *s, int64_t *offset)
{
    uint64_t n;
    size_t i;
    for (i = 0; i < 5; ++i)
        if (!strcmp(s, jsc_header[i])) {
            *offset = (int64_t)i;
            return 1;
        }
    if (!strcmp(s, "this")) {
        *offset = XXBYTE_JSC_THIS_REGISTER;
        return 1;
    }
    if (parse_suffix_number(s, "loc", (uint64_t)INT32_MAX, &n)) {
        *offset = -1 - (int64_t)n;
        return 1;
    }
    if (parse_suffix_number(s, "arg", (uint64_t)(JSC_FIRST_CONSTANT - 1 - XXBYTE_JSC_THIS_REGISTER), &n) && n > 0) {
        *offset = XXBYTE_JSC_THIS_REGISTER + (int64_t)n;
        return 1;
    }
    if (parse_suffix_number(s, "const", (uint64_t)(INT32_MAX - JSC_FIRST_CONSTANT), &n)) {
        *offset = JSC_FIRST_CONSTANT + (int64_t)n;
        return 1;
    }
    return 0;
}

/* Encoded slot of a register offset in width w (1, 2, 4), or 0 if it does not fit. */
static int register_slot(int64_t offset, unsigned w, int64_t *slot)
{
    if (w == 4) {
        if (offset < INT32_MIN || offset > INT32_MAX) return 0;
        *slot = offset;
        return 1;
    }
    {
        int64_t first = w == 1 ? 16 : 64, lo = w == 1 ? -128 : -32768, hi = w == 1 ? 127 : 32767;
        if (offset >= JSC_FIRST_CONSTANT) {
            int64_t v = first + (offset - JSC_FIRST_CONSTANT);
            if (v > hi) return 0;
            *slot = v;
            return 1;
        }
        if (offset < lo || offset >= first) return 0;
        *slot = offset;
        return 1;
    }
}

typedef struct jsc_value {
    int kind;
    int64_t value;  /* register offset, jump offset or number */
} jsc_value;

static int slot_fits(const jsc_value *v, unsigned w, int64_t *slot)
{
    int64_t lo = w == 1 ? -128 : w == 2 ? -32768 : INT32_MIN, hi = w == 1 ? 127 : w == 2 ? 32767 : INT32_MAX;
    uint64_t umax = w == 1 ? 0xFFu : w == 2 ? 0xFFFFu : 0xFFFFFFFFu;
    switch (v->kind) {
        case XXBYTE_JSC_ARG_REGISTER: return register_slot(v->value, w, slot);
        case XXBYTE_JSC_ARG_LABEL:
        case XXBYTE_JSC_ARG_INT:
            if (v->value < lo || v->value > hi) return 0;
            *slot = v->value;
            return 1;
        default:
            if (v->value < 0 || (uint64_t)v->value > umax) return 0;
            *slot = v->value;
            return 1;
    }
}

static int parse_label(xc_context *ctx, const char *s, int64_t *rel)
{
    const char *arrow = strstr(s, "->");
    if (arrow == s) {
        uint64_t target = 0;
        bool saved = ctx->unresolved;
        ctx->unresolved = false;
        if (!xc_eval(ctx, s + 2, &target)) return 0;
        if (ctx->unresolved) {
            *rel = 1; /* placeholder until the label is known */
        } else {
            *rel = (int64_t)(target - ctx->pc);
            if (*rel == 0) return xc_error(ctx, "a jump offset of 0 is the out-of-line marker");
        }
        ctx->unresolved = saved || ctx->unresolved;
        return 1;
    }
    if (arrow) {
        char head[40];
        size_t n = (size_t)(arrow - s);
        const char *t = arrow + 2;
        size_t tl = strlen(t);
        int64_t target;
        if (n < 2 || s[n - 1] != '(' || tl == 0 || t[tl - 1] != ')') return xc_error(ctx, "invalid jump '%s'", s);
        --n;
        if (n >= sizeof(head)) return xc_error(ctx, "invalid jump '%s'", s);
        memcpy(head, s, n);
        head[n] = 0;
        if (!parse_int(head, 1, INT32_MIN, INT32_MAX, rel)) return xc_error(ctx, "invalid jump offset '%s'", head);
        {
            char tail[40];
            if (tl - 1 >= sizeof(tail)) return xc_error(ctx, "invalid jump target");
            memcpy(tail, t, tl - 1);
            tail[tl - 1] = 0;
            if (!parse_int(tail, 1, INT64_MIN + 1, INT64_MAX, &target)) return xc_error(ctx, "invalid jump target '%s'", tail);
        }
        if (*rel != 0 && (uint64_t)target != ctx->pc + (uint64_t)*rel) return xc_error(ctx, "jump target %lld is not the address + %lld", (long long)target, (long long)*rel);
        return 1;
    }
    if (!parse_int(s, 1, INT32_MIN, INT32_MAX, rel)) return xc_error(ctx, "invalid jump '%s'", s);
    return 1;
}

static int parse_operand(xc_context *ctx, const xxbyte_jsc_opcode_info *op, uint32_t index, char *text, jsc_value *v)
{
    const char *name = op->operand_names[index];
    char *s = xc_trim(text), *colon;
    size_t n = 0;
    while (isalnum((unsigned char)s[n]) || s[n] == '_') ++n;
    colon = s + n;
    if (n && *colon == ':') {
        if (strlen(name) != n || strncmp(s, name, n) != 0) return xc_error(ctx, "operand %u of %s is %s", (unsigned)index + 1, op->name, name);
        s = xc_trim(colon + 1);
    }
    v->kind = op->kinds[index];
    switch (v->kind) {
        case XXBYTE_JSC_ARG_REGISTER:
            if (!parse_register(s, &v->value)) return xc_error(ctx, "invalid register '%s' for %s", s, name);
            return 1;
        case XXBYTE_JSC_ARG_LABEL: return parse_label(ctx, s, &v->value);
        case XXBYTE_JSC_ARG_INT:
            if (!parse_int(s, 1, INT32_MIN, INT32_MAX, &v->value)) return xc_error(ctx, "invalid int '%s' for %s", s, name);
            return 1;
        case XXBYTE_JSC_ARG_BOOL:
            if (!strcmp(s, "true")) v->value = 1;
            else if (!strcmp(s, "false")) v->value = 0;
            else if (!parse_int(s, 0, 0, UINT32_MAX, &v->value)) return xc_error(ctx, "invalid bool '%s' for %s", s, name);
            return 1;
        default:
            if (!parse_int(s, 0, 0, UINT32_MAX, &v->value)) return xc_error(ctx, "invalid number '%s' for %s", s, name);
            return 1;
    }
}

static void put_slot(uint8_t *p, int64_t v, unsigned w)
{
    unsigned i;
    for (i = 0; i < w; ++i) p[i] = (uint8_t)((uint64_t)v >> (8u * i));
}

int xc_jsc_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid JSC mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_JSC, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid JSC mode");
}

int xc_encode_jsc(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu, i;
    const xxbyte_jsc_opcode_info *op, *w16, *w32;
    char base[64], *parts[JSC_MAX_SLOTS + 1];
    jsc_value values[JSC_MAX_SLOTS];
    int64_t slots[JSC_MAX_SLOTS];
    unsigned forced = 0, w, head;
    size_t n = strlen(name), total;
    int count;
    uint8_t *out;
    xxbyte_instruction insn;

    if (n >= sizeof(base)) return xc_error(ctx, "unknown JSC opcode '%s'", name);
    memcpy(base, name, n + 1);
    if (n > 7 && !strcmp(base + n - 7, ".wide16")) forced = 2, base[n - 7] = 0;
    else if (n > 7 && !strcmp(base + n - 7, ".wide32")) forced = 4, base[n - 7] = 0;
    op = xxbyte_jsc_opcode_from_name(mode, base);
    if (!op) return xc_error(ctx, "unknown JSC opcode '%s'", name);
    if (op->flags & XXBYTE_JSC_OPCODE_PREFIX) return xc_error(ctx, "%s is a prefix: write the width as .wide16 / .wide32 on the instruction", name);
    w16 = xxbyte_jsc_opcode_from_name(mode, "wide16");
    w32 = xxbyte_jsc_opcode_from_name(mode, "wide32");
    if (!w16 || !w32) return xc_error(ctx, "internal: no JSC wide prefixes");

    if (op->operand_count > JSC_MAX_SLOTS) return xc_error(ctx, "internal: %s has too many operands", op->name);
    count = *xc_trim(text) ? xc_split(text, parts, JSC_MAX_SLOTS + 1) : 0;
    if (count < 0) return xc_error(ctx, "invalid operands");
    if ((uint32_t)count != op->operand_count)
        return xc_error(ctx, "%s takes %u operands (%s%s)", op->name, (unsigned)op->operand_count, op->operand_count ? op->operand_names[0] : "none",
                        op->operand_count > 1 ? ", ..." : "");
    for (i = 0; i < op->operand_count; ++i)
        if (!parse_operand(ctx, op, i, parts[i], &values[i])) return 0;

    for (w = forced ? forced : 1u; w <= 4u; w *= 2u) {
        for (i = 0; i < op->operand_count; ++i)
            if (!slot_fits(&values[i], w, &slots[i])) break;
        if (i == op->operand_count) break;
        if (forced) return xc_error(ctx, "operand %s does not fit %s", op->operand_names[i], name);
    }
    if (w > 4u) return xc_error(ctx, "operand does not fit a JSC instruction");
    head = w == 1 ? 1u : 1u + w;
    total = head + (size_t)op->operand_count * w;
    out = (uint8_t *)xx_mem_alloc(total);
    if (!out) return xc_error(ctx, "out of memory");
    if (w == 1) out[0] = (uint8_t)op->id;
    else {
        out[0] = (uint8_t)(w == 2 ? w16->id : w32->id);
        put_slot(out + 1, op->id, w);
    }
    for (i = 0; i < op->operand_count; ++i) put_slot(out + head + i * w, slots[i], w);

    if (xxbyte_decode(XXBYTE_FAMILY_JSC, mode, out, total, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != total ||
        (insn.opcode & 0xFFFFu) != op->id) {
        xx_mem_free(out);
        return xc_error(ctx, "internal: %s does not decode", name);
    }
    for (i = 0; i < op->operand_count; ++i) {
        xxbyte_operand slot;
        const xxbyte_operand *o = &slot;
        int64_t want = values[i].value;
        if (xxbyte_jsc_operand(&insn, i, &slot) != XXBYTE_STATUS_OK) {
            xx_mem_free(out);
            return xc_error(ctx, "internal: %s operand %s does not decode", name, op->operand_names[i]);
        }
        int64_t got = values[i].kind == XXBYTE_JSC_ARG_LABEL ? (int64_t)o->extra : o->value;
        if (values[i].kind == XXBYTE_JSC_ARG_BOOL || values[i].kind >= XXBYTE_JSC_ARG_UNSIGNED) got = (int64_t)(uint64_t)o->value;
        if (got != want) {
            xx_mem_free(out);
            return xc_error(ctx, "internal: %s operand %s decodes differently", name, op->operand_names[i]);
        }
    }
    *bytes = out;
    *size = total;
    return 1;
}

#else
int xc_jsc_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "JSC support is disabled");
}

int xc_encode_jsc(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "JSC support is disabled");
}
#endif
