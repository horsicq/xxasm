/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. TrueType hinting instruction assembler. The instruction table is
 * xxbyte's (xxbyte_truetype_opcode_info_get), and every assembled line is
 * checked by decoding it again with xxbyte.
 *
 * Syntax, as xxbyte (and fontTools' ttProgram) print it:
 *   SVTCA[0]  MIRP[11101]  ROUND[01]     argument bits in binary, exactly
 *                                        as many digits as the instruction
 *                                        has argument bits
 *   CALL[ ]  CALL[]  CALL                no argument bits
 *   PUSHB[ ] 1 2 3                       1..8 bytes (0..255)
 *   PUSHW[ ] -1 300                      1..8 words (-32768..32767)
 *   NPUSHB[ ] 1 2 ...  NPUSHW[ ] ...     0..255 values, the count byte is
 *                                        computed
 *   PUSH[ ] 1 300 2                      the shortest pushes, chosen as
 *                                        fontTools' assembler chooses them
 *   INSTR40[ ]                           the raw opcode 40 (decimal)
 * Several instructions may share a line ("SVTCA[0] RTG[ ]"); the values
 * of a push follow it on the same line. Mnemonics are case-insensitive.
 * fontTools' C-style comments are skipped, so its lines (the mnemonic,
 * a tab and the instruction's long name as a comment) assemble; ";" and
 * "//" start a comment.
 * Values are decimal or 0x hexadecimal, with an optional sign.
 */
#include "xxasm_internal.h"
#if XXASM_USE_TRUETYPE
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_truetype.h>
#include <ctype.h>
#include <string.h>

typedef struct tt_out {
    xc_context *ctx;
    uint8_t *data;
    size_t size, capacity;
} tt_out;

static int out_byte(tt_out *o, uint32_t b)
{
    if (o->size == o->capacity) {
        size_t cap = o->capacity ? o->capacity * 2 : 64;
        uint8_t *grown = (uint8_t *)xx_mem_alloc(cap);
        if (!grown) return xc_error(o->ctx, "out of memory");
        if (o->size) memcpy(grown, o->data, o->size);
        xx_mem_free(o->data);
        o->data = grown;
        o->capacity = cap;
    }
    o->data[o->size++] = (uint8_t)b;
    return 1;
}

static int ieq(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (!b[i] || toupper((unsigned char)a[i]) != toupper((unsigned char)b[i])) return 0;
    return b[n] == 0;
}

/* A signed decimal or 0x hexadecimal number at *p (up to 32 bits). */
static int number(const char **p, int64_t *value)
{
    const char *s = *p;
    int neg = 0;
    unsigned base = 10;
    int64_t v = 0;
    int digits = 0;
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X') && isxdigit((unsigned char)s[2])) {
        base = 16;
        s += 2;
    }
    for (;; ++s, ++digits) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (base == 16 && isxdigit((unsigned char)*s)) d = tolower((unsigned char)*s) - 'a' + 10;
        else break;
        v = v * (int64_t)base + d;
        if (v > INT64_C(0xFFFFFFFF)) return 0;
    }
    if (!digits || isalnum((unsigned char)*s) || *s == '_' || *s == '[') return 0;
    *value = neg ? -v : v;
    *p = s;
    return 1;
}

static void skip_blank(const char **p)
{
    while (**p == ' ' || **p == '\t' || **p == '\r' || **p == ',') ++*p;
}

static int is_number_start(const char *p)
{
    return isdigit((unsigned char)p[0]) || ((p[0] == '-' || p[0] == '+') && isdigit((unsigned char)p[1]));
}

static int emit_push(tt_out *o, int words, int counted, const int64_t *v, size_t n)
{
    size_t i;
    if (counted) {
        if (!out_byte(o, words ? 0x41 : 0x40) || !out_byte(o, (uint32_t)n)) return 0;
    } else if (!out_byte(o, (words ? 0xB8u : 0xB0u) + (uint32_t)n - 1u)) return 0;
    for (i = 0; i < n; ++i) {
        if (words) {
            if (!out_byte(o, (uint32_t)((v[i] >> 8) & 0xFF)) || !out_byte(o, (uint32_t)(v[i] & 0xFF))) return 0;
        } else if (!out_byte(o, (uint32_t)v[i])) return 0;
    }
    return 1;
}

