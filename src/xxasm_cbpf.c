/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Classic BPF assembler (BSD bpf, Linux socket filters, seccomp): the
 * text xxbyte prints, which is libpcap's bpf_image ("tcpdump -d") text.
 * Every instruction is checked by decoding it again with xxbyte.
 *
 * Syntax, one instruction per line, optionally after the "(NNN)" instruction
 * number of tcpdump -d (it must match the position: origin + 8 * NNN):
 *   ld #k | #pktlen | [k] | [name] | [x + k] | M[k]      ldh/ldb [k] | [x + k]
 *   ldx #k | #pktlen | M[k]      ldxb 4*([k]&0xf)      st/stx M[k]
 *   add/sub/mul/div/mod/and/or/xor/lsh/rsh #k | x      neg  tax  txa
 *   ja T      jeq/jgt/jge/jset #k | x jt T jf F      ret #k | ret (A; "ret a")
 * k is a number or expression (decimal, 0x hex, negative values wrap to 32
 * bits); [name] is a Linux ancillary word ([proto] ... [vlan_tpid]) in the
 * Linux processors. T and F are absolute instruction numbers when they are
 * plain numbers, as tcpdump prints them, or else expressions giving a byte
 * address (labels), which must be a later instruction. The suffix
 * "{jt=N, jf=N, k=N}" that xxbyte prints with XXBYTE_FORMAT_EXACT sets the
 * fields the instruction does not use.
 */
#include "xxasm_internal.h"
#if XXASM_USE_CBPF
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_cbpf.h>
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

static int lower_eq(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n; ++i)
        if (!b[i] || tolower((unsigned char)a[i]) != b[i]) return 0;
    return b[n] == 0;
}

/* A 32-bit field from an expression: -2^31 .. 2^32-1. */
static int eval_k(xc_context *ctx, const char *text, uint32_t *k)
{
    uint64_t v = 0;
    char buf[256];
    size_t n = strlen(text);
    while (n && (text[n - 1] == ' ' || text[n - 1] == '\t')) --n;
    if (!n || n >= sizeof(buf)) return xc_error(ctx, "classic BPF: missing or too long constant");
    memcpy(buf, text, n);
    buf[n] = 0;
    if (!xc_eval(ctx, buf, &v)) return 0;
    if (ctx->unresolved && !ctx->final) v = 0;
    if ((int64_t)v < -(int64_t)0x80000000 || ((int64_t)v > 0 && v > 0xFFFFFFFFu))
        return xc_error(ctx, "classic BPF: constant out of 32-bit range");
    *k = (uint32_t)v;
    return 1;
}

static uint32_t current_index(xc_context *ctx)
{
    return (uint32_t)(ctx->pc / 8u);
}

/* A jump target: a plain number is an instruction number, anything else a
 * byte address. Stores the offset from the next instruction. */
static int eval_target(xc_context *ctx, const char *text, uint64_t *delta)
{
    const char *p = skip_ws(text);
    uint32_t n = current_index(ctx);
    uint64_t v = 0;
    if (isdigit((unsigned char)*p) || *p == '-') {
        uint32_t t;
        if (!eval_k(ctx, p, &t)) return 0;
        *delta = (uint64_t)(uint32_t)(t - n - 1u);
        return 1;
    }
    {
        char buf[256];
        size_t len = strlen(p);
        while (len && (p[len - 1] == ' ' || p[len - 1] == '\t')) --len;
        if (!len || len >= sizeof(buf)) return xc_error(ctx, "classic BPF: missing jump target");
        memcpy(buf, p, len);
        buf[len] = 0;
        if (!xc_eval(ctx, buf, &v)) return 0;
    }
    if (ctx->unresolved && !ctx->final) {
        *delta = 0;
        return 1;
    }
    if (v % 8u || v < ctx->pc + 8u) return xc_error(ctx, "classic BPF: jump target must be a later instruction");
    *delta = (v - ctx->pc - 8u) / 8u;
    return 1;
}

