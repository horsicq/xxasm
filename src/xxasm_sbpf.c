/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. Solana sBPF assembler (SBPFv0 to SBPFv4): the text xxbyte prints for
 * XXBYTE_FAMILY_SBPF, which is the text of the solana-sbpf disassembler.
 * Every instruction is checked by decoding it again with xxbyte.
 *
 * Syntax, one instruction per line (names are case-insensitive):
 *   add64 r1, 5      add64 r1, r2      neg64 r3      le16 r2   be64 r2
 *   lddw r1, 0x1122334455667788
 *   ldxw r1, [r10-0x8]   stb [r10-0x1], 255   stxdw [r10-0x8], r1
 *   ja target        jeq r1, 7, target       jeq32 r1, r2, target (v3+)
 *   syscall sol_log_ syscall 12345   (a known syscall name or a hash)
 *   call target      v3+: a pc-relative call (src 1); "call N" with a
 *                    plain decimal N is a call with src 2 and imm N
 *                    v0..v2: "call entrypoint", "call function_N" or
 *                    "call label" give the loader's key of that function
 *                    (the murmur3 hash of "entrypoint" or of the pc)
 *   callx r3         the register field the version uses
 *   exit
 * A target is a label or an expression (a byte address, 8 per slot); an
 * undefined lbb_N (the block labels of a listing) is slot N, i.e. address
 * 8 * N from address 0. Registers are r0..r15. Immediates are 32-bit
 * (-2^31 .. 2^32-1), offsets 16-bit. A leading "N:" (the slot number of a
 * raw xxbyte_disasm_file listing) is skipped, so listings assemble as they
 * are; "[invalid]" targets and "unknown opcode=" lines do not assemble.
 */
#include "xxasm_internal.h"
#if XXASM_USE_SBPF
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_sbpf.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define SB_SLOT 8u

/* A decimal slot number 0 .. 2^61-1 (its byte address fits 64 bits). */
static int sb_slot_number(const char *t, int64_t *slot)
{
    uint64_t v = 0;
    if (!isdigit((unsigned char)*t)) return 0;
    for (; isdigit((unsigned char)*t); ++t) {
        v = v * 10u + (uint64_t)(*t - '0');
        if (v > UINT64_MAX / SB_SLOT) return 0;
    }
    if (*t) return 0;
    *slot = (int64_t)v;
    return 1;
}

static int sb_ieq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static int sb_reg(xc_context *ctx, const char *text, unsigned *reg)
{
    char *end;
    unsigned long v;
    while (isspace((unsigned char)*text)) ++text;
    if ((text[0] != 'r' && text[0] != 'R') || !isdigit((unsigned char)text[1])) return xc_error(ctx, "sBPF: expected a register r0..r15");
    v = strtoul(text + 1, &end, 10);
    while (isspace((unsigned char)*end)) ++end;
    if (*end || v > 15) return xc_error(ctx, "sBPF: expected a register r0..r15");
    *reg = (unsigned)v;
    return 1;
}

static int sb_is_reg(const char *text)
{
    while (isspace((unsigned char)*text)) ++text;
    return (text[0] == 'r' || text[0] == 'R') && isdigit((unsigned char)text[1]);
}

/* An expression; while layout is not final, an unknown symbol gives 0. */
static int sb_value(xc_context *ctx, char *text, uint64_t *value)
{
    text = xc_trim(text);
    if (!*text) return xc_error(ctx, "sBPF: missing operand");
    ctx->unresolved = false;
    if (!xc_eval(ctx, text, value)) return 0;
    if (ctx->unresolved && !ctx->final) *value = 0;
    return 1;
}

static int sb_imm32(xc_context *ctx, char *text, int32_t *imm)
{
    uint64_t v = 0;
    if (!sb_value(ctx, text, &v)) return 0;
    if ((int64_t)v < INT32_MIN || ((int64_t)v > 0 && v > UINT32_MAX)) {
        if (ctx->unresolved && !ctx->final) v = 0;
        else return xc_error(ctx, "sBPF: immediate out of range (-2^31..2^32-1)");
    }
    *imm = (int32_t)(uint32_t)v;
    return 1;
}

