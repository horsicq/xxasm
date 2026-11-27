/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* Native inverse of cdisasm's normalized x86 operand/field recipes.
 * Every catalog descriptor is retained; byte witnesses are never consulted. */
#include "xxasm_internal.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

typedef struct xe_register {
    const char *name;
    uint16_t id;
    uint8_t cls, number;
    uint16_t bits;
    uint8_t high, rex;
} xe_register;
#include "xxasm_x86_extra_tables.inc"

typedef struct xe_operand {
    int kind, bits, address, scale, segment;
    const xe_register *reg, *base, *index;
    uint64_t value, selector;
    bool unknown, rip, target, far;
    int mask, zero, broadcast, round, sae, dfv;
} xe_operand;

typedef struct xe_candidate {
    uint8_t field[26];
    int bits, address, reg, rm, mod, x, x4, opcode, segment;
    int mask, zero, broadcast, round, sae, dfv, untyped_memory_size;
    bool high, need_rex, has_sib, relative_memory, valid_broadcast, invalid_range;
    bool displacement_unknown;
    uint8_t sib;
    unsigned displacement_size, immediate_size[2];
    uint64_t displacement, immediate[2];
    bool immediate_unknown[2], relative[2], signed_immediate[2];
    bool immediate_register;
    uint8_t code[32];
    size_t size;
} xe_candidate;

static int xe_set(xe_candidate *c, unsigned field, unsigned value)
{
    if (field >= 26 || value > 255) return 0;
    c->field[field] = (uint8_t)value;
    return 1;
}

static bool xe_signed(uint64_t value, unsigned bits)
{
    uint64_t limit;
    if (bits >= 64) return true;
    limit = UINT64_C(1) << (bits - 1);
    return value < limit || value >= UINT64_MAX - limit + 1;
}

static bool xe_fits(uint64_t value, unsigned bits, bool sign)
{
    return bits >= 64 || xe_signed(value, bits) || (!sign && value < (UINT64_C(1) << bits));
}

static const xe_register *xe_reg(const char *name)
{
    size_t i;
    char spelling[24];
    if (xc_equal(name, "st")) name = "st0";
    if (strlen(name) == 5 && (name[0] == 's' || name[0] == 'S') && (name[1] == 't' || name[1] == 'T') && name[2] == '(' && name[4] == ')') {
        spelling[0] = 's';
        spelling[1] = 't';
        spelling[2] = name[3];
        spelling[3] = 0;
        name = spelling;
    }
    for (i = 0; i < sizeof(xe_registers) / sizeof(xe_registers[0]); ++i)
        if (xc_equal(name, xe_registers[i].name)) return &xe_registers[i];
    return NULL;
}

static int xe_eval(xc_context *ctx, const char *text, uint64_t *value, bool *unknown)
{
    bool before = ctx->unresolved;
    int ok;
    ctx->unresolved = false;
    ok = xc_eval(ctx, text, value);
    *unknown = ctx->unresolved;
    ctx->unresolved = before || *unknown;
    return ok;
}

static int xe_decorators(xc_context *ctx, char *text, xe_operand *op)
{
    char *p = strchr(text, '{');
    op->round = op->dfv = -1;
    while (p) {
        char *end = strchr(p + 1, '}');
        if (!end) return xc_error(ctx, "unterminated x86 operand decorator");
        *end = 0;
        if ((p[1] == 'k' || p[1] == 'K') && p[2] >= '0' && p[2] <= '7' && !p[3]) op->mask = p[2] - '0';
        else if (xc_equal(p + 1, "z")) op->zero = 1;
        else if (xc_equal(p + 1, "sae")) op->sae = 1;
        else if (xc_equal(p + 1, "rn-sae")) {
            op->round = 0;
            op->sae = 1;
        } else if (xc_equal(p + 1, "rd-sae")) {
            op->round = 1;
            op->sae = 1;
        } else if (xc_equal(p + 1, "ru-sae")) {
            op->round = 2;
            op->sae = 1;
        } else if (xc_equal(p + 1, "rz-sae")) {
            op->round = 3;
            op->sae = 1;
        } else if (tolower((unsigned char)p[1]) == 'd' && tolower((unsigned char)p[2]) == 'f' && tolower((unsigned char)p[3]) == 'v' && p[4] == '=') {
            char *flag = p + 5;
            op->dfv = 0;
            while (*flag) {
                char *comma = strchr(flag, ',');
                if (comma) *comma = 0;
                flag = xc_trim(flag);
                if (xc_equal(flag, "cf")) op->dfv |= 1;
                else if (xc_equal(flag, "zf")) op->dfv |= 2;
                else if (xc_equal(flag, "sf")) op->dfv |= 4;
                else if (xc_equal(flag, "of")) op->dfv |= 8;
                else if (!xc_equal(flag, "0")) return xc_error(ctx, "invalid APX default flag: %s", flag);
                if (!comma) break;
                flag = comma + 1;
            }
        } else if (p[1] == '1' && tolower((unsigned char)p[2]) == 't' && tolower((unsigned char)p[3]) == 'o' && isdigit((unsigned char)p[4])) {
            const char *digit = p + 4;
            unsigned count = 0;
            while (isdigit((unsigned char)*digit)) {
                unsigned value = (unsigned)(*digit++ - '0');
                if (count > (64u - value) / 10u) return xc_error(ctx, "x86 broadcast decorator count must be within 2..64");
                count = count * 10u + value;
            }
            if (*digit || count < 2) return xc_error(ctx, "unsupported x86 operand decorator {%s}", p + 1);
            op->broadcast = (int)count;
        } else return xc_error(ctx, "unsupported x86 operand decorator {%s}", p + 1);
        memmove(p, end + 1, strlen(end + 1) + 1);
        p = strchr(p, '{');
    }
    (void)xc_trim(text);
    return 1;
}

static int xe_memory(xc_context *ctx, char *text, xe_operand *op)
{
    char *p = xc_trim(text);
    int sign = 1;
    op->scale = 1;
    if (tolower((unsigned char)p[0]) == 'r' && tolower((unsigned char)p[1]) == 'e' && tolower((unsigned char)p[2]) == 'l' && isspace((unsigned char)p[3])) {
        op->rip = op->target = true;
        op->address = 64;
        return xe_eval(ctx, xc_trim(p + 4), &op->value, &op->unknown);
    }
    while (*p) {
        char *term, *star, separator, quote = 0;
        int nesting = 0;
        const xe_register *reg;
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
        if (*p) *p++ = 0;
        term = xc_trim(term);
        if (!*term) return xc_error(ctx, "empty x86 memory address term");
        star = strchr(term, '*');
        reg = xe_reg(term);
        if (star) {
            char scaled[512], *a, *b;
            uint64_t scale;
            bool unknown;
            memcpy(scaled, term, strlen(term) + 1);
            star = strchr(scaled, '*');
            *star = 0;
            a = xc_trim(scaled);
            b = xc_trim(star + 1);
            reg = xe_reg(a);
            if (!reg) {
                reg = xe_reg(b);
                b = a;
            }
            if (reg) {
                if (sign < 0 || op->index || !xe_eval(ctx, b, &scale, &unknown)) return xc_error(ctx, "invalid scaled x86 index");
                if (unknown || (scale != 1 && scale != 2 && scale != 4 && scale != 8)) return xc_error(ctx, "x86 scale must be 1, 2, 4 or 8");
                op->index = reg;
                op->scale = (int)scale;
            }
        } else if (reg) {
            if (sign < 0) return xc_error(ctx, "negative x86 address register");
            if (reg->cls >= 10 && reg->cls <= 12 && !op->index) op->index = reg;
            else if (!op->base) op->base = reg;
            else if (!op->index) op->index = reg;
            else return xc_error(ctx, "too many x86 address registers");
        } else if (xc_equal(term, "rip") || xc_equal(term, "eip")) {
            op->rip = true;
            op->address = xc_equal(term, "rip") ? 64 : 32;
            reg = (const xe_register *)op; /* This term has been consumed. */
        }
        if (!reg) {
            uint64_t value;
            bool unknown;
            if (!xe_eval(ctx, term, &value, &unknown)) return 0;
            op->value += sign < 0 ? UINT64_C(0) - value : value;
            op->unknown = op->unknown || unknown;
        }
        sign = separator == '-' ? -1 : 1;
    }
    if (op->base) {
        if (op->base->cls < 2 || op->base->cls > 4) return xc_error(ctx, "memory base must be a 16/32/64-bit GPR");
        op->address = op->base->bits;
    }
    if (op->index && op->index->cls >= 2 && op->index->cls <= 4) {
        if (op->address && op->address != op->index->bits) return xc_error(ctx, "x86 base/index widths differ");
        op->address = op->index->bits;
    }
    if (op->rip && (op->base || op->index || ctx->mode != 64)) return xc_error(ctx, "invalid RIP/EIP relative memory operand");
    return 1;
}

