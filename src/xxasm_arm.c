/* Copyright (c) 2026 hors<horsicq@gmail.com> */

#include "xxasm_internal.h"
#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* A32 and A64 words are little endian. T32 emits each halfword separately:
 * the first instruction halfword precedes the second in memory. */
typedef struct arm_reg {
    unsigned n, bits;
    int sp, zero;
} arm_reg;
typedef struct arm_memory {
    arm_reg base;
    uint64_t offset;
} arm_memory;

static int arm_indexed_memory_operand(xc_context *ctx, const xc_instruction *ins, int a64, arm_memory *mem, unsigned *index_mode);

static int arm_copy(char *dst, size_t capacity, const char *src)
{
    size_t n = strlen(src);
    if (n >= capacity) return 0;
    memcpy(dst, src, n + 1);
    return 1;
}

static int arm_register(const char *text, int a64, arm_reg *reg)
{
    char name[24], *end;
    unsigned long n;
    size_t i;
    if (!arm_copy(name, sizeof(name), text)) return 0;
    for (i = 0; name[i]; ++i) name[i] = (char)tolower((unsigned char)name[i]);
    memset(reg, 0, sizeof(*reg));
    reg->bits = 32;
    if (!a64) {
        if (!strcmp(name, "sp")) reg->n = 13;
        else if (!strcmp(name, "lr")) reg->n = 14;
        else if (!strcmp(name, "pc")) reg->n = 15;
        else if (!strcmp(name, "sb")) reg->n = 9;
        else if (!strcmp(name, "sl")) reg->n = 10;
        else if (!strcmp(name, "fp")) reg->n = 11;
        else if (!strcmp(name, "ip")) reg->n = 12;
        else {
            if (name[0] != 'r' || !isdigit((unsigned char)name[1])) return 0;
            n = strtoul(name + 1, &end, 10);
            if (*end || n > 15) return 0;
            reg->n = (unsigned)n;
        }
        return 1;
    }
    if (!strcmp(name, "sp") || !strcmp(name, "wsp")) {
        reg->n = 31;
        reg->sp = 1;
        reg->bits = name[0] == 's' ? 64 : 32;
        return 1;
    }
    if (!strcmp(name, "xzr") || !strcmp(name, "wzr")) {
        reg->n = 31;
        reg->zero = 1;
        reg->bits = name[0] == 'x' ? 64 : 32;
        return 1;
    }
    if ((name[0] != 'w' && name[0] != 'x') || !isdigit((unsigned char)name[1])) return 0;
    n = strtoul(name + 1, &end, 10);
    if (*end || n > 30) return 0;
    reg->n = (unsigned)n;
    reg->bits = name[0] == 'x' ? 64 : 32;
    return 1;
}

static int arm_numbered_operand(const char *text, char prefix, unsigned maximum, unsigned *number)
{
    char *end;
    unsigned long value;
    if (tolower((unsigned char)*text++) != prefix || !isdigit((unsigned char)*text)) return 0;
    value = strtoul(text, &end, 10);
    if (*end || value > maximum) return 0;
    *number = (unsigned)value;
    return 1;
}

static int arm_eval(xc_context *ctx, const char *text, uint64_t *value)
{
    while (isspace((unsigned char)*text)) ++text;
    if (*text == '#') ++text;
    return xc_eval(ctx, text, value);
}

static int arm_u32(uint64_t value)
{
    return value <= UINT32_MAX || value >= UINT64_C(0xffffffff80000000);
}

static uint32_t arm_ror32(uint32_t value, unsigned count)
{
    count &= 31;
    return count ? (value >> count) | (value << (32 - count)) : value;
}

static int arm_imm12(uint32_t value, uint32_t *encoded)
{
    unsigned rotate;
    for (rotate = 0; rotate < 16; ++rotate) {
        uint32_t candidate = arm_ror32(value, (32 - 2 * rotate) & 31);
        if (candidate <= 255) {
            *encoded = (rotate << 8) | candidate;
            return 1;
        }
    }
    return 0;
}

static int thumb_imm12(uint32_t value, uint32_t *encoded)
{
    unsigned imm;
    for (imm = 0; imm < 4096; ++imm) {
        uint32_t expanded, byte = imm & 255;
        if ((imm & 0xc00) == 0) {
            unsigned kind = (imm >> 8) & 3;
            if (kind && !byte) continue;
            expanded = kind == 0 ? byte : kind == 1 ? (byte << 16) | byte : kind == 2 ? (byte << 24) | (byte << 8) : byte * UINT32_C(0x01010101);
        } else expanded = arm_ror32(128 | (imm & 127), (imm >> 7) & 31);
        if (expanded == value) {
            *encoded = imm;
            return 1;
        }
    }
    return 0;
}

static int arm_condition(const char *name)
{
    static const char *const names[] = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al"};
    unsigned i;
    if (xc_equal(name, "hs")) return 2;
    if (xc_equal(name, "lo")) return 3;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (xc_equal(name, names[i])) return (int)i;
    return -1;
}

static int arm_known_name(const char *name, size_t length)
{
    static const char *const names[] = {"and", "eor", "sub",  "rsb",  "add", "adc", "sbc", "rsc", "tst", "teq",  "cmp",  "cmn",   "orr",
                                        "mov", "bic", "mvn",  "nop",  "b",   "bl",  "bx",  "blx", "svc", "movw", "movt", "push",  "pop",
                                        "ldr", "str", "ldrb", "strb", "lsl", "lsr", "asr", "ror", "rrx", "mul",  "adr",  "ldrsb", "ldrsh"};
    unsigned i;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        size_t n = strlen(names[i]);
        if ((length == n || (length == n + 1 && name[n] == 's')) && !strncmp(name, names[i], n)) return 1;
    }
    return 0;
}

static int arm_mnemonic(xc_context *ctx, const xc_instruction *ins, char *name, size_t capacity, unsigned *cond, int *flags)
{
    size_t n, i;
    int c;
    if (!arm_copy(name, capacity, ins->mnemonic)) return xc_error(ctx, "ARM mnemonic is too long");
    for (i = 0; name[i]; ++i) name[i] = (char)tolower((unsigned char)name[i]);
    *cond = 14;
    *flags = 0;
    n = strlen(name);
    if (n > 2 && (c = arm_condition(name + n - 2)) >= 0) {
        size_t base = n - 2;
        if (base && name[base - 1] == '.') --base;
        /* Check the base first: MOVS/ADCS/BICS end with condition-like letters. */
        if (arm_known_name(name, base)) {
            *cond = (unsigned)c;
            name[n - 2] = 0;
            n -= 2;
            if (n && name[n - 1] == '.') name[--n] = 0;
        }
    }
    if (n > 1 && name[n - 1] == 's' && strcmp(name, "mrs") && strcmp(name, "cps")) {
        name[n - 1] = 0;
        *flags = 1;
    }
    return 1;
}

static int arm_count(xc_context *ctx, const xc_instruction *ins, size_t count)
{
    return ins->count == count ? 1 : xc_error(ctx, "%s requires %u operand(s)", ins->mnemonic, (unsigned)count);
}

static int arm_shift(xc_context *ctx, const char *text, unsigned maximum, int allow_ror, unsigned *kind, unsigned *amount)
{
    char temp[96], *space;
    uint64_t value;
    if (!arm_copy(temp, sizeof(temp), text)) return xc_error(ctx, "shift expression is too long");
    space = temp;
    while (*space && !isspace((unsigned char)*space)) ++space;
    if (!*space) return xc_error(ctx, "shift requires an immediate amount");
    *space++ = 0;
    if (xc_equal(temp, "lsl")) *kind = 0;
    else if (xc_equal(temp, "lsr")) *kind = 1;
    else if (xc_equal(temp, "asr")) *kind = 2;
    else if (allow_ror && xc_equal(temp, "ror")) *kind = 3;
    else return xc_error(ctx, "unsupported shift '%s'", temp);
    if (!arm_eval(ctx, space, &value)) return 0;
    if (ctx->final && value > maximum) return xc_error(ctx, "shift amount exceeds %u", maximum);
    *amount = (unsigned)value;
    return 1;
}

static int arm_memory_operand(xc_context *ctx, const char *operand, int a64, arm_memory *mem)
{
    char temp[512], *parts[2], *body;
    arm_reg index;
    size_t n;
    int count;
    if (!arm_copy(temp, sizeof(temp), operand)) return xc_error(ctx, "memory expression is too long");
    body = xc_trim(temp);
    n = strlen(body);
    if (n < 3 || body[0] != '[' || body[n - 1] != ']') return xc_error(ctx, "supported memory syntax is [base, #offset]");
    body[n - 1] = 0;
    count = xc_split(body + 1, parts, 2);
    if (count < 1 || count > 2 || !arm_register(parts[0], a64, &mem->base)) return xc_error(ctx, "invalid memory base register");
    /* Keep register offsets out of the immediate encoder during every
     * layout pass. Treating an index as an unknown label can select a
     * different width before the catalog encoder handles the final pass. */
    if (count == 2 && arm_register(parts[1], a64, &index)) return xc_error(ctx, "register-offset memory requires the extra opcode encoder");
    mem->offset = 0;
    return count == 1 || arm_eval(ctx, parts[1], &mem->offset);
}

static int arm_register_list(xc_context *ctx, const char *operand, uint32_t *mask)
{
    char temp[256], *body, *parts[16];
    int count, i;
    size_t n;
    arm_reg first = {0}, last = {0};
    *mask = 0;
    if (!arm_copy(temp, sizeof(temp), operand)) return xc_error(ctx, "register list is too long");
    body = xc_trim(temp);
    n = strlen(body);
    if (n < 3 || body[0] != '{' || body[n - 1] != '}') return xc_error(ctx, "expected {register-list}");
    body[n - 1] = 0;
    count = xc_split(body + 1, parts, 16);
    if (count < 1) return xc_error(ctx, "invalid register list");
    for (i = 0; i < count; ++i) {
        char *dash = strchr(parts[i], '-');
        unsigned r;
        if (dash) *dash++ = 0;
        if (!arm_register(xc_trim(parts[i]), 0, &first) || (dash && !arm_register(xc_trim(dash), 0, &last))) return xc_error(ctx, "invalid register in list");
        if (!dash) last = first;
        if (first.n > last.n) return xc_error(ctx, "reversed register range");
        for (r = first.n; r <= last.n; ++r) {
            if (*mask & (UINT32_C(1) << r)) return xc_error(ctx, "duplicate register in list");
            *mask |= UINT32_C(1) << r;
        }
    }
    return 1;
}

/* ITSTATE[7:4] is the condition of the current slot. Bits [4:0]
 * shift together after each instruction, including wide instructions. */
int xc_thumb_predicate(xc_context *ctx, xc_instruction *ins)
{
    char *name = ins->mnemonic;
    const size_t n = strcspn(name, ".");
    if (n >= 2 && tolower((unsigned char)name[0]) == 'i' && tolower((unsigned char)name[1]) == 't') {
        unsigned mask;
        int cond;
        if (ctx->thumb_it) return xc_error(ctx, "nested Thumb IT block");
        if (ins->width == 2 || n > 5 || name[n] || ins->count != 1 || (cond = arm_condition(ins->operands[0])) < 0)
            return xc_error(ctx, "IT requires one condition and up to four slots");
        mask = 1u << (5 - n);
        for (size_t i = 2; i < n; ++i) {
            const int c = tolower((unsigned char)name[i]);
            if ((c != 't' && c != 'e') || (cond == 14 && c == 'e')) return xc_error(ctx, "invalid Thumb IT mask");
            mask |= (unsigned)((cond & 1) ^ (c == 'e')) << (5 - i);
        }
        ctx->thumb_it = (unsigned)cond << 4 | mask;
        return xc_emit(ctx, 0xbf00u | ctx->thumb_it, 2);
    }
    if (ctx->thumb_it) {
        char suffix[3] = {0};
        const int expected = (int)(ctx->thumb_it >> 4);
        size_t base = n;
        /* BKPT consumes a slot but is always unconditional. */
        if (xc_equal(name, "bkpt")) return -1;
        if (n > 2) {
            suffix[0] = name[n - 2];
            suffix[1] = name[n - 1];
        }
        if (expected != 14 || xc_equal(suffix, "al")) {
            if (arm_condition(suffix) != expected) return xc_error(ctx, "Thumb condition does not match IT block");
            base -= 2;
            memmove(name + base, name + n, strlen(name + n) + 1);
        }
        if (xc_equal(name, "bkpt")) return xc_error(ctx, "BKPT cannot have a condition");
        if (xc_equal(name, "muls")) return xc_error(ctx, "Thumb MULS cannot set flags in an IT block");
        if (xc_equal(name, "cbz") || xc_equal(name, "cbnz") || xc_equal(name, "cps") ||
            xc_equal(name, "cpsid") || xc_equal(name, "cpsie") || xc_equal(name, "setend") || xc_equal(name, "it"))
            return xc_error(ctx, "instruction is not permitted in an IT block");
        if ((ctx->thumb_it & 7u) && ((xc_equal(name, "pop") && ins->count == 1) ||
            ((xc_equal(name, "ldm") || xc_equal(name, "ldmia") || xc_equal(name, "ldmdb")) && ins->count == 2))) {
            uint32_t registers;
            if (!arm_register_list(ctx, ins->operands[ins->count - 1], &registers)) return 0;
            if (registers & 0x8000u) return xc_error(ctx, "loading PC must end its IT block");
        }
        if ((ctx->thumb_it & 7u) && (xc_equal(name, "b") || xc_equal(name, "bx") || xc_equal(name, "bl") ||
            xc_equal(name, "blx") || xc_equal(name, "tbb") || xc_equal(name, "tbh") ||
            (ins->count && (xc_equal(ins->operands[0], "pc") || xc_equal(ins->operands[0], "r15")) &&
             (xc_equal(name, "mov") || xc_equal(name, "add") || xc_equal(name, "ldr")))))
            return xc_error(ctx, "a branch must end its IT block");
    }
    return -1;
}

static int arm_delta(xc_context *ctx, const char *text, unsigned bias, int64_t *delta)
{
    uint64_t target;
    if (text[0] == '.' && text[1] == 0) {
        *delta = -(int64_t)bias;
        return 1;
    }
    if (!arm_eval(ctx, text, &target)) return 0;
    if (ctx->mode != CDISASM_ARM_MODE_A64) {
        uint32_t distance = (uint32_t)(target - ctx->pc - bias);
        *delta = distance <= INT32_MAX ? (int64_t)distance : (int64_t)distance - INT64_C(4294967296);
    } else *delta = (int64_t)(target - ctx->pc - bias);
    return 1;
}