/* PUSH[ ]: fontTools' choice of pushes (ttProgram._assemble). */
static int emit_auto(tt_out *o, const int64_t *args, size_t count)
{
    size_t words = 0;
    while (count) {
        size_t bytes = 0;
        while (words < count && words < 255 && !(args[words] >= 0 && args[words] <= 255)) ++words;
        while (words + bytes < count && bytes < 255 && args[words + bytes] >= 0 && args[words + bytes] <= 255) ++bytes;
        if (bytes < 2 && words + bytes < 255 && words + bytes != count) {
            words += bytes;
            continue;
        }
        if (words && !emit_push(o, 1, words > 8, args, words)) return 0;
        if (bytes && !emit_push(o, 0, bytes > 8, args + words, bytes)) return 0;
        args += words + bytes;
        count -= words + bytes;
        words = 0;
    }
    return 1;
}

static int assemble_line(xc_context *ctx, const char *s, tt_out *o)
{
    int64_t *values = NULL;
    size_t cap = 0;
    int ok = 1;
    for (;;) {
        const char *name, *bits = NULL;
        size_t name_len, bits_len = 0, count = 0;
        skip_blank(&s);
        if (!*s) break;
        if (!isalpha((unsigned char)*s)) {
            ok = xc_error(ctx, "expected a TrueType instruction at '%s'", s);
            break;
        }
        name = s;
        while (isalnum((unsigned char)*s)) ++s;
        name_len = (size_t)(s - name);
        {
            const char *q = s;
            while (*q == ' ' || *q == '\t') ++q;
            if (*q == '[') {
                const char *close = strchr(q, ']');
                if (!close) {
                    ok = xc_error(ctx, "missing ']' after '%.*s'", (int)name_len, name);
                    break;
                }
                bits = q + 1;
                bits_len = (size_t)(close - bits);
                while (bits_len && (bits[0] == ' ' || bits[0] == '\t')) ++bits, --bits_len;
                while (bits_len && (bits[bits_len - 1] == ' ' || bits[bits_len - 1] == '\t')) --bits_len;
                s = close + 1;
            }
        }
        if (name_len > 5 && ieq(name, 5, "INSTR") && isdigit((unsigned char)name[5])) {
            size_t k;
            uint32_t op = 0;
            for (k = 5; k < name_len; ++k) {
                if (!isdigit((unsigned char)name[k]) || (op = op * 10 + (uint32_t)(name[k] - '0')) > 255) break;
            }
            if (k != name_len || bits_len) {
                ok = xc_error(ctx, "invalid raw opcode '%.*s' (INSTR0..INSTR255)", (int)name_len, name);
                break;
            }
            if (!(ok = out_byte(o, op))) break;
            continue;
        }
        if (ieq(name, name_len, "PUSH") || ieq(name, name_len, "PUSHB") || ieq(name, name_len, "PUSHW") || ieq(name, name_len, "NPUSHB") ||
            ieq(name, name_len, "NPUSHW")) {
            int words = toupper((unsigned char)name[name_len - 1]) == 'W';
            int counted = toupper((unsigned char)name[0]) == 'N';
            int automatic = name_len == 4;
            size_t k;
            for (k = 0; k < bits_len; ++k) {
                if (bits[k] != '0' && bits[k] != '1') {
                    ok = xc_error(ctx, "invalid push argument '[%.*s]'", (int)bits_len, bits);
                    break;
                }
            }
            if (!ok) break;
            for (;;) {
                int64_t v;
                skip_blank(&s);
                if (!is_number_start(s)) break;
                if (!number(&s, &v)) {
                    ok = xc_error(ctx, "invalid push value at '%s'", s);
                    break;
                }
                if ((automatic || words) ? (v < -32768 || v > 32767) : (v < 0 || v > 255)) {
                    ok = xc_error(ctx, "%.*s value %lld out of range (%s)", (int)name_len, name, (long long)v,
                                  (automatic || words) ? "-32768..32767" : "0..255");
                    break;
                }
                if (count == cap) {
                    size_t ncap = cap ? cap * 2 : 16;
                    int64_t *grown = (int64_t *)xx_mem_alloc(ncap * sizeof(*grown));
                    if (!grown) {
                        ok = xc_error(ctx, "out of memory");
                        break;
                    }
                    if (count) memcpy(grown, values, count * sizeof(*grown));
                    xx_mem_free(values);
                    values = grown;
                    cap = ncap;
                }
                values[count++] = v;
            }
            if (!ok) break;
            if (automatic) {
                if (!(ok = emit_auto(o, values, count))) break;
                continue;
            }
            if (counted ? count > 255 : (count < 1 || count > 8)) {
                ok = xc_error(ctx, "%.*s takes %s values, not %u", (int)name_len, name, counted ? "0..255" : "1..8", (unsigned)count);
                break;
            }
            if (!(ok = emit_push(o, words, counted, values, count))) break;
            continue;
        }
        {
            char upper[32];
            uint32_t arg_bits = 0, value = 0;
            int32_t base;
            size_t k;
            if (name_len >= sizeof(upper)) {
                ok = xc_error(ctx, "unknown TrueType instruction '%.*s'", (int)name_len, name);
                break;
            }
            memcpy(upper, name, name_len);
            upper[name_len] = 0;
            base = xxbyte_truetype_opcode_from_name(upper, &arg_bits);
            if (base < 0) {
                ok = xc_error(ctx, "unknown TrueType instruction '%s'", upper);
                break;
            }
            if (bits_len != arg_bits && !(arg_bits == 0 && bits == NULL)) {
                ok = xc_error(ctx, "%s takes %u argument bit%s ('%s[%.*s]')", upper, (unsigned)arg_bits, arg_bits == 1 ? "" : "s", upper,
                              (int)bits_len, bits ? bits : "");
                break;
            }
            if (arg_bits != 0 && bits == NULL) {
                ok = xc_error(ctx, "%s needs its argument bits in brackets", upper);
                break;
            }
            for (k = 0; k < bits_len; ++k) {
                if (bits[k] != '0' && bits[k] != '1') {
                    ok = xc_error(ctx, "invalid argument bits '[%.*s]' (binary digits)", (int)bits_len, bits);
                    break;
                }
                value = value * 2 + (uint32_t)(bits[k] - '0');
            }
            if (!ok) break;
            if (!(ok = out_byte(o, (uint32_t)base + value))) break;
        }
    }
    xx_mem_free(values);
    return ok;
}