static int xe_parse(xc_context *ctx, const char *source, xe_operand *op)
{
    char copy[512], *p, *end, *colon;
    static const struct {
        const char *name;
        int bits;
    } sizes[] = {{"byte", 8},    {"word", 16},     {"dword", 32},  {"fword", 48},    {"qword", 64},  {"tword", 80},   {"tbyte", 80},
                 {"oword", 128}, {"xmmword", 128}, {"yword", 256}, {"ymmword", 256}, {"zword", 512}, {"zmmword", 512}};
    size_t i;
    memset(op, 0, sizeof(*op));
    if (strlen(source) >= sizeof(copy)) return xc_error(ctx, "x86 operand exceeds 511 characters");
    memcpy(copy, source, strlen(source) + 1);
    p = xc_trim(copy);
    if (!xe_decorators(ctx, p, op)) return 0;
    p = xc_trim(p);
    if (!*p) {
        op->kind = 0;
        return 1;
    }
    if (tolower((unsigned char)p[0]) == 'f' && tolower((unsigned char)p[1]) == 'a' && tolower((unsigned char)p[2]) == 'r' && isspace((unsigned char)p[3])) {
        op->far = true;
        p = xc_trim(p + 3);
    }
    if ((p[0] == 'm' || p[0] == 'M') && isdigit((unsigned char)p[1])) {
        char *cursor = p + 1;
        unsigned bytes = 0;
        while (isdigit((unsigned char)*cursor)) {
            if (bytes > 65535) return xc_error(ctx, "x86 memory size is too large");
            bytes = bytes * 10 + (unsigned)(*cursor++ - '0');
        }
        if (tolower((unsigned char)cursor[0]) == 'b' && tolower((unsigned char)cursor[1]) == 'y' && tolower((unsigned char)cursor[2]) == 't' &&
            tolower((unsigned char)cursor[3]) == 'e' && isspace((unsigned char)cursor[4])) {
            op->bits = (int)(bytes * 8);
            p = xc_trim(cursor + 4);
            if (tolower((unsigned char)p[0]) == 'p' && tolower((unsigned char)p[1]) == 't' && tolower((unsigned char)p[2]) == 'r' && isspace((unsigned char)p[3]))
                p = xc_trim(p + 3);
        }
    }
    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        size_t len = strlen(sizes[i].name), j;
        for (j = 0; j < len && p[j] && tolower((unsigned char)p[j]) == sizes[i].name[j]; ++j) {
        }
        if (j == len && (isspace((unsigned char)p[j]) || p[j] == '[')) {
            op->bits = sizes[i].bits;
            p = xc_trim(p + len);
            if (tolower((unsigned char)p[0]) == 'p' && tolower((unsigned char)p[1]) == 't' && tolower((unsigned char)p[2]) == 'r' && isspace((unsigned char)p[3]))
                p = xc_trim(p + 3);
            break;
        }
    }
    if (tolower((unsigned char)p[0]) == 'p' && tolower((unsigned char)p[1]) == 't' && tolower((unsigned char)p[2]) == 'r' && isspace((unsigned char)p[3]))
        p = xc_trim(p + 3);
    colon = strchr(p, ':');
    if (colon && colon < (strchr(p, '[') ? strchr(p, '[') : p + strlen(p))) {
        const xe_register *segment;
        *colon = 0;
        segment = xe_reg(xc_trim(p));
        if (segment && segment->cls == 17) {
            static const int prefixes[] = {0x26, 0x2e, 0x36, 0x3e, 0x64, 0x65};
            op->segment = prefixes[segment->number];
            p = xc_trim(colon + 1);
        } else {
            bool unknown;
            op->kind = 6;
            op->far = true;
            if (!xe_eval(ctx, xc_trim(p), &op->selector, &unknown) || !xe_eval(ctx, xc_trim(colon + 1), &op->value, &op->unknown)) return 0;
            op->unknown = op->unknown || unknown;
            return 1;
        }
    }
    if (*p == '[') {
        end = strrchr(p, ']');
        if (!end || *xc_trim(end + 1)) return xc_error(ctx, "malformed x86 memory operand");
        *end = 0;
        op->kind = 2;
        return xe_memory(ctx, p + 1, op);
    }
    op->reg = xe_reg(p);
    if (!op->reg) {
        size_t length = strlen(p);
        if (length >= 4 && p[length - 2] == '+' && (p[length - 1] == '1' || p[length - 1] == '3')) {
            int group = p[length - 1] - '0';
            p[length - 2] = 0;
            op->reg = xe_reg(xc_trim(p));
            if (!op->reg || (group == 1 ? op->reg->cls != 13 : op->reg->cls < 10 || op->reg->cls > 12)) op->reg = NULL;
        }
    }
    if (op->reg) {
        op->kind = 1;
        op->bits = op->reg->bits;
        return 1;
    }
    op->kind = 3;
    return xe_eval(ctx, p, &op->value, &op->unknown);
}

#include "xxasm_x86_string.inc"

static unsigned xe_bits(const xc_context *ctx, const cdisasm_x86_gen_descriptor *d, const xe_candidate *c)
{
    unsigned policy = d->operand_size_policy;
    if ((d->special_flags & 256) && ctx->mode == 64 && c->field[12] == 1 && c->field[6]) return 64;
    if (policy & 16) return 64;
    if (policy & 2) return ctx->mode == 64 ? 64 : 32;
    if (ctx->mode == 64 && (policy & 1)) return 64;
    if (policy & 32) return ctx->mode == 64 && c->field[6] ? 64 : 32;
    if (policy & 8) {
        if (ctx->mode != 64) return ctx->mode;
        if (!(policy & 4) && c->field[6]) return 64;
        return d->flags & 16 ? 64 : 32;
    }
    if (policy & 4) {
        if (ctx->mode == 16) return c->field[3] ? 32 : 16;
        if (ctx->mode == 64 && c->field[3] && c->field[6]) return 32;
        return c->field[3] ? 16 : 32;
    }
    if (ctx->mode == 64 && (d->flags & 16) && !c->field[3] && !c->field[6]) return 64;
    return (unsigned)c->bits;
}

static unsigned xe_size(const xc_context *ctx, const cdisasm_x86_gen_descriptor *d, const cdisasm_x86_gen_operand *r, const xe_candidate *c)
{
    unsigned bits = xe_bits(ctx, d, c);
    if (r->reg_class == 8 || (r->flags & 2)) bits = (unsigned)c->address;
    return bits == 16 ? r->size16 : bits == 64 ? r->size64 : r->size32;
}

static unsigned xe_immediate_size(const xc_context *ctx, const cdisasm_x86_gen_descriptor *d, const xe_candidate *c, unsigned recipe)
{
    unsigned bits = xe_bits(ctx, d, c);
    switch (recipe) {
        case 0: return 0;
        case 1:
        case 7: return 1;
        case 2: return 2;
        case 3:
        case 9: return 4;
        case 4:
        case 10: return 8;
        case 5: return bits / 8;
        case 6:
        case 8:
            if ((d->special_flags & 256) && c->field[12] == 1 && !c->field[6]) return 2;
            return bits == 16 ? 2 : 4;
        case 11: return (unsigned)c->address / 8;
        default: return 99;
    }
}

