/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/*
 * Z-machine code (xxbyte family ZMACHINE): the assembler side of the xxbyte
 * Z-machine text (see docs/zmachine.md). Processors zmachine1 ..
 * zmachine8 select the story file version (zmachine = version 5); the mode
 * is the version, the low 12 bits of the processor.
 *
 * Syntax, exactly as xxbyte prints it:
 *   add g10, 5 -> sp              operands, store after "->"
 *   je local0, 300 ?0x4A2         branch (absolute target or label)
 *   jz sp ?~rtrue                 branch on false; rtrue / rfalse
 *   inc local3 / inc [sp]         variable reference / indirect
 *   jump label                    absolute target
 *   print "text\n"                inline text (default encoding)
 *   print [0x11AA, 0x94A5]        inline text as words
 *   5:2  ?L:2  0x40:1  je.v       non-default encodings (wide constant,
 *                                 two-byte branch, one-byte jump offset,
 *                                 variable form of a 2OP)
 * Constants 0-255 are small, others (-32768 .. 65535) large; 2OP opcodes
 * use the long form when both operands are small constants or variables.
 * Every instruction is checked by decoding it back with xxbyte.
 */

#include "xxasm_internal.h"

#if XXASM_USE_ZMACHINE
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_zmachine.h>
#include <xxfclib/memory/xx_memory.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define ZM_MAX_PARTS 16
#define ZM_MAX_TEXT 65536

typedef struct zm_asm {
    xc_context *ctx;
    uint32_t version;
    const char *name;
} zm_asm;

typedef struct zm_operand {
    uint8_t type; /* 0 large, 1 small, 2 variable */
    uint16_t value;
} zm_operand;

/* sp, local0-local14, g00-gef */
static int zm_var_name(const char *t, uint32_t *v)
{
    char *end;
    unsigned long n;
    if (xc_equal(t, "sp")) {
        *v = 0;
        return 1;
    }
    if ((t[0] == 'l' || t[0] == 'L') && !strncmp(t + 1, "ocal", 4) && isdigit((unsigned char)t[5])) {
        n = strtoul(t + 5, &end, 10);
        if (*end || n > 14 || (t[5] == '0' && t[6])) return 0;
        *v = (uint32_t)n + 1u;
        return 1;
    }
    if ((t[0] == 'g' || t[0] == 'G') && isxdigit((unsigned char)t[1]) && isxdigit((unsigned char)t[2]) && !t[3]) {
        n = strtoul(t + 1, &end, 16);
        if (n > 0xEF) return 0;
        *v = (uint32_t)n + 16u;
        return 1;
    }
    return 0;
}

/* Strips a ":N" width marker; returns N or 0. */
static int zm_marker(char *t)
{
    size_t n = strlen(t);
    if (n >= 3 && t[n - 2] == ':' && (t[n - 1] == '1' || t[n - 1] == '2')) {
        int w = t[n - 1] - '0';
        t[n - 2] = 0;
        xc_trim(t);
        return w;
    }
    return 0;
}

static int zm_value(zm_asm *a, const char *t, int64_t *out)
{
    uint64_t v = 0;
    if (!*t) return xc_error(a->ctx, "%s: missing operand", a->name);
    if (!xc_eval(a->ctx, t, &v)) return 0;
    *out = (int64_t)v;
    return 1;
}

