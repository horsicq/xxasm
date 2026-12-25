/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. UEFI HII IFR assembler (forms package opcodes, UEFI 2.10, 33.3.8):
 * the text xxbyte prints. The opcode table and the field layouts are
 * xxbyte's (xxbyte_ifr_op_by_id), and every opcode is checked by decoding
 * it again with xxbyte.
 *
 * Syntax, one opcode per line:
 *   mnemonic [name=value {, name=value}] [, extra=HEX] [, scope]
 * The fields are those of the opcode's structure, in order, each by name
 * (see xxbyte_ifr.h or docs/ifr.md); the Length byte is computed and
 * "scope" sets the Scope bit. Optional parts are left out as a whole,
 * from the first missing one on. Values:
 *   numbers and ids   an expression (decimal, 0x hex, symbols)
 *   GUIDs             XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX
 *   names             "text" with \" \\ and \xNN
 *   lists             space-separated: values=1 2 3, classes=GUID GUID,
 *                     methods=ID@GUID ID@GUID
 *   data, extra       hex digits, two per byte
 * The mnemonic may be in upper case. "db" lines pass through.
 */
#include "xxasm_internal.h"
#if XXASM_USE_IFR
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_ifr.h>
#include <ctype.h>
#include <string.h>

#define IFR_MAX_ITEMS 48

typedef struct ifr_encoder {
    xc_context *ctx;
    const char *mnemonic;
    uint8_t bytes[XXBYTE_IFR_MAX_LENGTH];
    size_t size;
    char *keys[IFR_MAX_ITEMS];
    char *values[IFR_MAX_ITEMS]; /* NULL for an item without '=' */
    size_t count, next;
    uint32_t flags, type, list_count;
} ifr_encoder;

static int name_eq(const char *name, size_t size, const char *text)
{
    return strlen(text) == size && !memcmp(name, text, size);
}

/* The next layout token ("T:name" or "?"); 0 at the end. */
static int next_token(const char **layout, char *type, const char **name, size_t *size)
{
    const char *p = *layout;
    while (*p == ' ') ++p;
    if (!*p) return 0;
    *type = *p;
    *name = p;
    *size = 0;
    if (*p == '?') ++p;
    else {
        p += 2;
        *name = p;
        while (*p && *p != ' ') ++p;
        *size = (size_t)(p - *name);
    }
    *layout = p;
    return 1;
}

static int put_bytes(ifr_encoder *e, const uint8_t *bytes, size_t size)
{
    if (size > sizeof(e->bytes) - e->size) return xc_error(e->ctx, "IFR: %s is longer than 127 bytes", e->mnemonic);
    if (size) memcpy(e->bytes + e->size, bytes, size);
    e->size += size;
    return 1;
}