static int sb_off16(xc_context *ctx, int64_t v, int16_t *off)
{
    if (v < -32768 || v > 32767) {
        if (ctx->final) return xc_error(ctx, "sBPF: offset out of range (-32768..32767)");
        v = 0;
    }
    *off = (int16_t)v;
    return 1;
}

/* "[rN+off]", "[rN-off]" or "[rN]". */
static int sb_mem(xc_context *ctx, char *text, unsigned *reg, int16_t *off)
{
    char *p = xc_trim(text), *e, *sign;
    char save;
    uint64_t v = 0;
    int negative = 0;
    size_t n = strlen(p);
    if (n < 4 || p[0] != '[' || p[n - 1] != ']') return xc_error(ctx, "sBPF: expected [rN+offset]");
    p[n - 1] = 0;
    ++p;
    sign = p;
    while (*sign && *sign != '+' && *sign != '-') ++sign;
    save = *sign;
    *sign = 0;
    if (!sb_reg(ctx, p, reg)) return 0;
    *off = 0;
    if (!save) return 1;
    negative = save == '-';
    e = xc_trim(sign + 1);
    if (!sb_value(ctx, e, &v)) return 0;
    if (v > 32768u) {
        if (ctx->final) return xc_error(ctx, "sBPF: offset out of range (-32768..32767)");
        v = 0;
    }
    return sb_off16(ctx, negative ? -(int64_t)v : (int64_t)v, off);
}

/* A target as a slot number: a label or expression (a byte address), or an
 * undefined lbb_N. */
static int sb_target(xc_context *ctx, char *text, int64_t *slot)
{
    uint64_t v = 0;
    bool final = ctx->final;
    char *t = xc_trim(text);
    if (!strcmp(t, "[invalid]")) return xc_error(ctx, "sBPF: an [invalid] target cannot be assembled");
    ctx->final = false;
    ctx->unresolved = false;
    if (!xc_eval(ctx, t, &v)) {
        ctx->final = final;
        return 0;
    }
    ctx->final = final;
    if (ctx->unresolved) {
        const char *d = t + 4;
        if (!strncmp(t, "lbb_", 4) && *d) {
            while (isdigit((unsigned char)*d)) ++d;
            if (!*d) {
                ctx->unresolved = false;
                if (!sb_slot_number(t + 4, slot)) return xc_error(ctx, "sBPF: target %s out of range", t);
                return 1;
            }
        }
        if (final) return xc_eval(ctx, t, &v); /* reports the undefined symbol */
        *slot = (int64_t)(ctx->pc / SB_SLOT) + 1;
        return 1;
    }
    if (v % SB_SLOT != 0) {
        if (final) return xc_error(ctx, "sBPF: target 0x%llx is not a multiple of 8", (unsigned long long)v);
        v -= v % SB_SLOT;
    }
    *slot = (int64_t)(v / SB_SLOT);
    return 1;
}

static int sb_jump_off(xc_context *ctx, char *text, int16_t *off)
{
    int64_t slot = 0;
    if (!sb_target(ctx, text, &slot)) return 0;
    return sb_off16(ctx, slot - (int64_t)(ctx->pc / SB_SLOT) - 1, off);
}

static void sb_slot(uint8_t *p, unsigned opc, unsigned dst, unsigned src, int16_t off, int32_t imm)
{
    uint16_t o = (uint16_t)off;
    uint32_t u = (uint32_t)imm;
    p[0] = (uint8_t)opc;
    p[1] = (uint8_t)((src << 4) | (dst & 15u));
    p[2] = (uint8_t)o;
    p[3] = (uint8_t)(o >> 8);
    p[4] = (uint8_t)u;
    p[5] = (uint8_t)(u >> 8);
    p[6] = (uint8_t)(u >> 16);
    p[7] = (uint8_t)(u >> 24);
}

