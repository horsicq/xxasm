/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Encoding facts are consumed solely from xxbyte's public recipes.
 */
#include "xxasm_internal.h"
#if XXASM_USE_VBPCODE
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_vb.h>
#include <ctype.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <math.h>

static unsigned field_size(char c)
{
    switch (c) {
        case 'b':
        case 'B':
        case 'x': return 1;
        case 'd':
        case 'D':
        case 'f':
        case 'Y': return 4;
        case 'F':
        case 'y': return 8;
        default: return 2;
    }
}
static int prefix(const char *s, const char *p)
{
    while (*p)
        if (tolower((unsigned char)*s++) != *p++) return 0;
    return 1;
}
static int hex(const char *s, uint64_t *v)
{
    uint64_t n = 0;
    if (!*s) return 0;
    for (; *s; ++s) {
        unsigned d = isdigit((unsigned char)*s) ? (unsigned)(*s - '0') : (unsigned)(tolower((unsigned char)*s) - 'a' + 10);
        if (d > 15 || n > (UINT64_MAX - d) / 16) return 0;
        n = n * 16 + d;
    }
    *v = n;
    return 1;
}
static int raw_bits(char *s, unsigned bits, uint64_t *v)
{
    const char *p = bits == 16 ? "bits16(0x" : bits == 32 ? "bits32(0x" : "bits64(0x";
    size_t n = strlen(s);
    int ok;
    if (!prefix(s, p) || n != 10u + bits / 4u || s[n - 1] != ')') return 0;
    s[n - 1] = 0;
    ok = hex(s + 9, v);
    s[n - 1] = ')';
    return ok;
}
/* Currency never passes through a floating-point conversion. */
static int currency(const char *s, uint64_t *v)
{
    uint64_t n = 0, limit;
    unsigned frac = 0;
    int neg = *s == '-', dot = 0, digits = 0;
    if (*s == '-' || *s == '+') ++s;
    limit = neg ? UINT64_C(0x8000000000000000) : INT64_MAX;
    for (; *s; ++s) {
        unsigned d;
        if (*s == '.' && !dot) {
            dot = 1;
            continue;
        }
        if (!isdigit((unsigned char)*s) || (dot && frac == 4)) return 0;
        d = (unsigned)(*s - '0');
        if (n > (limit - d) / 10) return 0;
        n = n * 10 + d;
        ++digits;
        if (dot) ++frac;
    }
    if (!digits) return 0;
    while (frac++ < 4) {
        if (n > limit / 10) return 0;
        n *= 10;
    }
    *v = neg ? 0 - n : n;
    return 1;
}
/* Compare a positive decimal literal with the exact midpoint above the
 * finite IEEE encoding lower. A midpoint is (2*significand+1)*2^(exponent-1).
 * Integer decimal digits avoid host precision, locale and double rounding.
 * Binary64's smallest midpoint needs 1075 powers of five (< 800 digits). */