static int put_number(ifr_encoder *e, const char *text, unsigned size, uint64_t *result)
{
    uint64_t v = 0;
    uint8_t b[8];
    unsigned i;
    if (!*text) return xc_error(e->ctx, "IFR: missing number");
    if (!xc_eval(e->ctx, text, &v)) return 0;
    if (e->ctx->unresolved && !e->ctx->final) v = 0;
    if (size < 8) {
        uint64_t limit = UINT64_C(1) << (8 * size);
        if (v >= limit && v < (uint64_t)0 - limit / 2) return xc_error(e->ctx, "IFR: '%s' does not fit in %u byte%s", text, size, size == 1 ? "" : "s");
        v &= limit - 1;
    }
    for (i = 0; i < size; ++i) b[i] = (uint8_t)(v >> (8 * i));
    if (result) *result = v;
    return put_bytes(e, b, size);
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX at text[0 .. 36). */
static int put_guid(ifr_encoder *e, const char *text, size_t size)
{
    static const uint8_t order[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    uint8_t guid[16];
    size_t i, n = 0;
    if (size != 36) return xc_error(e->ctx, "IFR: malformed GUID");
    for (i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (text[i] != '-') return xc_error(e->ctx, "IFR: malformed GUID");
        } else {
            int high = hex_digit(text[i]), low = hex_digit(text[i + 1]);
            if (high < 0 || low < 0) return xc_error(e->ctx, "IFR: malformed GUID");
            guid[order[n++]] = (uint8_t)(high * 16 + low);
            ++i;
        }
    }
    return put_bytes(e, guid, 16);
}

static int put_hex(ifr_encoder *e, const char *text)
{
    size_t n = strlen(text), i;
    if (!n || n % 2) return xc_error(e->ctx, "IFR: hex bytes need two digits each");
    for (i = 0; i < n; i += 2) {
        int high = hex_digit(text[i]), low = hex_digit(text[i + 1]);
        uint8_t b;
        if (high < 0 || low < 0) return xc_error(e->ctx, "IFR: invalid hex digit in '%s'", text);
        b = (uint8_t)(high * 16 + low);
        if (!put_bytes(e, &b, 1)) return 0;
    }
    return 1;
}

static int put_name(ifr_encoder *e, const char *text)
{
    size_t n = strlen(text), i;
    uint8_t b;
    if (n < 2 || text[0] != '"' || text[n - 1] != '"') return xc_error(e->ctx, "IFR: a name must be a quoted string");
    for (i = 1; i + 1 < n; ++i) {
        b = (uint8_t)text[i];
        if (text[i] == '\\') {
            if (i + 2 < n && (text[i + 1] == '"' || text[i + 1] == '\\')) b = (uint8_t)text[++i];
            else if (i + 4 < n && text[i + 1] == 'x' && hex_digit(text[i + 2]) >= 0 && hex_digit(text[i + 3]) >= 0) {
                b = (uint8_t)(hex_digit(text[i + 2]) * 16 + hex_digit(text[i + 3]));
                i += 3;
            } else return xc_error(e->ctx, "IFR: invalid escape in name");
        } else if (text[i] == '"') return xc_error(e->ctx, "IFR: unescaped quote in name");
        if (!b) return xc_error(e->ctx, "IFR: a name cannot contain NUL");
        if (!put_bytes(e, &b, 1)) return 0;
    }
    b = 0;
    return put_bytes(e, &b, 1);
}

/* Calls put for every space-separated word of text; returns the count or -1. */
static int put_list(ifr_encoder *e, char *text, char type)
{
    int n = 0;
    char *p = text;
    for (;;) {
        char *word, saved;
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        word = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
        saved = *p;
        *p = 0;
        if (type == 'l') {
            if (!put_number(e, word, 2, NULL)) return -1;
        } else if (type == 'c') {
            if (!put_guid(e, word, strlen(word))) return -1;
        } else {
            char *at = strchr(word, '@');
            if (!at) {
                xc_error(e->ctx, "IFR: a method is ID@GUID");
                return -1;
            }
            *at = 0;
            if (!put_number(e, word, 2, NULL) || !put_guid(e, at + 1, strlen(at + 1))) return -1;
        }
        *p = saved;
        ++n;
    }
    return n;
}

static int put_field(ifr_encoder *e, char type, const char *name, size_t name_size, char *value)
{
    uint64_t v = 0;
    int n;
    switch (type) {
        case '1':
        case '2':
        case '4':
        case '8':
            if (!put_number(e, value, (unsigned)(type - '0'), &v)) return 0;
            if (name_eq(name, name_size, "flags")) e->flags = (uint32_t)v;
            else if (name_eq(name, name_size, "type")) e->type = (uint32_t)v;
            else if (name_eq(name, name_size, "count")) e->list_count = (uint32_t)v;
            return 1;
        case 's':
        case 'q':
        case 'v':
        case 'f':
        case 'd':
            return put_number(e, value, 2, NULL);
        case 'r':
            return put_number(e, value, 1, NULL);
        case 'm':
            return put_number(e, value, 1u << (e->flags & 3u), NULL);
        case 'g':
            return put_guid(e, value, strlen(value));
        case 'z':
            return put_name(e, value);
        case 'x':
            return put_hex(e, value);
        case 'l':
            n = put_list(e, value, type);
            if (n < 0) return 0;
            return (uint32_t)n == e->list_count ? 1 : xc_error(e->ctx, "IFR: values= needs count (%u) numbers", (unsigned)e->list_count);
        case 'c':
            n = put_list(e, value, type);
            if (n < 0) return 0;
            return (uint32_t)n == (e->flags & 3u) ? 1 : xc_error(e->ctx, "IFR: classes= needs flags & 3 (%u) GUIDs", (unsigned)(e->flags & 3u));
        case 'M':
            n = put_list(e, value, type);
            if (n < 0) return 0;
            return n > 0 ? 1 : xc_error(e->ctx, "IFR: methods= is empty");
        default:
            return xc_error(e->ctx, "internal: IFR layout type '%c'", type);
    }
}

/* Is the next item "name=..."? */
static int next_is(const ifr_encoder *e, const char *name, size_t name_size)
{
    return e->next < e->count && e->values[e->next] && name_eq(name, name_size, e->keys[e->next]);
}

/* Encodes the fields of layout: 1 done, 0 stopped at an absent optional
 * group, -1 error. */
static int put_layout(ifr_encoder *e, const char *layout)
{
    char type = 0;
    const char *name = NULL;
    size_t name_size = 0;
    while (next_token(&layout, &type, &name, &name_size)) {
        if (type == '?') {
            const char *peek = layout;
            if (!next_token(&peek, &type, &name, &name_size)) return 1;
            if (type == 't') {
                peek = xxbyte_ifr_type_layout(e->type);
                if (!peek || !next_token(&peek, &type, &name, &name_size)) return 0;
            }
            if (!next_is(e, name, name_size)) return 0;
            continue;
        }
        if (type == 't') {
            const char *sub = xxbyte_ifr_type_layout(e->type);
            if (!sub || put_layout(e, sub) != 1) return -1;
            continue;
        }
        if (!next_is(e, name, name_size)) {
            if (e->next < e->count) xc_error(e->ctx, "IFR: %s: expected '%.*s=' before '%s'", e->mnemonic, (int)name_size, name, e->keys[e->next]);
            else xc_error(e->ctx, "IFR: %s: missing '%.*s='", e->mnemonic, (int)name_size, name);
            return -1;
        }
        if (!put_field(e, type, name, name_size, e->values[e->next])) return -1;
        ++e->next;
    }
    return 1;
}

/* Splits text at the commas outside quotes into key[=value] items. */
static int split_items(ifr_encoder *e, char *text)
{
    char *p = text, *start = text;
    int quote = 0;
    if (!*xc_trim(text)) return 1;
    for (;; ++p) {
        if (*p == '"' && !quote) quote = 1;
        else if (quote && *p == '\\' && p[1]) ++p;
        else if (*p == '"') quote = 0;
        if ((*p == ',' && !quote) || !*p) {
            int last = !*p;
            char *item, *eq;
            if (quote) return xc_error(e->ctx, "IFR: unterminated string");
            *p = 0;
            item = xc_trim(start);
            if (!*item) return xc_error(e->ctx, "IFR: empty field");
            if (e->count >= IFR_MAX_ITEMS) return xc_error(e->ctx, "IFR: too many fields");
            eq = strchr(item, '=');
            if (eq) {
                *eq = 0;
                e->values[e->count] = xc_trim(eq + 1);
                item = xc_trim(item);
            } else e->values[e->count] = NULL;
            e->keys[e->count++] = item;
            if (last) break;
            start = p + 1;
        }
    }
    return 1;
}

int xc_ifr_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (mode != XXBYTE_IFR_MODE_DEFAULT || ctx->mode != mode) return xc_error(ctx, "invalid IFR mode");
    return 1;
}

