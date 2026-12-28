/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* Direct x86 opcode construction; no external assembler or object format. */
#include "xxasm_internal.h"
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct xr {
    int number, bits;
    bool high, rex_byte;
} xr;

typedef struct xo {
    int kind; /* 1 register, 2 memory, 3 immediate. */
    int bits;
    xr reg, base, index;
    int address, scale;
    bool rip, target, unknown, absolute_literal;
    uint64_t value;
} xo;

typedef struct xm {
    uint8_t modrm, sib;
    bool has_sib, rex_b, rex_x;
    unsigned displacement;
    uint64_t value;
    int address;
    bool relative_target;
} xm;

static bool xlong(const xc_context *ctx, const xc_instruction *ins);

static bool xsigned(uint64_t value, unsigned bits)
{
    uint64_t limit;
    if (bits == 64) return true;
    limit = UINT64_C(1) << (bits - 1);
    return value < limit || value >= UINT64_MAX - limit + 1;
}

/* Assemblers commonly accept a hexadecimal imm32 as a raw bit pattern for
 * 64-bit arithmetic. The CPU sign-extends it; a decimal positive value is
 * still range-checked as a mathematical integer. */
static bool xhex_imm32_pattern(const char *source, uint64_t value)
{
    const char *p = source;
    if (value > UINT32_MAX) return false;
    while (isspace((unsigned char)*p)) ++p;
    if (*p == '+') ++p;
    if (p[0] != '0' || (p[1] != 'x' && p[1] != 'X')) return false;
    p += 2;
    while (*p == '_') ++p;
    if (!isxdigit((unsigned char)*p)) return false;
    while (isxdigit((unsigned char)*p) || *p == '_') ++p;
    while (isspace((unsigned char)*p)) ++p;
    return *p == '\0';
}

static bool xbits(uint64_t value, unsigned bits)
{
    if (bits == 64) return true;
    return value <= ((UINT64_C(1) << bits) - 1) || xsigned(value, bits);
}

static int xrange(xc_context *ctx, uint64_t value, unsigned bits, bool sign, bool unknown, const char *what)
{
    if (ctx->final && !unknown && !(sign ? xsigned(value, bits) : xbits(value, bits)))
        return xc_error(ctx, "%s does not fit %s%u bits", what, sign ? "signed " : "", bits);
    return 1;
}

static int xeval(xc_context *ctx, const char *text, uint64_t *value, bool *unknown)
{
    bool previous = ctx->unresolved;
    int ok;
    ctx->unresolved = false;
    ok = xc_eval(ctx, text, value);
    *unknown = ctx->unresolved;
    ctx->unresolved = previous || *unknown;
    return ok;
}