/* A value operand (or, with varref, a variable reference). */
static int zm_operand_parse(zm_asm *a, char *t, int varref, zm_operand *op)
{
    uint32_t var = 0;
    int w;
    int64_t v = 0;
    t = xc_trim(t);
    w = zm_marker(t);
    if (w == 1) return xc_error(a->ctx, "%s: ':1' applies to jump offsets", a->name);
    if (varref) {
        size_t n = strlen(t);
        if (n >= 2 && t[0] == '[' && t[n - 1] == ']') {
            char *inner = t + 1;
            t[n - 1] = 0;
            inner = xc_trim(inner);
            if (w || !zm_var_name(inner, &var)) return xc_error(a->ctx, "%s: expected [variable]", a->name);
            op->type = 2;
            op->value = (uint16_t)var;
            return 1;
        }
        if (zm_var_name(t, &var)) {
            op->type = w == 2 ? 0 : 1;
            op->value = (uint16_t)var;
            return 1;
        }
    } else if (zm_var_name(t, &var)) {
        if (w) return xc_error(a->ctx, "%s: a variable has no width", a->name);
        op->type = 2;
        op->value = (uint16_t)var;
        return 1;
    }
    if (!zm_value(a, t, &v)) return 0;
    if (a->ctx->final && !a->ctx->unresolved && (v < -32768 || v > 65535)) return xc_error(a->ctx, "%s: constant out of range", a->name);
    op->value = (uint16_t)v;
    op->type = (w == 2 || a->ctx->unresolved || v < 0 || v > 255) ? 0 : 1;
    return 1;
}

/* top-level position of "->" or of " ?" (outside quotes and brackets) */
static char *zm_find(char *t, int what)
{
    char quote = 0;
    int depth = 0;
    for (; *t; ++t) {
        if (quote) {
            if (*t == '\\' && t[1]) ++t;
            else if (*t == quote) quote = 0;
        } else if (*t == '"') quote = '"';
        else if (*t == '[' || *t == '(') ++depth;
        else if (*t == ']' || *t == ')') --depth;
        else if (!depth && what == '>' && t[0] == '-' && t[1] == '>') return t;
        else if (!depth && what == '?' && t[0] == '?') return t;
    }
    return NULL;
}

typedef struct zm_out {
    uint8_t b[64];
    uint32_t n;
} zm_out;

static void put8(zm_out *o, uint32_t v)
{
    if (o->n < sizeof(o->b)) o->b[o->n] = (uint8_t)v;
    ++o->n;
}

static int zm_text(zm_asm *a, char *t, uint16_t **words, size_t *count)
{
    size_t n = strlen(t);
    t = xc_trim(t);
    n = strlen(t);
    if (n >= 2 && t[0] == '"' && t[n - 1] == '"') {
        uint16_t *z = (uint16_t *)xx_mem_alloc(sizeof(uint16_t) * (n + 1u));
        size_t zc = 0, i, wc = 0;
        xxbyte_status st;
        if (!z) return xc_error(a->ctx, "out of memory");
        for (i = 1; i + 1 < n; ++i) {
            char c = t[i];
            if (c == '\\') {
                char e = t[++i];
                if (i + 1 >= n) {
                    xx_mem_free(z);
                    return xc_error(a->ctx, "%s: bad escape", a->name);
                }
                if (e == 'n') z[zc++] = 13;
                else if (e == '"' || e == '\\') z[zc++] = (uint16_t)e;
                else if (e == '{') {
                    unsigned long v = 0;
                    size_t k = i + 1;
                    /* saturate above 1023 so that long digit strings cannot wrap */
                    while (k + 1 < n && isdigit((unsigned char)t[k])) {
                        if (v <= 1023u) v = v * 10u + (unsigned long)(t[k] - '0');
                        ++k;
                    }
                    if (k == i + 1 || k + 1 >= n || t[k] != '}' || v > 1023) {
                        xx_mem_free(z);
                        return xc_error(a->ctx, "%s: bad \\{N} escape", a->name);
                    }
                    z[zc++] = (uint16_t)v;
                    i = k;
                } else {
                    xx_mem_free(z);
                    return xc_error(a->ctx, "%s: unknown escape '\\%c'", a->name, e);
                }
            } else if (c == '"') {
                xx_mem_free(z);
                return xc_error(a->ctx, "%s: unescaped '\"' in text", a->name);
            } else {
                z[zc++] = (uint16_t)(unsigned char)c;
            }
        }
        st = xxbyte_zmachine_encode_text(a->version, z, zc, NULL, 0, &wc);
        if (st != XXBYTE_STATUS_OUT_OF_MEMORY && st != XXBYTE_STATUS_OK) {
            xx_mem_free(z);
            return xc_error(a->ctx, "%s: text cannot be encoded", a->name);
        }
        *words = (uint16_t *)xx_mem_alloc(sizeof(uint16_t) * (wc + 1u));
        if (!*words) {
            xx_mem_free(z);
            return xc_error(a->ctx, "out of memory");
        }
        st = xxbyte_zmachine_encode_text(a->version, z, zc, *words, wc, &wc);
        xx_mem_free(z);
        if (st != XXBYTE_STATUS_OK) return xc_error(a->ctx, "%s: text cannot be encoded", a->name);
        *count = wc;
        return 1;
    }
    if (n >= 2 && t[0] == '[' && t[n - 1] == ']') {
        char **parts;
        int k, np;
        t[n - 1] = 0;
        parts = (char **)xx_mem_alloc(sizeof(char *) * ZM_MAX_TEXT);
        if (!parts) return xc_error(a->ctx, "out of memory");
        np = xc_split(t + 1, parts, ZM_MAX_TEXT);
        if (np <= 0) {
            xx_mem_free(parts);
            return xc_error(a->ctx, "%s: expected [word, ...]", a->name);
        }
        *words = (uint16_t *)xx_mem_alloc(sizeof(uint16_t) * (size_t)np);
        if (!*words) {
            xx_mem_free(parts);
            return xc_error(a->ctx, "out of memory");
        }
        for (k = 0; k < np; ++k) {
            int64_t v = 0;
            if (!zm_value(a, xc_trim(parts[k]), &v)) {
                xx_mem_free(parts);
                xx_mem_free(*words);
                *words = NULL;
                return 0;
            }
            if (v < 0 || v > 0xFFFF || ((v & 0x8000) != 0) != (k == np - 1)) {
                xx_mem_free(parts);
                xx_mem_free(*words);
                *words = NULL;
                return xc_error(a->ctx, "%s: text words: only the last has bit 15 set", a->name);
            }
            (*words)[k] = (uint16_t)v;
        }
        xx_mem_free(parts);
        *count = (size_t)np;
        return 1;
    }
    return xc_error(a->ctx, "%s: expected \"text\" or [words]", a->name);
}