int xc_encode_ifr(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    ifr_encoder e;
    const xxbyte_ifr_op *op = NULL;
    char mnemonic[32];
    uint32_t id, scope = 0;
    size_t i, n = strlen(name);
    xxbyte_instruction check;
    uint8_t *out;

    if (!xc_ifr_processor_valid(ctx)) return 0;
    if (n >= sizeof(mnemonic)) return xc_error(ctx, "IFR: unknown opcode '%s'", name);
    for (i = 0; i <= n; ++i) mnemonic[i] = (char)tolower((unsigned char)name[i]);
    for (id = 1; id <= xxbyte_ifr_op_count(); ++id) {
        const xxbyte_ifr_op *candidate = xxbyte_ifr_op_by_id(id);
        if (!strcmp(candidate->name, mnemonic)) {
            op = candidate;
            break;
        }
    }
    if (!op) return xc_error(ctx, "IFR: unknown opcode '%s'", name);
    memset(&e, 0, sizeof(e));
    e.ctx = ctx;
    e.mnemonic = op->name;
    e.bytes[0] = op->opcode;
    e.size = 2;
    if (!put_bytes(&e, op->prefix, op->prefix_size) || !split_items(&e, text)) return 0;
    if (put_layout(&e, op->layout) < 0) return 0;
    if (next_is(&e, "extra", 5)) {
        if (op->prefix_size) return xc_error(ctx, "IFR: %s takes no extra bytes (use guid)", op->name);
        if (!put_hex(&e, e.values[e.next])) return 0;
        ++e.next;
    }
    if (e.next < e.count && !e.values[e.next] && !strcmp(e.keys[e.next], "scope")) {
        scope = 0x80;
        ++e.next;
    }
    if (e.next < e.count) return xc_error(ctx, "IFR: %s: unexpected '%s'", op->name, e.keys[e.next]);
    e.bytes[1] = (uint8_t)(e.size | scope);
    if (xxbyte_decode(XXBYTE_FAMILY_IFR, XXBYTE_IFR_MODE_DEFAULT, e.bytes, e.size, ctx->pc, &check) != XXBYTE_STATUS_OK || check.size != e.size ||
        check.opcode != op->opcode)
        return xc_error(ctx, "internal: IFR opcode does not decode");
    out = (uint8_t *)xx_mem_alloc(e.size);
    if (!out) return xc_error(ctx, "out of memory");
    memcpy(out, e.bytes, e.size);
    *bytes = out;
    *size = e.size;
    return 1;
}

#else
int xc_ifr_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "IFR support is disabled");
}

int xc_encode_ifr(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "IFR support is disabled");
}
#endif