static int arm_branch_check(xc_context *ctx, int64_t delta, unsigned bits, unsigned align)
{
    int64_t limit = INT64_C(1) << (bits - 1);
    if (!ctx->final) return 1;
    if (((uint64_t)delta & (align - 1)) != 0) return xc_error(ctx, "branch target must be aligned to %u bytes", align);
    if (delta < -limit || delta >= limit) return xc_error(ctx, "branch target is out of range");
    return 1;
}

static int arm_thumb_word(xc_context *ctx, uint32_t first, uint32_t second)
{
    return xc_emit(ctx, first, 2) && xc_emit(ctx, second, 2);
}

static int arm_thumb_data_shift(xc_context *ctx, const char *text, unsigned *kind, unsigned *amount)
{
    if (xc_equal(text, "rrx")) {
        *kind = 3;
        *amount = 0;
        return 1;
    }
    if (!arm_shift(ctx, text, 32, 1, kind, amount)) return 0;
    if (ctx->final && ((*kind == 0 && *amount > 31) || (*kind == 3 && *amount > 31) || ((*kind == 1 || *kind == 2) && *amount == 0)))
        return xc_error(ctx, "invalid Thumb shifted-register amount");
    return 1;
}

/* Return -1 for a non-register-offset operand so immediate addressing can
 * try it. Thumb permits a zero-to-three-bit left shift of the index. */
static int arm_thumb_register_memory(xc_context *ctx, const xc_instruction *ins, const char *name, int wide)
{
    char source[512], *body, *parts[3];
    arm_reg rd, base, index;
    size_t length;
    int count, load = name[0] == 'l';
    int byte = name[3] == 'b', half = name[3] == 'h' || !strcmp(name, "ldrsh");
    int signed_load = !strcmp(name, "ldrsb") || !strcmp(name, "ldrsh");
    unsigned shift = 0, kind = 0;
    uint32_t narrow_base, wide_base;
    if (ins->count != 2 || !arm_copy(source, sizeof(source), ins->operands[1])) return -1;
    body = xc_trim(source);
    length = strlen(body);
    if (length < 3 || body[0] != '[' || body[length - 1] != ']') return -1;
    body[length - 1] = 0;
    count = xc_split(body + 1, parts, 3);
    if ((count != 2 && count != 3) || !arm_register(parts[0], 0, &base) || !arm_register(parts[1], 0, &index)) return -1;
    if (!arm_register(ins->operands[0], 0, &rd) || rd.n == 13 || (load && (byte || half || signed_load) && rd.n == 15) || base.n == 15 || index.n == 13 || index.n == 15)
        return xc_error(ctx, "invalid Thumb register-offset transfer registers");
    if (count == 3 && (!arm_shift(ctx, parts[2], 3, 0, &kind, &shift) || kind)) return kind ? xc_error(ctx, "Thumb memory index only supports LSL") : 0;
    if (!wide && rd.n < 8 && base.n < 8 && index.n < 8 && shift == 0) {
        narrow_base = signed_load ? (half ? 0x5e00u : 0x5600u) : byte ? (load ? 0x5c00u : 0x5400u) : half ? (load ? 0x5a00u : 0x5200u) : (load ? 0x5800u : 0x5000u);
        return xc_emit(ctx, narrow_base | (index.n << 6) | (base.n << 3) | rd.n, 2);
    }
    if (ins->width == 1) return xc_error(ctx, "register-offset transfer does not fit a 16-bit Thumb encoding");
    wide_base = signed_load ? (half ? 0xf930u : 0xf910u) : byte ? (load ? 0xf810u : 0xf800u) : half ? (load ? 0xf830u : 0xf820u) : (load ? 0xf850u : 0xf840u);
    return arm_thumb_word(ctx, wide_base | base.n, (rd.n << 12) | (shift << 4) | index.n);
}

static int arm_thumb_prefetch(xc_context *ctx, const xc_instruction *ins, int instruction_prefetch)
{
    char source[512], *body, *parts[3];
    arm_reg base, index;
    size_t length;
    int count;
    unsigned shift = 0, kind = 0;
    uint64_t value = 0, magnitude;
    int64_t offset;
    uint32_t first, second;
    if (ins->count != 1 || ins->width == 1 || !arm_copy(source, sizeof(source), ins->operands[0]))
        return xc_error(ctx, "prefetch requires a 32-bit Thumb memory operand");
    body = xc_trim(source);
    length = strlen(body);
    if (length < 3 || body[0] != '[' || body[length - 1] != ']') return xc_error(ctx, "prefetch requires [base, offset]");
    body[length - 1] = 0;
    count = xc_split(body + 1, parts, 3);
    if (count < 1 || count > 3 || !arm_register(parts[0], 0, &base)) return xc_error(ctx, "invalid prefetch base register");
    second = UINT32_C(0xf000);
    if (count >= 2 && arm_register(parts[1], 0, &index)) {
        if (index.n >= 13) return xc_error(ctx, "invalid prefetch index register");
        if (count == 3 && (!arm_shift(ctx, parts[2], 3, 0, &kind, &shift) || kind)) return kind ? xc_error(ctx, "prefetch index only supports LSL") : 0;
        first = (instruction_prefetch ? UINT32_C(0xf910) : UINT32_C(0xf810)) | base.n;
        second |= (shift << 4) | index.n;
    } else {
        if (count == 3 || (count == 2 && !arm_eval(ctx, parts[1], &value))) return count == 3 ? xc_error(ctx, "invalid prefetch offset") : 0;
        offset = (int64_t)value;
        magnitude = offset < 0 ? UINT64_C(0) - value : value;
        if (offset >= 0) {
            if (ctx->final && magnitude > 4095) return xc_error(ctx, "prefetch offset exceeds 4095");
            first = (instruction_prefetch ? UINT32_C(0xf990) : UINT32_C(0xf890)) | base.n;
            second |= (uint32_t)magnitude & 4095u;
        } else if (base.n == 15) {
            if (ctx->final && magnitude > 4095) return xc_error(ctx, "PC-relative prefetch offset exceeds 4095");
            first = (instruction_prefetch ? UINT32_C(0xf910) : UINT32_C(0xf810)) | base.n;
            second |= (uint32_t)magnitude & 4095u;
        } else {
            if (ctx->final && magnitude > 255) return xc_error(ctx, "negative prefetch offset exceeds 255");
            first = (instruction_prefetch ? UINT32_C(0xf910) : UINT32_C(0xf810)) | base.n;
            second |= UINT32_C(0x0c00) | ((uint32_t)magnitude & 255u);
        }
    }
    return arm_thumb_word(ctx, first, second);
}

static int arm_data_opcode(const char *name)
{
    static const char *const names[] = {"and", "eor", "sub", "rsb", "add", "adc", "sbc", "rsc", "tst", "teq", "cmp", "cmn", "orr", "mov", "bic", "mvn"};
    unsigned i;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (!strcmp(name, names[i])) return (int)i;
    return -1;
}