/* Ignore-only prefixes are explicit controls, never length-policy padding. */
static bool xe_width_prefix_changes(const xc_context *ctx, const cdisasm_x86_gen_descriptor *d, const xe_form *form, const xe_candidate *c, unsigned field)
{
    unsigned i;
    xe_candidate plain = *c;
    for (i = 0; i < d->predicate_count; ++i) {
        const cdisasm_x86_gen_predicate *p = &cdisasm_x86_gen_predicates[d->first_predicate + i];
        if (p->field == field && !p->not_equal && p->value) return true;
    }
    plain.field[field] = 0;
    plain.bits = ctx->mode == 16 ? plain.field[3] ? 32 : 16 : ctx->mode == 64 && plain.field[6] ? 64 : plain.field[3] ? 16 : 32;
    for (i = 0; i < d->operand_count; ++i) {
        const cdisasm_x86_gen_operand *r = &cdisasm_x86_gen_operands[d->first_operand + i];
        if (xe_size(ctx, d, r, &plain) != xe_size(ctx, d, r, c)) return true;
    }
    if (xe_immediate_size(ctx, d, &plain, d->immediate0) != c->immediate_size[0] || xe_immediate_size(ctx, d, &plain, d->immediate1) != c->immediate_size[1]) return true;
    /* Widths affecting only implicit stack/control state require o16/o32/o64. */
    (void)form;
    return false;
}

static int xe_predicates(const cdisasm_x86_gen_descriptor *d, const xe_candidate *c)
{
    unsigned i;
    for (i = 0; i < d->predicate_count; ++i) {
        const cdisasm_x86_gen_predicate *p = &cdisasm_x86_gen_predicates[d->first_predicate + i];
        unsigned value = c->field[p->field];
        if (p->field == 14 && !value && c->mod != 3) value = 1;
        if ((value == p->value) == (p->not_equal != 0)) return 0;
    }
    return 1;
}

static int xe_name_matches(unsigned id, const char *name)
{
    size_t i;
    for (i = 0; i < sizeof(xe_names) / sizeof(xe_names[0]); ++i)
        if (xe_names[i].id == id && xc_equal(xe_names[i].name, name)) return 1;
    return 0;
}

static bool xe_address_hint(unsigned id)
{
    size_t i;
    for (i = 0; i < sizeof(xe_names) / sizeof(xe_names[0]); ++i)
        if (xe_names[i].id == id) {
            const char *name = xe_names[i].name;
            if (!strncmp(name, "prefetch", 8) || !strncmp(name, "clflush", 7) || !strcmp(name, "clwb") || !strcmp(name, "cldemote") || !strcmp(name, "invlpg"))
                return true;
        }
    return false;
}

static int xe_register_operand(const cdisasm_x86_gen_operand *r, const xe_operand *op, unsigned size, xe_candidate *c, unsigned space, bool apx)
{
    const xe_register *reg = op->reg;
    unsigned cls = r->reg_class, n;
    if (op->kind != 1 || !reg) return 0;
    n = reg->number;
    if (space == 0 && reg->cls <= 4 && n >= 16) {
        xe_set(c, 7, 1);
        apx = true;
    }
    if (space == 2 && reg->cls <= 4 && n >= 16 && (r->source == 3 || r->source == 5)) {
        if (r->source == 5 && !apx) xe_set(c, 11, 1);
        apx = true;
    }
    if (r->source == 12) return reg->id == r->literal;
    if (cls >= 1 && cls <= 4) {
        if (reg->cls != cls) return 0;
    } else if (cls >= 5 && cls <= 8) {
        if (reg->cls > 4 || (size != 255 && reg->bits != size * 8)) return 0;
    } else if (reg->cls != cls) return 0;
    if ((r->flags & 8) && reg->id == CDISASM_X86_REG_RSP) return 0;
    c->high = c->high || reg->high != 0;
    c->need_rex = c->need_rex || reg->rex != 0;
    switch (r->source) {
        case 1:
        case 2:
            if (n >= 16 && r->source != 2 && !apx) return 0;
            c->reg = (int)(n & 7);
            xe_set(c, 8, (n >> 3) & 1);
            xe_set(c, 9, (n >> 4) & 1);
            break;
        case 3:
        case 4:
            if (n >= 16 && r->source != 4 && !apx) return 0;
            c->rm = (int)(n & 7);
            c->mod = 3;
            xe_set(c, 10, (n >> 3) & 1);
            if (r->source == 4) c->x = (int)((n >> 4) & 1);
            else xe_set(c, 11, (n >> 4) & 1);
            break;
        case 5:
        case 6:
            if (n >= 16 && r->source != 6 && !apx) return 0;
            xe_set(c, 21, (~n) & 7);
            xe_set(c, 20, ((~n) >> 3) & 1);
            xe_set(c, 22, (n >> 4) & 1);
            break;
        case 7:
            c->opcode = (c->opcode & ~7) | (int)(n & 7);
            xe_set(c, 24, n & 7);
            xe_set(c, 10, (n >> 3) & 1);
            xe_set(c, 11, (n >> 4) & 1);
            break;
        case 8:
            if (n >= 16) return 0;
            c->immediate[0] = (c->immediate[0] & 15) | (n << 4);
            c->immediate_register = true;
            break;
        case 11: return n == 0;
        default: return 0;
    }
    if (space == 0 && n >= 16) xe_set(c, 7, 1);
    return 1;
}

static int xe_memory_operand(xc_context *ctx, const xc_instruction *ins, const cdisasm_x86_gen_descriptor *d, const cdisasm_x86_gen_operand *r, const xe_operand *op,
                             xe_candidate *c, unsigned space)
{
    int base = op->base ? op->base->number : -1, index = op->index ? op->index->number : -1;
    int scale = op->scale;
    unsigned size = xe_size(ctx, d, r, c), tuple = xe_bits(ctx, d, c) == 16 ? r->disp_scale16 : xe_bits(ctx, d, c) == 64 ? r->disp_scale64 : r->disp_scale32;
    bool longest = ins->width == 2 || (!ins->width && ctx->encoding == XXASM_ENCODING_LONGEST);
    bool intrinsic_broadcast = d->name_id == CDISASM_X86_NAME_VBCSTNEBF162PS || d->name_id == CDISASM_X86_NAME_VBCSTNESH2PS;
    uint64_t compressed = op->value;
    if (op->broadcast && !intrinsic_broadcast) size = r->element_size;
    if (!op->bits) c->untyped_memory_size = (int)size;
    if (op->kind != 2 || (op->bits && size != 255 && !(r->flags & 2) && !xe_address_hint(d->name_id) && op->bits != (int)size * 8)) return 0;
    c->displacement_unknown = op->unknown;
    if (op->broadcast) {
        if (intrinsic_broadcast) {
            if (op->broadcast != (4 << c->field[13])) return 0;
        } else {
            if (!(r->flags & 4) || (r->broadcast_count && op->broadcast != r->broadcast_count)) return 0;
            tuple = r->element_size;
        }
        c->valid_broadcast = true;
    }
    if (r->source == 10) {
        if (base >= 0 || index >= 0 || op->rip) return 0;
        /* MEMDISPv is stored in the catalog's address-immediate slot. */
        if (d->immediate0 == 11) {
            c->immediate[0] = op->value;
            c->immediate_unknown[0] = op->unknown;
        } else {
            c->displacement = op->value;
            c->displacement_size = (unsigned)c->address / 8;
        }
        return 1;
    }
    if (r->source != 9) return 0;
    if (op->index) {
        if (d->vsib_class) {
            if (op->index->cls != d->vsib_class + 9) return 0;
        } else if (op->index->cls < 2 || op->index->cls > 4) return 0;
    } else if (d->vsib_class) return 0;
    c->displacement = op->value;
    if (op->rip) {
        if (ctx->mode != 64 || base >= 0 || index >= 0) return 0;
        c->mod = 0;
        c->rm = 5;
        c->displacement_size = 4;
        c->relative_memory = op->target;
        return 1;
    }
    if (c->address == 16) {
        int rm;
        if (op->scale != 1) return 0;
        if (base < 0 && index < 0) {
            c->mod = 0;
            c->rm = 6;
            c->displacement_size = 2;
            return 1;
        }
        if (base < 0) {
            base = index;
            index = -1;
        }
        if (index < 0) rm = base == 6 ? 4 : base == 7 ? 5 : base == 5 ? 6 : base == 3 ? 7 : -1;
        else {
            if (base == 6 || base == 7) {
                int temp = base;
                base = index;
                index = temp;
            }
            rm = (base == 3 || base == 5) && (index == 6 || index == 7) ? (base == 5 ? 2 : 0) + (index == 7) : -1;
        }
        if (rm < 0) return 0;
        c->rm = rm;
        if (!op->value && !op->unknown && rm != 6 && !longest) c->mod = 0;
        else if (ins->width == 1 || (!longest && (op->unknown || xe_signed(op->value, 8)))) {
            c->mod = 1;
            c->displacement_size = 1;
        } else {
            c->mod = 2;
            c->displacement_size = 2;
        }
        return 1;
    }
    /* [reg*2+disp] is also [reg+reg+disp], allowing disp8 or no displacement. */
    if (!d->vsib_class && base < 0 && index >= 0 && scale == 2 && index != 4) {
        base = index;
        scale = 1;
    }
    if (!d->vsib_class && index == 4 && scale == 1 && base >= 0 && base != 4) {
        int temp = base;
        base = index;
        index = temp;
    }
    if (!d->vsib_class && index == 4) return 0;
    xe_set(c, 10, base >= 0 ? (unsigned)(base >> 3) & 1 : 0);
    xe_set(c, 11, base >= 0 ? (unsigned)(base >> 4) & 1 : 0);
    c->x = index >= 0 ? (index >> 3) & 1 : 0;
    c->x4 = index >= 0 ? (index >> 4) & 1 : 0;
    if (d->vsib_class) xe_set(c, 22, (unsigned)c->x4);
    if (space == 0 && (base >= 16 || index >= 16)) xe_set(c, 7, 1);
    if (space == 2 && index >= 16 && !d->vsib_class) xe_set(c, 14, 0);
    if (space == 2 && tuple > 1) {
        if ((int64_t)op->value % (int64_t)tuple == 0) compressed = (uint64_t)((int64_t)op->value / (int64_t)tuple);
        else compressed = 128;
    }
    if (base < 0) {
        c->mod = 0;
        c->displacement_size = 4;
    } else if (!op->value && !op->unknown && (base & 7) != 5 && !longest) c->mod = 0;
    else if (ins->width == 1 || (!longest && (op->unknown || xe_signed(compressed, 8)))) {
        c->mod = 1;
        c->displacement_size = 1;
        c->displacement = compressed;
    } else {
        c->mod = 2;
        c->displacement_size = 4;
    }
    c->has_sib = index >= 0 || (base >= 0 && (base & 7) == 4) || (base < 0 && ctx->mode == 64) || c->field[25];
    c->rm = c->has_sib ? 4 : base < 0 ? 5 : base & 7;
    if (c->has_sib) {
        unsigned scale_bits = scale == 8 ? 3 : scale == 4 ? 2 : scale == 2 ? 1 : 0;
        c->sib = (uint8_t)((scale_bits << 6) | ((index < 0 ? 4 : index & 7) << 3) | (base < 0 ? 5 : base & 7));
    }
    return 1;
}