static int decimal_midpoint(const char *text, int decimal_exp, unsigned width, uint64_t lower)
{
    uint8_t digits[1200];
    unsigned fraction = width == 4 ? 23u : 52u;
    unsigned bias = width == 4 ? 127u : 1023u;
    uint64_t mask = (UINT64_C(1) << fraction) - 1;
    unsigned encoded_exp = (unsigned)(lower >> fraction);
    uint64_t significand = lower & mask;
    int exponent = (encoded_exp ? (int)encoded_exp - (int)bias : 1 - (int)bias) - (int)fraction - 1;
    size_t count = 0, i;
    int64_t integer_digits = 0, leading = 0, order;
    int dot = 0, seen = 0;
    const char *first = NULL, *q;
    if (encoded_exp) significand |= UINT64_C(1) << fraction;
    significand = 2 * significand + 1;
    do { digits[count++] = (uint8_t)(significand % 10); significand /= 10; } while (significand);
    {
        unsigned power = (unsigned)(exponent < 0 ? -exponent : exponent);
        unsigned multiplier = exponent < 0 ? 5u : 2u;
        while (power--) {
            unsigned carry = 0;
            for (i = 0; i < count; ++i) {
                unsigned n = digits[i] * multiplier + carry;
                digits[i] = (uint8_t)(n % 10); carry = n / 10;
            }
            while (carry) { digits[count++] = (uint8_t)(carry % 10); carry /= 10; }
        }
    }
    for (q = text; *q && *q != 'e' && *q != 'E'; ++q) {
        if (*q == '.') { dot = 1; continue; }
        if (!dot) ++integer_digits;
        if (!seen && *q == '0') ++leading;
        else if (!seen) { first = q; seen = 1; }
    }
    if (!first) return -1; /* zero is below every positive midpoint */
    order = integer_digits - leading + decimal_exp;
    {
        int64_t midpoint_order = (int64_t)count + (exponent < 0 ? exponent : 0);
        if (order != midpoint_order) return order < midpoint_order ? -1 : 1;
    }
    q = first;
    for (i = 0; i < count || (*q && *q != 'e' && *q != 'E'); ++i) {
        unsigned a, b = i < count ? digits[count - i - 1] : 0;
        if (*q == '.') ++q;
        a = *q && *q != 'e' && *q != 'E' ? (unsigned)(*q++ - '0') : 0;
        if (a != b) return a < b ? -1 : 1;
    }
    return 0;
}

/* Locale-independent decimal grammar and IEEE round-to-nearest/ties-to-even.
 * Host arithmetic supplies an estimate only; exact integer midpoint comparisons
 * decide the result. A bounded binary search handles a poor/overflowed estimate. */
