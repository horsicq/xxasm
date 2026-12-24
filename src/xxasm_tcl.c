/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Tcl 8.6 / 9.0 bytecode assembler. The instruction tables are
 * xxbyte's (xxbyte_tcl_opcode_info_get, the libraries' own tables), and
 * every instruction is checked by decoding it again with xxbyte.
 *
 * Syntax, one instruction per line, as xxbyte (and the Tcl disassembler)
 * print it:
 *   mnemonic operand operand      push1 0, push4 300, loadScalar1 %v2,
 *                                 incrScalar1Imm %v2 +5, jump1 -9,
 *                                 jumpTrue4 +148, listIndexImm end-1,
 *                                 listRangeImm 1 end, strclass alnum,
 *                                 returnImm +1 0, startCommand +13 1,
 *                                 jumpTable 0, unsetScalar 0 %v16
 * Operands are separated by blanks (or commas); "#" starts a comment, so
 * the disassembler's "# \"puts\"", "# var \"x\"" and "# pc 45" are
 * ignored, and a leading "(pc)" is skipped, so its lines assemble too.
 * Numbers are decimal or 0x hexadecimal:
 *   INT1, INT4     signed, -128..127 / 32-bit ("+1" or "1")
 *   UINT1, UINT4   0..255 / 0..4294967295; tcl86 also takes the
 *                  sign-extended 64-bit form Tcl 8.6 prints for a UINT4
 *                  from 2^31 ("18446744073709551615")
 *   IDX4           "end", "end-N" (N 0..2147483646) or a signed 32-bit index
 *   LVT1, LVT4     "%vN" (or N), 0..255 / 32-bit
 *   AUX4, LIT1/4   N
 *   OFFSET1/4      the signed offset from the instruction, "+13", "-9"
 *   SCLS1          a class name (alnum alpha ascii control digit graph
 *                  lower print punct space upper word xdigit) or 0..12
 * Mnemonics are the instruction table's names, case-insensitive. The
 * literal, local and aux tables are not assembled: their indexes are
 * operands.
 */
#include "xxasm_internal.h"
#if XXASM_USE_TCL
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_tcl.h>
#include <ctype.h>
#include <string.h>

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return !*a && !*b;
}

/* Decimal or 0x hexadecimal, optional sign; *negative set for '-'. */
static int parse_u64(const char *s, uint64_t *value, int *negative)
{
    uint64_t v = 0;
    unsigned base = 10;
    *negative = 0;
    if (*s == '+' || *s == '-') *negative = *s++ == '-';
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    if (!*s) return 0;
    for (; *s; ++s) {
        unsigned d;
        if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
        else if (base == 16 && *s >= 'a' && *s <= 'f') d = (unsigned)(*s - 'a' + 10);
        else if (base == 16 && *s >= 'A' && *s <= 'F') d = (unsigned)(*s - 'A' + 10);
        else return 0;
        if (v > (UINT64_MAX - d) / base) return 0;
        v = v * base + d;
    }
    *value = v;
    return 1;
}

static int parse_signed(const char *s, int64_t min, int64_t max, int64_t *out)
{
    uint64_t v;
    int neg;
    if (!parse_u64(s, &v, &neg)) return 0;
    if (neg) {
        if (v > (uint64_t)(-(min + 1)) + 1u) return 0;
        *out = v == 0 ? 0 : -(int64_t)(v - 1) - 1;
    } else {
        if (v > (uint64_t)max) return 0;
        *out = (int64_t)v;
    }
    return 1;
}

static int parse_unsigned(const char *s, uint64_t max, uint64_t *out)
{
    int neg;
    if (!parse_u64(s, out, &neg) || neg) return 0;
    return *out <= max;
}