static uint32_t sb_pc_key(uint64_t pc)
{
    uint8_t b[8];
    unsigned i;
    for (i = 0; i < 8; ++i) b[i] = (uint8_t)(pc >> (8u * i));
    return xxbyte_sbpf_hash(b, sizeof(b));
}

static int sb_decimal(const char *t)
{
    if (*t == '-' || *t == '+') ++t;
    if (!isdigit((unsigned char)*t)) return 0;
    while (isdigit((unsigned char)*t)) ++t;
    return *t == 0;
}

/* Finds the opcode of mnemonic in version with format (the K or X form). */
static int sb_find(uint32_t version, const char *mnemonic, uint32_t format, unsigned *opcode)
{
    unsigned opc;
    for (opc = 0; opc < 256; ++opc) {
        const char *name = xxbyte_sbpf_opcode_name(version, opc);
        if (name && sb_ieq(name, mnemonic) && xxbyte_sbpf_opcode_format(version, opc) == format) {
            *opcode = opc;
            return 1;
        }
    }
    return 0;
}

static int sb_known(uint32_t version, const char *mnemonic)
{
    unsigned opc;
    for (opc = 0; opc < 256; ++opc) {
        const char *name = xxbyte_sbpf_opcode_name(version, opc);
        if (name && sb_ieq(name, mnemonic)) return 1;
    }
    return 0;
}

int xc_sbpf_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (mode > XXBYTE_SBPF_VERSION_MAX || ctx->mode != mode) return xc_error(ctx, "invalid sBPF version");
    return 1;
}