static int floating(const char *s, unsigned width, uint64_t *v)
{
    const char *decimal;
    long double x = 0, scale = 1;
    int neg = 0, digits = 0, exp = 0, esign = 1, decimal_exp;
    uint64_t bits, maximum = width == 4 ? UINT64_C(0x7F7FFFFF) : UINT64_C(0x7FEFFFFFFFFFFFFF);
    unsigned step;
    if (*s == '-' || *s == '+') { neg = *s == '-'; ++s; }
    decimal = s;
    if (xc_equal(s, "inf") || xc_equal(s, "nan")) {
        bits = maximum + 1;
        if (xc_equal(s, "nan")) bits |= width == 4 ? UINT64_C(0x400000) : UINT64_C(0x8000000000000);
    } else {
        while (isdigit((unsigned char)*s)) { x = x * 10 + (*s++ - '0'); digits = 1; }
        if (*s == '.') {
            ++s;
            while (isdigit((unsigned char)*s)) { scale /= 10; x += (*s++ - '0') * scale; digits = 1; }
        }
        if (!digits) return 0;
        if (*s == 'e' || *s == 'E') {
            ++s;
            if (*s == '-' || *s == '+') { esign = *s == '-' ? -1 : 1; ++s; }
            if (!isdigit((unsigned char)*s)) return 0;
            while (isdigit((unsigned char)*s)) {
                if (exp > 5000) return 0;
                exp = exp * 10 + (*s++ - '0');
            }
        }
        if (*s || exp > 5000) return 0;
        decimal_exp = esign * exp;
        while (exp--) x = esign > 0 ? x * 10 : x / 10;
        if (width == 4) {
            float f;
            uint32_t b;
            if (!isfinite(x) || x > 0x1.fffffep127L) bits = maximum;
            else { f = (float)x; memcpy(&b, &f, 4); bits = b; }
        } else {
            double d;
            if (!isfinite(x) || x > 0x1.fffffffffffffp1023L) bits = maximum;
            else { d = (double)x; memcpy(&bits, &d, 8); }
        }
        for (step = 0; step < 3; ++step) {
            int comparison;
            if (bits) {
                comparison = decimal_midpoint(decimal, decimal_exp, width, bits - 1);
                if (comparison < 0 || (comparison == 0 && (bits & 1))) { --bits; continue; }
            }
            comparison = decimal_midpoint(decimal, decimal_exp, width, bits);
            if (comparison > 0 || (comparison == 0 && (bits & 1))) {
                if (bits == maximum) return 0;
                ++bits; continue;
            }
            break;
        }
        if (step == 3) {
            uint64_t low = 0, high = maximum + 1;
            while (low < high) {
                uint64_t mid = low + (high - low) / 2;
                int comparison = decimal_midpoint(decimal, decimal_exp, width, mid);
                if (comparison > 0 || (comparison == 0 && (mid & 1))) low = mid + 1;
                else high = mid;
            }
            if (low > maximum) return 0;
            bits = low;
        }
    }
    *v = bits | (neg ? (width == 4 ? UINT64_C(0x80000000) : UINT64_C(0x8000000000000000)) : 0);
    return 1;
}
static int value(xc_context *ctx, char c, char *s, uint64_t *v, int *kind)
{
    unsigned width = field_size(c), bits = width * 8;
    int sign = c == 'a' || c == 'M' || c == 'B' || c == 'w' || c == 'd' || c == 'Y' || c == 'y';
    *kind = 0;
    if (c == 'a') {
        if (prefix(s, "var_") && hex(s + 4, v) && *v <= 32768) {
            *v = 0 - *v;
            return 1;
        }
        if (prefix(s, "arg_") && hex(s + 4, v) && *v <= 32767) return 1;
        return 0;
    }
    if (c == 'c' || c == 'i' || c == 'v' || c == 't') {
        const char *p = c == 'i' ? "imp_" : c == 'v' ? "vt_" : "const_";
        if (prefix(s, p)) {
            if (!hex(s + strlen(p), v) || *v > 65535) return 0;
            *kind = 1;
            return 1;
        }
        if (c != 't') return 0;
    }
    if (c == 'l' || c == 'e' || c == 'r') {
        *kind = prefix(s, "loc_") || isalpha((unsigned char)*s) || *s == '_';
        if (!xc_vb_target(ctx, s, v)) return 0;
        if (!ctx->final && ctx->unresolved) return 1;
        if (*v > 65535) return 0;
        if (*kind && ((c == 'e' && (*v == 0 || *v >= 65534)) || (c == 'r' && *v >= 65534))) return 0;
        return 1;
    }
    if (c == 'f' || c == 'F') return raw_bits(s, bits, v) || floating(s, width, v);
    if (c == 'u' && raw_bits(s, 16, v)) return 1;
    if (c == 'y' || c == 'Y') {
        if (!currency(s, v)) return 0;
    } else if (!xc_eval(ctx, s, v)) return 0;
    if (!ctx->final && ctx->unresolved) return 1;
    if (bits == 64) return 1;
    if (sign) {
        int64_t n = (int64_t)*v;
        return n >= -(INT64_C(1) << (bits - 1)) && n < (INT64_C(1) << (bits - 1));
    }
    return *v <= (c == 'u' ? 255u : (UINT64_C(1) << bits) - 1);
}
static void put(uint8_t *p, uint64_t v, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (i * 8));
}
static int operand_matches(const xxbyte_operand *o, char c, uint64_t raw, int index)
{
    uint32_t type = XXBYTE_OPERAND_IMMEDIATE, kind = XXBYTE_INDEX_NONE, flags = 0;
    unsigned n = field_size(c), bits = n * 8;
    uint64_t mask = n == 8 ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
    uint64_t value = raw & mask;
    if (c == 'a' || c == 'M' || c == 'B' || c == 'w' || c == 'd' || c == 'Y' || c == 'y') {
        flags = XXBYTE_OPERAND_FLAG_SIGNED;
        if (n < 8 && (value & (UINT64_C(1) << (bits - 1)))) value |= ~mask;
    }
    if (c == 'y') flags |= XXBYTE_OPERAND_FLAG_WIDE;
    if (c == 'a') {
        type = XXBYTE_OPERAND_INDEX;
        kind = XXBYTE_INDEX_FRAME;
    }
    if (c == 'c' || (c == 't' && index)) {
        type = XXBYTE_OPERAND_INDEX;
        kind = XXBYTE_INDEX_CONSTANT;
    }
    if (c == 'i') {
        type = XXBYTE_OPERAND_INDEX;
        kind = XXBYTE_INDEX_IMPORT;
    }
    if (c == 'v') {
        type = XXBYTE_OPERAND_INDEX;
        kind = XXBYTE_INDEX_VTABLE;
    }
    if (c == 'l' || (c == 'e' && value != 0 && value < 65534) || (c == 'r' && value < 65534)) type = XXBYTE_OPERAND_BRANCH;
    if (c == 'f' || c == 'F') {
        type = XXBYTE_OPERAND_FLOAT;
        if (c == 'F') flags = XXBYTE_OPERAND_FLAG_WIDE;
    }
    if (c == 'u') value &= 255;
    return o->type == type && o->kind == kind && o->flags == flags && o->size == n && (uint64_t)o->value == value && o->extra == (c == 'u' ? (raw & 65535) : 0);
}
/* Re-read all lazy entries while the original allocation remains alive. The
 * independently parsed values below also check every raw field and kind. */