/* Splits "{jt=1, jf=2, k=0x5}" off the end of text. */
static int exact_suffix(xc_context *ctx, char *text, int *have, uint32_t *jt, uint32_t *jf, uint32_t *k)
{
    char *open = strrchr(text, '{'), *p;
    have[0] = have[1] = have[2] = 0;
    if (!open) return 1;
    p = open + 1;
    {
        char *close = strchr(p, '}');
        if (!close || *skip_ws(close + 1)) return xc_error(ctx, "classic BPF: malformed {...} field list");
        *close = 0;
    }
    *open = 0;
    for (;;) {
        char *comma, *eq;
        int which;
        uint32_t v;
        p = (char *)skip_ws(p);
        if (!*p) break;
        comma = strchr(p, ',');
        if (comma) *comma = 0;
        eq = strchr(p, '=');
        if (!eq) return xc_error(ctx, "classic BPF: field list needs name=value");
        *eq = 0;
        p = xc_trim(p);
        which = !strcmp(p, "jt") ? 0 : !strcmp(p, "jf") ? 1 : !strcmp(p, "k") ? 2 : -1;
        if (which < 0) return xc_error(ctx, "classic BPF: unknown field '%s'", p);
        if (have[which]) return xc_error(ctx, "classic BPF: field '%s' given twice", p);
        if (!eval_k(ctx, eq + 1, &v)) return 0;
        if (which < 2 && v > 255) return xc_error(ctx, "classic BPF: %s must be 0..255", p);
        have[which] = 1;
        if (which == 0) *jt = v;
        else if (which == 1) *jf = v;
        else *k = v;
        if (!comma) break;
        p = comma + 1;
    }
    return 1;
}

static const char *const ancillary_names[] = {
    "proto", "type", "ifidx", "nla", "nlan", "mark", "queue", "hatype", "rxhash", "cpu", "xor_x", "vlan_tci", "vlanp", "poff", "random", "vlan_tpid",
};

/* "[...]" contents: k, an ancillary name, or "x + k". */
static int parse_bracket(xc_context *ctx, const char *s, size_t n, int allow_x, int *indirect, uint32_t *k)
{
    char buf[256];
    char *p;
    size_t i;
    if (n >= sizeof(buf)) return xc_error(ctx, "classic BPF: operand too long");
    memcpy(buf, s, n);
    buf[n] = 0;
    p = xc_trim(buf);
    *indirect = 0;
    if (allow_x && (p[0] == 'x' || p[0] == 'X') && (p[1] == ' ' || p[1] == '\t' || p[1] == '+')) {
        p = (char *)skip_ws(p + 1);
        if (*p != '+') return xc_error(ctx, "classic BPF: expected [x + k]");
        *indirect = 1;
        return eval_k(ctx, p + 1, k);
    }
    if (!(ctx->processor & XXBYTE_CBPF_MODE_FLAG_BSD)) {
        for (i = 0; i < sizeof(ancillary_names) / sizeof(ancillary_names[0]); ++i)
            if (!strcmp(p, ancillary_names[i])) {
                *k = XXBYTE_CBPF_SKF_AD_OFF + 4u * (uint32_t)i;
                return 1;
            }
    }
    return eval_k(ctx, p, k);
}

/* Operand forms. */
enum { F_NONE, F_IMM, F_LEN, F_ABS, F_IND, F_MEM, F_MSH, F_X, F_A };

static int classify(xc_context *ctx, const char *op, int *form, uint32_t *k)
{
    size_t n = strlen(op);
    *k = 0;
    if (!n) {
        *form = F_NONE;
        return 1;
    }
    if (lower_eq(op, n, "x")) {
        *form = F_X;
        return 1;
    }
    if (lower_eq(op, n, "a")) {
        *form = F_A;
        return 1;
    }
    if (lower_eq(op, n, "#pktlen") || lower_eq(op, n, "#len") || lower_eq(op, n, "len")) {
        *form = F_LEN;
        return 1;
    }
    if (op[0] == '#') {
        *form = F_IMM;
        return eval_k(ctx, op + 1, k);
    }
    if ((op[0] == 'M' || op[0] == 'm') && op[1] == '[' && op[n - 1] == ']') {
        int ind;
        *form = F_MEM;
        return parse_bracket(ctx, op + 2, n - 3, 0, &ind, k);
    }
    if (op[0] == '[' && op[n - 1] == ']') {
        int ind;
        if (!parse_bracket(ctx, op + 1, n - 2, 1, &ind, k)) return 0;
        *form = ind ? F_IND : F_ABS;
        return 1;
    }
    if (!strncmp(op, "4*([", 4) && n > 9 && !strcmp(op + n - 6, "]&0xf)")) {
        int ind;
        *form = F_MSH;
        return parse_bracket(ctx, op + 4, n - 10, 0, &ind, k);
    }
    /* a bare constant (bpf_asm style without '#') */
    *form = F_IMM;
    return eval_k(ctx, op, k);
}

typedef struct cbpf_form {
    const char *name;
    uint8_t form;
    uint16_t code;
} cbpf_form;