static bool xregister(const char *name, xr *reg)
{
    static const char *const r8[] = {"al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"};
    static const char *const r16[] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
    static const char *const r32[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
    static const char *const r64[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi"};
    static const char *const rb[] = {"spl", "bpl", "sil", "dil"};
    char extended[12];
    int n;
    memset(reg, 0, sizeof(*reg));
    reg->number = -1;
    for (n = 0; n != 8; ++n) {
        if (xc_equal(name, r8[n])) {
            reg->bits = 8;
            reg->high = n >= 4;
        } else if (xc_equal(name, r16[n])) reg->bits = 16;
        else if (xc_equal(name, r32[n])) reg->bits = 32;
        else if (xc_equal(name, r64[n])) reg->bits = 64;
        else continue;
        reg->number = n;
        return true;
    }
    for (n = 0; n != 4; ++n) {
        if (xc_equal(name, rb[n])) {
            reg->number = n + 4;
            reg->bits = 8;
            reg->rex_byte = true;
            return true;
        }
    }
    for (n = 8; n != 16; ++n) {
        (void)snprintf(extended, sizeof(extended), "r%d", n);
        if (xc_equal(name, extended)) reg->bits = 64;
        else {
            (void)snprintf(extended, sizeof(extended), "r%dd", n);
            if (xc_equal(name, extended)) reg->bits = 32;
            else {
                (void)snprintf(extended, sizeof(extended), "r%dw", n);
                if (xc_equal(name, extended)) reg->bits = 16;
                else {
                    (void)snprintf(extended, sizeof(extended), "r%db", n);
                    if (xc_equal(name, extended)) reg->bits = 8;
                    else continue;
                }
            }
        }
        reg->number = n;
        reg->rex_byte = reg->bits == 8;
        return true;
    }
    return false;
}

static int xcheck_reg(xc_context *ctx, const xr *reg)
{
    if (ctx->mode != 64 && (reg->bits == 64 || reg->number >= 8 || reg->rex_byte)) return xc_error(ctx, "register requires x86-64 processor mode");
    return 1;
}

static int xmemory(xc_context *ctx, const xc_instruction *ins, char *body, xo *op)
{
    char *p = body, *term;
    char *literal_end;
    int sign = 1;
    (void)strtoull(body, &literal_end, 0);
    op->absolute_literal = literal_end != body && !*literal_end;
    op->scale = 1;
    op->base.number = op->index.number = -1;
    if (tolower((unsigned char)p[0]) == 'r' && tolower((unsigned char)p[1]) == 'e' && tolower((unsigned char)p[2]) == 'l' && isspace((unsigned char)p[3])) {
        op->rip = op->target = true;
        if (!xeval(ctx, xc_trim(p + 4), &op->value, &op->unknown)) return 0;
        op->address = 64;
        if (ins->address_size && ins->address_size != 64) return xc_error(ctx, "RIP-relative memory requires 64-bit address size");
        return ctx->mode == 64 ? 1 : xc_error(ctx, "RIP-relative addressing requires x86-64 mode");
    }
    while (*p) {
        int nesting = 0;
        char separator;
        char *star;
        char quote = 0;
        xr reg;
        p = xc_trim(p);
        if (*p == '+' || *p == '-') {
            sign = *p == '-' ? -1 : 1;
            ++p;
        }
        term = p;
        while (*p) {
            if (quote) {
                if (*p == '\\' && p[1]) ++p;
                else if (*p == quote) quote = 0;
                ++p;
                continue;
            }
            if (*p == '\'' || *p == '"') {
                quote = *p++;
                continue;
            }
            if (*p == '(') ++nesting;
            else if (*p == ')') --nesting;
            if (!nesting && (*p == '+' || *p == '-')) break;
            ++p;
        }
        separator = *p;
        if (*p) *p++ = '\0';
        term = xc_trim(term);
        if (!*term) return xc_error(ctx, "empty memory address term");
        star = strchr(term, '*');
        if (star) {
            uint64_t scale;
            bool unknown;
            char scaled[512];
            char *lhs, *rhs;
            memcpy(scaled, term, strlen(term) + 1);
            star = strchr(scaled, '*');
            *star = '\0';
            lhs = xc_trim(scaled);
            rhs = xc_trim(star + 1);
            if (!xregister(lhs, &reg)) {
                if (!xregister(rhs, &reg)) {
                    /* Multiplication also belongs to ordinary displacement
                     * expressions, including parenthesized label arithmetic. */
                    uint64_t value;
                    bool displacement_unknown;
                    if (!xeval(ctx, term, &value, &displacement_unknown)) return 0;
                    op->value += sign < 0 ? UINT64_C(0) - value : value;
                    op->unknown = op->unknown || displacement_unknown;
                    sign = separator == '-' ? -1 : 1;
                    continue;
                }
                rhs = lhs;
            }
            if (sign < 0 || op->index.number >= 0 || op->rip) return xc_error(ctx, "invalid or repeated memory index register");
            if (!xeval(ctx, rhs, &scale, &unknown)) return 0;
            if (unknown || (scale != 1 && scale != 2 && scale != 4 && scale != 8)) return xc_error(ctx, "memory scale must be 1, 2, 4 or 8");
            op->index = reg;
            op->scale = (int)scale;
        } else if (xregister(term, &reg)) {
            if (sign < 0 || op->rip) return xc_error(ctx, "invalid negative memory base/index");
            if (op->base.number < 0) op->base = reg;
            else if (op->index.number < 0) op->index = reg;
            else return xc_error(ctx, "memory operand has too many registers");
        } else if (xc_equal(term, "rip")) {
            if (ctx->mode != 64 || sign < 0 || op->base.number >= 0 || op->index.number >= 0) return xc_error(ctx, "invalid RIP-relative memory operand");
            op->rip = true;
        } else {
            uint64_t value;
            bool unknown;
            if (!xeval(ctx, term, &value, &unknown)) return 0;
            op->value += sign < 0 ? UINT64_C(0) - value : value;
            op->unknown = op->unknown || unknown;
        }
        sign = separator == '-' ? -1 : 1;
    }
    if (op->base.number >= 0 && !xcheck_reg(ctx, &op->base)) return 0;
    if (op->index.number >= 0 && !xcheck_reg(ctx, &op->index)) return 0;
    if (op->base.number >= 0) op->address = op->base.bits;
    if (op->index.number >= 0) {
        if (op->address && op->address != op->index.bits) return xc_error(ctx, "memory base and index widths differ");
        op->address = op->index.bits;
    }
    if (op->rip) op->address = 64;
    if (!op->address) op->address = ins->address_size ? ins->address_size : (int)ctx->mode;
    if (ins->address_size && op->address != ins->address_size) return xc_error(ctx, "address-size prefix disagrees with memory registers");
    if ((ctx->mode == 64 && op->address != 32 && op->address != 64) || (ctx->mode != 64 && op->address != 16 && op->address != 32))
        return xc_error(ctx, "invalid memory address width for processor mode");
    return 1;
}

static int xoperand(xc_context *ctx, const xc_instruction *ins, const char *source, xo *op)
{
    char copy[512], *p, *end;
    static const char *const sizes[] = {"byte", "word", "dword", "qword"};
    static const int widths[] = {8, 16, 32, 64};
    size_t n;
    memset(op, 0, sizeof(*op));
    op->reg.number = op->base.number = op->index.number = -1;
    if (strlen(source) >= sizeof(copy)) return xc_error(ctx, "operand is too long");
    memcpy(copy, source, strlen(source) + 1);
    p = xc_trim(copy);
    for (n = 0; n < sizeof(sizes) / sizeof(sizes[0]); ++n) {
        size_t length = strlen(sizes[n]), k;
        for (k = 0; k < length && p[k] && tolower((unsigned char)p[k]) == sizes[n][k]; ++k) {
        }
        if (k == length && (isspace((unsigned char)p[k]) || p[k] == '[')) {
            op->bits = widths[n];
            p = xc_trim(p + length);
            if ((p[0] == 'p' || p[0] == 'P') && (p[1] == 't' || p[1] == 'T') && (p[2] == 'r' || p[2] == 'R') && (isspace((unsigned char)p[3]) || p[3] == '['))
                p = xc_trim(p + 3);
            break;
        }
    }
    if (*p == '[') {
        end = strrchr(p, ']');
        if (!end || *xc_trim(end + 1)) return xc_error(ctx, "malformed memory operand");
        *end = '\0';
        op->kind = 2;
        return xmemory(ctx, ins, xc_trim(p + 1), op);
    }
    if (xregister(p, &op->reg)) {
        if (op->bits && op->bits != op->reg.bits) return xc_error(ctx, "register size qualifier disagrees");
        op->kind = 1;
        op->bits = op->reg.bits;
        return xcheck_reg(ctx, &op->reg);
    }
    op->kind = 3;
    return xeval(ctx, p, &op->value, &op->unknown);
}

static int xmodrm(xc_context *ctx, const xc_instruction *ins, const xo *op, int field, xm *m)
{
    int base, index, mod, rm;
    memset(m, 0, sizeof(*m));
    m->address = ins->address_size ? ins->address_size : (int)ctx->mode;
    if (op->kind == 1) {
        m->modrm = (uint8_t)(0xc0 | ((field & 7) << 3) | (op->reg.number & 7));
        m->rex_b = op->reg.number >= 8;
        return 1;
    }
    if (op->kind != 2) return xc_error(ctx, "expected register or memory operand");
    m->address = op->address;
    m->value = op->value;
    base = op->base.number;
    index = op->index.number;
#if XXASM_USE_EXTRA_OPCODES
    /* An absolute long-mode ModRM address is a sign-extended disp32.
     * Reject a known wider address during layout so MOV can select moffs64
     * before the final emission pass. Unresolved labels still relax. */
    if (m->address == 64 && !op->rip && base < 0 && index < 0 && !op->unknown && !xsigned(op->value, 32))
        return xc_error(ctx, "absolute memory address does not fit a signed 32-bit displacement");
#endif
    if (m->address == 16) {
        if (op->scale != 1) return xc_error(ctx, "16-bit addresses cannot use scaled indexes");
        if (base < 0 && index < 0) {
            rm = 6;
            mod = 0;
            m->displacement = 2;
        } else {
            if (base < 0) {
                base = index;
                index = -1;
            }
            if (index < 0) {
                if (base == 6) rm = 4;
                else if (base == 7) rm = 5;
                else if (base == 5) rm = 6;
                else if (base == 3) rm = 7;
                else return xc_error(ctx, "16-bit address requires bx, bp, si or di");
            } else {
                if ((base == 6 || base == 7) && (index == 3 || index == 5)) {
                    int temp = base;
                    base = index;
                    index = temp;
                }
                if ((base != 3 && base != 5) || (index != 6 && index != 7)) return xc_error(ctx, "invalid 16-bit base/index combination");
                rm = (base == 5 ? 2 : 0) + (index == 7 ? 1 : 0);
            }
            if (!op->value && !op->unknown && rm != 6 && !xlong(ctx, ins)) mod = 0;
            else if (ins->width == 1 || (!xlong(ctx, ins) && (op->unknown || xsigned(op->value, 8)))) {
                mod = 1;
                m->displacement = 1;
            } else {
                mod = 2;
                m->displacement = 2;
            }
        }
        if (!xrange(ctx, op->value, m->displacement == 1 ? 8 : 16, m->displacement == 1, op->unknown, "memory displacement")) return 0;
        m->modrm = (uint8_t)((mod << 6) | ((field & 7) << 3) | rm);
        return 1;
    }
    if (op->rip) {
        m->modrm = (uint8_t)(((field & 7) << 3) | 5);
        m->displacement = 4;
        m->relative_target = op->target;
        return op->target || xrange(ctx, op->value, 32, true, op->unknown, "RIP displacement");
    }
    /* In an unscaled sum, either register may serve as the base. */
    if (index == 4 && op->scale == 1 && base >= 0 && base != 4) {
        int temp = base;
        base = index;
        index = temp;
    }
    if (index == 4) return xc_error(ctx, "esp/rsp cannot be a memory index register");
    m->rex_b = base >= 8;
    m->rex_x = index >= 8;
    if (base < 0) {
        mod = 0;
        m->displacement = 4;
    } else if (!op->value && !op->unknown && (base & 7) != 5 && !xlong(ctx, ins)) mod = 0;
    else if (ins->width == 1 || (!xlong(ctx, ins) && (op->unknown || xsigned(op->value, 8)))) {
        mod = 1;
        m->displacement = 1;
    } else {
        mod = 2;
        m->displacement = 4;
    }
    /* Mod=00,rm=101 is IP-relative in long mode even with address-size 32.
     * The no-base SIB spelling retains an absolute disp32 address. */
    m->has_sib = index >= 0 || (base >= 0 && (base & 7) == 4) || (base < 0 && ctx->mode == 64);
    rm = m->has_sib ? 4 : (base < 0 ? 5 : base & 7);
    m->modrm = (uint8_t)((mod << 6) | ((field & 7) << 3) | rm);
    if (m->has_sib) {
        int scale_bits = op->scale == 8 ? 3 : op->scale == 4 ? 2 : op->scale == 2 ? 1 : 0;
        m->sib = (uint8_t)((scale_bits << 6) | ((index < 0 ? 4 : index & 7) << 3) | (base < 0 ? 5 : base & 7));
    }
    if (m->displacement && !xrange(ctx, op->value, m->displacement * 8, m->displacement == 1 || m->address == 64, op->unknown, "memory displacement")) return 0;
    return 1;
}

static int xprefix(xc_context *ctx, const xc_instruction *ins, int bits, bool rex_w, int field, const xr *field_reg, const xo *rm, const xm *m)
{
    unsigned rex = 0;
    int address = m ? m->address : (ins->address_size ? ins->address_size : (int)ctx->mode);
    bool high = (field_reg && field_reg->high) || (rm && rm->kind == 1 && rm->reg.high);
    bool byte_rex = (field_reg && field_reg->rex_byte) || (rm && rm->kind == 1 && rm->reg.rex_byte);
    if (bits == 64 && ctx->mode != 64) return xc_error(ctx, "64-bit operand requires x86-64 mode");
    if ((ctx->mode == 64 && address != 32 && address != 64) || (ctx->mode != 64 && address != 16 && address != 32))
        return xc_error(ctx, "invalid address-size prefix for processor mode");
    /* Keep the established 16-bit ordering. In 32/64-bit mode place the
     * address override before the operand override, as the catalog does. */
    if (ctx->mode != 16 && address != (int)ctx->mode)
        if (!xc_emit(ctx, 0x67, 1)) return 0;
    if ((bits == 16 && ctx->mode != 16) || (bits == 32 && ctx->mode == 16))
        if (!xc_emit(ctx, 0x66, 1)) return 0;
    if (ctx->mode == 16 && address != (int)ctx->mode)
        if (!xc_emit(ctx, 0x67, 1)) return 0;
    if (rex_w) rex |= 8;
    if (field >= 8) rex |= 4;
    if (m && m->rex_x) rex |= 2;
    if (m && m->rex_b) rex |= 1;
    if (rex || byte_rex || ins->rex) {
        if (ctx->mode != 64) return xc_error(ctx, "REX prefix requires x86-64 mode");
        if (high) return xc_error(ctx, "high-byte registers ah/ch/dh/bh cannot be encoded with a REX prefix");
        if (!xc_emit(ctx, 0x40 | rex, 1)) return 0;
    }
    return 1;
}

static int xtail(xc_context *ctx, const xo *op, const xm *m, unsigned trailing)
{
    uint64_t value = m->value;
    if (!xc_emit(ctx, m->modrm, 1)) return 0;
    if (m->has_sib && !xc_emit(ctx, m->sib, 1)) return 0;
    if (m->relative_target) {
        value -= ctx->pc + ctx->size + m->displacement + trailing;
        if (!xrange(ctx, value, 32, true, op->unknown, "RIP-relative address")) return 0;
    }
    return !m->displacement || xc_emit(ctx, value, m->displacement);
}

static int xrm(xc_context *ctx, const xc_instruction *ins, unsigned opcode, unsigned opcode_bytes, int bits, bool rex_w, int field, const xr *field_reg, const xo *rm,
               unsigned trailing)
{
    xm m;
    if (!xmodrm(ctx, ins, rm, field, &m)) return 0;
    if (!xprefix(ctx, ins, bits, rex_w, field, field_reg, rm, &m)) return 0;
    return xc_emit(ctx, opcode, opcode_bytes) && xtail(ctx, rm, &m, trailing);
}

static int xmatch(xc_context *ctx, xo *a, xo *b)
{
    if (!a->bits) a->bits = b->bits;
    if (!b->bits && b->kind != 3) b->bits = a->bits;
    if (!a->bits) return xc_error(ctx, "memory operand needs byte/word/dword/qword size");
    if (b->kind != 3 && a->bits != b->bits) return xc_error(ctx, "operand sizes differ");
    if (b->kind == 3 && b->bits && b->bits != a->bits) return xc_error(ctx, "immediate size qualifier differs from destination");
    return 1;
}

static bool xlong(const xc_context *ctx, const xc_instruction *ins)
{
    return ins->width == 2 || (ins->width == 0 && ctx->encoding == XXASM_ENCODING_LONGEST);
}

static int xmov(xc_context *ctx, const xc_instruction *ins, xo *a, xo *b)
{
    int bits;
    if (a->kind == 3 || (a->kind == 2 && b->kind == 2)) return xc_error(ctx, "invalid mov operands");
    if (!xmatch(ctx, a, b)) return 0;
    bits = a->bits;
    if (b->kind != 3) {
        const xo *memory = a->kind == 2 ? a : b->kind == 2 ? b : NULL;
        const xo *accumulator = a->kind == 1 ? a : b->kind == 1 ? b : NULL;
        if (a->kind == 1 && memory && memory->absolute_literal && accumulator && accumulator->reg.number == 0 && memory->base.number < 0 && memory->index.number < 0 &&
            !memory->rip && !ins->direction && !ins->width) {
            xm m;
            memset(&m, 0, sizeof(m));
            m.address = memory->address;
            if (!xrange(ctx, memory->value, (unsigned)m.address, false, memory->unknown, "absolute memory address")) return 0;
            if (!xprefix(ctx, ins, bits, bits == 64, 0, &accumulator->reg, memory, &m)) return 0;
            return xc_emit(ctx, a->kind == 1 ? bits == 8 ? 0xa0 : 0xa1 : bits == 8 ? 0xa2 : 0xa3, 1) && xc_emit(ctx, memory->value, (unsigned)m.address / 8);
        }
        if (a->kind == 1 && b->kind == 1 && ins->direction == 1) return xrm(ctx, ins, bits == 8 ? 0x8a : 0x8b, 1, bits, bits == 64, a->reg.number, &a->reg, b, 0);
        if (b->kind == 1) {
            if (ins->direction == 1 && a->kind == 2) return xc_error(ctx, "{load} requires a register destination");
            return xrm(ctx, ins, bits == 8 ? 0x88 : 0x89, 1, bits, bits == 64, b->reg.number, &b->reg, a, 0);
        }
        if (ins->direction == 2) return xc_error(ctx, "{store} requires a register source");
        return xrm(ctx, ins, bits == 8 ? 0x8a : 0x8b, 1, bits, bits == 64, a->reg.number, &a->reg, b, 0);
    }
    if (ins->direction) return xc_error(ctx, "direction selector requires register/memory mov");
    if (a->kind == 1 && ((bits != 64 && !xlong(ctx, ins)) || (bits == 64 && ins->width != 1 && (xlong(ctx, ins) || (!b->unknown && !xsigned(b->value, 32)))))) {
        xm m;
        if (!xrange(ctx, b->value, (unsigned)bits, false, b->unknown, "mov immediate")) return 0;
        memset(&m, 0, sizeof(m));
        m.address = ins->address_size ? ins->address_size : (int)ctx->mode;
        m.rex_b = a->reg.number >= 8;
        if (!xprefix(ctx, ins, bits, bits == 64, 0, NULL, a, &m)) return 0;
        return xc_emit(ctx, (bits == 8 ? 0xb0 : 0xb8) + (a->reg.number & 7), 1) && xc_emit(ctx, b->value, (unsigned)bits / 8);
    }
    {
        unsigned bytes = bits == 64 ? 4 : (unsigned)bits / 8;
        if (!xrange(ctx, b->value, bytes * 8, bits == 64, b->unknown, "mov immediate")) return 0;
        return xrm(ctx, ins, bits == 8 ? 0xc6 : 0xc7, 1, bits, bits == 64, 0, NULL, a, bytes) && xc_emit(ctx, b->value, bytes);
    }
}

static int xbinary(xc_context *ctx, const xc_instruction *ins, xo *a, xo *b, int group)
{
    int bits;
    unsigned bytes, opcode;
    bool short_imm;
    if (a->kind == 3 || (a->kind == 2 && b->kind == 2)) return xc_error(ctx, "invalid arithmetic operands");
    if (!xmatch(ctx, a, b)) return 0;
    bits = a->bits;
    if (b->kind != 3) {
        if (b->kind == 1 && !(a->kind == 1 && ins->direction == 1)) {
            if (ins->direction == 1) return xc_error(ctx, "{load} requires register destination");
            opcode = (unsigned)(group * 8 + (bits == 8 ? 0 : 1));
            return xrm(ctx, ins, opcode, 1, bits, bits == 64, b->reg.number, &b->reg, a, 0);
        }
        if (ins->direction == 2) return xc_error(ctx, "{store} requires register source");
        opcode = (unsigned)(group * 8 + (bits == 8 ? 2 : 3));
        return xrm(ctx, ins, opcode, 1, bits, bits == 64, a->reg.number, &a->reg, b, 0);
    }
    if (ins->direction) return xc_error(ctx, "direction selector requires two non-immediate operands");
    short_imm = bits != 8 && (ins->width == 1 || (!xlong(ctx, ins) && (b->unknown || xsigned(b->value, 8))));
    bytes = short_imm || bits == 8 ? 1 : bits == 16 ? 2 : 4;
    if (!(bits == 64 && bytes == 4 && !b->unknown && xhex_imm32_pattern(ins->operands[1], b->value)) &&
        !xrange(ctx, b->value, bytes * 8, short_imm || bits == 64, b->unknown, "arithmetic immediate"))
        return 0;
    /* Accumulator opcodes save the ModR/M byte, without changing width. */
    if (!short_imm && !xlong(ctx, ins) && a->kind == 1 && a->reg.number == 0) {
        if (!xprefix(ctx, ins, bits, bits == 64, 0, &a->reg, NULL, NULL)) return 0;
        return xc_emit(ctx, (unsigned)(group * 8 + (bits == 8 ? 4 : 5)), 1) && xc_emit(ctx, b->value, bytes);
    }
    return xrm(ctx, ins, bits == 8 ? 0x80 : short_imm ? 0x83 : 0x81, 1, bits, bits == 64, group, NULL, a, bytes) && xc_emit(ctx, b->value, bytes);
}

static int xcondition(const char *name)
{
    static const char *const names[16][4] = {{"o", NULL, NULL, NULL},  {"no", NULL, NULL, NULL}, {"b", "c", "nae", NULL},  {"ae", "nb", "nc", NULL},
                                             {"e", "z", NULL, NULL},   {"ne", "nz", NULL, NULL}, {"be", "na", NULL, NULL}, {"a", "nbe", NULL, NULL},
                                             {"s", NULL, NULL, NULL},  {"ns", NULL, NULL, NULL}, {"p", "pe", NULL, NULL},  {"np", "po", NULL, NULL},
                                             {"l", "nge", NULL, NULL}, {"ge", "nl", NULL, NULL}, {"le", "ng", NULL, NULL}, {"g", "nle", NULL, NULL}};
    int n, k;
    for (n = 0; n != 16; ++n)
        for (k = 0; k != 4 && names[n][k]; ++k)
            if (xc_equal(name, names[n][k])) return n;
    return -1;
}

static uint64_t xbranch_relative(const xc_context *ctx, uint64_t target, unsigned length)
{
    uint64_t relative = target - (ctx->pc + length);
    if (ctx->mode != 64) {
        uint64_t mask = (UINT64_C(1) << ctx->mode) - 1;
        relative &= mask;
        if (relative & (UINT64_C(1) << (ctx->mode - 1))) relative |= ~mask;
    }
    return relative;
}

static int xbranch(xc_context *ctx, const xc_instruction *ins, xo *op, int condition, bool call)
{
    uint64_t relative;
    unsigned bytes = ctx->mode == 16 ? 2 : 4, length;
    bool short_form;
    if (op->kind != 3) {
        int bits = op->bits ? op->bits : (int)ctx->mode;
        if (condition >= 0) return xc_error(ctx, "conditional branches require a label or address");
        if (ins->width == 1) return xc_error(ctx, "indirect branches have no short encoding");
        if ((ctx->mode == 64 && bits != 64) || (ctx->mode != 64 && bits != 16 && bits != 32)) return xc_error(ctx, "invalid indirect branch operand width");
        return xrm(ctx, ins, 0xff, 1, ctx->mode == 64 ? 0 : bits, false, call ? 2 : 4, NULL, op, 0);
    }
    if (ins->rex || ins->address_size || ins->direction) return xc_error(ctx, "relative branches do not accept encoding prefix selectors");
    if (call && ins->width == 1) return xc_error(ctx, "call has no short relative encoding");
    relative = xbranch_relative(ctx, op->value, 2);
    short_form = !call && (ins->width == 1 || (!xlong(ctx, ins) && (op->unknown || xsigned(relative, 8))));
    if (short_form) {
        if (!xrange(ctx, relative, 8, true, op->unknown, "short branch displacement")) return 0;
        return xc_emit(ctx, condition >= 0 ? (unsigned)(0x70 + condition) : 0xeb, 1) && xc_emit(ctx, relative, 1);
    }
    /* In 16-bit mode the unqualified near Jcc spelling uses rel32. An
     * explicit .long keeps the requested operand-sized near branch. */
    if (ctx->mode == 16 && condition >= 0 && !ins->width && ctx->encoding != XXASM_ENCODING_LONGEST) bytes = 4;
    length = bytes + (condition >= 0 ? 2U : 1U);
    if (bytes == 4 && ctx->mode == 16) {
        ++length;
        relative = op->value - (ctx->pc + length);
    } else relative = xbranch_relative(ctx, op->value, length);
    if (!xrange(ctx, relative, bytes * 8, true, op->unknown, "branch displacement")) return 0;
    return (bytes != 4 || ctx->mode != 16 || xc_emit(ctx, 0x66, 1)) &&
           xc_emit(ctx,
                   condition >= 0 ? (unsigned)(0x800f | (condition << 8))
                   : call         ? 0xe8
                                  : 0xe9,
                   condition >= 0 ? 2 : 1) &&
           xc_emit(ctx, relative, bytes);
}

static int xstack(xc_context *ctx, const xc_instruction *ins, xo *op, bool pop)
{
    int bits = op->bits ? op->bits : (int)ctx->mode;
    if (ins->direction) return xc_error(ctx, "stack instructions do not accept direction selectors");
    if (op->kind == 3) {
        bool short_form;
        unsigned bytes;
        if (pop) return xc_error(ctx, "pop cannot use an immediate");
        if (bits == 8) bits = (int)ctx->mode;
        if ((ctx->mode == 64 && bits != 16 && bits != 64) || (ctx->mode != 64 && bits != 16 && bits != 32)) return xc_error(ctx, "invalid push immediate size");
        short_form = op->bits == 8 || ins->width == 1 || (!xlong(ctx, ins) && (op->unknown || xsigned(op->value, 8)));
        bytes = short_form ? 1 : bits == 16 ? 2 : 4;
        if (!xrange(ctx, op->value, bytes * 8, short_form || bits == 64, op->unknown, "push immediate")) return 0;
        if (!xprefix(ctx, ins, bits == 64 ? 0 : bits, false, 0, NULL, NULL, NULL)) return 0;
        return xc_emit(ctx, short_form ? 0x6a : 0x68, 1) && xc_emit(ctx, op->value, bytes);
    }
    if ((ctx->mode == 64 && bits != 16 && bits != 64) || (ctx->mode != 64 && bits != 16 && bits != 32)) return xc_error(ctx, "invalid push/pop operand size");
    if (op->kind == 1 && !xlong(ctx, ins)) {
        xm m;
        memset(&m, 0, sizeof(m));
        m.address = ins->address_size ? ins->address_size : (int)ctx->mode;
        m.rex_b = op->reg.number >= 8;
        return xprefix(ctx, ins, bits == 64 ? 0 : bits, false, 0, NULL, op, &m) && xc_emit(ctx, (pop ? 0x58 : 0x50) + (op->reg.number & 7), 1);
    }
    return xrm(ctx, ins, pop ? 0x8f : 0xff, 1, bits == 64 ? 0 : bits, false, pop ? 0 : 6, NULL, op, 0);
}

static int xunary(xc_context *ctx, const xc_instruction *ins, xo *op, int group)
{
    int bits = op->bits;
    if (op->kind == 3 || !bits) return xc_error(ctx, "unary instruction needs a sized register or memory operand");
    if (group < 2 && op->kind == 1 && bits != 8 && ctx->mode != 64 && !xlong(ctx, ins))
        return xprefix(ctx, ins, bits, false, 0, NULL, op, NULL) && xc_emit(ctx, (group == 0 ? 0x40 : 0x48) + op->reg.number, 1);
    return xrm(ctx, ins, group < 2 ? (bits == 8 ? 0xfe : 0xff) : (bits == 8 ? 0xf6 : 0xf7), 1, bits, bits == 64, group, NULL, op, 0);
}

static int xtest(xc_context *ctx, const xc_instruction *ins, xo *a, xo *b)
{
    int bits;
    unsigned bytes;
    if (a->kind == 3 || (a->kind == 2 && b->kind == 2)) return xc_error(ctx, "invalid test operands");
    if (!xmatch(ctx, a, b)) return 0;
    bits = a->bits;
    if (b->kind == 3) {
        bytes = bits == 64 ? 4 : (unsigned)bits / 8;
        if (!xrange(ctx, b->value, bytes * 8, bits == 64, b->unknown, "test immediate")) return 0;
        if (a->kind == 1 && a->reg.number == 0 && !xlong(ctx, ins))
            return xprefix(ctx, ins, bits, bits == 64, 0, &a->reg, NULL, NULL) && xc_emit(ctx, bits == 8 ? 0xa8 : 0xa9, 1) && xc_emit(ctx, b->value, bytes);
        return xrm(ctx, ins, bits == 8 ? 0xf6 : 0xf7, 1, bits, bits == 64, 0, NULL, a, bytes) && xc_emit(ctx, b->value, bytes);
    }
    if (b->kind == 1) return xrm(ctx, ins, bits == 8 ? 0x84 : 0x85, 1, bits, bits == 64, b->reg.number, &b->reg, a, 0);
    return xrm(ctx, ins, bits == 8 ? 0x84 : 0x85, 1, bits, bits == 64, a->reg.number, &a->reg, b, 0);
}

static int xxchg(xc_context *ctx, const xc_instruction *ins, xo *a, xo *b)
{
    int bits;
    if (a->kind == 3 || b->kind == 3 || (a->kind == 2 && b->kind == 2)) return xc_error(ctx, "invalid xchg operands");
    if (!xmatch(ctx, a, b)) return 0;
    bits = a->bits;
    if (a->kind == 1 && b->kind == 1 && bits != 8 && !xlong(ctx, ins) && (a->reg.number == 0 || b->reg.number == 0)) {
        const xo *other = a->reg.number == 0 ? b : a;
        xm m;
        /* 90 is NOP in long mode, so xchg eax,eax must use 87 C0 there. */
        if (!(ctx->mode == 64 && bits == 32 && other->reg.number == 0)) {
            memset(&m, 0, sizeof(m));
            m.address = ins->address_size ? ins->address_size : (int)ctx->mode;
            m.rex_b = other->reg.number >= 8;
            return xprefix(ctx, ins, bits, bits == 64, 0, NULL, other, &m) && xc_emit(ctx, 0x90 + (other->reg.number & 7), 1);
        }
    }
    if (b->kind == 1) return xrm(ctx, ins, bits == 8 ? 0x86 : 0x87, 1, bits, bits == 64, b->reg.number, &b->reg, a, 0);
    return xrm(ctx, ins, bits == 8 ? 0x86 : 0x87, 1, bits, bits == 64, a->reg.number, &a->reg, b, 0);
}

static int xshift(xc_context *ctx, const xc_instruction *ins, xo *a, xo *b, int group)
{
    unsigned opcode;
    bool immediate;
    if (a->kind == 3 || !a->bits) return xc_error(ctx, "shift needs a sized register or memory operand");
    immediate = b->kind == 3;
    if (!immediate && !(b->kind == 1 && b->reg.bits == 8 && b->reg.number == 1)) return xc_error(ctx, "shift count must be cl or an immediate");
    if (immediate && !xrange(ctx, b->value, 8, false, b->unknown, "shift count")) return 0;
    if (!immediate) opcode = a->bits == 8 ? 0xd2 : 0xd3;
    else if (b->value == 1 && !b->unknown && !xlong(ctx, ins)) opcode = a->bits == 8 ? 0xd0 : 0xd1;
    else opcode = a->bits == 8 ? 0xc0 : 0xc1;
    return xrm(ctx, ins, opcode, 1, a->bits, a->bits == 64, group, NULL, a, immediate && opcode < 0xc2 ? 1 : 0) &&
           (!(immediate && opcode < 0xc2) || xc_emit(ctx, b->value, 1));
}

static int ximul(xc_context *ctx, const xc_instruction *ins, xo *a, xo *b, xo *c, size_t count)
{
    bool short_form;
    unsigned bytes;
    if (count == 1) return xunary(ctx, ins, a, 5);
    if (a->kind != 1 || a->bits == 8) return xc_error(ctx, "imul destination must be a 16/32/64-bit register");
    if (count == 2 && b->kind != 3) {
        if (!xmatch(ctx, a, b)) return 0;
        return xrm(ctx, ins, 0xaf0f, 2, a->bits, a->bits == 64, a->reg.number, &a->reg, b, 0);
    }
    if (count == 2) {
        *c = *b;
        *b = *a;
    }
    if (c->kind != 3 || !xmatch(ctx, a, b)) return xc_error(ctx, "imul expects register, register/memory, immediate");
    short_form = ins->width == 1 || (!xlong(ctx, ins) && (c->unknown || xsigned(c->value, 8)));
    bytes = short_form ? 1 : a->bits == 16 ? 2 : 4;
    if (!xrange(ctx, c->value, bytes * 8, short_form || a->bits == 64, c->unknown, "imul immediate")) return 0;
    return xrm(ctx, ins, short_form ? 0x6b : 0x69, 1, a->bits, a->bits == 64, a->reg.number, &a->reg, b, bytes) && xc_emit(ctx, c->value, bytes);
}

int xc_encode_x86(xc_context *ctx, const xc_instruction *ins)
{
    xo op[8];
    size_t n;
    const char *name = ins->mnemonic;
    static const char *const binary[] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
    int condition;
    if (ctx->mode != 16 && ctx->mode != 32 && ctx->mode != 64) return xc_error(ctx, "invalid x86 processor mode");
    if (ins->rex && ctx->mode != 64) return xc_error(ctx, "REX prefix requires x86-64 mode");
    memset(op, 0, sizeof(op));
    for (n = 0; n < ins->count; ++n)
        if (!xoperand(ctx, ins, ins->operands[n], &op[n])) return 0;
    if (xc_equal(name, "mov") && ins->count == 2) return xmov(ctx, ins, &op[0], &op[1]);
    for (n = 0; n != 8; ++n)
        if (xc_equal(name, binary[n]) && ins->count == 2) return xbinary(ctx, ins, &op[0], &op[1], (int)n);
    if (xc_equal(name, "lea") && ins->count == 2) {
        if (ins->direction) return xc_error(ctx, "lea does not accept a direction selector");
        if (op[1].kind == 3) {
            /* A bare address is the NASM-style absolute memory operand. */
            op[1].kind = 2;
            op[1].address = ins->address_size ? ins->address_size : (int)ctx->mode;
            op[1].base.number = op[1].index.number = -1;
            op[1].scale = 1;
        }
        if (op[0].kind != 1 || op[0].bits == 8 || op[1].kind != 2) return xc_error(ctx, "lea expects register, memory");
        if (ctx->mode == 64 && op[1].address == 64 && op[1].base.number < 0 && op[1].index.number < 0 && !op[1].rip) {
            /* RIP-relative LEA reaches the same absolute target with a
             * shorter encoding and without a signed disp32 address limit. */
            op[1].rip = op[1].target = true;
        }
        return xrm(ctx, ins, 0x8d, 1, op[0].bits, op[0].bits == 64, op[0].reg.number, &op[0].reg, &op[1], 0);
    }
    if (ins->direction && !xc_equal(name, "mov")) return xc_error(ctx, "direction selector unsupported for this instruction");
    if ((xc_equal(name, "jmp") || xc_equal(name, "call")) && ins->count == 1) return xbranch(ctx, ins, &op[0], -1, xc_equal(name, "call"));
    condition = (name[0] == 'j' || name[0] == 'J') ? xcondition(name + 1) : -1;
    if (condition >= 0 && ins->count == 1) return xbranch(ctx, ins, &op[0], condition, false);
    if ((xc_equal(name, "push") || xc_equal(name, "pop")) && ins->count == 1) return xstack(ctx, ins, &op[0], xc_equal(name, "pop"));
    if ((xc_equal(name, "inc") || xc_equal(name, "dec")) && ins->count == 1) return xunary(ctx, ins, &op[0], xc_equal(name, "dec") ? 1 : 0);
    if ((xc_equal(name, "not") || xc_equal(name, "neg") || xc_equal(name, "mul") || xc_equal(name, "div") || xc_equal(name, "idiv")) && ins->count == 1)
        return xunary(ctx, ins, &op[0], xc_equal(name, "not") ? 2 : xc_equal(name, "neg") ? 3 : xc_equal(name, "mul") ? 4 : xc_equal(name, "div") ? 6 : 7);
    if (xc_equal(name, "imul") && ins->count >= 1 && ins->count <= 3) return ximul(ctx, ins, &op[0], &op[1], &op[2], ins->count);
    if (xc_equal(name, "test") && ins->count == 2) return xtest(ctx, ins, &op[0], &op[1]);
    if (xc_equal(name, "xchg") && ins->count == 2) return xxchg(ctx, ins, &op[0], &op[1]);
    if (ins->count == 2) {
        static const char *const shifts[] = {"rol", "ror", "rcl", "rcr", "shl", "shr", "sal", "sar"};
        for (n = 0; n != 8; ++n)
            if (xc_equal(name, shifts[n])) return xshift(ctx, ins, &op[0], &op[1], n == 6 ? 4 : (int)n);
    }
    if ((xc_equal(name, "movzx") || xc_equal(name, "movsx") || xc_equal(name, "movsxd")) && ins->count == 2) {
        unsigned opcode;
        if (op[0].kind != 1 || op[1].kind == 3 || !op[1].bits || op[0].bits <= op[1].bits)
            return xc_error(ctx, "extension move needs a wider register and a sized smaller operand");
        if (xc_equal(name, "movsxd")) {
            if (op[0].bits != 64 || op[1].bits != 32) return xc_error(ctx, "movsxd requires 64-bit destination and 32-bit source");
            return xrm(ctx, ins, 0x63, 1, 64, true, op[0].reg.number, &op[0].reg, &op[1], 0);
        }
        if (op[1].bits != 8 && op[1].bits != 16) return xc_error(ctx, "movzx/movsx source must be byte or word");
        opcode = (xc_equal(name, "movzx") ? 0xb60fU : 0xbe0fU) + (op[1].bits == 16 ? 0x100U : 0);
        return xrm(ctx, ins, opcode, 2, op[0].bits, op[0].bits == 64, op[0].reg.number, &op[0].reg, &op[1], 0);
    }
    if ((xc_equal(name, "ret") || xc_equal(name, "retn") || xc_equal(name, "retw")) && ins->count <= 1) {
        if (ins->rex || ins->address_size) return xc_error(ctx, "ret does not accept encoding prefix selectors");
        if (xc_equal(name, "retw") && ctx->mode != 16 && !xc_emit(ctx, 0x66, 1)) return 0;
        if (!ins->count) return xc_emit(ctx, 0xc3, 1);
        if (op[0].kind != 3) return xc_error(ctx, "ret requires an immediate stack adjustment");
        return xrange(ctx, op[0].value, 16, false, op[0].unknown, "ret stack adjustment") && xc_emit(ctx, 0xc2, 1) && xc_emit(ctx, op[0].value, 2);
    }
    if (xc_equal(name, "int") && ins->count == 1) {
        if (ins->rex || ins->address_size) return xc_error(ctx, "int does not accept encoding prefix selectors");
        if (op[0].kind != 3) return xc_error(ctx, "int requires an immediate interrupt number");
        if (!xrange(ctx, op[0].value, 8, false, op[0].unknown, "interrupt number")) return 0;
        /* The explicit INT imm8 form keeps its immediate byte. INT3 (or an
         * explicitly requested short form) uses the dedicated 0xCC opcode. */
        if (op[0].value == 3 && !op[0].unknown && ins->width == 1) return xc_emit(ctx, 0xcc, 1);
        return xc_emit(ctx, 0xcd, 1) && xc_emit(ctx, op[0].value, 1);
    }
    if (!ins->count) {
        if (xc_equal(name, "pushal") || xc_equal(name, "popal") || xc_equal(name, "pushaw") || xc_equal(name, "popaw")) {
            bool word = xc_equal(name, "pushaw") || xc_equal(name, "popaw");
            bool pop = xc_equal(name, "popal") || xc_equal(name, "popaw");
            if (ctx->mode == 64 || ins->rex || ins->address_size) return xc_error(ctx, "pusha/popa form is unavailable with these prefixes or mode");
            if ((word ? ctx->mode != 16 : ctx->mode == 16) && !xc_emit(ctx, 0x66, 1)) return 0;
            return xc_emit(ctx, pop ? 0x61 : 0x60, 1);
        }
        static const struct {
            const char *name;
            unsigned code, bytes;
        } fixed[] = {{"nop", 0x90, 1},       {"int3", 0xcc, 1},    {"syscall", 0x050f, 2}, {"sysenter", 0x340f, 2}, {"sysret", 0x070f, 2},
                     {"sysexit", 0x350f, 2}, {"ud2", 0x0b0f, 2},   {"hlt", 0xf4, 1},       {"clc", 0xf8, 1},        {"stc", 0xf9, 1},
                     {"cmc", 0xf5, 1},       {"cld", 0xfc, 1},     {"std", 0xfd, 1},       {"cli", 0xfa, 1},        {"sti", 0xfb, 1},
                     {"leave", 0xc9, 1},     {"cpuid", 0xa20f, 2}, {"rdtsc", 0x310f, 2},   {"pause", 0x90f3, 2}};
        for (n = 0; n < sizeof(fixed) / sizeof(fixed[0]); ++n)
            if (xc_equal(name, fixed[n].name)) {
                if ((xc_equal(name, "syscall") || xc_equal(name, "sysret")) && ctx->mode != 64) return xc_error(ctx, "%s requires x86-64 mode", name);
                if (ins->rex && !xc_equal(name, "nop")) return xc_error(ctx, "{rex} unsupported for this fixed instruction");
                if (ins->address_size) return xc_error(ctx, "address prefix unsupported for this fixed instruction");
                return (!ins->rex || xc_emit(ctx, 0x40, 1)) && xc_emit(ctx, fixed[n].code, fixed[n].bytes);
            }
        if (xc_equal(name, "cbw") || xc_equal(name, "cwde") || xc_equal(name, "cdqe") || xc_equal(name, "cwd") || xc_equal(name, "cdq") || xc_equal(name, "cqo")) {
            int bits = xc_equal(name, "cbw") || xc_equal(name, "cwd") ? 16 : xc_equal(name, "cwde") || xc_equal(name, "cdq") ? 32 : 64;
            return xprefix(ctx, ins, bits, bits == 64, 0, NULL, NULL, NULL) &&
                   xc_emit(ctx, xc_equal(name, "cbw") || xc_equal(name, "cwde") || xc_equal(name, "cdqe") ? 0x98 : 0x99, 1);
        }
        if (xc_equal(name, "pushf") || xc_equal(name, "popf") || xc_equal(name, "pushfd") || xc_equal(name, "popfd") || xc_equal(name, "pushfq") ||
            xc_equal(name, "popfq")) {
            size_t length = strlen(name);
            int bits = name[length - 1] == 'q' || name[length - 1] == 'Q' ? 64 : name[length - 1] == 'd' || name[length - 1] == 'D' ? 32 : 16;
            if (ctx->mode == 64 && bits == 32) return xc_error(ctx, "pushfd/popfd are unavailable in x86-64 mode");
            if (ctx->mode != 64 && bits == 64) return xc_error(ctx, "pushfq/popfq require x86-64 mode");
            return xprefix(ctx, ins, bits == 64 ? 0 : bits, false, 0, NULL, NULL, NULL) && xc_emit(ctx, name[1] == 'u' || name[1] == 'U' ? 0x9c : 0x9d, 1);
        }
    }
    return xc_error(ctx, "unsupported x86 instruction or operand count: %s", name);
}