int xc_zmachine_processor_valid(xc_context *ctx)
{
    uint32_t mode = (uint32_t)(ctx->processor & 0xFFFu);
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid Z-machine mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_ZMACHINE, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid Z-machine version");
}

int xc_encode_zmachine(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    zm_asm a;
    xxbyte_zmachine_opcode_info info;
    char mn[64], *store_text = NULL, *branch_text = NULL, *parts[ZM_MAX_PARTS];
    zm_operand ops[8];
    int np = 0, i, force_var = 0, jump_width = 0, branch_long = 0, branch_false = 0, branch_ret = -1;
    uint32_t store_var = 0, nops;
    size_t len = strlen(name);
    zm_out o;
    uint16_t *words = NULL;
    size_t nwords = 0;
    int64_t jump_target = 0, branch_target = 0;
    uint8_t *buf;
    xxbyte_instruction insn;
    memset(&a, 0, sizeof(a));
    memset(&o, 0, sizeof(o));
    memset(ops, 0, sizeof(ops));
    a.ctx = ctx;
    a.version = (uint32_t)(ctx->processor & 0xFFFu);
    a.name = name;
    if (len >= sizeof(mn)) return xc_error(ctx, "unknown Z-machine instruction '%s'", name);
    memcpy(mn, name, len + 1);
    if (len > 2 && mn[len - 2] == '.' && (mn[len - 1] == 'v' || mn[len - 1] == 'V')) {
        mn[len - 2] = 0;
        force_var = 1;
    }
    if (xxbyte_zmachine_find_opcode(a.version, mn, &info) != XXBYTE_STATUS_OK)
        return xc_error(ctx, "unknown Z-machine instruction '%s' for version %u", name, (unsigned)a.version);
    if (force_var && info.op_class != XXBYTE_ZMACHINE_CLASS_2OP) return xc_error(ctx, "%s: '.v' applies to 2OP instructions", name);
    text = xc_trim(text);
    /* text */
    if (info.text) {
        if (!zm_text(&a, text, &words, &nwords)) return 0;
        text = (char *)"";
    }
    /* branch, store */
    if (info.branch) {
        char *q = zm_find(text, '?'), *t;
        if (!q) return xc_error(ctx, "%s: missing branch ('?target')", name);
        *q = 0;
        t = q + 1;
        if (*t == '~') {
            branch_false = 1;
            ++t;
        }
        t = xc_trim(t);
        branch_long = zm_marker(t);
        if (branch_long == 1) return xc_error(ctx, "%s: branch width is ':2' or none", name);
        branch_text = t;
        if (xc_equal(t, "rtrue")) branch_ret = 1;
        else if (xc_equal(t, "rfalse")) branch_ret = 0;
        else if (!zm_value(&a, t, &branch_target)) return 0;
    } else if (zm_find(text, '?')) {
        return xc_error(ctx, "%s takes no branch", name);
    }
    if (info.store) {
        char *s = zm_find(text, '>');
        if (!s) return xc_error(ctx, "%s: missing store ('-> variable')", name);
        *s = 0;
        store_text = xc_trim(s + 2);
        if (!zm_var_name(store_text, &store_var)) return xc_error(ctx, "%s: store to sp, localN or gNN", name);
    } else if (zm_find(text, '>')) {
        return xc_error(ctx, "%s takes no store", name);
    }
    (void)branch_text;
    text = xc_trim(text);
    if (*text) {
        np = xc_split(text, parts, ZM_MAX_PARTS);
        if (np < 0) {
            xx_mem_free(words);
            return xc_error(ctx, "%s: bad operands", name);
        }
    }
    if ((uint32_t)np > info.max_operands || (info.op_class == XXBYTE_ZMACHINE_CLASS_1OP && np != 1)) {
        xx_mem_free(words);
        return xc_error(ctx, "%s takes %s%u operand%s", name, info.op_class == XXBYTE_ZMACHINE_CLASS_1OP ? "" : "at most ", (unsigned)info.max_operands,
                        info.max_operands == 1 ? "" : "s");
    }
    nops = (uint32_t)np;
    for (i = 0; i < np; ++i) {
        if (info.role == XXBYTE_ZMACHINE_ROLE_JUMP) {
            char *t = xc_trim(parts[i]);
            uint32_t var = 0;
            jump_width = zm_marker(t);
            if (zm_var_name(t, &var)) {
                if (jump_width) {
                    xx_mem_free(words);
                    return xc_error(ctx, "%s: a variable has no width", name);
                }
                ops[i].type = 2;
                ops[i].value = (uint16_t)var;
                jump_width = -1;
            } else {
                if (!zm_value(&a, t, &jump_target)) {
                    xx_mem_free(words);
                    return 0;
                }
                ops[i].type = jump_width == 1 ? 1 : 0;
            }
            continue;
        }
        if (!zm_operand_parse(&a, parts[i], i == 0 && info.varref, &ops[i])) {
            xx_mem_free(words);
            return 0;
        }
    }
    /* opcode bytes */
    switch (info.op_class) {
        case XXBYTE_ZMACHINE_CLASS_2OP:
            if (!force_var && nops == 2 && ops[0].type != 0 && ops[1].type != 0) {
                put8(&o, (ops[0].type == 2 ? 0x40u : 0u) | (ops[1].type == 2 ? 0x20u : 0u) | info.number);
                break;
            }
            put8(&o, 0xC0u | info.number);
            goto types;
        case XXBYTE_ZMACHINE_CLASS_1OP: put8(&o, 0x80u | ((uint32_t)ops[0].type << 4) | info.number); break;
        case XXBYTE_ZMACHINE_CLASS_0OP: put8(&o, 0xB0u | info.number); break;
        case XXBYTE_ZMACHINE_CLASS_VAR: put8(&o, 0xE0u | info.number); goto types;
        default:
            put8(&o, 0xBE);
            put8(&o, info.number);
        types: {
            uint32_t nbytes = info.max_operands == 8 ? 2u : 1u, k;
            for (k = 0; k < nbytes; ++k) {
                uint32_t b = 0, j;
                for (j = 0; j < 4; ++j) {
                    uint32_t idx = 4u * k + j;
                    b = b << 2 | (idx < nops ? ops[idx].type : 3u);
                }
                put8(&o, b);
            }
            break;
        }
    }
    for (i = 0; i < (int)nops; ++i) {
        if (info.role == XXBYTE_ZMACHINE_ROLE_JUMP && ops[i].type != 2) {
            /* the offset from the end of the instruction */
            uint32_t end = o.n + (ops[i].type == 0 ? 2u : 1u);
            int64_t off = jump_target - (int64_t)(ctx->pc + end) + 2;
            if (ops[i].type == 0) {
                if (ctx->final && !ctx->unresolved && (off < -32768 || off > 32767)) {
                    xx_mem_free(words);
                    return xc_error(ctx, "%s: target out of range", name);
                }
                put8(&o, ((uint32_t)off >> 8) & 0xFFu);
                put8(&o, (uint32_t)off & 0xFFu);
            } else {
                if (ctx->final && !ctx->unresolved && (off < 0 || off > 255)) {
                    xx_mem_free(words);
                    return xc_error(ctx, "%s: target out of range for a one-byte offset", name);
                }
                put8(&o, (uint32_t)off & 0xFFu);
            }
            continue;
        }
        if (ops[i].type == 0) {
            put8(&o, ops[i].value >> 8);
            put8(&o, ops[i].value & 0xFFu);
        } else {
            put8(&o, ops[i].value & 0xFFu);
        }
    }
    if (info.store) put8(&o, store_var);
    if (info.branch) {
        uint32_t sense = branch_false ? 0u : 0x80u;
        if (branch_ret >= 0) {
            if (branch_long == 2) {
                put8(&o, sense);
                put8(&o, (uint32_t)branch_ret);
            } else {
                put8(&o, sense | 0x40u | (uint32_t)branch_ret);
            }
        } else {
            int64_t off_short = branch_target - (int64_t)(ctx->pc + o.n + 1u) + 2;
            int64_t off_long = branch_target - (int64_t)(ctx->pc + o.n + 2u) + 2;
            if (branch_long != 2 && !ctx->unresolved && off_short >= 2 && off_short <= 63) {
                put8(&o, sense | 0x40u | (uint32_t)off_short);
            } else {
                if (ctx->final && !ctx->unresolved && (off_long < -8192 || off_long > 8191 || off_long == 0 || off_long == 1)) {
                    xx_mem_free(words);
                    return xc_error(ctx, "%s: branch target out of range", name);
                }
                put8(&o, sense | (((uint32_t)off_long >> 8) & 0x3Fu));
                put8(&o, (uint32_t)off_long & 0xFFu);
            }
        }
    }
    if (o.n > sizeof(o.b)) {
        xx_mem_free(words);
        return xc_error(ctx, "%s: instruction too long", name);
    }
    buf = (uint8_t *)xx_mem_alloc(o.n + 2u * nwords + 1u);
    if (!buf) {
        xx_mem_free(words);
        return xc_error(ctx, "out of memory");
    }
    memcpy(buf, o.b, o.n);
    for (i = 0; i < (int)nwords; ++i) {
        buf[o.n + 2u * (uint32_t)i] = (uint8_t)(words[i] >> 8);
        buf[o.n + 2u * (uint32_t)i + 1u] = (uint8_t)words[i];
    }
    *size = o.n + 2u * nwords;
    xx_mem_free(words);
    /* the bytes must decode back as this instruction, exactly */
    if (xxbyte_decode(XXBYTE_FAMILY_ZMACHINE, a.version, buf, *size, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != *size || insn.id != info.id) {
        xx_mem_free(buf);
        return xc_error(ctx, "%s: operands do not form a valid instruction", name);
    }
    *bytes = buf;
    return 1;
}

#else
int xc_zmachine_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Z-machine support is disabled");
}

int xc_encode_zmachine(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Z-machine support is disabled");
}
#endif