static int xe_byte(xe_candidate *c, unsigned byte)
{
    if (c->size >= 15) return 0;
    c->code[c->size++] = (uint8_t)byte;
    return 1;
}

static int xe_value(xe_candidate *c, uint64_t value, unsigned size)
{
    unsigned i;
    for (i = 0; i < size; ++i)
        if (!xe_byte(c, (unsigned)(value >> (i * 8)) & 255)) return 0;
    return 1;
}

static int xe_emit_candidate(xc_context *ctx, const xc_instruction *ins, const cdisasm_x86_gen_descriptor *d, const xe_form *form, xe_candidate *c)
{
    unsigned p0, p1, p2, v = ((unsigned)c->field[20] << 3) | c->field[21];
    unsigned rex = (c->field[6] << 3) | (c->field[8] << 2) | ((unsigned)c->x << 1) | c->field[10];
    unsigned pp = c->field[12] == 2 ? 3 : c->field[12] == 3 ? 2 : c->field[12];
    unsigned i, trailing = c->immediate_size[0] + c->immediate_size[1];
    bool rex2 = c->field[7] != 0;
    if (c->segment && !xe_byte(c, (unsigned)c->segment)) return 0;
    if (c->address != (int)ctx->mode && !xe_byte(c, 0x67)) return 0;
    if (form->space == 0) {
        if (c->field[5] && !xe_byte(c, 0xf0)) return 0;
        /* CRC32 with a 16-bit source conventionally puts 66 before F2. */
        if (c->field[3] && c->field[2] == 2 && !strcmp(form->name, "crc32") && !xe_byte(c, 0x66)) return 0;
        if (c->field[2] && !xe_byte(c, c->field[2] == 2 ? 0xf2 : 0xf3)) return 0;
        if (c->field[3] && (c->field[2] != 2 || strcmp(form->name, "crc32")) && !xe_byte(c, 0x66)) return 0;
        if (ctx->mode != 64 && (rex || rex2 || c->need_rex)) return 0;
        if (c->high && (rex || rex2 || c->need_rex || ins->rex)) return 0;
        if (rex2) {
            if (form->map > 1) return 0;
            if (!xe_byte(c, 0xd5) || !xe_byte(c, (form->map << 7) | (c->field[9] << 6) | ((unsigned)c->x4 << 5) | (c->field[11] << 4) | rex)) return 0;
        } else {
            if ((rex || c->need_rex || ins->rex) && !xe_byte(c, 0x40 | rex)) return 0;
            if (form->map && !xe_byte(c, 0x0f)) return 0;
            if (form->map == 2 && !xe_byte(c, 0x38)) return 0;
            if (form->map == 3 && !xe_byte(c, 0x3a)) return 0;
            if (form->map == 4 && !xe_byte(c, 0x0f)) return 0;
        }
    } else {
        if (c->high || c->field[2] || c->field[3] || c->field[5] || ins->rex || rex2) return 0;
        if (form->space != 2 && (c->field[9] || c->field[11] || c->field[22] || c->x4)) return 0;
        if (ctx->mode != 64 && (c->field[8] || c->field[9] || c->field[10] || c->field[11] || c->x || c->x4 || c->field[22] || !c->field[20])) return 0;
        p0 = ((~c->field[8] & 1) << 7) | ((~(unsigned)c->x & 1) << 6) | ((~c->field[10] & 1) << 5) | form->map;
        p1 = (c->field[6] << 7) | (v << 3) | (c->field[13] << 2) | pp;
        if (form->space == 1 && form->map == 1 && !c->field[6] && !c->x && !c->field[10] && ins->width != 2 &&
            (ins->width == 1 || ctx->encoding != XXASM_ENCODING_LONGEST)) {
            if (!xe_byte(c, 0xc5) || !xe_byte(c, ((~c->field[8] & 1) << 7) | (v << 3) | (c->field[13] << 2) | pp)) return 0;
        } else if (form->space == 2) {
            p0 |= ((~c->field[9] & 1) << 4) | (c->field[11] << 3);
            p1 = (c->field[6] << 7) | (v << 3) | (c->field[14] << 2) | pp;
            p2 = (c->field[16] << 7) | (c->field[13] << 5) | (c->field[15] << 4) | ((~c->field[22] & 1) << 3) | c->field[17];
            if (d->flags & 4) p2 = (p2 & ~0x1fu) | (c->field[18] << 4) | c->field[23];
            else if (d->flags & 2) p2 = (p2 & ~0x17u) | (c->field[18] << 4) | (c->field[19] << 2);
            if (!xe_byte(c, 0x62) || !xe_byte(c, p0) || !xe_byte(c, p1) || !xe_byte(c, p2)) return 0;
        } else if (!xe_byte(c, form->space == 3 ? 0x8f : 0xc4) || !xe_byte(c, p0) || !xe_byte(c, p1)) return 0;
    }
    if (form->map != 4 || form->space != 0)
        if (!xe_byte(c, (unsigned)c->opcode)) return 0;
    if (d->flags & 1) {
        if (!(d->mod_mask & (1u << c->mod)) || !(d->reg_mask & (1u << c->reg)) || !(d->rm_mask & (1u << c->rm))) return 0;
        if (!xe_byte(c, (unsigned)((c->mod << 6) | (c->reg << 3) | c->rm))) return 0;
        if (c->has_sib && !xe_byte(c, c->sib)) return 0;
    }
    if (c->relative_memory) c->displacement -= ctx->pc + c->size + c->displacement_size + trailing;
    if ((ctx->final || !c->displacement_unknown) && c->displacement_size &&
        !xe_fits(c->displacement, c->displacement_size * 8, c->displacement_size == 1 || c->address == 64 || c->relative_memory)) {
        if (ctx->final && ins->width != 1) return 0;
        c->invalid_range = true;
    }
    if (!xe_value(c, c->displacement, c->displacement_size)) return 0;
    for (i = 0; i < 2; ++i) {
        uint64_t value = c->immediate[i];
        if (!c->immediate_size[i]) continue;
        if (c->relative[i]) {
            unsigned ip_bits = ctx->mode;
            value -= ctx->pc + c->size + c->immediate_size[i] + (i == 0 ? c->immediate_size[1] : 0);
            /* Near CALL/JMP/Jcc use operand-sized IP arithmetic. Short branches
             * use mode width; XBEGIN uses EIP even in 16-bit execution mode. */
            if (ctx->mode != 64 && !strcmp(form->name, "xbegin")) ip_bits = 32;
            else if (ctx->mode != 64 && c->immediate_size[i] > 1 && (form->name[0] == 'j' || !strcmp(form->name, "call"))) ip_bits = c->immediate_size[i] * 8;
            if (ip_bits < 64) {
                uint64_t mask = (UINT64_C(1) << ip_bits) - 1;
                value &= mask;
                if (value & (UINT64_C(1) << (ip_bits - 1))) value |= ~mask;
            }
        }
        if ((ctx->final || !ins->width) && !c->immediate_unknown[i] && !xe_fits(value, c->immediate_size[i] * 8, c->signed_immediate[i] || c->relative[i])) {
            if (ins->width != 1) return 0;
            c->invalid_range = true;
        }
        if (!xe_value(c, value, c->immediate_size[i])) return 0;
    }
    if (form->map == 4 && form->space == 0 && !xe_byte(c, (unsigned)c->opcode)) return 0;
    return xe_predicates(d, c);
}