static const cbpf_form forms[] = {
    {"ld", F_IMM, 0x00},   {"ld", F_ABS, 0x20},   {"ld", F_IND, 0x40},  {"ld", F_MEM, 0x60},  {"ld", F_LEN, 0x80},
    {"ldh", F_ABS, 0x28},  {"ldh", F_IND, 0x48},  {"ldb", F_ABS, 0x30}, {"ldb", F_IND, 0x50},
    {"ldx", F_IMM, 0x01},  {"ldx", F_MEM, 0x61},  {"ldx", F_LEN, 0x81}, {"ldxb", F_MSH, 0xB1},
    {"st", F_MEM, 0x02},   {"stx", F_MEM, 0x03},
    {"add", F_IMM, 0x04},  {"sub", F_IMM, 0x14},  {"mul", F_IMM, 0x24}, {"div", F_IMM, 0x34}, {"or", F_IMM, 0x44},
    {"and", F_IMM, 0x54},  {"lsh", F_IMM, 0x64},  {"rsh", F_IMM, 0x74}, {"mod", F_IMM, 0x94}, {"xor", F_IMM, 0xA4},
    {"add", F_X, 0x0C},    {"sub", F_X, 0x1C},    {"mul", F_X, 0x2C},   {"div", F_X, 0x3C},   {"or", F_X, 0x4C},
    {"and", F_X, 0x5C},    {"lsh", F_X, 0x6C},    {"rsh", F_X, 0x7C},   {"mod", F_X, 0x9C},   {"xor", F_X, 0xAC},
    {"neg", F_NONE, 0x84}, {"tax", F_NONE, 0x07}, {"txa", F_NONE, 0x87},
    {"ret", F_IMM, 0x06},  {"ret", F_NONE, 0x16}, {"ret", F_A, 0x16},
    {"jeq", F_IMM, 0x15},  {"jgt", F_IMM, 0x25},  {"jge", F_IMM, 0x35}, {"jset", F_IMM, 0x45},
    {"jeq", F_X, 0x1D},    {"jgt", F_X, 0x2D},    {"jge", F_X, 0x3D},   {"jset", F_X, 0x4D},
};

int xc_cbpf_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (mode > XXBYTE_CBPF_MODE_BSD_BE || ctx->mode != mode) return xc_error(ctx, "invalid classic BPF mode");
    return 1;
}

