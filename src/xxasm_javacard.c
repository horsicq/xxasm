/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Java Card bytecode assembler (JCVMS Classic Edition 3.1, chapter 7).
 * The operand layout of each opcode comes from xxbyte: the opcode is decoded
 * once with zero operand bytes and the operand list it gives (type, size,
 * signedness) drives the encoder. Every result is decoded again by xxbyte.
 *
 * Syntax, one instruction per line, as xxbyte prints it:
 *   sconst_1                 implicit operands are not written
 *   bspush -3, sipush 1000, iipush 100000
 *   sload 4, sinc 1, -1, iinc_w 2, 300
 *   dup_x 2, 1               m, n (the two nibbles of the mn byte)
 *   ifeq 12, goto_w label    branch targets are addresses (expressions,
 *                            labels); the offset is target - address of the
 *                            branch opcode
 *   getfield_a_this #3       constant-pool indexes, '#' optional
 *   invokeinterface 2, #7, 1 nargs, index, method token
 *   newarray byte            boolean, byte, short, int or a number
 *   checkcast class, #5      class (0), boolean .. int, reference (14) or a number
 *   stableswitch {0: 20, 1: 24, default: 30}
 *   slookupswitch {-1: 20, 7: 24, default: 30}
 *                            table switches take consecutive keys (low to
 *                            high); lookup switches keep the pair order
 */
#include "xxasm_internal.h"
#if XXASM_USE_JAVACARD
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_javacard.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define JC_MAX_ENTRIES 65536u

typedef struct jc_out {
    uint8_t *p;
    size_t n, cap;
    int oom;
} jc_out;

static void out8(jc_out *o, uint32_t v)
{
    if (o->oom) return;
    if (o->n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 16;
        uint8_t *q = (uint8_t *)xx_mem_realloc(o->p, cap);
        if (!q) {
            o->oom = 1;
            return;
        }
        o->p = q;
        o->cap = cap;
    }
    o->p[o->n++] = (uint8_t)v;
}

static void out_be(jc_out *o, uint64_t v, unsigned size)
{
    while (size--) out8(o, (uint32_t)(v >> (size * 8u)));
}

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static int find_opcode(const char *name)
{
    uint32_t id;
    for (id = 1; id < XXBYTE_JAVACARD_ID_COUNT; ++id) {
        const char *m = xxbyte_javacard_mnemonic(id);
        if (m && ieq(m, name)) return xxbyte_javacard_opcode(id);
    }
    return -1;
}

/* Signed or unsigned value of an expression with a range check (deferred
 * until the final pass). */
static int value(xc_context *ctx, const char *text, int64_t lo, int64_t hi, int64_t *v, const char *what)
{
    uint64_t u;
    if (!*text) return xc_error(ctx, "expected %s", what);
    if (!xc_eval(ctx, text, &u)) return 0;
    *v = (int64_t)u;
    if (ctx->final && (*v < lo || *v > hi)) return xc_error(ctx, "%s out of range (%lld..%lld): %s", what, (long long)lo, (long long)hi, text);
    if (*v < lo || *v > hi) *v = 0;
    return 1;
}

static int type_code(xc_context *ctx, const char *text, int newarray, int64_t *v)
{
    static const char *const names[] = {"boolean", "byte", "short", "int"};
    size_t i;
    if (!newarray && ieq(text, "class")) {
        *v = 0;
        return 1;
    }
    if (!newarray && ieq(text, "reference")) {
        *v = XXBYTE_JAVACARD_T_REFERENCE;
        return 1;
    }
    for (i = 0; i < 4; ++i)
        if (ieq(text, names[i])) {
            *v = (int64_t)(XXBYTE_JAVACARD_T_BOOLEAN + i);
            return 1;
        }
    return value(ctx, text, 0, 255, v, "array type");
}

static int64_t smin(unsigned size)
{
    return -((int64_t)1 << (size * 8u - 1u));
}

static int64_t smax(unsigned size)
{
    return ((int64_t)1 << (size * 8u - 1u)) - 1;
}