static int encode(xc_context *ctx, const xxbyte_vb_recipe *r, char **args, size_t count, uint8_t **out, size_t *size)
{
    const char *fields = r->layout, *end = strchr(fields, ':');
    size_t fixed, entries = 0, bytes = r->opcode_size, i, offset;
    char entry = 0;
    uint8_t *p;
    uint64_t *values;
    int *kinds;
    xxbyte_instruction d;
    if (*fields == '*') {
        ++fields;
        entry = end[1];
        fixed = (size_t)(end - fields);
    } else fixed = strlen(fields);
    if (count < fixed || (!entry && count != fixed)) return 0;
    if (entry) {
        entries = count - fixed;
        bytes += 2;
    }
    for (i = 0; i < fixed; ++i) bytes += field_size(fields[i]);
    if (entry) {
        size_t body = bytes - r->opcode_size - 2;
        if (entries > (65535 - body) / field_size(entry)) return 0;
        body += entries * field_size(entry);
        if ((entry == 'a' && (!body || body >= 32768)) || (entry == 'l' && body >= 32768)) return 0;
        bytes += entries * field_size(entry);
    }
    p = xx_mem_alloc(bytes);
    values = xx_mem_alloc((count + 1) * sizeof(*values));
    kinds = xx_mem_alloc((count + 1) * sizeof(*kinds));
    if (!p || !values || !kinds) {
        xx_mem_free(p);
        xx_mem_free(values);
        xx_mem_free(kinds);
        return xc_error(ctx, "out of memory encoding VB P-code");
    }
    if (r->opcode_size == 2) {
        p[0] = (uint8_t)(r->opcode >> 8);
        p[1] = (uint8_t)r->opcode;
    } else p[0] = (uint8_t)r->opcode;
    offset = r->opcode_size;
    if (entry) {
        put(p + offset, bytes - offset - 2, 2);
        offset += 2;
    }
    for (i = 0; i < count; ++i) {
        char c = i < fixed ? fields[i] : entry;
        if (!value(ctx, c, args[i], &values[i], &kinds[i])) goto fail;
        put(p + offset, values[i], field_size(c));
        offset += field_size(c);
    }
    for (i = 0; i < fixed; ++i)
        if (fields[i] == 't') {
            int index = values[i] != 65535 && !(ctx->mode == 6 && (values[i + 2] & 128));
            if (index != kinds[i]) goto fail;
        }
    if (xxbyte_decode(XXBYTE_FAMILY_VB, ctx->mode, p, bytes, ctx->pc, &d) != XXBYTE_STATUS_OK || d.id != r->id || d.opcode != r->opcode || d.size != bytes ||
        d.operand_count != fixed || d.table_count != entries)
        goto fail;
    offset = r->opcode_size + (entry ? 2u : 0u);
    for (i = 0; i < count; ++i) {
        char c = i < fixed ? fields[i] : entry;
        xxbyte_operand o;
        if (i < fixed) o = d.operands[i];
        else if (xxbyte_vb_list_entry(&d, (uint32_t)(i - fixed), &o) != XXBYTE_STATUS_OK) goto fail;
        if (!operand_matches(&o, c, values[i], kinds[i])) goto fail;
    }
    xx_mem_free(values);
    xx_mem_free(kinds);
    *out = p;
    *size = bytes;
    return 1;
fail:
    xx_mem_free(p);
    xx_mem_free(values);
    xx_mem_free(kinds);
    return 0;
}
int xc_encode_vbpcode(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    char mnemonic[96], *suffix, **args, *copy, *p;
    size_t capacity = 1, count = 0, len = strlen(name);
    uint64_t selector = 0;
    int selected = 0, ok = 0;
    uint32_t cell;
    xxbyte_vb_recipe best = {0};
    uint8_t *chosen = NULL;
    size_t chosen_size = 0;
    if (len >= sizeof(mnemonic)) return xc_error(ctx, "VB mnemonic too long");
    memcpy(mnemonic, name, len + 1);
    suffix = strrchr(mnemonic, '.');
    if (suffix) {
        size_t n = strlen(suffix);
        if (!prefix(suffix, ".op") || (n != 5 && n != 7) || !hex(suffix + 3, &selector)) return xc_error(ctx, "invalid VB opcode selector");
        if (!((selector < 251 && n == 5) || (selector >= 0xFB00 && selector <= 0xFFFF && n == 7))) return xc_error(ctx, "invalid VB opcode selector width");
        selected = 1;
        *suffix = 0;
    }
    for (p = text; *p; ++p)
        if (*p == ',') ++capacity;
    args = xx_mem_alloc((capacity + 1) * sizeof(*args));
    copy = xx_mem_alloc(strlen(text) + 1);
    if (!args || !copy) {
        xx_mem_free(args);
        xx_mem_free(copy);
        return xc_error(ctx, "out of memory parsing VB operands");
    }
    strcpy(copy, text);
    /* Brace syntax is restricted to the final named-argument list. */
    {
        char *open = strchr(copy, '{'), *close = strchr(copy, '}');
        if (open || close) {
            if (!open || !close || close < open || strchr(open + 1, '{') || strchr(close + 1, '}') || *xc_trim(close + 1)) goto done;
            *open = ' ';
            *close = ' ';
            if (!*xc_trim(open + 1)) {
                char *q = open;
                while (q > copy && isspace((unsigned char)q[-1])) --q;
                if (q > copy && q[-1] == ',') q[-1] = 0;
            }
        }
    }
    {
        int n = xc_split(copy, args, capacity);
        if (n < 0) goto done;
        count = (size_t)n;
    }
    for (cell = 0; cell < 1531; ++cell) {
        uint32_t op = cell < 251 ? cell : 0xFB00u + cell - 251;
        xxbyte_vb_recipe r;
        xc_context trial = *ctx;
        xxasm_error error = {0};
        uint8_t *candidate = NULL;
        size_t n = 0;
        trial.error = &error;
        if (selected && selector != op) continue;
        if (xxbyte_vb_get_recipe(ctx->mode, op, &r) != XXBYTE_STATUS_OK || !xc_equal(mnemonic, r.name)) continue;
        if (!encode(&trial, &r, args, count, &candidate, &n)) continue;
        if (!chosen || n < chosen_size || (n == chosen_size && op < best.opcode)) {
            xx_mem_free(chosen);
            chosen = candidate;
            chosen_size = n;
            best = r;
            ctx->unresolved = trial.unresolved;
        } else xx_mem_free(candidate);
    }
    if (chosen) {
        *bytes = chosen;
        *size = chosen_size;
        ok = 1;
    }
done:
    /* args point into copy; neither is retained by decoded list views. */
    xx_mem_free(args);
    xx_mem_free(copy);
    return ok ? 1 : xc_error(ctx, "no matching VB P-code recipe or invalid operands: %s", name);
}
#else
typedef int xxasm_vbpcode_disabled;
#endif