static bool xe_hidden_operand(const xe_form *form, const cdisasm_x86_gen_operand *r)
{
    const char *name = form->name;
    bool shift = !strcmp(name, "rol") || !strcmp(name, "ror") || !strcmp(name, "rcl") || !strcmp(name, "rcr") || !strcmp(name, "shl") || !strcmp(name, "shr") ||
                 !strcmp(name, "sal") || !strcmp(name, "sar") || !strcmp(name, "shld") || !strcmp(name, "shrd");
    if (!(r->flags & 16)) return false;
    if (shift && ((r->kind == 7 && r->literal == 1) || (r->kind == 1 && r->source == 12 && r->literal == CDISASM_X86_REG_CL))) return false;
    return true;
}

static int xe_try(xc_context *ctx, const xc_instruction *ins, const cdisasm_x86_gen_descriptor *d, const xe_form *form, const xe_operand *ops, size_t count, int osz,
                  int w, xe_candidate *c)
{
    unsigned i, bits, used = 0, visible = 0, extra_implicit;
    int address = ins->address_size ? ins->address_size : (int)ctx->mode;
    bool apx = (d->flags & (2 | 4)) != 0;
    if (!strcmp(form->name, "call") || !strcmp(form->name, "jmp")) {
        bool far = count == 2 && ops[0].kind == 3 && ops[1].kind == 3;
        for (i = 0; i < count; ++i)
            if (ops[i].far || (ops[i].kind == 2 && (ops[i].bits == 48 || ops[i].bits == 80))) far = true;
        if (far != (form->far != 0)) return 0;
    }
    if (form->repeat && form->repeat != ins->repeat) return 0;
    if (ins->encoding_space && ins->encoding_space != 5 && (unsigned)(ins->encoding_space - 1) != form->space) return 0;
    if (ins->encoding_space == 5 && form->space != 0) return 0;
    if (ins->direction && !form->space && !form->map && form->opcode >= 0xa0 && form->opcode <= 0xa3 && !strcmp(form->name, "mov")) {
        if (ins->direction != ((form->opcode & 2) ? 2 : 1)) return 0;
    } else if (ins->direction) {
        const cdisasm_x86_gen_operand *first = NULL;
        for (i = 0; i < d->operand_count; ++i) {
            const cdisasm_x86_gen_operand *r = &cdisasm_x86_gen_operands[d->first_operand + i];
            if (!xe_hidden_operand(form, r)) {
                first = r;
                break;
            }
        }
        if (!first || (ins->direction == 1 ? first->source != 1 && first->source != 2 : first->source != 3 && first->source != 4 && first->source != 9)) return 0;
    }
    memset(c, 0, sizeof(*c));
    c->round = c->dfv = -1;
    c->reg = c->rm = 0;
    c->opcode = form->opcode;
    c->segment = ins->segment;
    for (i = 0; i < count; ++i) {
        if (ops[i].address) address = ops[i].target && ins->address_size ? ins->address_size : ops[i].address;
        if (ops[i].segment) {
            if (c->segment && c->segment != ops[i].segment) return 0;
            c->segment = ops[i].segment;
        }
        if (ops[i].mask) c->mask = ops[i].mask;
        if (ops[i].zero) c->zero = 1;
        if (ops[i].broadcast) c->broadcast = ops[i].broadcast;
        if (ops[i].round >= 0) c->round = ops[i].round;
        if (ops[i].sae) c->sae = 1;
        if (ops[i].dfv >= 0) c->dfv = ops[i].dfv;
    }
    {
        unsigned explicit_index = 0;
        bool specified = ins->address_size != 0;
        for (i = 0; i < count; ++i)
            if (ops[i].address) specified = true;
        for (i = 0; i < d->operand_count; ++i) {
            const cdisasm_x86_gen_operand *r = &cdisasm_x86_gen_operands[d->first_operand + i];
            if (xe_hidden_operand(form, r)) {
                if (r->reg_class == 8 && r->source == 11 && count && ops[0].reg && ops[0].reg->number == 0) {
                    address = ops[0].reg->bits;
                    specified = true;
                }
                continue;
            }
            if (explicit_index < count && r->reg_class == 8 && ops[explicit_index].reg) {
                address = ops[explicit_index].reg->bits;
                specified = true;
            }
            ++explicit_index;
        }
        if (!specified && !(d->easz_mask & (1u << (address == 16 ? 0 : address == 32 ? 1 : 2)))) {
            if (d->easz_mask & 2) address = 32;
            else if (ctx->mode == 64 && (d->easz_mask & 4)) address = 64;
            else if (ctx->mode != 64 && (d->easz_mask & 1)) address = 16;
        }
    }
    if (ins->address_size && address != ins->address_size) return 0;
    if ((ctx->mode == 64 && address != 32 && address != 64) || (ctx->mode != 64 && address != 16 && address != 32)) return 0;
    c->address = address;
    c->field[0] = ctx->mode == 16 ? 0 : ctx->mode == 32 ? 1 : 2;
    c->field[1] = address == 16 ? 1 : address == 32 ? 2 : 3;
    c->field[2] = (uint8_t)ins->repeat;
    c->field[3] = (uint8_t)osz;
    c->field[4] = (uint8_t)(address != (int)ctx->mode);
    c->field[5] = (uint8_t)ins->lock;
    c->field[6] = (uint8_t)w;
    c->field[14] = 1;
    c->field[20] = 1;
    c->field[21] = 7;
    if (ins->encoding_space == 5) c->field[7] = 1;
    c->field[24] = (uint8_t)(c->opcode & 7);
    if (!(d->mode_mask & (1u << c->field[0])) || !(d->easz_mask & (1u << (c->field[1] - 1)))) return 0;
    for (i = 0; i < d->predicate_count; ++i) {
        const cdisasm_x86_gen_predicate *p = &cdisasm_x86_gen_predicates[d->first_predicate + i];
        if (!p->not_equal && p->field >= 7 && p->field != 24) c->field[p->field] = p->value;
        else if (!p->not_equal && p->field == 2 && !ins->repeat) c->field[2] = p->value;
    }
    if (form->space) bits = c->field[12] == 1 ? 16 : ctx->mode == 64 && w ? 64 : 32;
    else bits = ctx->mode == 16 ? osz ? 32 : 16 : ctx->mode == 64 && w ? 64 : osz ? 16 : 32;
    c->bits = (int)bits;
    if (ins->operand_size && xe_bits(ctx, d, c) != (unsigned)ins->operand_size) return 0;
    if (!strcmp(form->name, "push") && count == 1 && ops[0].kind == 3 && !ins->operand_size) {
        unsigned stack_bits = ops[0].bits >= 16 ? (unsigned)ops[0].bits : ctx->mode;
        if (xe_bits(ctx, d, c) != stack_bits) return 0;
    }
    c->immediate_size[0] = xe_immediate_size(ctx, d, c, d->immediate0);
    c->immediate_size[1] = xe_immediate_size(ctx, d, c, d->immediate1);
    if (c->immediate_size[0] > 8 || c->immediate_size[1] > 8) return 0;
    if (!form->space && !ins->operand_size) {
        if (osz && !xe_width_prefix_changes(ctx, d, form, c, 3)) return 0;
        if (w && !xe_width_prefix_changes(ctx, d, form, c, 6)) return 0;
    }
    /* Fixed group selectors remain fixed; register recipes overwrite variables. */
    for (i = 0; i < 8; ++i)
        if (d->reg_mask & (1u << i)) {
            c->reg = (int)i;
            break;
        }
    for (i = 0; i < 8; ++i)
        if (d->rm_mask & (1u << i)) {
            c->rm = (int)i;
            break;
        }
    for (i = 0; i < 4; ++i)
        if (d->mod_mask & (1u << i)) {
            c->mod = (int)i;
            break;
        }
    for (i = 0; i < d->operand_count; ++i)
        if (!xe_hidden_operand(form, &cdisasm_x86_gen_operands[d->first_operand + i])) ++visible;
    extra_implicit = count > visible ? (unsigned)count - visible : 0;
    for (i = 0; i < d->operand_count; ++i) {
        const cdisasm_x86_gen_operand *r = &cdisasm_x86_gen_operands[d->first_operand + i];
        const xe_operand *op;
        unsigned size, slot;
        if (xe_hidden_operand(form, r)) {
            if (extra_implicit && used < count && r->kind == 1 && ops[used].kind == 1) {
                xe_candidate implicit_candidate = *c;
                if (xe_register_operand(r, &ops[used], xe_size(ctx, d, r, c), &implicit_candidate, form->space, apx || c->field[7])) {
                    ++used;
                    --extra_implicit;
                }
            }
            continue;
        }
        while (used < count && ops[used].kind == 0) ++used;
        if (used == count) return 0;
        op = &ops[used++];
        size = xe_size(ctx, d, r, c);
        if (r->kind == 1) {
            if (!xe_register_operand(r, op, size, c, form->space, apx || c->field[7] || (d->special_flags & 32))) return 0;
        } else if (r->kind == 2) {
            if (!xe_memory_operand(ctx, ins, d, r, op, c, form->space)) return 0;
        } else if (r->kind == 7) {
            if (op->kind != 3 || (!op->unknown && op->value != r->literal)) return 0;
        } else {
            if (op->kind != 3 && !(r->kind == 6 && op->kind == 6)) return 0;
            slot = r->immediate_index;
            if (slot > 1 || !c->immediate_size[slot]) return 0;
            if (op->bits && (!strcmp(form->name, "push") && op->bits >= 16 ? op->bits != (int)xe_bits(ctx, d, c) : op->bits != (int)c->immediate_size[slot] * 8))
                return 0;
            if (!slot && c->immediate_register) {
                unsigned mask = ctx->mode == 64 ? 0xf0u : 0x70u;
                if (!op->unknown && op->value >= 16 && (op->value & mask) != (c->immediate[0] & mask)) return 0;
                c->immediate[0] = (c->immediate[0] & mask) | (op->value & (255u ^ mask));
            } else c->immediate[slot] = op->value;
            c->immediate_unknown[slot] = op->unknown;
            c->relative[slot] = r->kind == 4;
            c->signed_immediate[slot] =
                (r->flags & 1) != 0 &&
                (!strcmp(form->name, "mov") || !strcmp(form->name, "push") || !strcmp(form->name, "imul") || !strcmp(form->name, "add") || !strcmp(form->name, "adc") ||
                 !strcmp(form->name, "sub") || !strcmp(form->name, "sbb") || !strcmp(form->name, "cmp") || !strcmp(form->name, "and") || !strcmp(form->name, "or") ||
                 !strcmp(form->name, "xor") || !strcmp(form->name, "test") || !strncmp(form->name, "ccmp", 4) || !strncmp(form->name, "ctest", 5));
            if (c->signed_immediate[slot] && r->kind == 3) {
                size_t oi;
                if (!strcmp(form->name, "push") && c->immediate_size[slot] * 8 >= xe_bits(ctx, d, c)) c->signed_immediate[slot] = false;
                for (oi = 0; oi < count; ++oi)
                    if ((ops[oi].kind == 1 && ops[oi].reg->cls <= 4) || (ops[oi].kind == 2 && ops[oi].bits)) {
                        if (ops[oi].bits <= (int)c->immediate_size[slot] * 8) c->signed_immediate[slot] = false;
                        break;
                    }
            }
            if (r->kind == 4 && ins->width == 1 && c->immediate_size[slot] != (unsigned)(!strcmp(form->name, "xbegin") ? 2 : 1)) return 0;
            if (r->kind == 4 && ins->width == 2 && c->immediate_size[slot] == (unsigned)(!strcmp(form->name, "xbegin") ? 2 : 1)) return 0;
            if (r->kind == 4 && c->immediate_size[slot] > 1 && !ins->operand_size && strcmp(form->name, "xbegin") &&
                c->immediate_size[slot] != (unsigned)(ctx->mode == 16 ? 2 : 4))
                return 0;
            if (op->kind == 6) {
                c->immediate[1] = op->selector;
                c->immediate_size[1] = 2;
            }
        }
    }
    while (used < count && ops[used].kind == 0) ++used;
    if (used + 1 == count && ops[used].kind == 1 && ops[used].reg->id == CDISASM_X86_REG_XMM0 &&
        (!strcmp(form->name, "blendvpd") || !strcmp(form->name, "blendvps") || !strcmp(form->name, "pblendvb") || !strcmp(form->name, "sha256rnds2")))
        ++used;
    if (used + 1 == count && !strcmp(form->name, "movdir64b") && ops[used].kind == 2 && count == 3 && ops[0].reg && ops[used].base == ops[0].reg && !ops[used].index &&
        !ops[used].value && !ops[used].rip && (!ops[used].bits || ops[used].bits == 512))
        ++used;
    if (used != count) return 0;
    if (ins->encoding_space == 5 && !c->field[7]) return 0;
    if (ins->nd >= 0 && c->field[18] != ins->nd) return 0;
    {
        bool zu = false, ndd = false;
        for (i = 0; i < d->operand_count; ++i) {
            const cdisasm_x86_gen_operand *r = &cdisasm_x86_gen_operands[d->first_operand + i];
            if (r->source == 5 || r->source == 6) {
                ndd = true;
                break;
            }
        }
        zu = (d->flags & 2) && c->field[18] && !ndd;
        if (zu != ins->zu) return 0;
    }
    if (c->dfv >= 0 && !(d->special_flags & 256)) return 0;
    if (d->special_flags & 256) {
        unsigned flags = c->dfv >= 0 ? (unsigned)c->dfv : 0;
        c->field[20] = (uint8_t)(flags >> 3);
        c->field[21] = (uint8_t)(flags & 7);
    }
    if (ins->nf) {
        if (!(d->flags & 2)) return 0;
        c->field[19] = 1;
    } else if (c->field[19] && !(d->flags & 4) && strncmp(form->name, "cfcmov", 6)) return 0;
    if (form->space == 2) {
        if ((d->special_flags & 2) && !c->mask) return 0;
        if (c->mask && !(d->special_flags & (1 | 2 | 512)) && !apx) return 0;
        if (c->zero && (!(d->special_flags & 64) || !c->mask)) return 0;
        if (apx) {
            if (c->mask || c->zero || c->broadcast || c->round >= 0 || c->sae) return 0;
        } else {
            c->field[17] = (uint8_t)c->mask;
            c->field[16] = (uint8_t)c->zero;
            c->field[15] = 0;
        }
        if (c->broadcast) {
            if (!(d->special_flags & 16)) return 0;
            c->field[15] = 1;
        }
        if (c->round >= 0) {
            if (!(d->special_flags & 4) || c->mod != 3) return 0;
            c->field[15] = 1;
            c->field[13] = (uint8_t)c->round;
        } else if (c->sae) {
            if (!(d->special_flags & (4 | 8)) || c->mod != 3) return 0;
            c->field[15] = 1;
        }
    } else if (c->mask || c->zero || (c->broadcast && !c->valid_broadcast) || c->round >= 0 || c->sae) return 0;
    return xe_emit_candidate(ctx, ins, d, form, c);
}