int xc_encode_sbpf(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    uint32_t version = ctx->processor & 0xFFFu;
    char line[512];
    char mnemonic[32];
    char *p, *ops[4];
    int count = 0;
    size_t k = 0, len = SB_SLOT;
    uint8_t buf[16];
    unsigned opc = 0, dst = 0, src = 0;
    int16_t off = 0;
    int32_t imm = 0;
    uint64_t wide = 0;
    uint32_t format;

    if (!xc_sbpf_processor_valid(ctx)) return 0;
    /* the statement splitter cut at the first blank: glue it back */
    if (strlen(name) + 1u + strlen(text) >= sizeof(line)) return xc_error(ctx, "sBPF: line too long");
    strcpy(line, name);
    if (*text) {
        strcat(line, " ");
        strcat(line, text);
    }
    p = xc_trim(line);
    /* the "N: " slot number of a raw xxbyte_disasm_file listing */
    if (isdigit((unsigned char)*p)) {
        char *q = p;
        while (isdigit((unsigned char)*q)) ++q;
        if (*q == ':') p = xc_trim(q + 1);
    }
    while (*p && !isspace((unsigned char)*p) && k + 1 < sizeof(mnemonic)) mnemonic[k++] = (char)tolower((unsigned char)*p++);
    mnemonic[k] = 0;
    if (*p && !isspace((unsigned char)*p)) return xc_error(ctx, "sBPF: unknown instruction");
    p = xc_trim(p);
    if (*p) {
        count = xc_split(p, ops, 4);
        if (count < 0) return xc_error(ctx, "sBPF: malformed operands");
    }
    memset(buf, 0, sizeof(buf));

    if (!strcmp(mnemonic, "unknown")) return xc_error(ctx, "sBPF: an unknown opcode cannot be assembled");
    if (!strcmp(mnemonic, "exit")) {
        if (count != 0) return xc_error(ctx, "sBPF: exit takes no operand");
        opc = 0x95;
    } else if (!strcmp(mnemonic, "syscall")) {
        const char *found = NULL;
        size_t i;
        if (count != 1) return xc_error(ctx, "sBPF: syscall needs a name or a hash");
        for (i = 0; i < xxbyte_sbpf_syscall_count(); ++i)
            if (!strcmp(xc_trim(ops[0]), xxbyte_sbpf_syscall_at(i))) found = xxbyte_sbpf_syscall_at(i);
        if (found) imm = (int32_t)xxbyte_sbpf_hash(found, strlen(found));
        else if (!sb_imm32(ctx, ops[0], &imm)) return 0;
        opc = 0x85;
    } else if (!strcmp(mnemonic, "call")) {
        char *t;
        if (count != 1) return xc_error(ctx, "sBPF: call needs a target");
        t = xc_trim(ops[0]);
        opc = 0x85;
        if (sb_decimal(t)) {
            if (!sb_imm32(ctx, t, &imm)) return 0;
            src = version >= 3u ? 2u : 0u;
        } else if (version >= 3u) {
            int64_t slot = 0;
            if (!sb_target(ctx, t, &slot)) return 0;
            /* the key is (pc + imm + 1) as u32: imm modulo 2^32 */
            imm = (int32_t)(uint32_t)((uint64_t)slot - ctx->pc / SB_SLOT - 1u);
            src = 1;
        } else if (!strcmp(t, "entrypoint")) {
            imm = (int32_t)xxbyte_sbpf_hash("entrypoint", 10);
        } else {
            int64_t slot = 0;
            const char *d = t + 9;
            if (!strncmp(t, "function_", 9) && *d) {
                while (isdigit((unsigned char)*d)) ++d;
            }
            if (!strncmp(t, "function_", 9) && t[9] && !*d) {
                if (!sb_slot_number(t + 9, &slot)) return xc_error(ctx, "sBPF: %s out of range", t);
            } else if (!sb_target(ctx, t, &slot)) return 0;
            imm = (int32_t)sb_pc_key((uint64_t)slot);
        }
    } else if (!strcmp(mnemonic, "callx")) {
        unsigned r = 0;
        if (count != 1 || !sb_reg(ctx, ops[0], &r)) return count != 1 ? xc_error(ctx, "sBPF: callx needs a register") : 0;
        opc = 0x8D;
        if (version == 2u) src = r;
        else if (version >= 3u) dst = r;
        else imm = (int32_t)r;
    } else if (!strcmp(mnemonic, "lddw")) {
        if (!sb_known(version, "lddw")) return xc_error(ctx, "sBPF: lddw needs SBPFv0, v1, v3 or v4");
        if (count != 2 || !sb_reg(ctx, ops[0], &dst)) return count != 2 ? xc_error(ctx, "sBPF: lddw needs rD, value") : 0;
        if (!sb_value(ctx, ops[1], &wide)) return 0;
        opc = 0x18;
        imm = (int32_t)(uint32_t)wide;
        len = 2u * SB_SLOT;
    } else if ((mnemonic[0] == 'l' && mnemonic[1] == 'e') || (mnemonic[0] == 'b' && mnemonic[1] == 'e')) {
        /* le16 / be64, and the other widths the disassembler prints */
        char *e;
        long width;
        if (!sb_known(version, mnemonic[0] == 'l' ? "le" : "be")) return xc_error(ctx, "sBPF: %s is not in this version", mnemonic);
        width = strtol(mnemonic + 2, &e, 10);
        if (e == mnemonic + 2 || *e) return xc_error(ctx, "sBPF: unknown instruction '%s'", mnemonic);
        if (width < INT32_MIN || width > INT32_MAX) return xc_error(ctx, "sBPF: width out of range");
        if (count != 1 || !sb_reg(ctx, ops[0], &dst)) return count != 1 ? xc_error(ctx, "sBPF: %s needs rD", mnemonic) : 0;
        opc = mnemonic[0] == 'l' ? 0xD4 : 0xDC;
        imm = (int32_t)width;
    } else if (!strcmp(mnemonic, "ja")) {
        if (count != 1) return xc_error(ctx, "sBPF: ja needs a target");
        if (!sb_jump_off(ctx, ops[0], &off)) return 0;
        opc = 0x05;
    } else {
        if (!sb_known(version, mnemonic)) return xc_error(ctx, "sBPF: unknown instruction '%s' for SBPFv%u", mnemonic, (unsigned)version);
        if (count == 3) {
            format = sb_is_reg(ops[1]) ? XXBYTE_SBPF_FMT_JCC_X : XXBYTE_SBPF_FMT_JCC_K;
            if (!sb_find(version, mnemonic, format, &opc)) return xc_error(ctx, "sBPF: %s takes no such operands", mnemonic);
            if (!sb_reg(ctx, ops[0], &dst)) return 0;
            if (format == XXBYTE_SBPF_FMT_JCC_X ? !sb_reg(ctx, ops[1], &src) : !sb_imm32(ctx, ops[1], &imm)) return 0;
            if (!sb_jump_off(ctx, ops[2], &off)) return 0;
        } else if (count == 2 && xc_trim(ops[0])[0] == '[') {
            format = sb_is_reg(ops[1]) ? XXBYTE_SBPF_FMT_STX : XXBYTE_SBPF_FMT_ST;
            if (!sb_find(version, mnemonic, format, &opc)) return xc_error(ctx, "sBPF: %s takes no such operands", mnemonic);
            if (!sb_mem(ctx, ops[0], &dst, &off)) return 0;
            if (format == XXBYTE_SBPF_FMT_STX ? !sb_reg(ctx, ops[1], &src) : !sb_imm32(ctx, ops[1], &imm)) return 0;
        } else if (count == 2 && xc_trim(ops[1])[0] == '[') {
            if (!sb_find(version, mnemonic, XXBYTE_SBPF_FMT_LDX, &opc)) return xc_error(ctx, "sBPF: %s takes no such operands", mnemonic);
            if (!sb_reg(ctx, ops[0], &dst) || !sb_mem(ctx, ops[1], &src, &off)) return 0;
        } else if (count == 2) {
            format = sb_is_reg(ops[1]) ? XXBYTE_SBPF_FMT_ALU_X : XXBYTE_SBPF_FMT_ALU_K;
            if (!sb_find(version, mnemonic, format, &opc)) return xc_error(ctx, "sBPF: %s takes no such operands", mnemonic);
            if (!sb_reg(ctx, ops[0], &dst)) return 0;
            if (format == XXBYTE_SBPF_FMT_ALU_X ? !sb_reg(ctx, ops[1], &src) : !sb_imm32(ctx, ops[1], &imm)) return 0;
        } else if (count == 1 && sb_find(version, mnemonic, XXBYTE_SBPF_FMT_NEG, &opc)) {
            if (!sb_reg(ctx, ops[0], &dst)) return 0;
        } else {
            return xc_error(ctx, "sBPF: %s takes no such operands", mnemonic);
        }
    }
    sb_slot(buf, opc, dst, src, off, imm);
    if (len == 2u * SB_SLOT) sb_slot(buf + SB_SLOT, 0, 0, 0, 0, (int32_t)(uint32_t)(wide >> 32));
    /* decode it again */
    {
        xxbyte_instruction check;
        if (xxbyte_decode(XXBYTE_FAMILY_SBPF, version, buf, len, ctx->pc, &check) != XXBYTE_STATUS_OK || check.size != len || check.opcode != opc)
            return xc_error(ctx, "internal: sBPF instruction does not decode");
    }
    *bytes = (uint8_t *)xx_mem_alloc(len);
    if (!*bytes) return xc_error(ctx, "out of memory");
    memcpy(*bytes, buf, len);
    *size = len;
    return 1;
}

#else
int xc_sbpf_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "sBPF support is disabled");
}

int xc_encode_sbpf(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "sBPF support is disabled");
}
#endif