static int branch(xc_context *ctx, const char *text, unsigned size, jc_out *o)
{
    uint64_t target;
    int64_t offset;
    if (!*text) return xc_error(ctx, "expected a branch target");
    if (!xc_eval(ctx, text, &target)) return 0;
    offset = (int64_t)(target - ctx->pc);
    if (offset < smin(size) || offset > smax(size)) {
        if (ctx->final) return xc_error(ctx, "branch target out of range (%d-byte offset %lld)", (int)size, (long long)offset);
        offset = 0;
    }
    out_be(o, (uint64_t)offset, size);
    return 1;
}

static int encode_switch(xc_context *ctx, int op, char *text, jc_out *o)
{
    int table = op == 0x73 || op == 0x74, wide = op == 0x74 || op == 0x76;
    unsigned ksize = wide ? 4u : 2u;
    char *body, *end, **parts;
    char *dflt = NULL;
    int count, i, n = 0;
    int64_t *keys;
    char **targets;
    int ok = 0;

    body = xc_trim(text);
    end = body + strlen(body);
    if (*body != '{' || end == body || end[-1] != '}') return xc_error(ctx, "expected {key: target, ..., default: target}");
    end[-1] = 0;
    ++body;
    parts = (char **)xx_mem_alloc((JC_MAX_ENTRIES + 1u) * sizeof(char *));
    keys = (int64_t *)xx_mem_alloc((JC_MAX_ENTRIES + 1u) * sizeof(int64_t));
    targets = (char **)xx_mem_alloc((JC_MAX_ENTRIES + 1u) * sizeof(char *));
    if (!parts || !keys || !targets) {
        xc_error(ctx, "out of memory");
        goto done;
    }
    count = xc_split(body, parts, JC_MAX_ENTRIES + 1u);
    if (count < 0) {
        xc_error(ctx, "invalid switch table");
        goto done;
    }
    for (i = 0; i < count; ++i) {
        char *colon = strchr(parts[i], ':');
        char *key;
        if (!colon) {
            xc_error(ctx, "expected key: target");
            goto done;
        }
        *colon = 0;
        key = xc_trim(parts[i]);
        if (ieq(key, "default")) {
            if (dflt) {
                xc_error(ctx, "two defaults");
                goto done;
            }
            dflt = xc_trim(colon + 1);
            continue;
        }
        if (!value(ctx, key, smin(ksize), smax(ksize), &keys[n], "switch key")) goto done;
        targets[n++] = xc_trim(colon + 1);
    }
    if (!dflt) {
        xc_error(ctx, "switch without default");
        goto done;
    }
    out8(o, (uint32_t)op);
    if (!branch(ctx, dflt, 2, o)) goto done;
    if (table) {
        if (n == 0) {
            xc_error(ctx, "a table switch needs at least one key");
            goto done;
        }
        for (i = 1; i < n; ++i)
            if (keys[i] != keys[0] + i) {
                xc_error(ctx, "table switch keys must be consecutive");
                goto done;
            }
        out_be(o, (uint64_t)keys[0], ksize);
        out_be(o, (uint64_t)keys[n - 1], ksize);
        for (i = 0; i < n; ++i)
            if (!branch(ctx, targets[i], 2, o)) goto done;
    } else {
        if (n > 65535) {
            xc_error(ctx, "too many pairs");
            goto done;
        }
        out_be(o, (uint64_t)n, 2);
        for (i = 0; i < n; ++i) {
            out_be(o, (uint64_t)keys[i], ksize);
            if (!branch(ctx, targets[i], 2, o)) goto done;
        }
    }
    ok = 1;
done:
    xx_mem_free(parts);
    xx_mem_free(keys);
    xx_mem_free(targets);
    return ok;
}