int xc_encode_x86_extra(xc_context *ctx, const xc_instruction *ins)
{
    xe_operand operands[8];
    xe_candidate best;
    size_t i;
    bool named = false, have = false, ambiguous = false, far_mnemonic = false, movabs = false, wait_prefix = false;
    unsigned ignored_repeat = 0;
    int untyped_size = 0;
    bool longest = ins->width == 2 || (!ins->width && ctx->encoding == XXASM_ENCODING_LONGEST);
    xc_instruction aliased = *ins;
    cdisasm_decode_flags decode_flags;
    char alias[64];
    static const struct {
        const char *from, *to;
    } aliases[] = {{"e", "z"},   {"ne", "nz"}, {"ae", "nb"}, {"nc", "nb"}, {"c", "b"},   {"nae", "b"}, {"na", "be"},
                   {"a", "nbe"}, {"pe", "p"},  {"po", "np"}, {"nge", "l"}, {"ge", "nl"}, {"ng", "le"}, {"g", "nle"}};
    const char *condition = NULL, *prefix = NULL;
    char normalized[80];
    size_t length = strlen(ins->mnemonic);
    if (length >= sizeof(normalized)) return -1;
    for (i = 0; i <= length; ++i) normalized[i] = (char)tolower((unsigned char)ins->mnemonic[i]);
    aliased.mnemonic = normalized;
    ins = &aliased;
    /* These legacy zero-operand instructions accept a redundant REP byte in
     * flat-binary assemblers. Encode and validate the unprefixed catalog form,
     * then retain the requested byte even when the disassembler ignores it. */
    if ((!strcmp(normalized, "monitor") || !strcmp(normalized, "vmcall")) && ins->repeat == 3 && !ins->count) {
        ignored_repeat = ins->repeat;
        aliased.repeat = 0;
    } else if (!strcmp(normalized, "sfence") && ins->repeat == 2 && !ins->count) {
        ignored_repeat = ins->repeat;
        aliased.repeat = 0;
    }
    if (!strncmp(normalized, "setzu", 5)) {
        memmove(normalized + 3, normalized + 5, strlen(normalized + 5) + 1);
        aliased.zu = true;
    } else if (!strcmp(normalized, "imulzu")) {
        strcpy(normalized, "imul");
        aliased.zu = true;
    }
    far_mnemonic = !strcmp(normalized, "call_far") || !strcmp(normalized, "jmp_far");
    /* The waiting x87 spellings are FWAIT followed by their non-waiting
     * counterparts. The catalog contains the latter as ordinary forms. */
    if (!strcmp(normalized, "fstcw") || !strcmp(normalized, "fstsw") || !strcmp(normalized, "fstenv") || !strcmp(normalized, "fsave")) {
        memmove(normalized + 1, normalized, strlen(normalized) + 1);
        normalized[0] = 'f';
        normalized[1] = 'n';
        wait_prefix = true;
    }
    movabs = !strcmp(normalized, "movabs");
    if (movabs) {
        if (ctx->mode != 64 || ins->width == 1) return -1;
        strcpy(normalized, "mov");
        aliased.width = 2;
        longest = true;
    }
    if (!strncmp(normalized, "rep_", 4) || !strncmp(normalized, "repe_", 5) || !strncmp(normalized, "repne_", 6)) {
        size_t skip = !strncmp(normalized, "repne_", 6) ? 6 : !strncmp(normalized, "repe_", 5) ? 5 : 4;
        if (!aliased.repeat) aliased.repeat = skip == 6 ? 2 : 3;
        memmove(normalized, normalized + skip, strlen(normalized + skip) + 1);
    }
    {
        static const struct {
            const char *from, *to;
        } spellings[] = {{"mov_cr", "mov"},          {"mov_dr", "mov"},         {"movsd_xmm", "movsd"},      {"cmpsd_xmm", "cmpsd"},   {"call_near", "call"},
                         {"call_far", "call"},       {"jmp_far", "jmp"},        {"ret_near", "ret"},         {"ret_far", "retf"},      {"bextr_xop", "bextr"},
                         {"pextrw_sse4", "pextrw"},  {"vpextrw_c5", "vpextrw"}, {"syscall_amd", "syscall"},  {"sysret_amd", "sysret"}, {"prefetch_exclusive", "prefetch"},
                         {"fdisi8087_nop", "fdisi"}, {"feni8087_nop", "feni"},  {"fsetpm287_nop", "fsetpm"}, {"wait", "fwait"},        {"xlatb", "xlat"},
                         {"fndisi", "fdisi"},        {"fneni", "feni"},         {"fnsetpm", "fsetpm"}};
        for (i = 0; i < sizeof(spellings) / sizeof(spellings[0]); ++i)
            if (!strcmp(normalized, spellings[i].from)) {
                strcpy(normalized, spellings[i].to);
                break;
            }
    }
    length = strlen(normalized);
    if (length > 5 && !strcmp(normalized + length - 5, "_lock")) {
        normalized[length - 5] = 0;
        aliased.lock = 1;
    }
    if (ins->rex && ctx->mode != 64) return xc_error(ctx, "REX prefix requires x86-64 mode");
    if (!strncmp(ins->mnemonic, "cfcmov", 6)) {
        prefix = "cfcmov";
        condition = ins->mnemonic + 6;
    } else if (!strncmp(ins->mnemonic, "ccmp", 4)) {
        prefix = "ccmp";
        condition = ins->mnemonic + 4;
    } else if (!strncmp(ins->mnemonic, "ctest", 5)) {
        prefix = "ctest";
        condition = ins->mnemonic + 5;
    } else if (!strncmp(ins->mnemonic, "cmov", 4)) {
        prefix = "cmov";
        condition = ins->mnemonic + 4;
    } else if (!strncmp(ins->mnemonic, "set", 3)) {
        prefix = "set";
        condition = ins->mnemonic + 3;
    } else if (ins->mnemonic[0] == 'j') {
        prefix = "j";
        condition = ins->mnemonic + 1;
    }
    if (condition)
        for (i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i)
            if (xc_equal(condition, aliases[i].from)) {
                (void)snprintf(alias, sizeof(alias), "%s%s", prefix, aliases[i].to);
                aliased.mnemonic = alias;
                break;
            }
    ins = &aliased;
    if (ins->count > 8) return xc_error(ctx, "too many x86 operands");
    if (cdisasm_cpu_decode_flag_mask(ctx->processor, ctx->mode, &decode_flags) != CDISASM_STATUS_OK) return -1;
    if (!ins->count && (!strcmp(ins->mnemonic, "loadall286") || !strcmp(ins->mnemonic, "loadall") || !strcmp(ins->mnemonic, "vmgexit") ||
                        (!strcmp(ins->mnemonic, "montmul") && ctx->mode == 64))) {
        static const uint8_t loadall286[] = {0x0f, 0x05}, loadall[] = {0x0f, 0x07}, vmgexit[] = {0xf3, 0x0f, 0x01, 0xd9}, montmul[] = {0xf3, 0x0f, 0xa6, 0xc0};
        const uint8_t *code = !strcmp(ins->mnemonic, "loadall286") ? loadall286
                              : !strcmp(ins->mnemonic, "loadall")  ? loadall
                              : !strcmp(ins->mnemonic, "montmul")  ? montmul
                                                                   : vmgexit;
        size_t size = code == vmgexit || code == montmul ? sizeof(vmgexit) : sizeof(loadall);
        cdisasm_x86_instruction decoded;
        if (ins->lock || ins->rex || ins->operand_size || ins->address_size || ins->segment || ins->nd >= 0 || ins->nf || ins->zu || ins->direction ||
            ins->encoding_space > 1 || (ins->repeat && (ins->repeat != 3 || (code != vmgexit && code != montmul))))
            return -1;
        if (cdisasm_decode(ctx->processor, ctx->mode, code, size, ctx->pc, &decode_flags, &decoded) != size || !xe_name_matches(decoded.name_id, ins->mnemonic))
            return -1;
        ctx->size = size;
        memcpy(ctx->bytes, code, size);
        return 1;
    }
    for (i = 0; i < sizeof(xe_forms) / sizeof(xe_forms[0]); ++i)
        if (xc_equal(ins->mnemonic, xe_forms[i].name)) {
            named = true;
            break;
        }
    if (!named) return -1;
    for (i = 0; i < ins->count; ++i)
        if (!xe_parse(ctx, ins->operands[i], &operands[i])) return 0;
    if (!ins->count && (!strcmp(ins->mnemonic, "fxch") || !strcmp(ins->mnemonic, "fucom") || !strcmp(ins->mnemonic, "fucomp"))) {
        memset(&operands[0], 0, sizeof(operands[0]));
        operands[0].kind = 1;
        operands[0].reg = xe_reg("st1");
        operands[0].bits = operands[0].reg->bits;
        operands[0].round = operands[0].dfv = -1;
        aliased.count = 1;
    } else if (!ins->count && (!strcmp(ins->mnemonic, "faddp") || !strcmp(ins->mnemonic, "fdivp") || !strcmp(ins->mnemonic, "fdivrp") ||
                               !strcmp(ins->mnemonic, "fmulp") || !strcmp(ins->mnemonic, "fsubp") || !strcmp(ins->mnemonic, "fsubrp"))) {
        memset(operands, 0, sizeof(operands[0]) * 2);
        operands[0].kind = operands[1].kind = 1;
        operands[0].reg = xe_reg("st1");
        operands[1].reg = xe_reg("st0");
        operands[0].bits = operands[0].reg->bits;
        operands[1].bits = operands[1].reg->bits;
        operands[0].round = operands[0].dfv = operands[1].round = operands[1].dfv = -1;
        aliased.count = 2;
    }
    /* WORD/DWORD on x87 environment and save operands selects the 16/32-bit
     * environment layout, whose actual memory footprint is much larger. */
    if (ins->count == 1 && operands[0].kind == 2 &&
        (!strcmp(ins->mnemonic, "fldenv") || !strcmp(ins->mnemonic, "fnstenv") || !strcmp(ins->mnemonic, "frstor") || !strcmp(ins->mnemonic, "fnsave")) &&
        (operands[0].bits == 16 || operands[0].bits == 32)) {
        if (ins->operand_size && ins->operand_size != operands[0].bits) return -1;
        aliased.operand_size = operands[0].bits;
        operands[0].bits = 0;
    }
    (void)xe_string_normalize(ctx, &aliased, operands);
    if (far_mnemonic && ins->count) operands[0].far = true;
    if (strcmp(ins->mnemonic, "call") && strcmp(ins->mnemonic, "jmp"))
        for (i = 0; i < ins->count; ++i)
            if (operands[i].far) return -1;
    if (!strcmp(ins->mnemonic, "mov") && ins->count == 2 && operands[0].reg && operands[0].reg->cls == 17 && operands[1].reg && operands[1].reg->cls == 3) {
        for (i = 0; i < sizeof(xe_registers) / sizeof(xe_registers[0]); ++i)
            if (xe_registers[i].cls == 2 && xe_registers[i].number == operands[1].reg->number) {
                operands[1].reg = &xe_registers[i];
                operands[1].bits = 16;
                break;
            }
    }
    if (ins->count == 1 && operands[0].kind == 6) {
        operands[1] = operands[0];
        operands[1].value = operands[0].selector;
        operands[1].bits = 16;
        operands[0].kind = operands[1].kind = 3;
        aliased.count = 2;
    }
    if (!strcmp(ins->mnemonic, "call") || !strcmp(ins->mnemonic, "jmp")) {
        bool far = ins->count == 2 && operands[0].kind == 3 && operands[1].kind == 3;
        for (i = 0; i < ins->count; ++i)
            if (operands[i].far || (operands[i].kind == 2 && (operands[i].bits == 48 || operands[i].bits == 80))) far = true;
        if (far && ins->count) {
            int bits = ins->operand_size;
            if (!bits && operands[0].bits) bits = operands[0].bits - (operands[0].kind == 2 ? 16 : 0);
            if (!bits) bits = ctx->mode == 16 ? 16 : 32;
            aliased.operand_size = bits;
            if (operands[0].kind == 2 && !operands[0].bits) operands[0].bits = bits + 16;
        }
    }
    if (ins->count && operands[0].kind == 2 && !operands[0].bits &&
        (!strcmp(ins->mnemonic, "push") || !strcmp(ins->mnemonic, "pop") || !strcmp(ins->mnemonic, "call") || !strcmp(ins->mnemonic, "jmp")))
        operands[0].bits = ins->operand_size ? ins->operand_size : (int)ctx->mode;
    if (!strcmp(ins->mnemonic, "push") && ins->count == 1 && operands[0].kind == 3 && operands[0].bits >= 16 && !ins->operand_size)
        aliased.operand_size = operands[0].bits;
    if (ins->direction) {
        if (ins->count != 2 || (ins->direction == 1 && operands[0].kind != 1) || (ins->direction == 2 && operands[1].kind != 1)) return -1;
    }
    if (ins->count == 2 && operands[0].kind == 2 && !operands[0].bits && operands[1].kind == 3 && !ins->operand_size) return -1;
    memset(&best, 0, sizeof(best));
    for (i = 0; i < sizeof(xe_forms) / sizeof(xe_forms[0]); ++i) {
        const cdisasm_x86_gen_descriptor *d = &cdisasm_x86_gen_descriptors[i];
        int osz, w;
        if (!xc_equal(ins->mnemonic, xe_forms[i].name)) continue;
        for (osz = 0; osz != 2; ++osz)
            for (w = 0; w != (ctx->mode == 64 || xe_forms[i].space ? 2 : 1); ++w) {
                xe_candidate candidate;
                cdisasm_x86_instruction decoded;
                if (!xe_try(ctx, ins, d, &xe_forms[i], operands, ins->count, osz, w, &candidate)) continue;
                if (movabs && candidate.immediate_size[0] != 8) {
                    size_t operand_index;
                    bool absolute = false;
                    if (candidate.address != 64) continue;
                    for (operand_index = 0; operand_index < d->operand_count; ++operand_index)
                        if (cdisasm_x86_gen_operands[d->first_operand + operand_index].source == 10) absolute = true;
                    if (!absolute) continue;
                }
                if (cdisasm_decode(ctx->processor, ctx->mode, candidate.code, candidate.size, ctx->pc, &decode_flags, &decoded) != candidate.size) continue;
                if (decoded.name_id != d->name_id && !xe_name_matches(decoded.name_id, xe_forms[i].name)) continue;
                if (candidate.untyped_memory_size) {
                    if (untyped_size && untyped_size != candidate.untyped_memory_size) ambiguous = true;
                    untyped_size = candidate.untyped_memory_size;
                }
                /* Prefer a representable address over a truncated layout placeholder.
                 * An explicit short request retains its shortest range diagnostic. */
                if (!have || (ins->width != 1 && best.invalid_range && !candidate.invalid_range) ||
                    ((ins->width == 1 || best.invalid_range == candidate.invalid_range) && (longest ? candidate.size > best.size : candidate.size < best.size))) {
                    best = candidate;
                    have = true;
                }
            }
    }
    if (!have) return -1;
    if (best.invalid_range && ctx->final) return xc_error(ctx, "requested short x86 encoding exceeds operand range");
    if (ambiguous && !ins->operand_size && !xc_equal(ins->mnemonic, "jmp") && !xc_equal(ins->mnemonic, "call") && !xc_equal(ins->mnemonic, "push") &&
        !xc_equal(ins->mnemonic, "pop") && strcmp(ins->mnemonic, "fldenv") && strcmp(ins->mnemonic, "fnstenv") && strcmp(ins->mnemonic, "frstor") &&
        strcmp(ins->mnemonic, "fnsave"))
        return -1;
    if (wait_prefix) {
        if (best.size >= 15) return -1;
        memmove(best.code + 1, best.code, best.size);
        best.code[0] = 0x9b;
        ++best.size;
    }
    if (ignored_repeat) {
        if (best.size >= 15) return -1;
        memmove(best.code + 1, best.code, best.size);
        best.code[0] = ignored_repeat == 2 ? 0xf2 : 0xf3;
        ++best.size;
        ctx->catalog_verified = true;
    }
    ctx->size = best.size;
    memcpy(ctx->bytes, best.code, best.size);
    return 1;
}