static int arm_a32(xc_context *ctx, const xc_instruction *ins, const char *name, unsigned cond, int flags)
{
    uint32_t word = cond << 28, op2 = 0, mask;
    uint64_t value;
    arm_reg rd, rn, rm;
    int opcode = arm_data_opcode(name);
    int64_t delta;
    if (!strcmp(name, "lsl") || !strcmp(name, "lsr") || !strcmp(name, "asr") || !strcmp(name, "ror") || !strcmp(name, "rrx")) {
        unsigned kind = !strcmp(name, "lsl") ? 0u : !strcmp(name, "lsr") ? 1u : !strcmp(name, "asr") ? 2u : 3u;
        int rrx = !strcmp(name, "rrx");
        if (!arm_count(ctx, ins, rrx ? 2u : 3u)) return 0;
        if (!arm_register(ins->operands[0], 0, &rd) || !arm_register(ins->operands[1], 0, &rm)) return xc_error(ctx, "%s requires ARM registers", name);
        op2 = rm.n;
        if (!rrx) {
            if (arm_register(ins->operands[2], 0, &rn)) {
                if (rd.n == 15 || rm.n == 15 || rn.n == 15) return xc_error(ctx, "register-controlled shift cannot use pc");
                op2 |= (rn.n << 8) | UINT32_C(0x10);
            } else {
                if (!arm_eval(ctx, ins->operands[2], &value)) return 0;
                /* As in GNU/LLVM, an explicit zero shift denotes identity;
                 * LSR/ASR encoded with imm5=0 instead mean a shift by 32. */
                if (!value) kind = 0;
                if (ctx->final && ((kind == 0 && value > 31) || ((kind == 1 || kind == 2) && (!value || value > 32)) || (kind == 3 && (!value || value > 31))))
                    return xc_error(ctx, "invalid ARM shift amount");
                op2 |= ((uint32_t)value & 31u) << 7;
            }
        }
        return xc_emit(ctx, word | UINT32_C(0x01a00000) | (flags ? UINT32_C(0x00100000) : 0) | (rd.n << 12) | (kind << 5) | op2, 4);
    }
    if (!strcmp(name, "nop")) {
        if (!arm_count(ctx, ins, 0) || flags) return flags ? xc_error(ctx, "nop does not set flags") : 0;
        return xc_emit(ctx, word | UINT32_C(0x0320f000), 4);
    }
    if (!strcmp(name, "b") || !strcmp(name, "bl")) {
        if (!arm_count(ctx, ins, 1) || flags || !arm_delta(ctx, ins->operands[0], 8, &delta)) return flags ? xc_error(ctx, "branch does not accept an S suffix") : 0;
        if (!arm_branch_check(ctx, delta, 26, 4)) return 0;
        return xc_emit(ctx, word | UINT32_C(0x0a000000) | (!strcmp(name, "bl") ? UINT32_C(0x01000000) : 0) | ((uint32_t)((uint64_t)delta >> 2) & UINT32_C(0x00ffffff)),
                       4);
    }
    if (!strcmp(name, "bx") || !strcmp(name, "blx")) {
        if (!arm_count(ctx, ins, 1)) return 0;
        if (!strcmp(name, "blx") && !arm_register(ins->operands[0], 0, &rm)) {
            uint64_t target;
            uint32_t distance;
            if (flags || cond != 14 || !arm_eval(ctx, ins->operands[0], &target)) return xc_error(ctx, "A32 immediate BLX requires an unconditional target");
            distance = (uint32_t)((target & ~UINT64_C(1)) - ctx->pc - 8);
            delta = distance <= INT32_MAX ? (int64_t)distance : (int64_t)distance - INT64_C(4294967296);
            if (!arm_branch_check(ctx, delta, 26, 2)) return 0;
            return xc_emit(ctx, UINT32_C(0xfa000000) | (((uint32_t)delta & 2u) << 23) | (((uint32_t)((uint64_t)delta >> 2)) & UINT32_C(0x00ffffff)), 4);
        }
        if (flags || !arm_register(ins->operands[0], 0, &rm) || rm.n == 15) return xc_error(ctx, "%s requires a register r0-r14", name);
        return xc_emit(ctx, word | (!strcmp(name, "bx") ? UINT32_C(0x012fff10) : UINT32_C(0x012fff30)) | rm.n, 4);
    }
    if (!strcmp(name, "mul")) {
        arm_reg rs;
        if (ins->count != 2 && ins->count != 3) return xc_error(ctx, "mul requires two or three registers");
        if (!arm_register(ins->operands[0], 0, &rd) || !arm_register(ins->operands[1], 0, &rm) || (ins->count == 3 && !arm_register(ins->operands[2], 0, &rs)) ||
            rd.n == 15 || rm.n == 15 || (ins->count == 3 && rs.n == 15))
            return xc_error(ctx, "mul requires general-purpose registers");
        if (ins->count == 2) {
            rs = rm;
            rm = rd;
        }
        return xc_emit(ctx, word | (flags ? UINT32_C(0x00100000) : 0) | (rd.n << 16) | (rs.n << 8) | UINT32_C(0x90) | rm.n, 4);
    }
    if (!strcmp(name, "svc")) {
        if (!arm_count(ctx, ins, 1) || !arm_eval(ctx, ins->operands[0], &value)) return 0;
        if (flags || (ctx->final && value > 0xffffff)) return xc_error(ctx, "svc immediate must fit 24 bits");
        return xc_emit(ctx, word | UINT32_C(0x0f000000) | ((uint32_t)value & UINT32_C(0x00ffffff)), 4);
    }
    if (!strcmp(name, "mrc")) {
        unsigned coprocessor, crn, crm, opcode1, opcode2 = 0;
        if ((ins->count != 5 && ins->count != 6) || flags || !arm_numbered_operand(ins->operands[0], 'p', 15, &coprocessor) || !arm_eval(ctx, ins->operands[1], &value) ||
            !arm_register(ins->operands[2], 0, &rd) || !arm_numbered_operand(ins->operands[3], 'c', 15, &crn) || !arm_numbered_operand(ins->operands[4], 'c', 15, &crm))
            return xc_error(ctx, "mrc requires pN, opcode, Rt, cN, cM, optional opcode");
        opcode1 = (unsigned)value;
        if (ins->count == 6) {
            if (!arm_eval(ctx, ins->operands[5], &value)) return 0;
            opcode2 = (unsigned)value;
        }
        if (ctx->final && (opcode1 > 7 || opcode2 > 7)) return xc_error(ctx, "mrc opcodes must fit three bits");
        return xc_emit(ctx, word | UINT32_C(0x0e100010) | (opcode1 << 21) | (crn << 16) | (rd.n << 12) | (coprocessor << 8) | (opcode2 << 5) | crm, 4);
    }
    if (!strcmp(name, "strbt") || !strcmp(name, "strd")) {
        arm_memory mem;
        int pair = !strcmp(name, "strd");
        int64_t offset;
        uint64_t magnitude;
        size_t memory_index = pair ? 2u : 1u;
        if (!arm_count(ctx, ins, pair ? 3u : 2u) || flags || !arm_register(ins->operands[0], 0, &rd) ||
            (pair && (!arm_register(ins->operands[1], 0, &rm) || rm.n != rd.n + 1u || rd.n >= 14u)) || !arm_memory_operand(ctx, ins->operands[memory_index], 0, &mem))
            return xc_error(ctx, "invalid A32 unprivileged-byte or register-pair store");
        offset = (int64_t)mem.offset;
        magnitude = offset < 0 ? UINT64_C(0) - mem.offset : mem.offset;
        if (ctx->final && magnitude > (pair ? 255u : 4095u)) return xc_error(ctx, "A32 store offset is out of range");
        if (pair) {
            word |= UINT32_C(0x014000f0) | (offset >= 0 ? UINT32_C(0x00800000) : 0) | (mem.base.n << 16) | (rd.n << 12) | (((uint32_t)magnitude & 0xf0u) << 4) |
                    ((uint32_t)magnitude & 15u);
        } else {
            word |= UINT32_C(0x04600000) | (offset >= 0 ? UINT32_C(0x00800000) : 0) | (mem.base.n << 16) | (rd.n << 12) | ((uint32_t)magnitude & 4095u);
        }
        return xc_emit(ctx, word, 4);
    }
    if (!strcmp(name, "pld")) {
        char source[512], *body, *parts[2];
        int count, negative = 0, register_offset = 0;
        size_t length;
        uint64_t magnitude = 0;
        if (!arm_count(ctx, ins, 1) || flags || cond != 14 || !arm_copy(source, sizeof(source), ins->operands[0]))
            return xc_error(ctx, "pld requires one unconditional memory operand");
        body = xc_trim(source);
        length = strlen(body);
        if (length < 3 || body[0] != '[' || body[length - 1] != ']') return xc_error(ctx, "pld requires [base, offset]");
        body[length - 1] = 0;
        count = xc_split(body + 1, parts, 2);
        if (count < 1 || count > 2 || !arm_register(parts[0], 0, &rn)) return xc_error(ctx, "invalid pld base register");
        if (count == 2) {
            const char *text = parts[1];
            if (*text == '-') {
                negative = 1;
                ++text;
            }
            if (arm_register(text, 0, &rm)) {
                register_offset = 1;
                if (rm.n == 15) return xc_error(ctx, "invalid pld index register");
                op2 = rm.n;
            } else {
                if (!arm_eval(ctx, text, &value)) return 0;
                if ((int64_t)value < 0) {
                    negative = 1;
                    magnitude = UINT64_C(0) - value;
                } else magnitude = value;
                if (ctx->final && magnitude > 4095) return xc_error(ctx, "pld offset exceeds 4095");
                op2 = (uint32_t)magnitude & 4095u;
            }
        }
        return xc_emit(ctx, UINT32_C(0xf550f000) | (register_offset ? UINT32_C(0x02000000) : 0) | (!negative ? UINT32_C(0x00800000) : 0) | (rn.n << 16) | op2, 4);
    }
    if (!strcmp(name, "movw") || !strcmp(name, "movt")) {
        if (!arm_count(ctx, ins, 2) || !arm_eval(ctx, ins->operands[1], &value)) return 0;
        if (flags || !arm_register(ins->operands[0], 0, &rd) || rd.n == 15) return xc_error(ctx, "%s requires a destination r0-r14", name);
        if (ctx->final && value > 65535) return xc_error(ctx, "%s immediate must fit 16 bits", name);
        return xc_emit(
            ctx,
            word | (!strcmp(name, "movw") ? UINT32_C(0x03000000) : UINT32_C(0x03400000)) | (rd.n << 12) | (((uint32_t)value & 0xf000) << 4) | ((uint32_t)value & 0xfff),
            4);
    }
    if (!strcmp(name, "push") || !strcmp(name, "pop")) {
        int pop = !strcmp(name, "pop");
        if (!arm_count(ctx, ins, 1) || !arm_register_list(ctx, ins->operands[0], &mask)) return 0;
        if (flags || (mask & (1u << 13)) || (!pop && (mask & (1u << 15)))) return xc_error(ctx, "invalid register list for %s", name);
        return xc_emit(ctx, word | (pop ? UINT32_C(0x08bd0000) : UINT32_C(0x092d0000)) | mask, 4);
    }
    if (!strcmp(name, "ldr") || !strcmp(name, "str") || !strcmp(name, "ldrb") || !strcmp(name, "strb")) {
        char source[512], *body, *parts[3], *offset_text = NULL, *shift_text = NULL;
        int load = name[0] == 'l', byte = name[3] == 'b';
        int post = ins->count > 2, writeback = 0, count, negative = 0, register_offset = 0;
        unsigned kind = 0, amount = 0;
        size_t length;
        uint64_t magnitude = 0;
        if (ins->count < 2 || ins->count > 4 || !arm_copy(source, sizeof(source), ins->operands[1])) return xc_error(ctx, "invalid A32 load/store operands");
        if (flags || !arm_register(ins->operands[0], 0, &rd) || (byte && rd.n == 15)) return xc_error(ctx, "invalid transfer register");
        body = xc_trim(source);
        length = strlen(body);
        if (length && body[length - 1] == '!') {
            body[--length] = 0;
            writeback = 1;
        }
        if (length < 3 || body[0] != '[' || body[length - 1] != ']' || (post && writeback))
            return xc_error(ctx, "A32 memory operand must use [base, offset] with optional writeback");
        body[length - 1] = 0;
        count = xc_split(body + 1, parts, 3);
        if (count < 1 || count > 3 || !arm_register(parts[0], 0, &rn) || (post && count != 1)) return xc_error(ctx, "invalid A32 memory base register");
        if (post) {
            offset_text = ins->operands[2];
            if (ins->count == 4) shift_text = ins->operands[3];
        } else if (count >= 2) {
            offset_text = parts[1];
            if (count == 3) shift_text = parts[2];
        }
        if (offset_text) {
            while (isspace((unsigned char)*offset_text)) ++offset_text;
            if (*offset_text == '-') {
                negative = 1;
                ++offset_text;
            }
            if (arm_register(offset_text, 0, &rm)) {
                register_offset = 1;
                if (rm.n == 15) return xc_error(ctx, "PC cannot be an A32 memory index");
                if (shift_text) {
                    if (!arm_shift(ctx, shift_text, 32, 1, &kind, &amount)) return 0;
                    if (ctx->final && ((kind == 0 && amount > 31) || (kind == 3 && amount > 31))) return xc_error(ctx, "invalid A32 memory-index shift");
                    if (!amount) kind = 0;
                }
                op2 = (((uint32_t)amount & 31u) << 7) | (kind << 5) | rm.n;
            } else {
                if (shift_text || !arm_eval(ctx, offset_text, &value)) return shift_text ? xc_error(ctx, "immediate A32 offset cannot have a shift") : 0;
                if ((int64_t)value < 0) {
                    if (negative) return xc_error(ctx, "double-negative A32 memory offset");
                    negative = 1;
                    magnitude = UINT64_C(0) - value;
                } else magnitude = value;
                if (ctx->final && magnitude > 4095) return xc_error(ctx, "load/store offset must be within -4095..4095");
                op2 = (uint32_t)magnitude & 4095u;
            }
        }
        return xc_emit(ctx,
                       word | UINT32_C(0x04000000) | (register_offset ? UINT32_C(0x02000000) : 0) | (!post ? UINT32_C(0x01000000) : 0) |
                           (!negative ? UINT32_C(0x00800000) : 0) | (byte ? UINT32_C(0x00400000) : 0) | (writeback ? UINT32_C(0x00200000) : 0) |
                           (load ? UINT32_C(0x00100000) : 0) | (rn.n << 16) | (rd.n << 12) | op2,
                       4);
    }
    if (opcode >= 0) {
        int unary = opcode == 13 || opcode == 15;
        int test = opcode >= 8 && opcode <= 11;
        int accumulated = !unary && !test && ins->count == 2;
        size_t operand = unary || test || accumulated ? 1 : 2;
        unsigned shift = 0, amount = 0;
        if (ins->count != operand + 1 && ins->count != operand + 2) return xc_error(ctx, "invalid operands for %s", name);
        memset(&rd, 0, sizeof(rd));
        memset(&rn, 0, sizeof(rn));
        if (!arm_register(ins->operands[0], 0, test ? &rn : &rd) || (!unary && !test && !accumulated && !arm_register(ins->operands[1], 0, &rn)))
            return xc_error(ctx, "expected ARM register");
        if (accumulated) rn = rd;
        if (arm_register(ins->operands[operand], 0, &rm)) {
            if (ins->count == operand + 2) {
                char shifted[96], *control;
                arm_reg rs;
                if (!arm_copy(shifted, sizeof(shifted), ins->operands[operand + 1])) return xc_error(ctx, "shift expression is too long");
                control = shifted;
                while (*control && !isspace((unsigned char)*control)) ++control;
                if (*control) *control++ = 0;
                control = xc_trim(control);
                if (xc_equal(shifted, "rrx") && !*control) {
                    shift = 3;
                } else if (*control && arm_register(control, 0, &rs)) {
                    if (xc_equal(shifted, "lsl")) shift = 0;
                    else if (xc_equal(shifted, "lsr")) shift = 1;
                    else if (xc_equal(shifted, "asr")) shift = 2;
                    else if (xc_equal(shifted, "ror")) shift = 3;
                    else return xc_error(ctx, "unsupported shift '%s'", shifted);
                    if (rd.n == 15 || rn.n == 15 || rm.n == 15 || rs.n == 15) return xc_error(ctx, "register-controlled shift cannot use pc");
                    op2 = (rs.n << 8) | UINT32_C(0x10);
                } else {
                    if (!arm_shift(ctx, ins->operands[operand + 1], 32, 1, &shift, &amount)) return 0;
                    if (!amount) shift = 0;
                    if (ctx->final && ((shift == 0 && amount > 31) || (shift == 3 && (!amount || amount > 31)) || ((shift == 1 || shift == 2) && !amount)))
                        return xc_error(ctx, "invalid ARM shift amount");
                }
            }
            op2 |= ((amount & 31) << 7) | (shift << 5) | rm.n;
        } else {
            int fits;
            if (!arm_eval(ctx, ins->operands[operand], &value)) return 0;
            if (ins->count == operand + 2) {
                const char *rotation = ins->operands[operand + 1];
                uint64_t rotation_value;
                uint32_t immediate;
                int effective_value;
                while (isspace((unsigned char)*rotation)) ++rotation;
                effective_value = strlen(rotation) >= 4 && tolower((unsigned char)rotation[0]) == 'r' && tolower((unsigned char)rotation[1]) == 'o' &&
                                  tolower((unsigned char)rotation[2]) == 'r' && isspace((unsigned char)rotation[3]);
                if (effective_value) rotation += 3;
                if (!arm_eval(ctx, rotation, &rotation_value)) return 0;
                if (ctx->final && (rotation_value > 30 || (rotation_value & 1))) return xc_error(ctx, "A32 immediate rotation must be even, within 0..30");
                amount = (unsigned)(rotation_value & 30);
                immediate = effective_value ? arm_ror32((uint32_t)value, (32 - amount) & 31) : (uint32_t)value;
                fits = (effective_value ? arm_u32(value) : value <= 255) && immediate <= 255;
                op2 = (amount / 2 << 8) | (immediate & 255);
            } else {
                fits = arm_u32(value) && arm_imm12((uint32_t)value, &op2);
            }
            if (ctx->final && !fits) return xc_error(ctx, "immediate is not an ARM rotated 8-bit value; use movw/movt to build constants");
            word |= UINT32_C(0x02000000);
        }
        return xc_emit(ctx, word | ((uint32_t)opcode << 21) | ((flags || test) ? UINT32_C(0x00100000) : 0) | (rn.n << 16) | (rd.n << 12) | op2, 4);
    }
    return xc_error(ctx, "unsupported A32 instruction '%s'", ins->mnemonic);
}

static int arm_thumb_branch(xc_context *ctx, const xc_instruction *ins, const char *name, unsigned cond)
{
    int link = !strcmp(name, "bl"), wide;
    int64_t delta;
    uint32_t v, first, second, s, i1, i2, j1, j2;
    if (!arm_count(ctx, ins, 1) || !arm_delta(ctx, ins->operands[0], 4, &delta)) return 0;
    if (link && cond != 14) return xc_error(ctx, "conditional Thumb BL requires an IT block");
    wide = link || ins->width == 2 || (ins->width == 0 && ctx->encoding == XXASM_ENCODING_LONGEST);
    if (!wide && ins->width != 1 && !ctx->unresolved) {
        int64_t limit = cond == 14 ? 2048 : 256;
        if (delta < -limit || delta >= limit) wide = 1;
    }
    if (link && ins->width == 1) return xc_error(ctx, "Thumb BL has no 16-bit encoding");
    if (!wide) {
        if (!arm_branch_check(ctx, delta, cond == 14 ? 12 : 9, 2)) return 0;
        return xc_emit(
            ctx, cond == 14 ? UINT32_C(0xe000) | ((uint32_t)((uint64_t)delta >> 1) & 0x7ff) : UINT32_C(0xd000) | (cond << 8) | ((uint32_t)((uint64_t)delta >> 1) & 255),
            2);
    }
    if (!arm_branch_check(ctx, delta, cond == 14 ? 25 : 21, 2)) return 0;
    v = (uint32_t)delta;
    if (cond != 14) {
        first = 0xf000 | (((v >> 20) & 1) << 10) | (cond << 6) | ((v >> 12) & 63);
        second = 0x8000 | (((v >> 18) & 1) << 13) | (((v >> 19) & 1) << 11) | ((v >> 1) & 0x7ff);
    } else {
        s = (v >> 24) & 1;
        i1 = (v >> 23) & 1;
        i2 = (v >> 22) & 1;
        j1 = (~(i1 ^ s)) & 1;
        j2 = (~(i2 ^ s)) & 1;
        first = 0xf000 | (s << 10) | ((v >> 12) & 0x3ff);
        second = (link ? 0xd000 : 0x9000) | (j1 << 13) | (j2 << 11) | ((v >> 1) & 0x7ff);
    }
    return arm_thumb_word(ctx, first, second);
}