static int operand(xc_context *ctx, uint32_t mode, uint32_t type, const char *s, uint8_t *out, size_t *n)
{
    int64_t sv = 0;
    uint64_t uv = 0;
    uint32_t raw;
    int wide = 1;
    switch (type) {
        case XXBYTE_TCL_OPERAND_INT1:
            if (!parse_signed(s, -128, 127, &sv)) return xc_error(ctx, "invalid INT1 operand '%s' (-128..127)", s);
            wide = 0;
            raw = (uint32_t)sv;
            break;
        case XXBYTE_TCL_OPERAND_INT4:
            if (!parse_signed(s, INT32_MIN, INT32_MAX, &sv)) return xc_error(ctx, "invalid INT4 operand '%s'", s);
            raw = (uint32_t)sv;
            break;
        case XXBYTE_TCL_OPERAND_OFFSET1:
            if (!parse_signed(s, -128, 127, &sv)) return xc_error(ctx, "invalid 1-byte jump offset '%s' (-128..+127)", s);
            wide = 0;
            raw = (uint32_t)sv;
            break;
        case XXBYTE_TCL_OPERAND_OFFSET4:
            if (!parse_signed(s, INT32_MIN, INT32_MAX, &sv)) return xc_error(ctx, "invalid jump offset '%s'", s);
            raw = (uint32_t)sv;
            break;
        case XXBYTE_TCL_OPERAND_UINT1:
        case XXBYTE_TCL_OPERAND_LIT1:
            if (!parse_unsigned(s, 255, &uv)) return xc_error(ctx, "invalid 1-byte operand '%s' (0..255)", s);
            wide = 0;
            raw = (uint32_t)uv;
            break;
        case XXBYTE_TCL_OPERAND_UINT4:
            if (!parse_unsigned(s, UINT64_MAX, &uv)) return xc_error(ctx, "invalid UINT4 operand '%s'", s);
            if (uv > UINT32_MAX) {
                /* Tcl 8.6 prints UINT4 >= 2^31 sign-extended to 64 bits */
                if (mode != XXBYTE_TCL_MODE_86 || uv < UINT64_C(0xFFFFFFFF80000000)) return xc_error(ctx, "UINT4 operand '%s' out of range", s);
            }
            raw = (uint32_t)uv;
            break;
        case XXBYTE_TCL_OPERAND_LIT4:
        case XXBYTE_TCL_OPERAND_AUX4:
            if (!parse_unsigned(s, UINT32_MAX, &uv)) return xc_error(ctx, "invalid index operand '%s'", s);
            raw = (uint32_t)uv;
            break;
        case XXBYTE_TCL_OPERAND_LVT1:
        case XXBYTE_TCL_OPERAND_LVT4:
            if (s[0] == '%' && (s[1] == 'v' || s[1] == 'V')) s += 2;
            if (!parse_unsigned(s, type == XXBYTE_TCL_OPERAND_LVT1 ? 255u : UINT32_MAX, &uv)) return xc_error(ctx, "invalid local operand '%s'", s);
            wide = type == XXBYTE_TCL_OPERAND_LVT4;
            raw = (uint32_t)uv;
            break;
        case XXBYTE_TCL_OPERAND_IDX4:
            if (ieq(s, "end")) raw = (uint32_t)-2;
            else if (!strncmp(s, "end-", 4) || !strncmp(s, "END-", 4)) {
                if (!parse_unsigned(s + 4, 2147483646u, &uv)) return xc_error(ctx, "invalid list index '%s'", s);
                raw = (uint32_t)(-2 - (int64_t)uv);
            } else {
                if (!parse_signed(s, INT32_MIN, INT32_MAX, &sv)) return xc_error(ctx, "invalid list index '%s'", s);
                raw = (uint32_t)sv;
            }
            break;
        case XXBYTE_TCL_OPERAND_SCLS1: {
            uint32_t i;
            wide = 0;
            for (i = 0; xxbyte_tcl_class_name(i); ++i)
                if (ieq(s, xxbyte_tcl_class_name(i))) break;
            if (!xxbyte_tcl_class_name(i)) {
                if (!parse_unsigned(s, 12, &uv)) return xc_error(ctx, "unknown string class '%s'", s);
                i = (uint32_t)uv;
            }
            raw = i;
            break;
        }
        default: return xc_error(ctx, "internal: operand type %u", (unsigned)type);
    }
    if (wide) {
        out[(*n)++] = (uint8_t)(raw >> 24);
        out[(*n)++] = (uint8_t)(raw >> 16);
        out[(*n)++] = (uint8_t)(raw >> 8);
        out[(*n)++] = (uint8_t)raw;
    } else {
        out[(*n)++] = (uint8_t)raw;
    }
    return 1;
}