static int encode(xc_context *ctx, int op, char *text, jc_out *o)
{
    static const uint8_t zeros[16] = {0};
    uint8_t probe[16];
    xxbyte_instruction shape;
    char *parts[8];
    int count, i, want = 0, k = 0;

    if (op >= 0x73 && op <= 0x76) return encode_switch(ctx, op, text, o);
    memcpy(probe, zeros, sizeof(probe));
    probe[0] = (uint8_t)op;
    if (xxbyte_decode(XXBYTE_FAMILY_JAVACARD, XXBYTE_JAVACARD_MODE_DEFAULT, probe, sizeof(probe), 0, &shape) != XXBYTE_STATUS_OK)
        return xc_error(ctx, "internal: opcode 0x%02X does not decode", (unsigned)op);
    for (i = 0; i < (int)shape.operand_count; ++i)
        if (!(shape.operands[i].flags & XXBYTE_OPERAND_FLAG_IMPLICIT)) ++want;
    count = xc_split(text, parts, 8);
    if (count < 0) return xc_error(ctx, "invalid operands");
    if (count != want) return xc_error(ctx, "%s takes %d operand(s)", shape.mnemonic, want);
    out8(o, (uint32_t)op);
    for (i = 0; i < (int)shape.operand_count; ++i) {
        const xxbyte_operand *s = &shape.operands[i];
        const char *t;
        int64_t v = 0;
        if (s->flags & XXBYTE_OPERAND_FLAG_IMPLICIT) continue;
        t = xc_trim(parts[k++]);
        if (s->type == XXBYTE_OPERAND_BRANCH) {
            if (!branch(ctx, t, s->size, o)) return 0;
            continue;
        }
        if (s->type == XXBYTE_OPERAND_IMMEDIATE && i == 0 && (op == 0x90 || op == 0x94 || op == 0x95)) {
            if (!type_code(ctx, t, op == 0x90, &v)) return 0;
        } else if (op == 0x3F || op == 0x40) { /* dup_x, swap_x: m, n nibbles */
            if (!value(ctx, t, 0, 15, &v, i == 0 ? "m" : "n")) return 0;
            if (i == 1) {
                if (!o->oom) o->p[o->n - 1] |= (uint8_t)v;
                continue;
            }
            out8(o, (uint32_t)v << 4);
            continue;
        } else if (s->type == XXBYTE_OPERAND_INDEX) {
            if (s->kind == XXBYTE_INDEX_CONSTANT && *t != '#' && !isdigit((unsigned char)*t)) return xc_error(ctx, "expected a constant-pool index #N");
            if (!value(ctx, t, 0, ((int64_t)1 << (s->size * 8u)) - 1, &v, "index")) return 0;
        } else if (s->flags & XXBYTE_OPERAND_FLAG_SIGNED) {
            if (!value(ctx, t, smin(s->size), smax(s->size), &v, "immediate")) return 0;
        } else {
            if (!value(ctx, t, 0, ((int64_t)1 << (s->size * 8u)) - 1, &v, "immediate")) return 0;
        }
        out_be(o, (uint64_t)v, s->size);
    }
    return 1;
}

int xc_javacard_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid Java Card mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_JAVACARD, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid Java Card mode");
}

int xc_encode_javacard(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    jc_out o;
    xxbyte_instruction insn;
    int op = find_opcode(name);

    if (op < 0) return xc_error(ctx, "unknown Java Card instruction '%s'", name);
    memset(&o, 0, sizeof(o));
    if (!encode(ctx, op, text, &o)) {
        xx_mem_free(o.p);
        return 0;
    }
    if (o.oom) {
        xx_mem_free(o.p);
        return xc_error(ctx, "out of memory");
    }
    if (xxbyte_decode(XXBYTE_FAMILY_JAVACARD, XXBYTE_JAVACARD_MODE_DEFAULT, o.p, o.n, ctx->pc, &insn) != XXBYTE_STATUS_OK || insn.size != o.n ||
        insn.opcode != (uint32_t)op) {
        xx_mem_free(o.p);
        return xc_error(ctx, "internal: %s does not decode back", name);
    }
    *bytes = o.p;
    *size = o.n;
    return 1;
}

#else
int xc_javacard_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "Java Card support is disabled");
}

int xc_encode_javacard(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "Java Card support is disabled");
}
#endif