static int arm_thumb(xc_context *ctx, const xc_instruction *ins, const char *name, unsigned cond, int flags)
{
    int wide = ins->width == 2 || (ins->width == 0 && ctx->encoding == XXASM_ENCODING_LONGEST);
    int narrow = ins->width == 1;
    /* Short data-processing encodings implicitly set flags only outside IT. */
    const int short_flags = ctx->thumb_it ? !flags : flags;
    arm_reg rd, rn, rm;
    uint64_t value;
    uint32_t imm = 0, first, second, mask;
    if (!strcmp(name, "b") || !strcmp(name, "bl")) {
        if (flags) return xc_error(ctx, "branch does not accept an S suffix");
        return arm_thumb_branch(ctx, ins, name, cond);
    }
    if (cond != 14) return xc_error(ctx, "conditional Thumb instructions require an IT block");
    if (!strcmp(name, "yield") || !strcmp(name, "wfe") || !strcmp(name, "wfi") || !strcmp(name, "sev")) {
        unsigned hint = !strcmp(name, "yield") ? 1u : !strcmp(name, "wfe") ? 2u : !strcmp(name, "wfi") ? 3u : 4u;
        if (!arm_count(ctx, ins, 0) || flags) return 0;
        return wide ? arm_thumb_word(ctx, 0xf3afu, 0x8000u | hint) : xc_emit(ctx, 0xbf00u | (hint << 4), 2);
    }
    if (!strcmp(name, "rfe") || !strcmp(name, "rfeia") || !strcmp(name, "rfedb")) {
        char base[24];
        size_t length;
        int writeback = 0, decrement = !strcmp(name, "rfedb");
        if (!arm_count(ctx, ins, 1) || flags || narrow || !arm_copy(base, sizeof(base), ins->operands[0])) return xc_error(ctx, "RFE requires a base register");
        length = strlen(base);
        if (length && base[length - 1] == '!') {
            base[length - 1] = 0;
            writeback = 1;
        }
        if (!arm_register(base, 0, &rn) || rn.n == 15) return xc_error(ctx, "RFE requires a non-PC base register");
        return arm_thumb_word(ctx, (decrement ? 0xe810u : 0xe990u) | (writeback ? 0x20u : 0) | rn.n, 0xc000u);
    }
    if (!strcmp(name, "srsdb") || !strcmp(name, "srsia")) {
        char mode_text[64];
        size_t length;
        int writeback = 0;
        if (!arm_count(ctx, ins, 1) || flags || narrow || !arm_copy(mode_text, sizeof(mode_text), ins->operands[0]))
            return xc_error(ctx, "SRS requires a processor mode");
        length = strlen(mode_text);
        if (length && mode_text[length - 1] == '!') {
            mode_text[length - 1] = 0;
            writeback = 1;
        }
        if (!arm_eval(ctx, mode_text, &value)) return 0;
        if (ctx->final && value > 31) return xc_error(ctx, "SRS mode must fit five bits");
        return arm_thumb_word(ctx, (!strcmp(name, "srsdb") ? 0xe80du : 0xe98du) | (writeback ? 0x20u : 0), 0xc000u | ((uint32_t)value & 31u));
    }
    if (!strcmp(name, "cpsid") || !strcmp(name, "cpsie")) {
        const char *letters;
        unsigned mask = 0;
        int disable = !strcmp(name, "cpsid");
        if (ins->count < 1 || ins->count > 2 || flags || narrow) return xc_error(ctx, "CPSID/CPSIE requires a flag mask and optional mode");
        if (!wide && ins->count == 1) return xc_error(ctx, "narrow CPSID/CPSIE is handled by the catalog encoder");
        letters = ins->operands[0];
        while (*letters) {
            switch (tolower((unsigned char)*letters)) {
                case 'a': mask |= 4u; break;
                case 'i': mask |= 2u; break;
                case 'f': mask |= 1u; break;
                default: return xc_error(ctx, "CPS flag mask must contain only a, i, and f");
            }
            ++letters;
        }
        if (!mask) return xc_error(ctx, "CPS flag mask cannot be empty");
        value = 0;
        if (ins->count == 2 && !arm_eval(ctx, ins->operands[1], &value)) return 0;
        if (ctx->final && value > 31) return xc_error(ctx, "CPS processor mode must fit five bits");
        return arm_thumb_word(ctx, 0xf3afu, (disable ? 0x8600u : 0x8400u) | ((ins->count == 2 ? 1u : 0u) << 8) | (mask << 5) | ((uint32_t)value & 31u));
    }
    if (!strcmp(name, "cdp") || !strcmp(name, "cdp2")) {
        unsigned coprocessor, crd, crn, crm, opcode1, opcode2 = 0;
        if ((ins->count != 5 && ins->count != 6) || flags || narrow || !arm_numbered_operand(ins->operands[0], 'p', 15, &coprocessor) ||
            !arm_eval(ctx, ins->operands[1], &value) || !arm_numbered_operand(ins->operands[2], 'c', 15, &crd) ||
            !arm_numbered_operand(ins->operands[3], 'c', 15, &crn) || !arm_numbered_operand(ins->operands[4], 'c', 15, &crm))
            return xc_error(ctx, "CDP requires pN, opcode, Cd, Cn, Cm, optional opcode");
        opcode1 = (unsigned)value;
        if (ins->count == 6) {
            if (!arm_eval(ctx, ins->operands[5], &value)) return 0;
            opcode2 = (unsigned)value;
        }
        if (ctx->final && (opcode1 > 15 || opcode2 > 7)) return xc_error(ctx, "CDP opcode fields are out of range");
        return arm_thumb_word(ctx, (!strcmp(name, "cdp2") ? 0xfe00u : 0xee00u) | (opcode1 << 4) | crn, (crd << 12) | (coprocessor << 8) | (opcode2 << 5) | crm);
    }
    if (!strcmp(name, "mcr") || !strcmp(name, "mrc") || !strcmp(name, "mcr2") || !strcmp(name, "mrc2")) {
        unsigned coprocessor, crn, crm, opcode1, opcode2 = 0;
        int read = name[1] == 'r', cp2 = name[3] == '2';
        if ((ins->count != 5 && ins->count != 6) || flags || narrow || !arm_numbered_operand(ins->operands[0], 'p', 15, &coprocessor) ||
            !arm_eval(ctx, ins->operands[1], &value) || !arm_register(ins->operands[2], 0, &rd) || !arm_numbered_operand(ins->operands[3], 'c', 15, &crn) ||
            !arm_numbered_operand(ins->operands[4], 'c', 15, &crm))
            return xc_error(ctx, "MCR/MRC requires pN, opcode, Rt, Cn, Cm, optional opcode");
        opcode1 = (unsigned)value;
        if (ins->count == 6) {
            if (!arm_eval(ctx, ins->operands[5], &value)) return 0;
            opcode2 = (unsigned)value;
        }
        if (ctx->final && (opcode1 > 7 || opcode2 > 7 || (!read && rd.n == 15))) return xc_error(ctx, "MCR/MRC operand or opcode is out of range");
        return arm_thumb_word(ctx, (cp2 ? 0xfe00u : 0xee00u) | (opcode1 << 5) | (read ? 0x10u : 0) | crn,
                              (rd.n << 12) | (coprocessor << 8) | (opcode2 << 5) | 0x10u | crm);
    }
    if (!strcmp(name, "mcrr") || !strcmp(name, "mrrc") || !strcmp(name, "mcrr2") || !strcmp(name, "mrrc2")) {
        unsigned coprocessor, crm, opcode;
        int read = name[1] == 'r', cp2 = name[4] == '2';
        if (!arm_count(ctx, ins, 5) || flags || narrow || !arm_numbered_operand(ins->operands[0], 'p', 15, &coprocessor) || !arm_eval(ctx, ins->operands[1], &value) ||
            !arm_register(ins->operands[2], 0, &rd) || rd.n == 15 || !arm_register(ins->operands[3], 0, &rn) || rn.n == 15 ||
            !arm_numbered_operand(ins->operands[4], 'c', 15, &crm))
            return xc_error(ctx, "MCRR/MRRC requires pN, opcode, Rt, Rt2, Cm");
        opcode = (unsigned)value;
        if (ctx->final && opcode > 15) return xc_error(ctx, "MCRR/MRRC opcode must fit four bits");
        return arm_thumb_word(ctx, (cp2 ? 0xfc40u : 0xec40u) | (read ? 0x10u : 0) | rn.n, (rd.n << 12) | (coprocessor << 8) | (opcode << 4) | crm);
    }
    if (!strcmp(name, "ldc") || !strcmp(name, "ldc2") || !strcmp(name, "ldcl") || !strcmp(name, "ldcl2") || !strcmp(name, "stc") || !strcmp(name, "stc2") ||
        !strcmp(name, "stcl") || !strcmp(name, "stcl2")) {
        xc_instruction transfer = {0};
        arm_memory mem;
        unsigned coprocessor, crd, index_mode = 0;
        int load = name[0] == 'l', cp2 = strchr(name, '2') != NULL;
        int long_transfer = strchr(name, 'l') != NULL && !load;
        int64_t offset;
        uint64_t magnitude;
        if ((ins->count != 3 && ins->count != 4) || flags || narrow || !arm_numbered_operand(ins->operands[0], 'p', 15, &coprocessor) ||
            !arm_numbered_operand(ins->operands[1], 'c', 15, &crd))
            return xc_error(ctx, "LDC/STC requires pN, Cd, and an address");
        if (load) long_transfer = name[3] == 'l';
        transfer.mnemonic = ins->mnemonic;
        transfer.count = ins->count - 1;
        transfer.operands[0] = ins->operands[1];
        transfer.operands[1] = ins->operands[2];
        if (ins->count == 4) transfer.operands[2] = ins->operands[3];
        if (!arm_indexed_memory_operand(ctx, &transfer, 0, &mem, &index_mode)) return 0;
        offset = (int64_t)mem.offset;
        magnitude = offset < 0 ? UINT64_C(0) - mem.offset : mem.offset;
        if (ctx->final && (mem.base.n == 15 || magnitude > 1020 || (magnitude & 3)))
            return xc_error(ctx, "coprocessor transfer needs a non-PC base and a word-scaled offset");
        first = (cp2 ? 0xfc00u : 0xec00u) | (index_mode == 1 ? 0 : 0x100u) | (offset >= 0 ? 0x80u : 0) | (long_transfer ? 0x40u : 0) | (index_mode ? 0x20u : 0) |
                (load ? 0x10u : 0) | mem.base.n;
        second = (crd << 12) | (coprocessor << 8) | ((uint32_t)magnitude >> 2);
        return arm_thumb_word(ctx, first, second);
    }
    if (!strcmp(name, "ssat") || !strcmp(name, "usat") || !strcmp(name, "ssat16") || !strcmp(name, "usat16")) {
        int signed_saturation = name[0] == 's';
        int halfword = strstr(name, "16") != NULL;
        unsigned kind = 0, amount = 0;
        unsigned maximum = halfword ? (signed_saturation ? 16u : 15u) : (signed_saturation ? 32u : 31u);
        if (ins->count != 3u && (halfword || ins->count != 4u)) return xc_error(ctx, "SSAT/USAT requires destination, saturation width, source, and optional shift");
        if (flags || narrow || !arm_register(ins->operands[0], 0, &rd) || rd.n == 13 || rd.n == 15 || !arm_eval(ctx, ins->operands[1], &value) ||
            !arm_register(ins->operands[2], 0, &rn) || rn.n == 13 || rn.n == 15)
            return xc_error(ctx, "invalid Thumb saturation operands");
        if (ctx->final && (value > maximum || (signed_saturation && value == 0))) return xc_error(ctx, "Thumb saturation width is out of range");
        if (!halfword && ins->count == 4) {
            if (!arm_shift(ctx, ins->operands[3], 31, 0, &kind, &amount)) return 0;
            if (ctx->final && kind == 2 && amount == 0) return xc_error(ctx, "ASR saturation shift must be 1..31");
            if (kind != 0 && kind != 2) return xc_error(ctx, "Thumb saturation accepts only LSL or ASR");
        }
        first = (signed_saturation ? 0xf300u : 0xf380u) | (halfword ? 0x20u : kind == 2 ? 0x20u : 0) | rn.n;
        second = ((amount & 28u) << 10) | (rd.n << 8) | ((amount & 3u) << 6) | (((uint32_t)value - (signed_saturation ? 1u : 0u)) & 31u);
        return arm_thumb_word(ctx, first, second);
    }
    if (!strcmp(name, "qadd") || !strcmp(name, "qdadd") || !strcmp(name, "qsub") || !strcmp(name, "qdsub")) {
        unsigned opcode = !strcmp(name, "qadd") ? 8u : !strcmp(name, "qdadd") ? 9u : !strcmp(name, "qsub") ? 10u : 11u;
        if ((ins->count != 2 && ins->count != 3) || narrow || flags || !arm_register(ins->operands[0], 0, &rd) || rd.n >= 13 ||
            (ins->count == 3 && (!arm_register(ins->operands[1], 0, &rn) || rn.n >= 13)) || !arm_register(ins->operands[ins->count == 2 ? 1 : 2], 0, &rm) || rm.n >= 13)
            return xc_error(ctx, "Thumb saturating arithmetic requires two or three r0-r12 registers");
        if (ins->count == 2) rn = rd;
        return arm_thumb_word(ctx, 0xfa80u | rn.n, 0xf000u | (rd.n << 8) | (opcode << 4) | rm.n);
    }
    if (!strcmp(name, "pkhbt") || !strcmp(name, "pkhtb")) {
        int top = !strcmp(name, "pkhtb");
        unsigned kind = top ? 2u : 0u, amount = top ? 32u : 0u;
        const char *shift_text = NULL;
        if (ins->count < 2 || ins->count > 4 || flags || narrow || !arm_register(ins->operands[0], 0, &rd) || rd.n >= 13 || !arm_register(ins->operands[1], 0, &rn) ||
            rn.n >= 13)
            return xc_error(ctx, "Thumb PKH requires r0-r12 registers");
        if (ins->count >= 3 && arm_register(ins->operands[2], 0, &rm)) {
            if (rm.n >= 13) return xc_error(ctx, "invalid PKH shifted register");
            if (ins->count == 4) shift_text = ins->operands[3];
        } else {
            rm = rn;
            rn = rd;
            if (ins->count >= 3) shift_text = ins->operands[2];
            if (ins->count == 4) return xc_error(ctx, "invalid PKH operands");
        }
        if (shift_text) {
            if (!arm_shift(ctx, shift_text, 32, 0, &kind, &amount)) return 0;
            if (kind != (top ? 2u : 0u)) return xc_error(ctx, "PKHBT needs LSL; PKHTB needs ASR");
        }
        if (ctx->final && (top ? amount == 0 || amount > 32 : amount > 31)) return xc_error(ctx, "PKH shift amount is out of range");
        return arm_thumb_word(ctx, 0xeac0u | rn.n, ((amount & 28u) << 10) | (rd.n << 8) | ((amount & 3u) << 6) | (kind << 4) | rm.n);
    }
    if (!strcmp(name, "pld") || !strcmp(name, "pli")) {
        if (flags) return xc_error(ctx, "prefetch has no flag-setting form");
        return arm_thumb_prefetch(ctx, ins, !strcmp(name, "pli"));
    }
    if (!strcmp(name, "mul") && !flags) {
        if (ins->count != 2 && ins->count != 3) return xc_error(ctx, "mul requires two or three registers");
        if (!arm_register(ins->operands[0], 0, &rd) || !arm_register(ins->operands[1], 0, &rn) ||
            !arm_register(ins->operands[ins->count == 2 ? 0 : 2], 0, &rm) || rd.n == 13 || rn.n == 13 || rm.n == 13 || rd.n == 15 || rn.n == 15 || rm.n == 15)
            return xc_error(ctx, "Thumb mul requires r0-r12/r14 and a 32-bit encoding");
        if (!wide && ctx->thumb_it && rd.n < 8 && rn.n < 8 && rm.n < 8 && (rd.n == rn.n || rd.n == rm.n))
            return xc_emit(ctx, 0x4340u | ((rd.n == rn.n ? rm.n : rn.n) << 3) | rd.n, 2);
        if (narrow) return xc_error(ctx, "operands do not fit narrow Thumb multiply");
        return arm_thumb_word(ctx, 0xfb00 | rn.n, 0xf000 | (rd.n << 8) | rm.n);
    }
    if (!strcmp(name, "lsl") || !strcmp(name, "lsr") || !strcmp(name, "asr") || !strcmp(name, "ror") || !strcmp(name, "rrx")) {
        unsigned kind = !strcmp(name, "lsl") ? 0u : !strcmp(name, "lsr") ? 1u : !strcmp(name, "asr") ? 2u : 3u;
        int rrx = !strcmp(name, "rrx");
        size_t amount_index;
        if ((rrx && ins->count != 2) || (!rrx && ins->count != 2 && ins->count != 3)) return xc_error(ctx, "invalid Thumb shift operands");
        if (!arm_register(ins->operands[0], 0, &rd) || !arm_register(ins->operands[ins->count == 2 && !rrx ? 0 : 1], 0, &rn) || rd.n == 13 || rn.n == 13 || rd.n == 15 ||
            rn.n == 15)
            return xc_error(ctx, "Thumb shift requires r0-r12/r14");
        amount_index = ins->count - 1;
        if (!rrx && arm_register(ins->operands[amount_index], 0, &rm)) {
            if (rm.n == 13 || rm.n == 15) return xc_error(ctx, "invalid Thumb shift control register");
            if (!wide && short_flags && rd.n < 8 && rm.n < 8 && rd.n == rn.n) {
                static const unsigned opcodes[] = {0x4080, 0x40c0, 0x4100, 0x41c0};
                return xc_emit(ctx, opcodes[kind] | (rm.n << 3) | rd.n, 2);
            }
            if (narrow) return xc_error(ctx, "register shift has no matching 16-bit form");
            return arm_thumb_word(ctx, 0xfa00 | (kind << 5) | (flags ? 0x10u : 0) | rn.n, 0xf000 | (rd.n << 8) | rm.n);
        }
        value = 0;
        if (!rrx) {
            if (!arm_eval(ctx, ins->operands[amount_index], &value)) return 0;
            if (ctx->final && ((kind == 0 && value > 31) || ((kind == 1 || kind == 2) && (!value || value > 32)) || (kind == 3 && (!value || value > 31))))
                return xc_error(ctx, "invalid Thumb shift amount");
        }
        if (!wide && short_flags && kind < 3 && rd.n < 8 && rn.n < 8) return xc_emit(ctx, (kind << 11) | (((uint32_t)value & 31) << 6) | (rn.n << 3) | rd.n, 2);
        if (narrow) return xc_error(ctx, "shift has no matching 16-bit form with the requested flag effects");
        return arm_thumb_word(ctx, flags ? 0xea5f : 0xea4f, (((uint32_t)value & 28) << 10) | (rd.n << 8) | (((uint32_t)value & 3) << 6) | (kind << 4) | rn.n);
    }
    if (!strcmp(name, "adr")) {
        int64_t delta;
        uint64_t magnitude;
        if (!arm_count(ctx, ins, 2) || !arm_register(ins->operands[0], 0, &rd) || rd.n >= 15 || flags)
            return xc_error(ctx, "adr requires a register r0-r14 and a target address");
        if (!arm_eval(ctx, ins->operands[1], &value)) return 0;
        delta = (int64_t)(int32_t)((uint32_t)value - (uint32_t)((ctx->pc + 4) & ~UINT64_C(3)));
        if (narrow && ctx->final && (rd.n >= 8 || delta < 0 || delta > 1020 || (delta & 3))) return xc_error(ctx, "adr target does not fit a 16-bit encoding");
        if (!wide && rd.n < 8 && (narrow || ctx->unresolved || (delta >= 0 && delta <= 1020 && !(delta & 3))))
            return xc_emit(ctx, 0xa000 | (rd.n << 8) | (((uint32_t)delta >> 2) & 255), 2);
        if (narrow) return xc_error(ctx, "adr target does not fit a 16-bit encoding");
        magnitude = delta < 0 ? (uint64_t)-delta : (uint64_t)delta;
        if (ctx->final && magnitude > 4095) return xc_error(ctx, "adr target is outside -4095..4095 bytes");
        return arm_thumb_word(ctx, (delta < 0 ? 0xf2afu : 0xf20fu) | (((uint32_t)magnitude >> 11) << 10 & 0x400),
                              (((uint32_t)magnitude & 0x700) << 4) | (rd.n << 8) | ((uint32_t)magnitude & 255));
    }
    if (!strcmp(name, "ldrd") || !strcmp(name, "strd")) {
        arm_memory mem;
        xc_instruction indexed = *ins;
        unsigned index_mode = 0;
        int load = !strcmp(name, "ldrd");
        int64_t offset;
        uint64_t magnitude;
        if ((ins->count != 3 && ins->count != 4) || flags || narrow || !arm_register(ins->operands[0], 0, &rd) || !arm_register(ins->operands[1], 0, &rm) || rd.n == 15 ||
            rm.n == 15)
            return xc_error(ctx, "Thumb doubleword transfer requires two registers and memory");
        indexed.count = ins->count - 1;
        indexed.operands[1] = ins->operands[2];
        indexed.operands[2] = ins->count == 4 ? ins->operands[3] : NULL;
        if (!arm_indexed_memory_operand(ctx, &indexed, 0, &mem, &index_mode)) return 0;
        if (mem.base.n == 15 && (!load || index_mode)) return xc_error(ctx, "invalid PC-relative doubleword transfer");
        offset = (int64_t)mem.offset;
        magnitude = offset < 0 ? UINT64_C(0) - mem.offset : mem.offset;
        if (ctx->final && (magnitude > 1020 || (magnitude & 3u))) return xc_error(ctx, "doubleword transfer offset must fit 0..1020 in steps of 4");
        first = (load ? 0xe850u : 0xe840u) | mem.base.n | (index_mode != 1 ? 0x100u : 0) | (offset >= 0 ? 0x80u : 0) | (index_mode ? 0x20u : 0);
        second = (rd.n << 12) | (rm.n << 8) | (((uint32_t)magnitude >> 2) & 255u);
        return arm_thumb_word(ctx, first, second);
    }
    if (!strcmp(name, "ldrsb") || !strcmp(name, "ldrsh")) {
        arm_memory mem;
        int half = !strcmp(name, "ldrsh");
        int64_t offset;
        uint64_t magnitude;
        unsigned index_mode = 0;
        int indexed = arm_thumb_register_memory(ctx, ins, name, wide);
        if (indexed >= 0) return indexed;
        if (!arm_indexed_memory_operand(ctx, ins, 0, &mem, &index_mode)) return 0;
        if (flags || narrow || !arm_register(ins->operands[0], 0, &rd) || rd.n == 15) return xc_error(ctx, "signed Thumb load requires a 32-bit encoding and r0-r14");
        if (index_mode && mem.base.n == 15) return xc_error(ctx, "PC-relative signed load does not support writeback");
        offset = (int64_t)mem.offset;
        magnitude = offset < 0 ? UINT64_C(0) - mem.offset : mem.offset;
        if (!index_mode && (offset >= 0 || mem.base.n == 15)) {
            if (ctx->final && magnitude > 4095) return xc_error(ctx, "signed load offset exceeds 4095");
            first = (half ? 0xf9b0u : 0xf990u) | mem.base.n;
            if (offset < 0) first &= ~0x80u;
            return arm_thumb_word(ctx, first, (rd.n << 12) | ((uint32_t)magnitude & 4095));
        }
        if (ctx->final && magnitude > 255) return xc_error(ctx, "indexed signed load offset exceeds 255");
        second = (rd.n << 12) | (index_mode == 1 ? 0x0900u : index_mode == 3 ? 0x0d00u : 0x0c00u) | (offset >= 0 ? 0x0200u : 0) | ((uint32_t)magnitude & 255);
        return arm_thumb_word(ctx, (half ? 0xf930u : 0xf910u) | mem.base.n, second);
    }
    if (!strcmp(name, "nop")) {
        if (!arm_count(ctx, ins, 0) || flags) return flags ? xc_error(ctx, "nop does not set flags") : 0;
        return wide ? arm_thumb_word(ctx, 0xf3af, 0x8000) : xc_emit(ctx, 0xbf00, 2);
    }
    if (!strcmp(name, "bx") || !strcmp(name, "blx")) {
        if (!arm_count(ctx, ins, 1)) return 0;
        if (!strcmp(name, "blx") && !arm_register(ins->operands[0], 0, &rm)) {
            uint32_t delta, s, i1, i2;
            int64_t signed_delta;
            if (flags || narrow || !arm_eval(ctx, ins->operands[0], &value)) return xc_error(ctx, "Thumb immediate blx requires a 32-bit encoding and a target address");
            delta = (uint32_t)value - (uint32_t)((ctx->pc + 4) & ~UINT64_C(3));
            signed_delta = (int64_t)(int32_t)delta;
            if (!arm_branch_check(ctx, signed_delta, 25, 4)) return 0;
            s = (delta >> 24) & 1;
            i1 = (delta >> 23) & 1;
            i2 = (delta >> 22) & 1;
            return arm_thumb_word(ctx, 0xf000 | (s << 10) | ((delta >> 12) & 0x3ff),
                                  0xc000 | (((~(i1 ^ s)) & 1) << 13) | (((~(i2 ^ s)) & 1) << 11) | ((delta >> 1) & 0x7fe));
        }
        if (flags || !arm_register(ins->operands[0], 0, &rm) || rm.n == 15) return xc_error(ctx, "%s requires a register r0-r14", name);
        if (ins->width == 2) return xc_error(ctx, "register %s has no 32-bit Thumb encoding", name);
        return xc_emit(ctx, (!strcmp(name, "bx") ? 0x4700u : 0x4780u) | (rm.n << 3), 2);
    }
    if (!strcmp(name, "svc")) {
        if (!arm_count(ctx, ins, 1) || !arm_eval(ctx, ins->operands[0], &value)) return 0;
        if (flags || ins->width == 2 || (ctx->final && value > 255)) return xc_error(ctx, "Thumb svc requires an 8-bit immediate and has only a 16-bit encoding");
        return xc_emit(ctx, 0xdf00 | ((uint32_t)value & 255), 2);
    }
    if (!strcmp(name, "movw") || !strcmp(name, "movt")) {
        if (!arm_count(ctx, ins, 2) || !arm_eval(ctx, ins->operands[1], &value)) return 0;
        if (flags || narrow || !arm_register(ins->operands[0], 0, &rd) || rd.n >= 13) return xc_error(ctx, "%s requires r0-r12 and a 32-bit encoding", name);
        if (ctx->final && value > 65535) return xc_error(ctx, "%s immediate must fit 16 bits", name);
        first = (!strcmp(name, "movw") ? 0xf240u : 0xf2c0u) | (((uint32_t)value >> 12) & 15) | ((((uint32_t)value >> 11) & 1) << 10);
        second = ((((uint32_t)value >> 8) & 7) << 12) | (rd.n << 8) | ((uint32_t)value & 255);
        return arm_thumb_word(ctx, first, second);
    }
    if (!strcmp(name, "addw") || !strcmp(name, "subw")) {
        size_t immediate = ins->count == 2 ? 1u : 2u;
        if ((ins->count != 2 && ins->count != 3) || flags || narrow || !arm_register(ins->operands[0], 0, &rd) || rd.n == 15 ||
            (ins->count == 3 && !arm_register(ins->operands[1], 0, &rn)))
            return xc_error(ctx, "addw/subw requires destination, source, and a 12-bit immediate");
        if (ins->count == 2) rn = rd;
        if (!arm_eval(ctx, ins->operands[immediate], &value)) return 0;
        if (ctx->final && value > 4095) return xc_error(ctx, "addw/subw immediate must fit 12 bits");
        first = (!strcmp(name, "subw") ? 0xf2a0u : 0xf200u) | rn.n | ((((uint32_t)value >> 11) & 1u) << 10);
        second = ((((uint32_t)value >> 8) & 7u) << 12) | (rd.n << 8) | ((uint32_t)value & 255u);
        return arm_thumb_word(ctx, first, second);
    }
    if (!strcmp(name, "push") || !strcmp(name, "pop")) {
        int pop = !strcmp(name, "pop");
        uint32_t allowed = pop ? 0x80ffu : 0x40ffu;
        if (!arm_count(ctx, ins, 1) || !arm_register_list(ctx, ins->operands[0], &mask)) return 0;
        if (flags || (mask & (1u << 13)) || (!pop && (mask & (1u << 15))) || (pop && (mask & 0xc000) == 0xc000))
            return xc_error(ctx, "invalid Thumb %s register list", name);
        if (!wide && !(mask & ~allowed)) {
            return xc_emit(ctx, (pop ? 0xbc00u : 0xb400u) | (mask & 255) | ((mask & (pop ? 0x8000u : 0x4000u)) ? 0x100u : 0), 2);
        }
        if (narrow) return xc_error(ctx, "register list does not fit a 16-bit %s", name);
        /* Single-register wide aliases use a different load/store encoding. */
        if (!(mask & (mask - 1))) {
            unsigned r = 0;
            while (!(mask & (1u << r))) ++r;
            return arm_thumb_word(ctx, pop ? 0xf85d : 0xf84d, (r << 12) | (pop ? 0x0b04u : 0x0d04u));
        }
        return arm_thumb_word(ctx, pop ? 0xe8bd : 0xe92d, mask);
    }
    if (!strcmp(name, "stmia") || !strcmp(name, "ldmia")) {
        char base_name[24];
        size_t length;
        int load = !strcmp(name, "ldmia"), writeback = 0;
        if (!arm_count(ctx, ins, 2) || flags || narrow || !arm_copy(base_name, sizeof(base_name), ins->operands[0]))
            return xc_error(ctx, "Thumb multiple-register transfer requires base and register list");
        length = strlen(base_name);
        if (length && base_name[length - 1] == '!') {
            base_name[length - 1] = 0;
            writeback = 1;
        }
        if (!arm_register(base_name, 0, &rn) || rn.n == 15 || !arm_register_list(ctx, ins->operands[1], &mask) || (mask & (1u << 13)) || (!load && (mask & (1u << 15))) ||
            (writeback && (mask & (1u << rn.n))))
            return xc_error(ctx, "invalid Thumb multiple-register transfer");
        first = (load ? 0xe890u : 0xe880u) | (writeback ? 0x20u : 0) | rn.n;
        return arm_thumb_word(ctx, first, mask);
    }
    if (!strcmp(name, "ldr") || !strcmp(name, "str") || !strcmp(name, "ldrb") || !strcmp(name, "strb") || !strcmp(name, "ldrh") || !strcmp(name, "strh")) {
        arm_memory mem;
        int load = name[0] == 'l', byte = name[3] == 'b', half = name[3] == 'h';
        unsigned scale = byte ? 1 : half ? 2 : 4;
        unsigned index_mode = 0;
        int64_t offset;
        uint64_t magnitude;
        int indexed = arm_thumb_register_memory(ctx, ins, name, wide);
        if (indexed >= 0) return indexed;
        if (!arm_indexed_memory_operand(ctx, ins, 0, &mem, &index_mode)) return 0;
        if (flags || !arm_register(ins->operands[0], 0, &rd) || rd.n == 13 || (byte && rd.n == 15)) return xc_error(ctx, "invalid Thumb transfer register");
        value = mem.offset;
        offset = (int64_t)value;
        magnitude = offset < 0 ? UINT64_C(0) - value : value;
        if (!wide && !index_mode && offset >= 0 && rd.n < 8 && mem.base.n < 8 && value <= 31 * scale && value % scale == 0)
            return xc_emit(ctx,
                           (byte   ? (load ? 0x7800u : 0x7000u)
                            : half ? (load ? 0x8800u : 0x8000u)
                                   : (load ? 0x6800u : 0x6000u)) |
                               (((uint32_t)value / scale) << 6) | (mem.base.n << 3) | rd.n,
                           2);
        if (!wide && !index_mode && !byte && !half && rd.n < 8 && mem.base.n == 13 && value <= 1020 && !(value & 3))
            return xc_emit(ctx, (load ? 0x9800u : 0x9000u) | (rd.n << 8) | ((uint32_t)value >> 2), 2);
        if (!wide && !index_mode && load && !byte && !half && rd.n < 8 && mem.base.n == 15 && value <= 1020 && !(value & 3))
            return xc_emit(ctx, 0x4800 | (rd.n << 8) | ((uint32_t)value >> 2), 2);
        if (narrow) return xc_error(ctx, "operands do not fit a 16-bit load/store");
        if (mem.base.n == 15 && (!load || index_mode)) return xc_error(ctx, "unsupported Thumb PC-relative memory form");
        if (!index_mode && mem.base.n == 15 && offset < 0) {
            if (ctx->final && magnitude > 4095) return xc_error(ctx, "PC-relative load offset exceeds 4095");
            first = (byte ? 0xf890u : half ? 0xf8b0u : 0xf8d0u) | mem.base.n;
            return arm_thumb_word(ctx, first & ~0x80u, (rd.n << 12) | ((uint32_t)magnitude & 4095));
        }
        if (!index_mode && offset >= 0) {
            if (ctx->final && value > 4095) return xc_error(ctx, "wide Thumb load/store offset must be within 0..4095");
            first = (byte ? (load ? 0xf890u : 0xf880u) : half ? (load ? 0xf8b0u : 0xf8a0u) : (load ? 0xf8d0u : 0xf8c0u)) | mem.base.n;
            return arm_thumb_word(ctx, first, (rd.n << 12) | ((uint32_t)value & 4095));
        }
        if (ctx->final && magnitude > 255) return xc_error(ctx, "indexed Thumb load/store offset exceeds 255");
        first = (byte ? (load ? 0xf810u : 0xf800u) : half ? (load ? 0xf830u : 0xf820u) : (load ? 0xf850u : 0xf840u)) | mem.base.n;
        second = (rd.n << 12) | (index_mode == 1 ? 0x0900u : index_mode == 3 ? 0x0d00u : 0x0c00u) | (offset >= 0 ? 0x0200u : 0) | ((uint32_t)magnitude & 255);
        return arm_thumb_word(ctx, first, second);
    }
    if (!strcmp(name, "mov") || !strcmp(name, "mvn")) {
        int invert = !strcmp(name, "mvn"), fits;
        unsigned shift = 0, amount = 0;
        if (ins->count != 2 && ins->count != 3) return xc_error(ctx, "invalid operands for %s", name);
        if (!arm_register(ins->operands[0], 0, &rd)) return xc_error(ctx, "expected ARM destination register");
        if (arm_register(ins->operands[1], 0, &rm)) {
            if (ins->count == 3 && !arm_thumb_data_shift(ctx, ins->operands[2], &shift, &amount)) return 0;
            if (!wide && ins->count == 2 && !invert && !flags) {
                if (rd.n == 15 && rm.n == 15) return xc_error(ctx, "mov pc,pc is unpredictable in Thumb");
                return xc_emit(ctx, 0x4600 | ((rd.n & 8) << 4) | (rm.n << 3) | (rd.n & 7), 2);
            }
            if (!wide && ins->count == 2 && short_flags && rd.n < 8 && rm.n < 8) {
                if (!invert) return xc_emit(ctx, (rm.n << 3) | rd.n, 2);
                return xc_emit(ctx, 0x43c0 | (rm.n << 3) | rd.n, 2);
            }
            if (narrow || rd.n >= 13 || rm.n >= 13) return xc_error(ctx, "operands do not fit the requested Thumb mov/mvn encoding");
            first = (invert ? 0xea6fu : 0xea4fu) | (flags ? 0x10u : 0);
            second = ((amount & 28) << 10) | (rd.n << 8) | ((amount & 3) << 6) | (shift << 4) | rm.n;
            return arm_thumb_word(ctx, first, second);
        }
        if (ins->count != 2) return xc_error(ctx, "unexpected shift after immediate");
        if (!arm_eval(ctx, ins->operands[1], &value)) return 0;
        if (!wide && !invert && short_flags && rd.n < 8 && value <= 255) return xc_emit(ctx, 0x2000 | (rd.n << 8) | (uint32_t)value, 2);
        if (narrow || rd.n >= 13) return xc_error(ctx, "immediate mov/mvn requires a 32-bit Thumb encoding for these operands");
        fits = arm_u32(value) && thumb_imm12((uint32_t)value, &imm);
        if (!fits && !invert && !flags && value <= 65535) {
            first = 0xf240 | (((uint32_t)value >> 12) & 15) | ((((uint32_t)value >> 11) & 1) << 10);
            second = ((((uint32_t)value >> 8) & 7) << 12) | (rd.n << 8) | ((uint32_t)value & 255);
            return arm_thumb_word(ctx, first, second);
        }
        if (ctx->final && !fits) return xc_error(ctx, "immediate is not encodable by one Thumb mov/mvn; use movw/movt");
        first = (invert ? 0xf06fu : 0xf04fu) | (flags ? 0x10u : 0) | (((imm >> 11) & 1) << 10);
        second = (((imm >> 8) & 7) << 12) | (rd.n << 8) | (imm & 255);
        return arm_thumb_word(ctx, first, second);
    }
    if (!strcmp(name, "add") || !strcmp(name, "sub") || !strcmp(name, "adc") || !strcmp(name, "sbc") || !strcmp(name, "rsb") || !strcmp(name, "cmp") ||
        !strcmp(name, "cmn") || !strcmp(name, "tst") || !strcmp(name, "teq") || !strcmp(name, "and") || !strcmp(name, "orr") || !strcmp(name, "orn") ||
        !strcmp(name, "eor") || !strcmp(name, "bic")) {
        int cmp = !strcmp(name, "cmp"), sub = !strcmp(name, "sub"), add = !strcmp(name, "add");
        int adc = !strcmp(name, "adc"), sbc = !strcmp(name, "sbc"), rsb = !strcmp(name, "rsb");
        int cmn = !strcmp(name, "cmn"), tst = !strcmp(name, "tst"), teq = !strcmp(name, "teq");
        int orn = !strcmp(name, "orn"), test = cmp || cmn || tst || teq;
        size_t operand;
        unsigned shift = 0, amount = 0;
        int fits;
        if (test) {
            if (ins->count != 2 && ins->count != 3) return xc_error(ctx, "cmp requires two operands and an optional register shift");
            if (!arm_register(ins->operands[0], 0, &rn)) return xc_error(ctx, "expected ARM register");
            rd.n = 15;
            operand = 1;
            flags = 1;
        } else {
            if (ins->count < 2 || ins->count > 4 || !arm_register(ins->operands[0], 0, &rd)) return xc_error(ctx, "invalid Thumb arithmetic operands");
            if (ins->count == 2) {
                rn = rd;
                operand = 1;
            } else {
                if (!arm_register(ins->operands[1], 0, &rn)) return xc_error(ctx, "expected ARM source register");
                operand = 2;
            }
        }
        if (arm_register(ins->operands[operand], 0, &rm)) {
            if (ins->count > operand + 1 && !arm_thumb_data_shift(ctx, ins->operands[operand + 1], &shift, &amount)) return 0;
            if (!wide && ins->count == operand + 1) {
                if (cmp) return xc_emit(ctx, (rn.n < 8 && rm.n < 8 ? 0x4280u | (rm.n << 3) | rn.n : 0x4500u | ((rn.n & 8) << 4) | (rm.n << 3) | (rn.n & 7)), 2);
                if ((cmn || tst) && rn.n < 8 && rm.n < 8) return xc_emit(ctx, (cmn ? 0x42c0u : 0x4200u) | (rm.n << 3) | rn.n, 2);
                if ((add || sub) && short_flags && rd.n < 8 && rn.n < 8 && rm.n < 8) return xc_emit(ctx, (sub ? 0x1a00u : 0x1800u) | (rm.n << 6) | (rn.n << 3) | rd.n, 2);
                if (add && !flags && (rd.n == rn.n || rd.n == rm.n)) {
                    unsigned other = rd.n == rn.n ? rm.n : rn.n;
                    /* ADD is commutative, so the high-register 16-bit form
                     * also covers ADD Rd, Rn, Rd. */
                    return xc_emit(ctx, 0x4400 | ((rd.n & 8) << 4) | (other << 3) | (rd.n & 7), 2);
                }
                if ((adc || sbc) && short_flags && rd.n == rn.n && rd.n < 8 && rm.n < 8) return xc_emit(ctx, (adc ? 0x4140u : 0x4180u) | (rm.n << 3) | rd.n, 2);
                if (!add && !sub && !adc && !sbc && !rsb && !orn && short_flags && rd.n == rn.n && rd.n < 8 && rm.n < 8) {
                    unsigned operation = !strcmp(name, "and") ? 0 : !strcmp(name, "eor") ? 1 : !strcmp(name, "orr") ? 12 : 14;
                    return xc_emit(ctx, 0x4000 | (operation << 6) | (rm.n << 3) | rd.n, 2);
                }
            }
            if (narrow || rn.n == 15 || (rn.n == 13 && !add && !sub) || rm.n == 13 || rm.n == 15 ||
                (!test && (rd.n == 15 || (rd.n == 13 && ((!add && !sub) || rn.n != 13)))))
                return xc_error(ctx, "operands do not fit the requested Thumb arithmetic encoding");
            first = cmp || sub                    ? 0xeba0u
                    : add || cmn                  ? 0xeb00u
                    : adc                         ? 0xeb40u
                    : sbc                         ? 0xeb60u
                    : rsb                         ? 0xebc0u
                    : tst || !strcmp(name, "and") ? 0xea00u
                    : orn                         ? 0xea60u
                    : !strcmp(name, "orr")        ? 0xea40u
                    : teq || !strcmp(name, "eor") ? 0xea80u
                                                  : 0xea20u;
            first |= (flags ? 0x10u : 0) | rn.n;
            second = ((amount & 28) << 10) | (rd.n << 8) | ((amount & 3) << 6) | (shift << 4) | rm.n;
            return arm_thumb_word(ctx, first, second);
        }
        if (ins->count != operand + 1) return xc_error(ctx, "unexpected shift after Thumb immediate");
        if (!arm_eval(ctx, ins->operands[operand], &value)) return 0;
        /* SUBS PC, LR, #imm8 returns from an exception and restores CPSR.
         * It has a dedicated T32 encoding rather than the ordinary data-
         * processing immediate encoding. */
        if (sub && flags && rd.n == 15 && rn.n == 14) {
            if (narrow || (ctx->final && value > 255)) return xc_error(ctx, "Thumb exception-return SUBS requires an 8-bit immediate");
            return arm_thumb_word(ctx, 0xf3deu, 0x8f00u | ((uint32_t)value & 255u));
        }
        if (!wide) {
            if (rsb && short_flags && value == 0 && rd.n < 8 && rn.n < 8) return xc_emit(ctx, 0x4240u | (rn.n << 3) | rd.n, 2);
            if (cmp && rn.n < 8 && value <= 255) return xc_emit(ctx, 0x2800 | (rn.n << 8) | (uint32_t)value, 2);
            if ((add || sub) && short_flags && rd.n < 8 && rn.n < 8) {
                if (ctx->thumb_it && ins->count == 2 && value <= 255)
                    return xc_emit(ctx, (sub ? 0x3800u : 0x3000u) | (rd.n << 8) | (uint32_t)value, 2);
                if (value <= 7) return xc_emit(ctx, (sub ? 0x1e00u : 0x1c00u) | ((uint32_t)value << 6) | (rn.n << 3) | rd.n, 2);
                if (rd.n == rn.n && value <= 255) return xc_emit(ctx, (sub ? 0x3800u : 0x3000u) | (rd.n << 8) | (uint32_t)value, 2);
            }
            if ((add || sub) && !flags && rd.n == 13 && rn.n == 13 && value <= 508 && !(value & 3))
                return xc_emit(ctx, (sub ? 0xb080u : 0xb000u) | ((uint32_t)value >> 2), 2);
            if (add && !flags && rd.n < 8 && rn.n == 13 && value <= 1020 && !(value & 3)) return xc_emit(ctx, 0xa800 | (rd.n << 8) | ((uint32_t)value >> 2), 2);
        }
        if (narrow || rn.n == 15 || (!test && rd.n >= 15) || (!add && !sub && !test && (rn.n >= 13 || rd.n >= 13)))
            return xc_error(ctx, "operands do not fit the requested Thumb arithmetic encoding");
        fits = arm_u32(value) && thumb_imm12((uint32_t)value, &imm);
        if (!fits && (add || sub) && !flags && value <= 4095) {
            first = (sub ? 0xf2a0u : 0xf200u) | rn.n | ((((uint32_t)value >> 11) & 1) << 10);
            second = ((((uint32_t)value >> 8) & 7) << 12) | (rd.n << 8) | ((uint32_t)value & 255);
            return arm_thumb_word(ctx, first, second);
        }
        if (ctx->final && !fits) return xc_error(ctx, "immediate is not encodable in one Thumb arithmetic instruction");
        first = cmp || sub                    ? 0xf1a0u
                : add || cmn                  ? 0xf100u
                : adc                         ? 0xf140u
                : sbc                         ? 0xf160u
                : rsb                         ? 0xf1c0u
                : tst || !strcmp(name, "and") ? 0xf000u
                : orn                         ? 0xf060u
                : !strcmp(name, "orr")        ? 0xf040u
                : teq || !strcmp(name, "eor") ? 0xf080u
                                              : 0xf020u;
        first |= (flags ? 0x10u : 0) | rn.n | (((imm >> 11) & 1) << 10);
        second = (((imm >> 8) & 7) << 12) | (rd.n << 8) | (imm & 255);
        return arm_thumb_word(ctx, first, second);
    }
    return xc_error(ctx, "unsupported T32 instruction '%s'", ins->mnemonic);
}