static char *next_token(char **p)
{
    char *s = *p, *t;
    while (*s == ' ' || *s == '\t' || *s == ',' || *s == '\r') ++s;
    if (!*s) {
        *p = s;
        return NULL;
    }
    t = s;
    while (*s && *s != ' ' && *s != '\t' && *s != ',' && *s != '\r') ++s;
    if (*s) *s++ = 0;
    *p = s;
    return t;
}

int xc_tcl_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid Tcl mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_TCL, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid Tcl mode");
}

int xc_encode_tcl(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    xxbyte_tcl_opcode_info info;
    xxbyte_instruction insn;
    uint8_t code[16];
    size_t n = 0;
    int32_t opcode;
    uint32_t i;
    char *p = text, *tok;

    if (name[0] == '(') {
        /* "(pc) mnemonic ...", a disassembler line */
        size_t len = strlen(name);
        uint64_t pc;
        int neg;
        char number[32];
        if (len < 3 || len - 2 >= sizeof(number) || name[len - 1] != ')') return xc_error(ctx, "invalid pc prefix '%s'", name);
        memcpy(number, name + 1, len - 2);
        number[len - 2] = 0;
        if (!parse_u64(number, &pc, &neg) || neg) return xc_error(ctx, "invalid pc prefix '%s'", name);
        name = next_token(&p);
        if (!name) return xc_error(ctx, "missing mnemonic after the pc");
    }
    opcode = xxbyte_tcl_opcode_from_name(mode, name);
    if (opcode < 0) {
        uint32_t op;
        for (op = 0; op < 256; ++op) {
            if (xxbyte_tcl_opcode_info_get(mode, op, &info) != XXBYTE_STATUS_OK) break;
            if (ieq(info.name, name)) {
                opcode = (int32_t)op;
                break;
            }
        }
    }
    if (opcode < 0 || xxbyte_tcl_opcode_info_get(mode, (uint32_t)opcode, &info) != XXBYTE_STATUS_OK)
        return xc_error(ctx, "unknown Tcl %s instruction '%s'", xxbyte_tcl_mode_name(mode), name);
    code[n++] = (uint8_t)opcode;
    for (i = 0; i < info.operand_count; ++i) {
        tok = next_token(&p);
        if (!tok) return xc_error(ctx, "%s takes %u operand%s", info.name, (unsigned)info.operand_count, info.operand_count == 1 ? "" : "s");
        if (!operand(ctx, mode, info.operand_type[i], tok, code, &n)) return 0;
    }
    if (next_token(&p)) return xc_error(ctx, "%s takes %u operand%s", info.name, (unsigned)info.operand_count, info.operand_count == 1 ? "" : "s");
    if (xxbyte_decode(XXBYTE_FAMILY_TCL, mode, code, n, 0, &insn) != XXBYTE_STATUS_OK || insn.size != n || insn.opcode != (uint32_t)opcode)
        return xc_error(ctx, "internal: %s does not decode", info.name);
    *bytes = (uint8_t *)xx_mem_alloc(n);
    if (!*bytes) return xc_error(ctx, "out of memory");
    memcpy(*bytes, code, n);
    *size = n;
    return 1;
}

#else
int xc_tcl_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Tcl support is disabled");
}

int xc_encode_tcl(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Tcl support is disabled");
}
#endif