int xc_truetype_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid TrueType mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_TRUETYPE, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid TrueType mode");
}

int xc_encode_truetype(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    size_t nl = strlen(name), tl = strlen(text), at;
    char *line = (char *)xx_mem_alloc(nl + tl + 2);
    char *r, *w;
    tt_out o;
    int ok;

    if (!line) return xc_error(ctx, "out of memory");
    memcpy(line, name, nl);
    line[nl] = ' ';
    memcpy(line + nl + 1, text, tl + 1);
    /* drop fontTools' comments */
    for (r = w = line; *r;) {
        if (r[0] == '/' && r[1] == '*') {
            char *end = strstr(r + 2, "*/");
            if (!end) {
                xx_mem_free(line);
                return xc_error(ctx, "unterminated comment");
            }
            r = end + 2;
            *w++ = ' ';
        } else *w++ = *r++;
    }
    *w = 0;
    memset(&o, 0, sizeof(o));
    o.ctx = ctx;
    ok = assemble_line(ctx, line, &o);
    xx_mem_free(line);
    /* every instruction must decode again, back to back */
    for (at = 0; ok && at < o.size;) {
        xxbyte_instruction insn;
        if (xxbyte_decode(XXBYTE_FAMILY_TRUETYPE, mode, o.data + at, o.size - at, at, &insn) != XXBYTE_STATUS_OK || insn.size == 0) {
            ok = xc_error(ctx, "internal: the assembled bytes do not decode");
            break;
        }
        at += insn.size;
    }
    if (!ok) {
        xx_mem_free(o.data);
        return 0;
    }
    if (!o.size) {
        /* an empty PUSH[ ] */
        o.data = (uint8_t *)xx_mem_alloc(1);
        if (!o.data) return xc_error(ctx, "out of memory");
    }
    *bytes = o.data;
    *size = o.size;
    return 1;
}

#else
int xc_truetype_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "TrueType support is disabled");
}

int xc_encode_truetype(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "TrueType support is disabled");
}
#endif
