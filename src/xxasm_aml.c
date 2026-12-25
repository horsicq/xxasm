/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. ACPI Machine Language assembler (ACPI 6.5, chapter 20): the text
 * xxbyte prints, one instruction per line. The opcode table comes from
 * xxbyte (xxbyte_aml_opcode_from_name), and every instruction is checked by
 * decoding it again with xxbyte.
 *
 * Syntax (docs/aml.md has the whole list):
 *   Mnemonic [operand, ...]   an opcode with its PkgLength, names and data:
 *                             Method 0x10, M2, 0x02 / Byte 0x0A / Add /
 *                             String "text" / OperationRegion OPR0, 0x00
 *   Ref NAME                  a NameString as a term
 *   Call NAME[, N]            the same bytes (N, the argument count, is
 *                             not encoded)
 *   NullName                  0x00 as a Target
 *   DefName NAME              the name CreateField and friends declare
 *   MatchOp MEQ | 0xNN        Match operator byte
 *   FieldFlags B, Timeout W   the BankField flags, the Acquire timeout
 *   ByteList HEX              raw bytes (a Buffer's data)
 *   NamedField NAME, BITS / ReservedField BITS / AccessField T, A /
 *   ExtAccessField T, A, L / ConnectField        field list elements
 * A PkgLength is VALUE, VALUE:BYTES or VALUE:BYTES:RESERVED; it is not
 * computed: it counts its own bytes and everything up to the end of the
 * package. Numbers are decimal or 0x hexadecimal. Mnemonics are
 * case-insensitive, names are not. "db" takes the bytes that are not AML.
 */
#include "xxasm_internal.h"
#if XXASM_USE_AML
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_aml.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct aml_out {
    uint8_t *p;
    size_t n, cap;
    int oom;
} aml_out;

static int out_bytes(aml_out *o, const void *data, size_t n)
{
    if (o->n + n > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 64;
        uint8_t *q;
        while (cap < o->n + n) cap *= 2;
        q = (uint8_t *)xx_mem_realloc(o->p, cap);
        if (!q) {
            o->oom = 1;
            return 0;
        }
        o->p = q;
        o->cap = cap;
    }
    if (n) memcpy(o->p + o->n, data, n);
    o->n += n;
    return 1;
}

static int out_byte(aml_out *o, unsigned value)
{
    uint8_t b = (uint8_t)value;
    return out_bytes(o, &b, 1);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decimal or 0x hexadecimal, the whole of text[0..length). */
static int parse_number(const char *text, size_t length, uint64_t *value)
{
    uint64_t v = 0;
    size_t i = 0;
    if (length > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        for (i = 2; i < length; ++i) {
            int d = hexval(text[i]);
            if (d < 0 || v >> 60) return 0;
            v = v << 4 | (uint64_t)d;
        }
    } else {
        if (!length) return 0;
        for (; i < length; ++i) {
            if (text[i] < '0' || text[i] > '9' || v > (UINT64_MAX - (uint64_t)(text[i] - '0')) / 10u) return 0;
            v = v * 10u + (uint64_t)(text[i] - '0');
        }
    }
    *value = v;
    return 1;
}

static int emit_integer(xc_context *ctx, aml_out *o, const char *text, unsigned width, const char *what)
{
    uint64_t v = 0;
    unsigned i;
    if (!parse_number(text, strlen(text), &v)) return xc_error(ctx, "AML: %s: '%s' is not a number", what, text);
    if (width < 8 && v >> (8 * width)) return xc_error(ctx, "AML: %s: %s does not fit %u byte%s", what, text, width, width == 1 ? "" : "s");
    for (i = 0; i < width; ++i)
        if (!out_byte(o, (unsigned)(v >> (8 * i)) & 0xFFu)) return 0;
    return 1;
}

/* VALUE[:BYTES[:RESERVED]] */
static int emit_pkglength(xc_context *ctx, aml_out *o, const char *text)
{
    const char *c1 = strchr(text, ':'), *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
    uint64_t value = 0, bytes = 0, reserved = 0;
    unsigned i;
    if (!parse_number(text, c1 ? (size_t)(c1 - text) : strlen(text), &value) || value > 0x0FFFFFFFu) return xc_error(ctx, "AML: bad PkgLength '%s'", text);
    bytes = xxbyte_aml_pkglength_size((uint32_t)value);
    if (c1 && (!parse_number(c1 + 1, c2 ? (size_t)(c2 - c1 - 1) : strlen(c1 + 1), &bytes) || bytes < 1 || bytes > 4)) return xc_error(ctx, "AML: bad PkgLength size in '%s'", text);
    if (c2 && (!parse_number(c2 + 1, strlen(c2 + 1), &reserved) || reserved > 3)) return xc_error(ctx, "AML: bad PkgLength reserved bits in '%s'", text);
    if (bytes < xxbyte_aml_pkglength_size((uint32_t)value)) return xc_error(ctx, "AML: PkgLength %s does not fit %u byte%s", text, (unsigned)bytes, bytes == 1 ? "" : "s");
    if (bytes == 1) {
        if (reserved) return xc_error(ctx, "AML: a one-byte PkgLength has no reserved bits");
        return out_byte(o, (unsigned)value);
    }
    if (!out_byte(o, (unsigned)((bytes - 1) << 6 | reserved << 4 | (value & 15u)))) return 0;
    for (i = 0; i + 1 < bytes; ++i)
        if (!out_byte(o, (unsigned)(value >> (4 + 8 * i)) & 0xFFu)) return 0;
    return 1;
}

static int emit_name(xc_context *ctx, aml_out *o, const char *text, int segment_only)
{
    size_t n = 0, length = strlen(text);
    uint8_t *buffer;
    xxbyte_status status = xxbyte_aml_encode_name(text, length, NULL, 0, &n);
    int ok;
    if (status == XXBYTE_STATUS_INVALID_INSTRUCTION || n == 0) return xc_error(ctx, "AML: bad name '%s'", text);
    buffer = (uint8_t *)xx_mem_alloc(n);
    if (!buffer) {
        o->oom = 1;
        return 0;
    }
    if (xxbyte_aml_encode_name(text, length, buffer, n, &n) != XXBYTE_STATUS_OK) {
        xx_mem_free(buffer);
        return xc_error(ctx, "AML: bad name '%s'", text);
    }
    if (segment_only && (n != 4 || text[0] == '\\' || text[0] == '^')) {
        xx_mem_free(buffer);
        return xc_error(ctx, "AML: '%s' is not a single name segment", text);
    }
    ok = out_bytes(o, buffer, n);
    xx_mem_free(buffer);
    return ok;
}

/* "text" with \" \\ and \xNN; the NUL is appended. */
static int emit_string(xc_context *ctx, aml_out *o, const char *text)
{
    size_t length = strlen(text), i;
    if (length < 2 || text[0] != '"' || text[length - 1] != '"') return xc_error(ctx, "AML: String needs a quoted string");
    for (i = 1; i + 1 < length; ++i) {
        unsigned c = (unsigned char)text[i];
        if (c == '"') return xc_error(ctx, "AML: unescaped quote in a string");
        if (c == '\\') {
            if (i + 2 < length && (text[i + 1] == '"' || text[i + 1] == '\\')) c = (unsigned char)text[++i];
            else if (i + 4 < length && text[i + 1] == 'x' && hexval(text[i + 2]) >= 0 && hexval(text[i + 3]) >= 0) {
                c = (unsigned)(hexval(text[i + 2]) << 4 | hexval(text[i + 3]));
                i += 3;
            } else return xc_error(ctx, "AML: bad escape in a string (use \\\" \\\\ \\xNN)");
        }
        if (c == 0) return xc_error(ctx, "AML: a string cannot hold a NUL");
        if (!out_byte(o, c)) return 0;
    }
    return out_byte(o, 0);
}

static int emit_hex(xc_context *ctx, aml_out *o, char **parts, int count)
{
    int k;
    for (k = 0; k < count; ++k) {
        const char *p = parts[k];
        while (*p) {
            if (isspace((unsigned char)*p)) {
                ++p;
                continue;
            }
            if (hexval(p[0]) < 0 || hexval(p[1]) < 0) return xc_error(ctx, "AML: ByteList needs pairs of hex digits");
            if (!out_byte(o, (unsigned)(hexval(p[0]) << 4 | hexval(p[1])))) return 0;
            p += 2;
        }
    }
    return 1;
}

int xc_aml_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (mode != XXBYTE_AML_MODE_DEFAULT || ctx->mode != mode) return xc_error(ctx, "invalid AML mode");
    return 1;
}

#define AML_MAX_PARTS 8

static int encode(xc_context *ctx, const xxbyte_aml_opcode_info *info, char **parts, int count, aml_out *o, xxbyte_aml_context *context)
{
    static const char *const match_names[] = {"MTR", "MEQ", "MLE", "MLT", "MGE", "MGT"};
    uint32_t id = info->opcode + 1u;
    const char *f;
    int used = 0, i;

    memset(context, 0, sizeof(*context));
    context->kind = XXBYTE_AML_CONTEXT_TERM;
#define NEED(n)                                                                                                             \
    do {                                                                                                                    \
        if (count != (n)) return xc_error(ctx, "AML: %s takes %d operand%s, not %d", info->name, (n), (n) == 1 ? "" : "s", count); \
    } while (0)
    switch (id) {
        case XXBYTE_AML_ID_REF:
            NEED(1);
            if (strcmp(parts[0], "null") == 0) return xc_error(ctx, "AML: the null name is not a term (use NullName or Zero)");
            return emit_name(ctx, o, parts[0], 0);
        case XXBYTE_AML_ID_CALL: {
            uint64_t argc = 0;
            if (count != 1 && count != 2) return xc_error(ctx, "AML: Call takes a name and an optional argument count");
            if (strcmp(parts[0], "null") == 0) return xc_error(ctx, "AML: the null name cannot be called");
            if (count == 2 && (!parse_number(parts[1], strlen(parts[1]), &argc) || argc > 7)) return xc_error(ctx, "AML: a method takes 0 to 7 arguments");
            context->kind = XXBYTE_AML_CONTEXT_CALL;
            context->argc = (uint32_t)argc;
            return emit_name(ctx, o, parts[0], 0);
        }
        case XXBYTE_AML_ID_NULLNAME:
            NEED(0);
            context->kind = XXBYTE_AML_CONTEXT_TARGET;
            return out_byte(o, 0);
        case XXBYTE_AML_ID_DEFNAME:
            NEED(1);
            context->kind = XXBYTE_AML_CONTEXT_DEFNAME;
            return emit_name(ctx, o, parts[0], 0);
        case XXBYTE_AML_ID_MATCHOP:
            NEED(1);
            context->kind = XXBYTE_AML_CONTEXT_MATCHOP;
            for (i = 0; i < 6; ++i)
                if (xc_equal(parts[0], match_names[i])) return out_byte(o, (unsigned)i);
            return emit_integer(ctx, o, parts[0], 1, info->name);
        case XXBYTE_AML_ID_FIELDFLAGS:
            NEED(1);
            context->kind = XXBYTE_AML_CONTEXT_FIELDFLAGS;
            return emit_integer(ctx, o, parts[0], 1, info->name);
        case XXBYTE_AML_ID_TIMEOUT:
            NEED(1);
            context->kind = XXBYTE_AML_CONTEXT_TIMEOUT;
            return emit_integer(ctx, o, parts[0], 2, info->name);
        case XXBYTE_AML_ID_BYTELIST:
            if (count < 1) return xc_error(ctx, "AML: ByteList needs hex digits");
            context->kind = XXBYTE_AML_CONTEXT_BYTELIST;
            if (!emit_hex(ctx, o, parts, count)) return 0;
            if (o->n == 0) return xc_error(ctx, "AML: ByteList needs hex digits");
            return 1;
        case XXBYTE_AML_ID_NAMEDFIELD:
            NEED(2);
            context->kind = XXBYTE_AML_CONTEXT_FIELD;
            return emit_name(ctx, o, parts[0], 1) && emit_pkglength(ctx, o, parts[1]);
        case XXBYTE_AML_ID_RESERVEDFIELD:
            NEED(1);
            context->kind = XXBYTE_AML_CONTEXT_FIELD;
            return out_byte(o, 0) && emit_pkglength(ctx, o, parts[0]);
        case XXBYTE_AML_ID_ACCESSFIELD:
        case XXBYTE_AML_ID_EXTACCESSFIELD:
            NEED(id == XXBYTE_AML_ID_ACCESSFIELD ? 2 : 3);
            context->kind = XXBYTE_AML_CONTEXT_FIELD;
            if (!out_byte(o, id == XXBYTE_AML_ID_ACCESSFIELD ? 1 : 3)) return 0;
            for (i = 0; i < count; ++i)
                if (!emit_integer(ctx, o, parts[i], 1, info->name)) return 0;
            return 1;
        case XXBYTE_AML_ID_CONNECTFIELD:
            NEED(0);
            context->kind = XXBYTE_AML_CONTEXT_FIELD;
            return out_byte(o, 2);
        default:
            break;
    }
    NEED((int)strlen(info->fields));
#undef NEED
    if (info->opcode > 0xFF && !out_byte(o, info->opcode >> 8)) return 0;
    if (!out_byte(o, info->opcode & 0xFFu)) return 0;
    for (f = info->fields; *f; ++f, ++used) {
        const char *part = parts[used];
        int ok;
        switch (*f) {
            case 'p':
                ok = emit_pkglength(ctx, o, part);
                break;
            case 'n':
                ok = emit_name(ctx, o, part, 0);
                break;
            case 'b':
                ok = emit_integer(ctx, o, part, 1, info->name);
                break;
            case 'w':
                ok = emit_integer(ctx, o, part, 2, info->name);
                break;
            case 'd':
                ok = emit_integer(ctx, o, part, 4, info->name);
                break;
            case 'q':
                ok = emit_integer(ctx, o, part, 8, info->name);
                break;
            default:
                ok = emit_string(ctx, o, part);
                break;
        }
        if (!ok) return 0;
    }
    return 1;
}

int xc_encode_aml(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    const xxbyte_aml_opcode_info *info;
    char *parts[AML_MAX_PARTS];
    xxbyte_aml_context context;
    xxbyte_instruction insn;
    aml_out o;
    int count;

    memset(&o, 0, sizeof(o));
    if (!xc_aml_processor_valid(ctx)) return 0;
    info = xxbyte_aml_opcode_from_name(name);
    if (!info) return xc_error(ctx, "AML: unknown mnemonic '%s'", name);
    count = xc_split(text, parts, AML_MAX_PARTS);
    if (count < 0) return xc_error(ctx, "AML: bad operand list for %s", info->name);
    if (!encode(ctx, info, parts, count, &o, &context)) {
        xx_mem_free(o.p);
        return o.oom ? xc_error(ctx, "out of memory") : 0;
    }
    if (context.kind == XXBYTE_AML_CONTEXT_BYTELIST) context.size = (uint32_t)o.n;
    if (xxbyte_decode_ex(XXBYTE_FAMILY_AML, XXBYTE_AML_MODE_DEFAULT, &context, o.p, o.n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != o.n || insn.id != info->opcode + 1u) {
        xx_mem_free(o.p);
        return xc_error(ctx, "AML: '%s' does not decode as written (0x00 and 0x92 0x93..0x95 read differently by position)", info->name);
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}

#else
int xc_aml_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "AML support is disabled");
}

int xc_encode_aml(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "AML support is disabled");
}
#endif