int xc_encode_cbpf(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    char mnem[16];
    char *rest = text, *jt_text = NULL, *jf_text = NULL;
    int form = F_NONE, have[3];
    uint32_t k = 0, xjt = 0, xjf = 0, xk = 0;
    size_t i, n;
    int is_jump, is_ja;
    xxbyte_cbpf_insn insn;
    uint8_t *out;
    uint32_t used;

    memset(&insn, 0, sizeof(insn));
    if (!xc_cbpf_processor_valid(ctx)) return 0;
    if (ctx->pc % 8u) return xc_error(ctx, "classic BPF instructions must be 8-byte aligned");
    /* "(NNN)" from tcpdump -d */
    if (name[0] == '(') {
        char *end = NULL;
        long long v;
        const char *w;
        errno = 0;
        v = strtoll(name + 1, &end, 10);
        if (!end || end == name + 1 || strcmp(end, ")")) return xc_error(ctx, "classic BPF: malformed instruction number '%s'", name);
        /* tcpdump prints the number as a C int: -2^31 .. 2^32-1 covers it and its unsigned reading */
        if (errno == ERANGE || v < -2147483647LL - 1 || v > 4294967295LL)
            return xc_error(ctx, "classic BPF: instruction number '%s' out of range", name);
        if ((uint32_t)v != current_index(ctx))
            return xc_error(ctx, "classic BPF: instruction number %lld, but this is instruction %u", v, (unsigned)current_index(ctx));
        w = skip_ws(text);
        n = 0;
        while (w[n] && w[n] != ' ' && w[n] != '\t') ++n;
        if (!n) return xc_error(ctx, "classic BPF: missing mnemonic");
        if (n >= sizeof(mnem)) return xc_error(ctx, "classic BPF: unknown mnemonic");
        memcpy(mnem, w, n);
        mnem[n] = 0;
        rest = (char *)skip_ws(w + n);
    } else {
        n = strlen(name);
        if (n >= sizeof(mnem)) return xc_error(ctx, "classic BPF: unknown mnemonic '%s'", name);
        memcpy(mnem, name, n + 1);
    }
    for (i = 0; mnem[i]; ++i) mnem[i] = (char)tolower((unsigned char)mnem[i]);
    if (!exact_suffix(ctx, rest, have, &xjt, &xjf, &xk)) return 0;
    is_ja = !strcmp(mnem, "ja") || !strcmp(mnem, "jmp");
    is_jump = !strcmp(mnem, "jeq") || !strcmp(mnem, "jgt") || !strcmp(mnem, "jge") || !strcmp(mnem, "jset");
    if (is_jump) {
        /* "#k jt T jf F" (tcpdump puts a tab before jf) */
        char *p = rest, *q;
        jt_text = NULL;
        for (q = p; *q; ++q)
            if ((q == p || q[-1] == ' ' || q[-1] == '\t') && q[0] == 'j' && q[1] == 't' && (q[2] == ' ' || q[2] == '\t')) jt_text = q;
        if (!jt_text) return xc_error(ctx, "classic BPF: %s needs 'jt T jf F'", mnem);
        *jt_text = 0;
        jt_text += 3;
        jf_text = NULL;
        for (q = jt_text; *q; ++q)
            if ((q[-1] == ' ' || q[-1] == '\t') && q[0] == 'j' && q[1] == 'f' && (q[2] == ' ' || q[2] == '\t')) {
                jf_text = q;
                break;
            }
        if (!jf_text) return xc_error(ctx, "classic BPF: %s needs 'jf F'", mnem);
        *jf_text = 0;
        jf_text += 3;
    }
    rest = xc_trim(rest);
    if (is_jump && *rest && rest[strlen(rest) - 1] == ',') {
        rest[strlen(rest) - 1] = 0;
        rest = xc_trim(rest);
    }
    if (is_ja) {
        uint64_t delta = 0;
        if (!*rest) return xc_error(ctx, "classic BPF: ja needs a target");
        if (!eval_target(ctx, rest, &delta)) return 0;
        if (delta > 0xFFFFFFFFu) return xc_error(ctx, "classic BPF: ja target out of range");
        insn.code = 0x05;
        insn.k = (uint32_t)delta;
    } else {
        int found = 0;
        if (!classify(ctx, rest, &form, &k)) return 0;
        for (i = 0; i < sizeof(forms) / sizeof(forms[0]); ++i)
            if (!strcmp(forms[i].name, mnem) && forms[i].form == form) {
                insn.code = forms[i].code;
                found = 1;
                break;
            }
        if (!found) {
            for (i = 0; i < sizeof(forms) / sizeof(forms[0]); ++i)
                if (!strcmp(forms[i].name, mnem)) return xc_error(ctx, "classic BPF: invalid operand for %s", mnem);
            return xc_error(ctx, "classic BPF: unknown mnemonic '%s'", mnem);
        }
        insn.k = k;
        if (is_jump) {
            uint64_t t = 0, f = 0;
            if (!eval_target(ctx, jt_text, &t) || !eval_target(ctx, jf_text, &f)) return 0;
            if (t > 255 || f > 255) {
                if (ctx->final || !ctx->unresolved) return xc_error(ctx, "classic BPF: conditional jump more than 255 instructions ahead");
                t = f = 0;
            }
            insn.jt = (uint8_t)t;
            insn.jf = (uint8_t)f;
        }
    }
    used = xxbyte_cbpf_code_fields(insn.code);
    if (((have[0] || have[1]) && (used & XXBYTE_CBPF_FIELD_JUMPS)) || (have[2] && (used & XXBYTE_CBPF_FIELD_K)))
        return xc_error(ctx, "classic BPF: {...} may only set fields that %s does not use", mnem);
    if (have[0]) insn.jt = (uint8_t)xjt;
    if (have[1]) insn.jf = (uint8_t)xjf;
    if (have[2]) insn.k = xk;
    out = (uint8_t *)xx_mem_alloc(8);
    if (!out) return xc_error(ctx, "out of memory");
    xxbyte_cbpf_write(mode, &insn, out);
    {
        xxbyte_instruction check;
        xxbyte_cbpf_insn back;
        if (xxbyte_decode(XXBYTE_FAMILY_CBPF, mode, out, 8, ctx->pc, &check) != XXBYTE_STATUS_OK || check.size != 8) {
            xx_mem_free(out);
            return xc_error(ctx, "internal: classic BPF instruction does not decode");
        }
        back = xxbyte_cbpf_read(mode, out);
        if (back.code != insn.code || back.jt != insn.jt || back.jf != insn.jf || back.k != insn.k || strcmp(check.mnemonic, mnem) != 0) {
            if (!(is_ja && !strcmp(check.mnemonic, "ja"))) {
                xx_mem_free(out);
                return xc_error(ctx, "internal: classic BPF instruction decodes differently");
            }
        }
    }
    *bytes = out;
    *size = 8;
    return 1;
}

#else
int xc_cbpf_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "classic BPF support is disabled");
}

int xc_encode_cbpf(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "classic BPF support is disabled");
}
#endif