static uint64_t arm_mask(unsigned bits)
{
    return bits == 64 ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
}

static int arm_logical_immediate(uint64_t value, unsigned bits, uint32_t *encoded)
{
    unsigned size, ones, rotate, position;
    value &= arm_mask(bits);
    if (!value || value == arm_mask(bits)) return 0;
    for (size = 2; size <= bits; size *= 2) {
        uint64_t mask = arm_mask(size);
        for (ones = 1; ones < size; ++ones) {
            uint64_t run = arm_mask(ones);
            for (rotate = 0; rotate < size; ++rotate) {
                uint64_t element = rotate ? ((run >> rotate) | (run << (size - rotate))) & mask : run;
                uint64_t repeated = element;
                for (position = size; position < bits; position += size) repeated |= element << position;
                if (repeated == value) {
                    unsigned imms = ((~(size - 1u) << 1) | (ones - 1u)) & 63;
                    *encoded = (size == 64 ? 1u << 22 : 0) | (rotate << 16) | (imms << 10);
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int arm_a64_move_immediate(xc_context *ctx, arm_reg rd, uint64_t value, uint32_t *word)
{
    unsigned half, bits = rd.bits;
    uint64_t mask = arm_mask(bits);
    uint32_t logical;
    if (ctx->final && bits == 32 && !arm_u32(value)) return xc_error(ctx, "immediate does not fit a 32-bit register");
    value &= mask;
    for (half = 0; half < bits / 16; ++half) {
        uint64_t field = UINT64_C(65535) << (half * 16);
        if (!(value & ~field)) {
            *word = (bits == 64 ? UINT32_C(0xd2800000) : UINT32_C(0x52800000)) | (half << 21) | ((uint32_t)((value >> (half * 16)) & 65535) << 5) | rd.n;
            return 1;
        }
    }
    for (half = 0; half < bits / 16; ++half) {
        uint64_t inverted = (~value) & mask, field = UINT64_C(65535) << (half * 16);
        if (!(inverted & ~field)) {
            *word = (bits == 64 ? UINT32_C(0x92800000) : UINT32_C(0x12800000)) | (half << 21) | ((uint32_t)((inverted >> (half * 16)) & 65535) << 5) | rd.n;
            return 1;
        }
    }
    if (!rd.zero && arm_logical_immediate(value, bits, &logical)) {
        *word = (bits == 64 ? UINT32_C(0xb20003e0) : UINT32_C(0x320003e0)) | logical | rd.n;
        return 1;
    }
    if (!ctx->final) {
        *word = (bits == 64 ? UINT32_C(0xd2800000) : UINT32_C(0x52800000)) | rd.n;
        return 1;
    }
    return xc_error(ctx, "constant needs multiple A64 instructions; write movz/movk explicitly");
}

/* Immediate load/store forms can use post-index or pre-index writeback. */
static int arm_indexed_memory_operand(xc_context *ctx, const xc_instruction *ins, int a64, arm_memory *mem, unsigned *index_mode)
{
    char source[512], *body;
    size_t length;
    if (ins->count != 2 && ins->count != 3) return xc_error(ctx, "%s requires a register and memory operand", ins->mnemonic);
    if (!arm_copy(source, sizeof(source), ins->operands[1])) return xc_error(ctx, "memory expression is too long");
    body = xc_trim(source);
    length = strlen(body);
    *index_mode = 0;
    if (ins->count == 3) {
        if (!arm_memory_operand(ctx, body, a64, mem)) return 0;
        if (mem->offset != 0) return xc_error(ctx, "post-index memory must start at [base]");
        *index_mode = 1;
        return arm_eval(ctx, ins->operands[2], &mem->offset);
    }
    if (length && body[length - 1] == '!') {
        body[length - 1] = 0;
        *index_mode = 3;
    }
    return arm_memory_operand(ctx, body, a64, mem);
}

static int arm_a64(xc_context *ctx, const xc_instruction *ins)
{
    const char *name = ins->mnemonic;
    arm_reg rd, rn, rm;
    uint64_t value;
    uint32_t word = 0, imm = 0;
    int64_t delta;
    if (xc_equal(name, "nop")) {
        if (!arm_count(ctx, ins, 0)) return 0;
        return xc_emit(ctx, UINT32_C(0xd503201f), 4);
    }
    if (xc_equal(name, "ret") || xc_equal(name, "br") || xc_equal(name, "blr")) {
        int ret = xc_equal(name, "ret");
        if (ret && ins->count == 0) {
            rm.n = 30;
            rm.bits = 64;
            rm.sp = rm.zero = 0;
        } else {
            if (!arm_count(ctx, ins, 1)) return 0;
            if (!arm_register(ins->operands[0], 1, &rm) || rm.bits != 64 || rm.sp) return xc_error(ctx, "%s requires x0-x30 or xzr", name);
        }
        word = ret ? UINT32_C(0xd65f0000) : xc_equal(name, "br") ? UINT32_C(0xd61f0000) : UINT32_C(0xd63f0000);
        return xc_emit(ctx, word | (rm.n << 5), 4);
    }
    if (xc_equal(name, "b") || xc_equal(name, "bl") || (tolower((unsigned char)name[0]) == 'b' && name[1] == '.')) {
        int cond = name[1] == '.' ? arm_condition(name + 2) : -1;
        if (name[1] == '.' && cond < 0) return xc_error(ctx, "invalid A64 branch condition");
        if (!arm_count(ctx, ins, 1) || !arm_delta(ctx, ins->operands[0], 0, &delta)) return 0;
        if (!arm_branch_check(ctx, delta, cond >= 0 ? 21 : 28, 4)) return 0;
        word = cond >= 0 ? UINT32_C(0x54000000) | (((uint32_t)((uint64_t)delta >> 2) & 0x7ffff) << 5) | (uint32_t)cond
                         : (xc_equal(name, "bl") ? UINT32_C(0x94000000) : UINT32_C(0x14000000)) | ((uint32_t)((uint64_t)delta >> 2) & 0x3ffffff);
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "cbz") || xc_equal(name, "cbnz")) {
        if (!arm_count(ctx, ins, 2) || !arm_delta(ctx, ins->operands[1], 0, &delta)) return 0;
        if (!arm_register(ins->operands[0], 1, &rd) || rd.sp) return xc_error(ctx, "expected general register");
        if (!arm_branch_check(ctx, delta, 21, 4)) return 0;
        return xc_emit(ctx,
                       (rd.bits == 64 ? UINT32_C(0xb4000000) : UINT32_C(0x34000000)) | (xc_equal(name, "cbnz") ? UINT32_C(0x01000000) : 0) |
                           (((uint32_t)((uint64_t)delta >> 2) & 0x7ffff) << 5) | rd.n,
                       4);
    }
    if (xc_equal(name, "tbz") || xc_equal(name, "tbnz")) {
        if (!arm_count(ctx, ins, 3) || !arm_eval(ctx, ins->operands[1], &value) || !arm_delta(ctx, ins->operands[2], 0, &delta)) return 0;
        if (!arm_register(ins->operands[0], 1, &rd) || rd.sp) return xc_error(ctx, "test-and-branch requires a general register");
        if (ctx->final && value >= rd.bits) return xc_error(ctx, "test-and-branch bit index is out of range");
        if (!arm_branch_check(ctx, delta, 16, 4)) return 0;
        word = (xc_equal(name, "tbnz") ? UINT32_C(0x37000000) : UINT32_C(0x36000000)) | (((uint32_t)value & 32u) << 26) | (((uint32_t)value & 31u) << 19) |
               (((uint32_t)((uint64_t)delta >> 2) & 0x3fffu) << 5) | rd.n;
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "svc") || xc_equal(name, "brk")) {
        if (!arm_count(ctx, ins, 1) || !arm_eval(ctx, ins->operands[0], &value)) return 0;
        if (ctx->final && value > 65535) return xc_error(ctx, "%s immediate must fit 16 bits", name);
        return xc_emit(ctx, (xc_equal(name, "svc") ? UINT32_C(0xd4000001) : UINT32_C(0xd4200000)) | (((uint32_t)value & 65535) << 5), 4);
    }
    if (xc_equal(name, "isb")) {
        if (ins->count != 0 && ins->count != 1) return xc_error(ctx, "isb accepts one barrier option");
        value = 15;
        if (ins->count && !xc_equal(ins->operands[0], "sy") && !arm_eval(ctx, ins->operands[0], &value)) return 0;
        if (ctx->final && value > 15) return xc_error(ctx, "isb option must fit four bits");
        return xc_emit(ctx, UINT32_C(0xd50330df) | (((uint32_t)value & 15u) << 8), 4);
    }
    if (xc_equal(name, "mrs") || xc_equal(name, "msr")) {
        int read = xc_equal(name, "mrs");
        const char *system;
        if (!arm_count(ctx, ins, 2)) return 0;
        system = ins->operands[read ? 1 : 0];
        while (isspace((unsigned char)*system)) ++system;
        if (*system == '#') ++system;
        /* Named system registers are resolved by the extra catalog encoder. */
        if (!isdigit((unsigned char)*system)) return xc_error(ctx, "named system register requires the extra encoder");
        if (!arm_eval(ctx, system, &value)) return 0;
        if (!arm_register(ins->operands[read ? 0 : 1], 1, &rd) || rd.bits != 64 || rd.sp || (ctx->final && value > 65535))
            return xc_error(ctx, "system-register transfer requires a 16-bit encoding and X register");
        return xc_emit(ctx, (read ? UINT32_C(0xd5200000) : UINT32_C(0xd5000000)) | (((uint32_t)value & 65535u) << 5) | rd.n, 4);
    }
    if (xc_equal(name, "movz") || xc_equal(name, "movk") || xc_equal(name, "movn")) {
        unsigned shift = 0, kind = 0;
        if (ins->count != 2 && ins->count != 3) return xc_error(ctx, "%s requires a register, immediate, and optional lsl shift", name);
        if (!arm_register(ins->operands[0], 1, &rd) || rd.sp) return xc_error(ctx, "invalid move-wide destination");
        if (!arm_eval(ctx, ins->operands[1], &value)) return 0;
        if (ins->count == 3 && !arm_shift(ctx, ins->operands[2], rd.bits - 16, 0, &kind, &shift)) return 0;
        if (kind || (ctx->final && ((shift & 15) || value > 65535)))
            return xc_error(ctx, "move-wide immediate must fit 16 bits, shifted by a multiple of 16 within the register");
        word = xc_equal(name, "movz") ? UINT32_C(0x52800000) : xc_equal(name, "movk") ? UINT32_C(0x72800000) : UINT32_C(0x12800000);
        return xc_emit(ctx, word | (rd.bits == 64 ? UINT32_C(0x80000000) : 0) | ((shift / 16) << 21) | (((uint32_t)value & 65535) << 5) | rd.n, 4);
    }
    if (xc_equal(name, "mov")) {
        if (!arm_count(ctx, ins, 2)) return 0;
        if (!arm_register(ins->operands[0], 1, &rd)) return xc_error(ctx, "expected A64 destination register");
        if (arm_register(ins->operands[1], 1, &rm)) {
            if (rd.bits != rm.bits) return xc_error(ctx, "register widths must match");
            if (rd.sp || rm.sp) {
                if (rd.zero || rm.zero) return xc_error(ctx, "mov between SP and the zero register is unsupported");
                word = rd.bits == 64 ? UINT32_C(0x91000000) : UINT32_C(0x11000000);
                return xc_emit(ctx, word | (rm.n << 5) | rd.n, 4);
            }
            return xc_emit(ctx, (rd.bits == 64 ? UINT32_C(0xaa0003e0) : UINT32_C(0x2a0003e0)) | (rm.n << 16) | rd.n, 4);
        }
        if (rd.sp) return xc_error(ctx, "immediate mov to SP is unsupported");
        if (!arm_eval(ctx, ins->operands[1], &value) || !arm_a64_move_immediate(ctx, rd, value, &word)) return 0;
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "mvn")) {
        unsigned shift = 0, kind = 0;
        if (ins->count != 2 && ins->count != 3) return xc_error(ctx, "mvn requires two registers and an optional shift");
        if (!arm_register(ins->operands[0], 1, &rd) || !arm_register(ins->operands[1], 1, &rm) || rd.bits != rm.bits || rd.sp || rm.sp)
            return xc_error(ctx, "mvn requires equally sized general registers");
        if (ins->count == 3 && !arm_shift(ctx, ins->operands[2], rd.bits - 1, 1, &kind, &shift)) return 0;
        word = UINT32_C(0x2a2003e0) | (rd.bits == 64 ? UINT32_C(0x80000000) : 0) | (kind << 22) | (rm.n << 16) | ((shift & 63) << 10) | rd.n;
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "cset")) {
        int cond;
        if (!arm_count(ctx, ins, 2)) return 0;
        if (!arm_register(ins->operands[0], 1, &rd) || rd.sp) return xc_error(ctx, "cset requires a general destination register");
        cond = arm_condition(ins->operands[1]);
        if (cond < 0 || cond >= 14) return xc_error(ctx, "cset requires a conditional condition code");
        word = UINT32_C(0x1a9f07e0) | (rd.bits == 64 ? UINT32_C(0x80000000) : 0) | ((uint32_t)(cond ^ 1) << 12) | rd.n;
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "sxtb") || xc_equal(name, "sxth") || xc_equal(name, "sxtw")) {
        unsigned top_bit = xc_equal(name, "sxtb") ? 7u : xc_equal(name, "sxth") ? 15u : 31u;
        if (!arm_count(ctx, ins, 2)) return 0;
        if (!arm_register(ins->operands[0], 1, &rd) || !arm_register(ins->operands[1], 1, &rn) || rd.sp || rn.sp || rn.bits != 32 || (top_bit == 31 && rd.bits != 64))
            return xc_error(ctx, "sign extension requires a W source and a W or X destination");
        word = (rd.bits == 64 ? UINT32_C(0x93400000) : UINT32_C(0x13000000)) | (top_bit << 10) | (rn.n << 5) | rd.n;
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "lsl") && ins->count == 3 && !arm_register(ins->operands[2], 1, &rm)) {
        if (!arm_register(ins->operands[0], 1, &rd) || !arm_register(ins->operands[1], 1, &rn) || rd.sp || rn.sp || rd.bits != rn.bits)
            return xc_error(ctx, "LSL requires matching W or X registers");
        if (!arm_eval(ctx, ins->operands[2], &value)) return 0;
        if (ctx->final && value >= rd.bits) return xc_error(ctx, "LSL amount exceeds register width");
        /* UBFM with a right rotation and a mask ending at width - shift - 1. */
        const unsigned mask = rd.bits - 1u;
        const unsigned shift = (unsigned)value & mask;
        word = rd.bits == 64 ? UINT32_C(0xd3400000) : UINT32_C(0x53000000);
        return xc_emit(ctx, word | (((0u - shift) & mask) << 16) | ((mask - shift) << 10) | (rn.n << 5) | rd.n, 4);
    }
    if (xc_equal(name, "sbfm") || xc_equal(name, "ubfm") || xc_equal(name, "sbfiz") || xc_equal(name, "ubfiz") || xc_equal(name, "sbfx") || xc_equal(name, "ubfx")) {
        uint64_t first_imm, second_imm;
        unsigned immr, imms, bits;
        int insert = xc_equal(name, "sbfiz") || xc_equal(name, "ubfiz");
        int extract = xc_equal(name, "sbfx") || xc_equal(name, "ubfx");
        int unsigned_form = tolower((unsigned char)name[0]) == 'u';
        if (!arm_count(ctx, ins, 4)) return 0;
        if (!arm_register(ins->operands[0], 1, &rd) || !arm_register(ins->operands[1], 1, &rn) || rd.sp || rn.sp || rd.bits != rn.bits)
            return xc_error(ctx, "bitfield registers must have matching widths");
        if (!arm_eval(ctx, ins->operands[2], &first_imm) || !arm_eval(ctx, ins->operands[3], &second_imm)) return 0;
        bits = rd.bits;
        if (ctx->final && (first_imm >= bits || (insert || extract ? second_imm == 0 || second_imm > bits - first_imm : second_imm >= bits)))
            return xc_error(ctx, "bitfield position or width is out of range");
        if (insert) {
            immr = (unsigned)(-first_imm) & (bits - 1u);
            imms = ((unsigned)second_imm - 1u) & (bits - 1u);
        } else if (extract) {
            immr = (unsigned)first_imm & (bits - 1u);
            imms = ((unsigned)first_imm + (unsigned)second_imm - 1u) & (bits - 1u);
        } else {
            immr = (unsigned)first_imm & (bits - 1u);
            imms = (unsigned)second_imm & (bits - 1u);
        }
        word =
            (unsigned_form ? UINT32_C(0x53000000) : UINT32_C(0x13000000)) | (rd.bits == 64 ? UINT32_C(0x80400000) : 0) | (immr << 16) | (imms << 10) | (rn.n << 5) | rd.n;
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "ccmn") || xc_equal(name, "ccmp")) {
        int cond;
        if (!arm_count(ctx, ins, 4)) return 0;
        if (!arm_register(ins->operands[0], 1, &rn) || rn.sp) return xc_error(ctx, "conditional compare requires a general source register");
        if (!arm_eval(ctx, ins->operands[2], &value)) return 0;
        if (ctx->final && value > 15) return xc_error(ctx, "conditional compare NZCV must fit four bits");
        cond = arm_condition(ins->operands[3]);
        if (cond < 0 || cond > 14) return xc_error(ctx, "invalid conditional compare condition");
        word = (xc_equal(name, "ccmp") ? UINT32_C(0x7a400000) : UINT32_C(0x3a400000)) | (rn.bits == 64 ? UINT32_C(0x80000000) : 0) | ((uint32_t)cond << 12) |
               (rn.n << 5) | ((uint32_t)value & 15u);
        if (arm_register(ins->operands[1], 1, &rm)) {
            if (rm.sp || rm.bits != rn.bits) return xc_error(ctx, "conditional compare register widths must match");
            word |= rm.n << 16;
        } else {
            if (!arm_eval(ctx, ins->operands[1], &value)) return 0;
            if (ctx->final && value > 31) return xc_error(ctx, "conditional compare immediate must fit five bits");
            word |= UINT32_C(0x800) | (((uint32_t)value & 31u) << 16);
        }
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "addg") || xc_equal(name, "subg")) {
        uint64_t offset, tag;
        if (!arm_count(ctx, ins, 4)) return 0;
        if (!arm_register(ins->operands[0], 1, &rd) || !arm_register(ins->operands[1], 1, &rn) || rd.bits != 64 || rn.bits != 64 || rd.zero || rn.zero)
            return xc_error(ctx, "tag arithmetic requires X registers or SP");
        if (!arm_eval(ctx, ins->operands[2], &offset) || !arm_eval(ctx, ins->operands[3], &tag)) return 0;
        if (ctx->final && (offset > 1008 || (offset & 15u) || tag > 15)) return xc_error(ctx, "tag arithmetic offset must be 0..1008 in steps of 16 and tag 0..15");
        word = (xc_equal(name, "addg") ? UINT32_C(0x91800000) : UINT32_C(0xd1800000)) | (((uint32_t)(offset >> 4) & 63u) << 16) | (((uint32_t)tag & 15u) << 10) |
               (rn.n << 5) | rd.n;
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "stg") || xc_equal(name, "ldg")) {
        arm_memory mem;
        unsigned index_mode = 0, encoded_mode;
        int64_t offset;
        if (!arm_indexed_memory_operand(ctx, ins, 1, &mem, &index_mode)) return 0;
        if (!arm_register(ins->operands[0], 1, &rd) || rd.bits != 64 || rd.zero || mem.base.bits != 64 || mem.base.zero || (xc_equal(name, "ldg") && index_mode))
            return xc_error(ctx, "invalid memory-tag load/store registers or writeback");
        offset = (int64_t)mem.offset;
        if (ctx->final && ((offset & 15) || offset < -4096 || offset > 4080)) return xc_error(ctx, "memory-tag offset must fit signed 9 bits in steps of 16");
        encoded_mode = xc_equal(name, "ldg") ? 0 : index_mode == 1 ? 0x400u : index_mode == 3 ? 0xc00u : 0x800u;
        word =
            (xc_equal(name, "ldg") ? UINT32_C(0xd9600000) : UINT32_C(0xd9200000)) | ((((uint32_t)(offset >> 4)) & 511u) << 12) | encoded_mode | (mem.base.n << 5) | rd.n;
        return xc_emit(ctx, word, 4);
    }
    if (xc_equal(name, "ldr") || xc_equal(name, "str") || xc_equal(name, "ldrb") || xc_equal(name, "strb") || xc_equal(name, "ldrh") || xc_equal(name, "strh") ||
        xc_equal(name, "ldur") || xc_equal(name, "stur") || xc_equal(name, "ldrsb") || xc_equal(name, "ldrsh") || xc_equal(name, "ldrsw")) {
        arm_memory mem;
        int load = tolower((unsigned char)name[0]) == 'l';
        int byte = xc_equal(name, "ldrb") || xc_equal(name, "strb") || xc_equal(name, "ldrsb");
        int half = xc_equal(name, "ldrh") || xc_equal(name, "strh") || xc_equal(name, "ldrsh");
        int signed_load = xc_equal(name, "ldrsb") || xc_equal(name, "ldrsh") || xc_equal(name, "ldrsw");
        int unscaled = xc_equal(name, "ldur") || xc_equal(name, "stur");
        unsigned scale, size, opc, index_mode = 0;
        int64_t offset;
        if (!arm_indexed_memory_operand(ctx, ins, 1, &mem, &index_mode)) return 0;
        if (!arm_register(ins->operands[0], 1, &rd) || rd.sp || mem.base.bits != 64 || mem.base.zero || (!signed_load && (byte || half) && rd.bits != 32) ||
            (xc_equal(name, "ldrsw") && rd.bits != 64))
            return xc_error(ctx, "invalid A64 load/store registers");
        if (unscaled && index_mode) return xc_error(ctx, "LDUR/STUR do not support writeback addressing");
        size = byte ? 0 : half ? 1 : rd.bits == 64 ? 3 : 2;
        if (xc_equal(name, "ldrsw")) size = 2;
        opc = signed_load ? (rd.bits == 64 ? 2u : 3u) : load ? 1u : 0u;
        scale = 1u << size;
        offset = (int64_t)mem.offset;
        if (!unscaled && (index_mode || offset < 0 || (mem.offset % scale))) unscaled = 1;
        if (unscaled) {
            if (ctx->final && (offset < -256 || offset > 255)) return xc_error(ctx, "unscaled load/store offset must be within -256..255");
            word = UINT32_C(0x38000000) | (size << 30) | (opc << 22) | (((uint32_t)mem.offset & 511) << 12) | (index_mode << 10);
        } else {
            if (ctx->final && mem.offset / scale > 4095) return xc_error(ctx, "scaled load/store offset is out of range");
            word = UINT32_C(0x39000000) | (size << 30) | (opc << 22) | (((uint32_t)(mem.offset / scale) & 4095) << 10);
        }
        return xc_emit(ctx, word | (mem.base.n << 5) | rd.n, 4);
    }
    if (xc_equal(name, "add") || xc_equal(name, "sub") || xc_equal(name, "adds") || xc_equal(name, "subs") || xc_equal(name, "cmp") || xc_equal(name, "cmn") ||
        xc_equal(name, "and") || xc_equal(name, "ands") || xc_equal(name, "orr") || xc_equal(name, "eor") || xc_equal(name, "tst") || xc_equal(name, "bic") ||
        xc_equal(name, "bics") || xc_equal(name, "orn") || xc_equal(name, "eon")) {
        int test = xc_equal(name, "cmp") || xc_equal(name, "cmn") || xc_equal(name, "tst");
        int logical = xc_equal(name, "and") || xc_equal(name, "ands") || xc_equal(name, "orr") || xc_equal(name, "eor") || xc_equal(name, "tst") ||
                      xc_equal(name, "bic") || xc_equal(name, "bics") || xc_equal(name, "orn") || xc_equal(name, "eon");
        int inverted = xc_equal(name, "bic") || xc_equal(name, "bics") || xc_equal(name, "orn") || xc_equal(name, "eon");
        int sub = xc_equal(name, "sub") || xc_equal(name, "subs") || xc_equal(name, "cmp");
        int flags = test || xc_equal(name, "adds") || xc_equal(name, "subs") || xc_equal(name, "ands") || xc_equal(name, "bics");
        size_t operand = test ? 1 : 2;
        unsigned shift = 0, kind = 0;
        if (ins->count != operand + 1 && ins->count != operand + 2) return xc_error(ctx, "invalid operands for %s", name);
        if (test) {
            if (!arm_register(ins->operands[0], 1, &rn)) return xc_error(ctx, "expected A64 register");
            rd = rn;
            rd.n = 31;
            rd.sp = 0;
            rd.zero = 1;
        } else if (!arm_register(ins->operands[0], 1, &rd) || !arm_register(ins->operands[1], 1, &rn)) return xc_error(ctx, "expected A64 registers");
        if (rd.bits != rn.bits) return xc_error(ctx, "register widths must match");
        if (arm_register(ins->operands[operand], 1, &rm)) {
            if (rd.bits != rm.bits || rd.sp || rn.sp || rm.sp) return xc_error(ctx, "shifted-register form requires equally sized general registers");
            if (ins->count == operand + 2 && !arm_shift(ctx, ins->operands[operand + 1], rd.bits - 1, logical, &kind, &shift)) return 0;
            if (logical) {
                word = (xc_equal(name, "orr") || xc_equal(name, "orn"))   ? UINT32_C(0x2a000000)
                       : (xc_equal(name, "eor") || xc_equal(name, "eon")) ? UINT32_C(0x4a000000)
                       : flags                                            ? UINT32_C(0x6a000000)
                                                                          : UINT32_C(0x0a000000);
                if (inverted) word |= UINT32_C(0x00200000);
            } else word = UINT32_C(0x0b000000) | (sub ? UINT32_C(0x40000000) : 0) | (flags ? UINT32_C(0x20000000) : 0);
            word |= (kind << 22) | (rm.n << 16) | ((shift & 63) << 10);
        } else {
            if (!arm_eval(ctx, ins->operands[operand], &value)) return 0;
            if (logical) {
                int fits;
                if (inverted) return xc_error(ctx, "%s immediate form has no direct encoding", name);
                if (ins->count != operand + 1 || rn.sp || (flags ? rd.sp : rd.zero)) return xc_error(ctx, "invalid SP/zero register in logical immediate operands");
                fits = (rd.bits == 64 || arm_u32(value)) && arm_logical_immediate(value, rd.bits, &imm);
                if (ctx->final && !fits) return xc_error(ctx, "immediate is not an A64 logical bitmask");
                if (!fits) imm = 0;
                word = xc_equal(name, "orr") ? UINT32_C(0x32000000) : xc_equal(name, "eor") ? UINT32_C(0x52000000) : flags ? UINT32_C(0x72000000) : UINT32_C(0x12000000);
                word |= imm;
            } else {
                if (rn.zero || (flags ? rd.sp : rd.zero)) return xc_error(ctx, "invalid SP/zero register in immediate arithmetic");
                if (ins->count == operand + 2) {
                    if (!arm_shift(ctx, ins->operands[operand + 1], 12, 0, &kind, &shift)) return 0;
                    if (kind || (ctx->final && shift != 0 && shift != 12)) return xc_error(ctx, "immediate add/sub only supports lsl #0 or #12");
                } else if (value > 4095 && !(value & 4095) && value / 4096 <= 4095) {
                    value /= 4096;
                    shift = 12;
                }
                if (ctx->final && value > 4095) return xc_error(ctx, "add/sub immediate must fit 12 bits, optionally shifted left by 12");
                word = UINT32_C(0x11000000) | (sub ? UINT32_C(0x40000000) : 0) | (flags ? UINT32_C(0x20000000) : 0) | (shift == 12 ? UINT32_C(0x00400000) : 0) |
                       (((uint32_t)value & 4095) << 10);
            }
        }
        return xc_emit(ctx, word | (rd.bits == 64 ? UINT32_C(0x80000000) : 0) | (rn.n << 5) | rd.n, 4);
    }
    return xc_error(ctx, "unsupported A64 instruction '%s'", name);
}

int xc_encode_arm(xc_context *ctx, const xc_instruction *ins)
{
    char name[40];
    unsigned cond = 14;
    int flags = 0;
    if (ins->direction || ins->address_size || ins->rex) return xc_error(ctx, "x86 encoding modifiers are not valid for ARM");
    if (ctx->final && (ctx->pc & (ctx->mode == CDISASM_ARM_MODE_T32 ? 1u : 3u))) return xc_error(ctx, "ARM instruction address is misaligned");
    if (ctx->mode != CDISASM_ARM_MODE_T32 && ins->width == 1) return xc_error(ctx, "A32/A64 instructions have a fixed 32-bit encoding; short/.n is unavailable");
    if (ctx->mode == CDISASM_ARM_MODE_A64) return arm_a64(ctx, ins);
    if (!arm_mnemonic(ctx, ins, name, sizeof(name), &cond, &flags)) return 0;
    if (ctx->mode == CDISASM_ARM_MODE_A32) return arm_a32(ctx, ins, name, cond, flags);
    if (ctx->mode == CDISASM_ARM_MODE_T32) return arm_thumb(ctx, ins, name, cond, flags);
    return xc_error(ctx, "unsupported ARM execution mode");
}
