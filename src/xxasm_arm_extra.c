/* Copyright (c) 2026 hors<horsicq@gmail.com> */

#include "xxasm_internal.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_USE_EXTRA_OPCODES
#if !defined(CDISASM_ARM_HAS_FORM_VALIDATION) || !defined(CDISASM_ARM_HAS_ALIAS_VALIDATION)
#error "XXASM_USE_EXTRA_OPCODES requires cdisasm ARM form and alias validation APIs"
#endif
#include "xxasm_decimal.inc"
#include "xxasm_arm_sve.inc"
#include "xxasm_arm_native.inc"
#include "xxasm_arm_scalar.inc"

typedef struct xc_arm_form {
    uint32_t mask, value, recipe_first;
    uint16_t recipe_count, form_id;
    uint8_t mode, width;
    uint16_t name_id;
    uint32_t condition_mask;
    uint16_t alias_id;
    uint8_t target_kind;
    uint8_t flags_suffix;
    uint8_t group_count;
    uint8_t optional_xm;
} xc_arm_form;

typedef struct xc_arm_numeric_semantic {
    uint32_t recipe_index;
    uint16_t form_id;
    int16_t multiplier, addend;
    uint8_t is_signed, transform;
} xc_arm_numeric_semantic;

typedef struct xc_arm_alias_equation {
    uint16_t alias_id;
    uint32_t row;
    uint8_t rhs;
} xc_arm_alias_equation;

typedef struct xc_arm_form_equation {
    uint16_t form_id;
    uint32_t row;
    uint8_t rhs;
} xc_arm_form_equation;

typedef struct xc_arm_apple_opcode {
    const char *name;
    uint32_t value;
    uint16_t name_id;
    uint8_t operand_form;
} xc_arm_apple_opcode;

typedef struct xc_arm_sysreg {
    const char *name;
    uint16_t code;
    uint8_t access;
} xc_arm_sysreg;

#include "xxasm_arm_extra_sysregs.inc"

#include "xxasm_arm_extra_generated.inc"

/* Transform reads record exact input fields, including conditional reads.
 * The inverse engine enumerates a transform's remaining field values, rather
 * than searching instruction words or consulting preassembled witnesses. */
static uint32_t xc_arm_read(uint32_t word, unsigned shift, uint32_t mask, uint32_t *dependencies)
{
    if (shift >= 32) return 0;
    *dependencies |= mask << shift;
    return (word >> shift) & mask;
}

#include "xxasm_arm_extra_transforms.inc"

typedef struct xc_arm_bits {
    uint32_t row[32];
    uint32_t rhs;
} xc_arm_bits;

typedef struct xc_arm_affine {
    uint32_t bits[64];
    uint64_t constant;
    unsigned width;
} xc_arm_affine;

typedef struct xc_arm_search {
    xc_context *ctx;
    const xc_arm_form *form;
    const char *text;
    size_t mnemonic_length;
    bool input_unresolved;
    uint32_t result;
    unsigned long steps;
} xc_arm_search;

static int xc_arm_equation(xc_arm_bits *state, uint32_t row, unsigned value)
{
    unsigned bit, other;
    value &= 1;
    for (bit = 0; bit < 32; ++bit) {
        uint32_t pivot = UINT32_C(1) << bit;
        if ((row & pivot) && state->row[bit]) {
            row ^= state->row[bit];
            value ^= (state->rhs >> bit) & 1;
        }
    }
    for (bit = 0; bit < 32; ++bit) {
        uint32_t pivot = UINT32_C(1) << bit;
        if (row & pivot) {
            state->row[bit] = row;
            if (value) state->rhs |= pivot;
            else state->rhs &= ~pivot;
            for (other = 0; other < 32; ++other) {
                if (other != bit && (state->row[other] & pivot)) {
                    state->row[other] ^= row;
                    if (value) state->rhs ^= UINT32_C(1) << other;
                }
            }
            return 1;
        }
    }
    return value == 0;
}

static int xc_arm_assign(xc_arm_bits *state, uint32_t mask, uint32_t value)
{
    unsigned bit;
    for (bit = 0; bit < 32; ++bit)
        if ((mask & (UINT32_C(1) << bit)) && !xc_arm_equation(state, UINT32_C(1) << bit, (value >> bit) & 1)) return 0;
    return 1;
}

static uint32_t xc_arm_known(const xc_arm_bits *state)
{
    uint32_t mask = 0;
    unsigned bit;
    for (bit = 0; bit < 32; ++bit)
        if (state->row[bit] == (UINT32_C(1) << bit)) mask |= UINT32_C(1) << bit;
    return mask;
}

static int xc_arm_expression(uint32_t id, xc_arm_affine *result)
{
    xc_arm_affine stack[8];
    unsigned count = 0, i, bit;
    const cdisasm_arm_asmgen_span *program;
    if (id >= sizeof(cdisasm_arm_asmgen_programs) / sizeof(cdisasm_arm_asmgen_programs[0])) return 0;
    program = &cdisasm_arm_asmgen_programs[id];
    for (i = 0; i < program->count; ++i) {
        const cdisasm_arm_asmgen_bc *op = &cdisasm_arm_asmgen_bytecode[program->first + i];
        if (op->opcode == 2) {
            if (count == 8 || op->a < 0 || op->b <= 0 || op->a + op->b > 32) return 0;
            memset(&stack[count], 0, sizeof(stack[count]));
            stack[count].width = (unsigned)op->b;
            for (bit = 0; bit < (unsigned)op->b; ++bit) stack[count].bits[bit] = UINT32_C(1) << ((unsigned)op->a + bit);
            ++count;
        } else if (op->opcode == 17) {
            if (!count) return 0;
            stack[count - 1].constant ^= arm_asmgen_width_mask((uint8_t)stack[count - 1].width);
        } else if (op->opcode == 41 || op->opcode == 40) {
            xc_arm_affine *a, *b;
            unsigned width;
            if (count < 2) return 0;
            a = &stack[count - 2];
            b = &stack[count - 1];
            if (op->opcode == 41) {
                width = a->width > b->width ? a->width : b->width;
                for (bit = 0; bit < width; ++bit) a->bits[bit] ^= b->bits[bit];
                a->constant ^= b->constant;
                a->width = width;
            } else {
                width = a->width + b->width;
                if (width > 64) return 0;
                for (bit = width; bit-- > b->width;) a->bits[bit] = a->bits[bit - b->width];
                for (bit = 0; bit < b->width; ++bit) a->bits[bit] = b->bits[bit];
                a->constant = (a->constant << b->width) | b->constant;
                a->width = width;
            }
            --count;
        } else return 0;
    }
    if (count != 1) return 0;
    *result = stack[0];
    return 1;
}

static int xc_arm_number(const char *text, size_t position, uint64_t *value, size_t *end)
{
    size_t cursor = position;
    int negative = 0;
    unsigned base = 10, digits = 0;
    uint64_t number = 0;
    if (text[cursor] == '-' || text[cursor] == '+') {
        negative = text[cursor] == '-';
        ++cursor;
    }
    if (!isdigit((unsigned char)text[cursor])) return 0;
    if (text[cursor] == '0' && (text[cursor + 1] == 'x' || text[cursor + 1] == 'X')) {
        base = 16;
        cursor += 2;
    }
    for (;;) {
        unsigned char c = (unsigned char)text[cursor];
        unsigned digit = c >= '0' && c <= '9'   ? (unsigned)(c - '0')
                         : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a') + 10u
                         : c >= 'A' && c <= 'F' ? (unsigned)(c - 'A') + 10u
                                                : 16u;
        if (digit >= base) break;
        if (number > (UINT64_MAX - digit) / base) return 0;
        number = number * base + digit;
        ++cursor;
        ++digits;
    }
    if (!digits) return 0;
    *value = negative ? UINT64_C(0) - number : number;
    *end = cursor;
    return 1;
}

static int xc_arm_input_value(xc_arm_search *search, size_t position, uint64_t *value, size_t *end)
{
    size_t cursor = position;
    char expression[512];
    xc_context temporary = *search->ctx;
    xxasm_error error = {0};
    search->input_unresolved = false;
    /* A shorter mnemonic must not consume the rest of another mnemonic as
     * an unresolved label during layout (B versus BXJ, for example). */
    if (position < search->mnemonic_length) return 0;
    if (xc_arm_number(search->text, position, value, end) &&
        (!search->text[*end] || !strchr("+-*/%&|^<>", search->text[*end]) ||
         (search->text[*end] == '/' && (search->text[*end + 1] == 'z' || search->text[*end + 1] == 'm') && position &&
          (search->text[position - 1] == 'p' || (position > 1 && search->text[position - 1] == 'n' && search->text[position - 2] == 'p')))))
        return 1;
    while (search->text[cursor] && !strchr(",[]{}!", search->text[cursor])) ++cursor;
    if (cursor == position || cursor - position >= sizeof(expression)) return 0;
    memcpy(expression, search->text + position, cursor - position);
    expression[cursor - position] = 0;
    temporary.error = &error;
    temporary.unresolved = false;
    if (!xc_eval(&temporary, expression, value)) return 0;
    search->ctx->unresolved |= temporary.unresolved;
    search->input_unresolved = temporary.unresolved;
    *end = cursor;
    return 1;
}

/* Architectural Z-register ranges also accept their expanded list spelling.
 * Check every intervening register before matching the range's last endpoint. */
static int xc_arm_expanded_range(const char *text, size_t position, size_t *end)
{
    size_t first = position, cursor, last_start = 0;
    unsigned long previous;
    unsigned count = 1;
    char type, *last;
    while (first && text[first] != '{') --first;
    if (text[first] != '{' || text[first + 1] != 'z' || !isdigit((unsigned char)text[first + 2])) return 0;
    previous = strtoul(text + first + 2, &last, 10);
    if (previous > 31) return 0;
    type = last[0] == '.' ? last[1] : 0;
    if ((type && !strchr("bhsdq", type)) || (size_t)(last - text) + (type ? 2u : 0u) != position) return 0;
    cursor = position;
    while (text[cursor] == ',') {
        unsigned long reg;
        last_start = ++cursor;
        if (text[cursor++] != 'z' || !isdigit((unsigned char)text[cursor])) return 0;
        reg = strtoul(text + cursor, &last, 10);
        if (reg > 31 || reg != ((previous + 1) & 31u) || (type && (last[0] != '.' || last[1] != type))) return 0;
        cursor = (size_t)(last - text) + (type ? 2u : 0u);
        previous = reg;
        if (++count > 32) return 0;
    }
    if (count < 2 || text[cursor] != '}') return 0;
    *end = last_start;
    return 1;
}

static int xc_arm_legacy_register(const char *text, size_t position, size_t *length)
{
    static const struct {
        const char *name;
        int number;
    } aliases[] = {{"sb", 9}, {"sl", 10}, {"fp", 11}, {"ip", 12}, {"sp", 13}, {"lr", 14}, {"pc", 15}};
    size_t index;
    if (position && (isalnum((unsigned char)text[position - 1]) || text[position - 1] == '_')) return -1;
    if (tolower((unsigned char)text[position]) == 'r' && isdigit((unsigned char)text[position + 1])) {
        unsigned number = (unsigned)(text[position + 1] - '0');
        size_t size = 2;
        if (isdigit((unsigned char)text[position + 2])) {
            number = number * 10u + (unsigned)(text[position + 2] - '0');
            ++size;
        }
        if (number >= 9 && number <= 15 && !isalnum((unsigned char)text[position + size]) && text[position + size] != '_') {
            *length = size;
            return (int)number;
        }
    }
    for (index = 0; index < sizeof(aliases) / sizeof(aliases[0]); ++index) {
        const char *name = aliases[index].name;
        if (tolower((unsigned char)text[position]) == name[0] && tolower((unsigned char)text[position + 1]) == name[1] && !isalnum((unsigned char)text[position + 2]) &&
            text[position + 2] != '_') {
            *length = 2;
            return aliases[index].number;
        }
    }
    return -1;
}

static int xc_arm_match(xc_arm_search *search, size_t position, const char *fragment, size_t *end, bool floating)
{
    size_t at = 0;
    while (fragment[at]) {
        unsigned char c = (unsigned char)fragment[at];
        if (isspace(c)) {
            ++at;
            continue;
        }
        if (c == '-' && !fragment[at + 1] && search->text[position] == ',' && search->form->mode == 3) return xc_arm_expanded_range(search->text, position, end);
        if (search->form->mode != 3) {
            size_t fragment_length, input_length;
            int fragment_register = xc_arm_legacy_register(fragment, at, &fragment_length);
            int input_register = xc_arm_legacy_register(search->text, position, &input_length);
            if (fragment_register >= 0 && fragment_register == input_register) {
                at += fragment_length;
                position += input_length;
                continue;
            }
        }
        if (fragment[at] == '.' && (fragment[at + 1] == 'w' || fragment[at + 1] == 'n') && !fragment[at + 2] && search->form->mode == 2 &&
            search->text[position] != '.') {
            at += 2;
            continue;
        }
        if (isdigit(c) || ((c == '-' || c == '+') && isdigit((unsigned char)fragment[at + 1]))) {
            uint64_t expected, actual;
            size_t expected_end, actual_end;
            if (!xc_arm_number(fragment, at, &expected, &expected_end)) return 0;
            if (position && search->text[position - 1] == '#' && (floating || fragment[expected_end] == '.')) {
                if (!xc_decimal_equal(fragment, at, search->text, position, &expected_end, &actual_end)) return 0;
            } else {
                if (!xc_arm_number(search->text, position, &actual, &actual_end)) {
                    if (!xc_arm_input_value(search, position, &actual, &actual_end)) return 0;
                    if (!search->input_unresolved && expected != actual) return 0;
                } else if (expected != actual) return 0;
            }
            at = expected_end;
            position = actual_end;
        } else {
            if (tolower(c) != tolower((unsigned char)search->text[position])) return 0;
            ++at;
            ++position;
        }
    }
    *end = position;
    return 1;
}

static int xc_arm_numeric_inverse(xc_arm_search *search, xc_arm_bits *state, const cdisasm_arm_asmgen_recipe_op *op, size_t position, size_t *end)
{
    xc_arm_affine expression;
    uint64_t value;
    unsigned bit, skip = op->opcode == CDISASM_ARM_ASMGEN_UINT_RSHIFT1 ? 1 : 0;
    unsigned width;
    size_t low = 0, high = sizeof(xc_arm_numeric_semantics) / sizeof(xc_arm_numeric_semantics[0]);
    uint32_t recipe_index = (uint32_t)(op - cdisasm_arm_asmgen_recipe_ops);
    const xc_arm_numeric_semantic *semantic = NULL;
    search->input_unresolved = false;
    if (!xc_arm_expression(op->value, &expression)) return 0;
    if (search->form->mode == 3 && expression.width == 5 && position && (search->text[position - 1] == 'x' || search->text[position - 1] == 'w') &&
        search->text[position] == 'z' && search->text[position + 1] == 'r' && !isalnum((unsigned char)search->text[position + 2]) && search->text[position + 2] != '_') {
        value = 31;
        *end = position + 2;
    } else if (!xc_arm_input_value(search, position, &value, end)) return 0;
    /* During layout an unknown expression must not be treated as semantic
     * zero: zero can be outside the operand's domain (SSAT starts at one).
     * Leave that operand's encoded bits free until its value is known. */
    if (search->input_unresolved && !search->ctx->final) return 1;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (xc_arm_numeric_semantics[middle].recipe_index < recipe_index) low = middle + 1;
        else high = middle;
    }
    if (low < sizeof(xc_arm_numeric_semantics) / sizeof(xc_arm_numeric_semantics[0]) && xc_arm_numeric_semantics[low].recipe_index == recipe_index &&
        xc_arm_numeric_semantics[low].form_id == search->form->form_id)
        semantic = &xc_arm_numeric_semantics[low];
    if (semantic && semantic->transform == 7) {
        memset(&expression, 0, sizeof(expression));
        expression.width = 4;
        expression.bits[0] = UINT32_C(1) << 19;
        expression.bits[1] = UINT32_C(1) << 20;
        expression.bits[2] = UINT32_C(1) << 21;
        expression.bits[3] = UINT32_C(1) << 11;
    } else if (semantic && semantic->transform == 8) {
        expression.width = 3;
    }
    if (expression.width <= skip) return 0;
    width = expression.width - skip;
    if (semantic) {
        int64_t adjusted;
        if (semantic->transform == 10 && (value == 0 || value > (uint64_t)semantic->addend)) return 0;
        if ((semantic->addend > 0 && (int64_t)value < INT64_MIN + semantic->addend) || (semantic->addend < 0 && (int64_t)value > INT64_MAX + semantic->addend)) return 0;
        adjusted = (int64_t)value - semantic->addend;
        if (semantic->transform == 9 || semantic->transform == 11) {
            unsigned mask = semantic->transform == 11 ? 15u : 31u;
            if (value > mask) return 0;
            adjusted &= mask;
        }
        if (semantic->transform == 2 && value > 31) return 0;
        if (semantic->transform == 4) {
            if (value > 1) return 0;
            adjusted = adjusted * 2 + 1;
        }
        if (semantic->transform == 3) {
            unsigned lsb = search->form->mode == 1 ? (state->rhs >> 7) & 31 : (((state->rhs >> 12) & 7) << 2) | ((state->rhs >> 6) & 3);
            if (value == 0 || value > 32 || value + lsb > 32) return 0;
            adjusted += lsb;
        }
        if (semantic->transform == 5 || semantic->transform == 6) {
            unsigned shift = semantic->transform == 6 ? 2u : (state->rhs >> 5) & 3u;
            if ((shift == 1 || shift == 2) && (value == 0 || value > 32)) return 0;
            if ((shift == 1 || shift == 2) && value == 32) adjusted = 0;
            if (shift == 3 && value == 0) return 0;
        }
        if (semantic->transform == 1) {
            unsigned rotation;
            if (value > UINT32_MAX) return 0;
            for (rotation = 0; rotation < 32; rotation += 2) {
                uint32_t rotated = rotation ? ((uint32_t)value << rotation) | ((uint32_t)value >> (32 - rotation)) : (uint32_t)value;
                xc_arm_bits candidate = *state;
                if (rotated <= 255 && xc_arm_assign(&candidate, 4095, rotated | ((rotation / 2) << 8))) {
                    *state = candidate;
                    return 1;
                }
            }
            return 0;
        }
        if (!semantic->multiplier || (adjusted == INT64_MIN && semantic->multiplier == -1) || adjusted % semantic->multiplier) return 0;
        value = (uint64_t)(adjusted / semantic->multiplier);
    }
    if (op->opcode == CDISASM_ARM_ASMGEN_SINT || (semantic && semantic->is_signed)) {
        if (width < 64 && value > ((UINT64_C(1) << (width - 1)) - 1) && value < UINT64_MAX - ((UINT64_C(1) << (width - 1)) - 1)) return 0;
    } else if (width < 64 && value > ((UINT64_C(1) << width) - 1)) return 0;
    for (bit = 0; bit < width; ++bit)
        if (!xc_arm_equation(state, expression.bits[bit + skip], (unsigned)(((value >> bit) ^ (expression.constant >> (bit + skip))) & 1))) return 0;
    return 1;
}

/* The source grammar exposes MSR's four-bit mask as a bare integer and loses
 * its CPSR/SPSR selector. Assembly names both parts of that operand explicitly. */
static int xc_arm_psr_inverse(xc_arm_search *search, xc_arm_bits *state, size_t position, size_t *end)
{
    static const char fields[] = "cxsf";
    const char *text = search->text + position;
    unsigned saved, mask = 0;
    size_t cursor = 4;
    if (!strncmp(text, "cpsr", 4)) saved = 0;
    else if (!strncmp(text, "spsr", 4)) saved = 1;
    else if (!strncmp(text, "apsr", 4)) {
        saved = 0;
        if (text[cursor] == ',') mask = 8;
        else if (!strncmp(text + cursor, "_nzcvqg,", 8)) {
            mask = 12;
            cursor += 7;
        } else if (!strncmp(text + cursor, "_nzcvq,", 7)) {
            mask = 8;
            cursor += 6;
        } else if (!strncmp(text + cursor, "_g,", 3)) {
            mask = 4;
            cursor += 2;
        } else return 0;
    } else return 0;
    if (!mask) {
        if (text[cursor] == ',') mask = 9; /* Legacy CPSR/SPSR means the f,c fields. */
        else if (text[cursor++] == '_') {
            while (text[cursor] && text[cursor] != ',') {
                const char *field = strchr(fields, text[cursor++]);
                unsigned bit;
                if (!field) return 0;
                bit = 1u << (unsigned)(field - fields);
                if (mask & bit) return 0;
                mask |= bit;
            }
        } else return 0;
    }
    if (!mask || text[cursor] != ',') return 0;
    *end = position + cursor;
    return xc_arm_assign(state, search->form->mode == 1 ? UINT32_C(0x004f0000) : UINT32_C(0x00100f00),
                         search->form->mode == 1 ? ((uint32_t)saved << 22) | ((uint32_t)mask << 16) : ((uint32_t)saved << 20) | ((uint32_t)mask << 8));
}

static int xc_arm_range(int64_t delta, unsigned bits, unsigned alignment, int unsigned_range)
{
    int64_t limit = INT64_C(1) << (bits - (unsigned_range ? 0 : 1));
    return !((uint64_t)delta & (alignment - 1)) && delta < limit && (unsigned_range ? delta >= 0 : delta >= -limit);
}

static int xc_arm_pc_inverse(xc_arm_search *search, xc_arm_bits *state, const cdisasm_arm_asmgen_recipe_op *op, size_t position, size_t *end)
{
    uint64_t target, base = search->ctx->pc;
    int64_t delta;
    uint32_t mask = 0, value = 0, v, s, j1, j2;
    unsigned bits = 0, alignment = 1, unsigned_range = 0;
    if (search->text[position] == '#') ++position;
    if (!xc_arm_input_value(search, position, &target, end)) return 0;
    if (op->opcode == CDISASM_ARM_ASMGEN_BRANCH_TARGET) {
        unsigned kind = search->form->target_kind;
        if (kind == 1 || kind == 2) base += 8;
        else if (kind >= 3 && kind <= 9) base += 4;
        if (kind == 9) base &= ~UINT64_C(3);
        if (search->form->mode != 3) {
            uint32_t distance = (uint32_t)(target - base);
            delta = distance <= INT32_MAX ? (int64_t)distance : (int64_t)distance - INT64_C(4294967296);
        } else delta = (int64_t)(target - base);
        v = (uint32_t)delta;
        switch (kind) {
            case 1:
                mask = 0x00ffffff;
                value = v >> 2;
                bits = 26;
                alignment = 4;
                break;
            case 2:
                mask = 0x01ffffff;
                value = ((v >> 1) & 1) << 24 | ((v >> 2) & 0x00ffffff);
                bits = 26;
                alignment = 2;
                break;
            case 3:
                mask = 0x000002f8;
                value = ((v & 64) << 3) | ((v & 62) << 2);
                bits = 7;
                alignment = 2;
                unsigned_range = 1;
                break;
            case 4:
                mask = 255;
                value = v >> 1;
                bits = 9;
                alignment = 2;
                break;
            case 5:
                mask = 2047;
                value = v >> 1;
                bits = 12;
                alignment = 2;
                break;
            case 6:
                mask = 0x043f2fff;
                value = (((v >> 20) & 1) << 26) | (((v >> 12) & 63) << 16) | (((v >> 18) & 1) << 13) | (((v >> 19) & 1) << 11) | ((v >> 1) & 2047);
                bits = 21;
                alignment = 2;
                break;
            case 7:
            case 8:
            case 9:
                s = (v >> 24) & 1;
                j1 = (~((v >> 23) ^ s)) & 1;
                j2 = (~((v >> 22) ^ s)) & 1;
                mask = kind == 9 ? 0x07ff2ffe : 0x07ff2fff;
                value = (s << 26) | (((v >> 12) & 1023) << 16) | (j1 << 13) | (j2 << 11) | ((v >> 1) & 2047);
                bits = 25;
                alignment = kind == 9 ? 4 : 2;
                break;
            case 10:
            case 12:
                mask = 0x00ffffe0;
                value = (v >> 2) << 5;
                bits = 21;
                alignment = 4;
                break;
            case 11:
                mask = 0x03ffffff;
                value = v >> 2;
                bits = 28;
                alignment = 4;
                break;
            case 13:
                mask = 0x0007ffe0;
                value = (v >> 2) << 5;
                bits = 16;
                alignment = 4;
                break;
            case 14:
                mask = 0x00003fe0;
                value = (v >> 2) << 5;
                bits = 11;
                alignment = 4;
                break;
            default: return 0;
        }
    } else if (op->opcode == CDISASM_ARM_ASMGEN_A64_PC_LABEL) {
        if (op->value == 1) base &= ~UINT64_C(4095);
        delta = (int64_t)(target - base);
        v = (uint32_t)delta;
        if (op->value <= 1) {
            alignment = op->value == 1 ? 4096 : 1;
            if (delta % (int64_t)alignment) return 0;
            delta /= (int64_t)alignment;
            v = (uint32_t)delta;
            mask = 0x60ffffe0;
            value = ((v & 3) << 29) | (((v >> 2) & 0x7ffff) << 5);
            bits = 21;
            alignment = 1;
        } else if (op->value == 2) {
            mask = 0x00ffffe0;
            value = (v >> 2) << 5;
            bits = 21;
            alignment = 4;
        } else return 0;
    } else {
        delta = (int64_t)(base - target);
        v = (uint32_t)delta;
        mask = 0x001fffe0;
        value = (v >> 2) << 5;
        bits = 18;
        alignment = 4;
        unsigned_range = 1;
    }
    if (!search->ctx->unresolved && !xc_arm_range(delta, bits, alignment, (int)unsigned_range)) return 0;
    return xc_arm_assign(state, mask, value);
}

static int xc_arm_solve(xc_arm_search *, const xc_arm_bits *, unsigned, size_t);

/* The catalog expands optional zero offsets/shifts. Their omitted spellings
 * have the same architectural value, so bind the default fields explicitly. */
static int xc_arm_default_operand(xc_arm_search *search, const xc_arm_bits *state, unsigned index, size_t position)
{
    xc_arm_bits next = *state;
    char optional[96];
    size_t used = 0;
    unsigned cursor = index;
    int implicit_index = search->form->optional_xm && search->text[position] == ']';
    if (search->text[position] && search->text[position] != ']') return 0;
    if (implicit_index && !xc_arm_assign(&next, UINT32_C(31) << 16, UINT32_C(31) << 16)) return 0;
    while (cursor < search->form->recipe_count) {
        char fragment[512];
        uint32_t dependencies = 0, unknown;
        size_t length, at;
        const cdisasm_arm_asmgen_recipe_op *op = &cdisasm_arm_asmgen_recipe_ops[search->form->recipe_first + cursor];
        if (op->opcode == CDISASM_ARM_ASMGEN_TEXT && cdisasm_arm_asmgen_text_data[cdisasm_arm_asmgen_text_offsets[op->value]] == ']') break;
        do {
            dependencies = 0;
            length = arm_asmgen_render_recipe(search->form->recipe_first + cursor, 1, next.rhs,
                                              search->form->mode == 1   ? CDISASM_ARM_ISA_A32
                                              : search->form->mode == 2 ? CDISASM_ARM_ISA_T32
                                                                        : CDISASM_ARM_ISA_A64,
                                              search->ctx->pc, 0, 0, fragment, sizeof(fragment), &dependencies);
            unknown = dependencies & ~xc_arm_known(&next);
            if (unknown && !xc_arm_assign(&next, unknown, 0)) return 0;
        } while (unknown);
        if (length == SIZE_MAX || length >= sizeof(fragment)) return 0;
        for (at = 0; at < length; ++at)
            if (!isspace((unsigned char)fragment[at])) {
                if (used + 1 >= sizeof(optional)) return 0;
                optional[used++] = (char)tolower((unsigned char)fragment[at]);
            }
        ++cursor;
    }
    optional[used] = 0;
    if (implicit_index && !strncmp(optional, ",xzr", 4) &&
        (!optional[4] || (!strncmp(optional + 4, ",lsl#", 5) && optional[9] >= '0' && optional[9] <= '4' && !optional[10])))
        return xc_arm_solve(search, &next, cursor, position);
    if (cursor == index ||
        ((!search->text[position] || cursor == search->form->recipe_count || (strcmp(optional, ",#0") && strcmp(optional, ",#-0") && strcmp(optional, ",#0,mulvl"))) &&
         (strcmp(optional, ",lsl#0") && strcmp(optional, ",ror#0"))))
        return 0;
    return xc_arm_solve(search, &next, cursor, position);
}

static int xc_arm_validate(xc_arm_search *search, const xc_arm_bits *state)
{
    const xc_arm_form *form = search->form;
    uint32_t word = state->rhs;
    uint8_t bytes[4];
    unsigned byte;
    cdisasm_arm_instruction decoded;
    if (form->mode == 2 && form->width == 4) word = (word << 16) | (word >> 16);
    if (cdisasm_arm_validate_form(search->ctx->processor, search->ctx->mode, word, form->width, form->form_id) != CDISASM_STATUS_OK) return 0;
    if (form->alias_id && cdisasm_arm_validate_alias(search->ctx->processor, search->ctx->mode, word, form->width, form->form_id, form->alias_id) != CDISASM_STATUS_OK)
        return 0;
    for (byte = 0; byte < form->width; ++byte) bytes[byte] = (uint8_t)(word >> (byte * 8));
    if (cdisasm_arm_decode(search->ctx->processor, search->ctx->mode, bytes, form->width, search->ctx->pc, NULL, &decoded) == form->width) {
        if (decoded.instruction_flags & CDISASM_ARM_INSTRUCTION_FLAG_ILLEGAL) return 0;
        if (decoded.form_id != form->form_id && decoded.name_id != form->name_id && decoded.name_id != xc_arm_forms[form->form_id - 1].name_id) {
            size_t alias_index;
            int related = 0;
            for (alias_index = 0; alias_index < sizeof(xc_arm_forms) / sizeof(xc_arm_forms[0]); ++alias_index) {
                const xc_arm_form *alias = &xc_arm_forms[alias_index];
                size_t equation;
                int bindings = 1;
                if (!alias->alias_id || alias->form_id != form->form_id || alias->name_id != decoded.name_id) continue;
                for (equation = 0; equation < sizeof(xc_arm_alias_equations) / sizeof(xc_arm_alias_equations[0]); ++equation) {
                    const xc_arm_alias_equation *binding = &xc_arm_alias_equations[equation];
                    uint32_t parity;
                    if (binding->alias_id != alias->alias_id) continue;
                    parity = state->rhs & binding->row;
                    parity ^= parity >> 16;
                    parity ^= parity >> 8;
                    parity ^= parity >> 4;
                    parity ^= parity >> 2;
                    parity ^= parity >> 1;
                    if ((parity & 1) != binding->rhs) {
                        bindings = 0;
                        break;
                    }
                }
                if (bindings &&
                    cdisasm_arm_validate_alias(search->ctx->processor, search->ctx->mode, word, form->width, form->form_id, alias->alias_id) == CDISASM_STATUS_OK) {
                    related = 1;
                    break;
                }
            }
            /* A generated opaque leaf must not override a known, unrelated
             * native instruction such as a PC store lowering to multiply. */
            if (!related) return 0;
        }
    } else if (decoded.last_error_id != CDISASM_STATUS_UNSUPPORTED_INSTRUCTION) return 0;
    search->result = word;
    return 1;
}

static int xc_arm_finish(xc_arm_search *search, const xc_arm_bits *state, uint32_t remaining)
{
    xc_arm_bits next;
    uint32_t bit;
    if (xc_arm_validate(search, state)) return 1;
    remaining &= ~xc_arm_known(state);
    if (!remaining) return 0;
    bit = remaining & (UINT32_C(0) - remaining);
    next = *state;
    if (xc_arm_assign(&next, bit, 0) && xc_arm_finish(search, &next, remaining & ~bit)) return 1;
    next = *state;
    return xc_arm_assign(&next, bit, bit) && xc_arm_finish(search, &next, remaining & ~bit);
}

static int xc_arm_transform(xc_arm_search *search, const xc_arm_bits *state, unsigned index, size_t position)
{
    const xc_arm_form *form = search->form;
    uint32_t dependencies = 0, unknown, bit;
    char fragment[512];
    size_t length, end;
    xc_arm_bits next;
    uint8_t opcode = cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].opcode;
    bool floating = opcode == CDISASM_ARM_ASMGEN_A64_SVE_FP_IMM8 || opcode == CDISASM_ARM_ASMGEN_A64_ASIMD_FMOV_IMM8 || opcode == CDISASM_ARM_ASMGEN_A32_VFP_FP_IMM8;
    length = arm_asmgen_render_recipe(form->recipe_first + index, 1, state->rhs,
                                      form->mode == 1   ? CDISASM_ARM_ISA_A32
                                      : form->mode == 2 ? CDISASM_ARM_ISA_T32
                                                        : CDISASM_ARM_ISA_A64,
                                      search->ctx->pc, 0, 0, fragment, sizeof(fragment), &dependencies);
    if ((form->form_id == 819 || form->form_id == 831 || form->form_id == 832 || form->form_id == 1346 || form->form_id == 1358 || form->form_id == 1359) &&
        cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].opcode == CDISASM_ARM_ASMGEN_SELECT &&
        cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1784) {
        /* SHA's two-register forms always use Q registers. The generic
         * grammar selector instead tests the destination's high number bit. */
        fragment[0] = 'q';
        fragment[1] = 0;
        length = 1;
        dependencies = 0;
    }
    if ((form->form_id == 2633 || form->form_id == 2635 || form->form_id == 2639) &&
        cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].opcode == CDISASM_ARM_ASMGEN_SELECT &&
        (cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1444 || cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1445 ||
         cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1447 || cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1448 ||
         cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1456 || cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1457)) {
        unsigned size = xc_arm_read(state->rhs, 22, 3, &dependencies);
        /* Dot products accumulate four byte/halfword elements into S/D. */
        if (size < 2) length = SIZE_MAX;
        else {
            fragment[0] = size == 2 ? 'b' : 'h';
            fragment[1] = 0;
            length = 1;
        }
    }
    if ((form->form_id == 2809 || form->form_id == 2813) && cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].opcode == CDISASM_ARM_ASMGEN_SELECT &&
        (cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1720 || cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1721 ||
         cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1729 || cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].value == 1730)) {
        unsigned size = xc_arm_read(state->rhs, 22, 3, &dependencies);
        /* Polynomial multiplication doubles its input element width. */
        if (size != 1 && size != 3) length = SIZE_MAX;
        else {
            fragment[0] = size == 1 ? 'b' : 's';
            fragment[1] = 0;
            length = 1;
        }
    }
    if (form->form_id == 4497 && cdisasm_arm_asmgen_recipe_ops[form->recipe_first + index].opcode == CDISASM_ARM_ASMGEN_SELECT) {
        static const char *const options[] = {"osh", "nsh", "ish", "sy"};
        const char *option = options[xc_arm_read(state->rhs, 10, 3, &dependencies)];
        length = strlen(option);
        memcpy(fragment, option, length + 1);
    }
    if (opcode == CDISASM_ARM_ASMGEN_SELECT) {
        size_t low = 0, high = sizeof(xc_arm_halfsize_selections) / sizeof(xc_arm_halfsize_selections[0]);
        uint32_t recipe_index = form->recipe_first + index;
        while (low < high) {
            size_t middle = low + (high - low) / 2;
            if (xc_arm_halfsize_selections[middle] < recipe_index) low = middle + 1;
            else high = middle;
        }
        if (low < sizeof(xc_arm_halfsize_selections) / sizeof(xc_arm_halfsize_selections[0]) && xc_arm_halfsize_selections[low] == recipe_index) {
            unsigned size = xc_arm_read(state->rhs, 22, 3, &dependencies);
            if (!size) length = SIZE_MAX;
            else {
                fragment[0] = "bhs"[size - 1];
                fragment[1] = 0;
                length = 1;
            }
        }
    }
    if (opcode == CDISASM_ARM_ASMGEN_A32_MRS_SPEC_REG && length == 4 && fragment[0] == 'a' && search->text[position] == 'c') fragment[0] = 'c';
    if (index == 0 && form->flags_suffix && length < sizeof(fragment) - 1 && length != SIZE_MAX) {
        fragment[length++] = 's';
        fragment[length] = 0;
    }
    unknown = dependencies & ~xc_arm_known(state);
    if (unknown) {
        bit = unknown & (UINT32_C(0) - unknown);
        next = *state;
        if (xc_arm_assign(&next, bit, 0) && xc_arm_transform(search, &next, index, position)) return 1;
        next = *state;
        return xc_arm_assign(&next, bit, bit) && xc_arm_transform(search, &next, index, position);
    }
    if (length == SIZE_MAX || length >= sizeof(fragment) || !xc_arm_match(search, position, fragment, &end, floating)) return 0;
    return xc_arm_solve(search, state, index + 1, end);
}

static int xc_arm_solve(xc_arm_search *search, const xc_arm_bits *state, unsigned index, size_t position)
{
    const cdisasm_arm_asmgen_recipe_op *op;
    xc_arm_bits next;
    size_t end;
    ++search->steps;
    if (index == search->form->recipe_count) return !search->text[position] && xc_arm_finish(search, state, search->form->condition_mask);
    if ((!search->text[position] || search->text[position] == ']') && xc_arm_default_operand(search, state, index, position)) return 1;
    op = &cdisasm_arm_asmgen_recipe_ops[search->form->recipe_first + index];
    if (search->form->form_id >= 2449 && search->form->form_id <= 2455 && op->opcode == CDISASM_ARM_ASMGEN_TEXT && index + 2 < search->form->recipe_count &&
        !strcmp((const char *)cdisasm_arm_asmgen_text_data + cdisasm_arm_asmgen_text_offsets[op->value], "[") && op[1].opcode == CDISASM_ARM_ASMGEN_UINT &&
        op[2].opcode == CDISASM_ARM_ASMGEN_TEXT && !strcmp((const char *)cdisasm_arm_asmgen_text_data + cdisasm_arm_asmgen_text_offsets[op[2].value], "]") &&
        (search->text[position] == ',' || !search->text[position])) {
        xc_arm_affine expression;
        unsigned bit;
        next = *state;
        if (!xc_arm_expression(op[1].value, &expression)) return 0;
        for (bit = 0; bit < expression.width; ++bit)
            if (!xc_arm_equation(&next, expression.bits[bit], (unsigned)((expression.constant >> bit) & 1))) return 0;
        return xc_arm_solve(search, &next, index + 3, position);
    }
    if (index && index + 2 < search->form->recipe_count && op[-1].opcode == CDISASM_ARM_ASMGEN_TEXT && op->opcode == CDISASM_ARM_ASMGEN_TEXT &&
        op[1].opcode == CDISASM_ARM_ASMGEN_TEXT && op[2].opcode == CDISASM_ARM_ASMGEN_TEXT &&
        !strcmp((const char *)cdisasm_arm_asmgen_text_data + cdisasm_arm_asmgen_text_offsets[op[-1].value], "#") &&
        !strcmp((const char *)cdisasm_arm_asmgen_text_data + cdisasm_arm_asmgen_text_offsets[op->value], "0") &&
        !strcmp((const char *)cdisasm_arm_asmgen_text_data + cdisasm_arm_asmgen_text_offsets[op[1].value], ".") &&
        !strcmp((const char *)cdisasm_arm_asmgen_text_data + cdisasm_arm_asmgen_text_offsets[op[2].value], "0")) {
        size_t expected_end;
        uint64_t actual;
        if (xc_decimal_equal("0.0", 0, search->text, position, &expected_end, &end)) return xc_arm_solve(search, state, index + 3, end);
        return xc_arm_input_value(search, position, &actual, &end) && (search->input_unresolved || actual == 0) && xc_arm_solve(search, state, index + 3, end);
    }
    if (op->opcode == CDISASM_ARM_ASMGEN_TEXT && cdisasm_arm_asmgen_text_data[cdisasm_arm_asmgen_text_offsets[op->value]] == '#' &&
        !cdisasm_arm_asmgen_text_data[cdisasm_arm_asmgen_text_offsets[op->value] + 1]) {
        const cdisasm_arm_asmgen_recipe_op *previous = index ? op - 1 : NULL;
        const cdisasm_arm_asmgen_recipe_op *following = index + 1 < search->form->recipe_count ? op + 1 : NULL;
        /* A32/T32 assemblers commonly omit the '#' on numeric immediates.
         * The catalog formatter prints it, but the operand value is the same. */
        if (search->text[position] != '#' && (isdigit((unsigned char)search->text[position]) ||
                                              ((search->text[position] == '+' || search->text[position] == '-') && isdigit((unsigned char)search->text[position + 1]))))
            return xc_arm_solve(search, state, index + 1, position);
        if (previous && previous->opcode == CDISASM_ARM_ASMGEN_TEXT && previous->value == op->value) return xc_arm_solve(search, state, index + 1, position);
        if (following &&
            (following->opcode == CDISASM_ARM_ASMGEN_BRANCH_TARGET || following->opcode == CDISASM_ARM_ASMGEN_A64_PC_LABEL ||
             following->opcode == CDISASM_ARM_ASMGEN_A64_PAUTH_LR_PC_LABEL) &&
            search->text[position] != '#')
            return xc_arm_solve(search, state, index + 1, position);
    }
    if (op->opcode == CDISASM_ARM_ASMGEN_UINT || op->opcode == CDISASM_ARM_ASMGEN_SINT || op->opcode == CDISASM_ARM_ASMGEN_UINT_RSHIFT1) {
        next = *state;
        if (search->form->form_id == 96 || search->form->form_id == 240 || search->form->form_id == 1823) {
            xc_arm_affine expression;
            uint32_t mask = 0;
            unsigned bit;
            if (!xc_arm_expression(op->value, &expression)) return 0;
            for (bit = 0; bit < expression.width; ++bit) mask |= expression.bits[bit];
            if (mask == (search->form->mode == 1 ? UINT32_C(0x000f0000) : UINT32_C(0x00000f00)))
                return xc_arm_psr_inverse(search, &next, position, &end) && xc_arm_solve(search, &next, index + 1, end);
        }
        return xc_arm_numeric_inverse(search, &next, op, position, &end) && xc_arm_solve(search, &next, index + 1, end);
    }
    if (op->opcode == CDISASM_ARM_ASMGEN_BRANCH_TARGET || op->opcode == CDISASM_ARM_ASMGEN_A64_PC_LABEL || op->opcode == CDISASM_ARM_ASMGEN_A64_PAUTH_LR_PC_LABEL) {
        next = *state;
        return xc_arm_pc_inverse(search, &next, op, position, &end) && xc_arm_solve(search, &next, index + 1, end);
    }
    return xc_arm_transform(search, state, index, position);
}

static int xc_arm_source(xc_context *ctx, const xc_instruction *ins, char *text, size_t capacity)
{
    size_t used = 0, operand, cursor;
    const char *part = ins->mnemonic;
    for (operand = 0; operand <= ins->count; ++operand) {
        if (operand) part = ins->operands[operand - 1];
        if (operand > 1) {
            if (used + 1 >= capacity) return xc_error(ctx, "ARM instruction is too long");
            text[used++] = ',';
        }
        for (cursor = 0; part[cursor]; ++cursor) {
            char c = part[cursor];
            if (isspace((unsigned char)c)) continue;
            if (operand && ctx->mode != CDISASM_ARM_MODE_A64) {
                size_t register_length;
                int register_number = xc_arm_legacy_register(part, cursor, &register_length);
                if (register_number >= 0) {
                    if (used + 3 >= capacity) return xc_error(ctx, "ARM instruction is too long");
                    text[used++] = 'r';
                    if (register_number >= 10) text[used++] = '1';
                    text[used++] = (char)('0' + register_number % 10);
                    cursor += register_length - 1;
                    continue;
                }
            }
            if (c == '#') {
                char expression[512], number[32];
                size_t end = cursor + 1, n, number_start = cursor + 1;
                int depth = 0, floating = 0;
                int numeric_start, hexadecimal;
                uint64_t value;
                while (isspace((unsigned char)part[number_start])) ++number_start;
                numeric_start = isdigit((unsigned char)part[number_start]) || (part[number_start] && strchr("+-.", part[number_start]));
                if (part[number_start] == '+' || part[number_start] == '-') ++number_start;
                hexadecimal = part[number_start] == '0' && tolower((unsigned char)part[number_start + 1]) == 'x';
                while (part[end]) {
                    char token = part[end];
                    if (token == '(') ++depth;
                    else if (token == ')' && depth) --depth;
                    if (!depth && strchr(",]}!", token)) break;
                    if (numeric_start && (token == '.' || (!hexadecimal && (token == 'e' || token == 'E')))) floating = 1;
                    ++end;
                }
                if (!floating && end > cursor + 1 && end - cursor - 1 < sizeof(expression)) {
                    xc_context evaluation = *ctx;
                    memcpy(expression, part + cursor + 1, end - cursor - 1);
                    expression[end - cursor - 1] = 0;
                    evaluation.unresolved = false;
                    if (!xc_eval(&evaluation, expression, &value)) return 0;
                    ctx->unresolved |= evaluation.unresolved;
                    if (evaluation.unresolved) {
                        if (used + 1 >= capacity) return xc_error(ctx, "ARM instruction is too long");
                        text[used++] = '#';
                        continue;
                    }
                    (void)snprintf(number, sizeof(number), "#%lld", (long long)(int64_t)value);
                    n = strlen(number);
                    if (used + n >= capacity) return xc_error(ctx, "ARM instruction is too long");
                    memcpy(text + used, number, n);
                    used += n;
                    cursor = end - 1;
                    continue;
                }
            }
            if (used + 1 >= capacity) return xc_error(ctx, "ARM instruction is too long");
            text[used++] = (char)tolower((unsigned char)c);
        }
    }
    text[used] = 0;
    if (ctx->mode == CDISASM_ARM_MODE_A64 && strstr(text, "[xzr")) return xc_error(ctx, "XZR cannot be a memory base; use SP for register 31");
    if (ctx->mode == CDISASM_ARM_MODE_A64) {
        char expanded[2048];
        size_t input = 0, output = 0;
        while (text[input]) {
            if (text[input] == '{' && text[input + 1] == 'z' && isdigit((unsigned char)text[input + 2])) {
                char *first_end, *last_end;
                unsigned long first = strtoul(text + input + 2, &first_end, 10);
                char type = first_end[0] == '.' ? first_end[1] : 0;
                if (first <= 31 && type && strchr("bhsdq", type) && first_end[2] == '-' && first_end[3] == 'z' && isdigit((unsigned char)first_end[4])) {
                    unsigned long last = strtoul(first_end + 4, &last_end, 10);
                    if (last <= 31 && last_end[0] == '.' && last_end[1] == type && last_end[2] == '}') {
                        unsigned member, count = (unsigned)((last - first) & 31u) + 1u;
                        if (output + 1 >= sizeof(expanded)) return xc_error(ctx, "ARM instruction is too long");
                        expanded[output++] = '{';
                        for (member = 0; member < count; ++member) {
                            int length = snprintf(expanded + output, sizeof(expanded) - output, "%sz%u.%c", member ? "," : "", (unsigned)((first + member) & 31u), type);
                            if (length < 0 || (size_t)length >= sizeof(expanded) - output) return xc_error(ctx, "ARM instruction is too long");
                            output += (size_t)length;
                        }
                        input = (size_t)(last_end - text) + 2;
                    }
                }
            }
            if (output + 1 >= sizeof(expanded)) return xc_error(ctx, "ARM instruction is too long");
            expanded[output++] = text[input++];
        }
        if (output >= capacity) return xc_error(ctx, "ARM instruction is too long");
        expanded[output] = 0;
        memcpy(text, expanded, output + 1);
    }
    if (ctx->mode != CDISASM_ARM_MODE_A64) {
        char expanded[2048];
        size_t input = 0, output = 0;
        while (text[input]) {
            if (text[input] == '{') {
                size_t close = input + 1, at = close;
                uint32_t registers = 0;
                int valid = 1;
                while (text[close] && text[close] != '}') ++close;
                while (at < close) {
                    char *last;
                    unsigned long first, final;
                    unsigned reg;
                    if (text[at++] != 'r') {
                        valid = 0;
                        break;
                    }
                    if (!isdigit((unsigned char)text[at])) {
                        valid = 0;
                        break;
                    }
                    first = strtoul(text + at, &last, 10);
                    at = (size_t)(last - text);
                    final = first;
                    if (text[at] == '-' && text[at + 1] == 'r') {
                        at += 2;
                        if (!isdigit((unsigned char)text[at])) {
                            valid = 0;
                            break;
                        }
                        final = strtoul(text + at, &last, 10);
                        at = (size_t)(last - text);
                    }
                    if (first > final || final > 15) {
                        valid = 0;
                        break;
                    }
                    for (reg = (unsigned)first; reg <= (unsigned) final; ++reg) {
                        if (registers & (UINT32_C(1) << reg)) return xc_error(ctx, "duplicate ARM register in list");
                        registers |= UINT32_C(1) << reg;
                    }
                    if (at < close && text[at++] != ',') {
                        valid = 0;
                        break;
                    }
                }
                if (valid && text[close] == '}') {
                    unsigned reg, count = 0;
                    if (!registers) return xc_error(ctx, "empty ARM register list");
                    if (output + 2 >= sizeof(expanded)) return xc_error(ctx, "ARM instruction is too long");
                    expanded[output++] = '{';
                    for (reg = 0; reg < 16; ++reg)
                        if (registers & (UINT32_C(1) << reg)) {
                            int n;
                            if (count++) {
                                if (output + 2 >= sizeof(expanded)) return xc_error(ctx, "ARM instruction is too long");
                                expanded[output++] = ',';
                            }
                            n = snprintf(expanded + output, sizeof(expanded) - output, "r%u", reg);
                            if (n < 0 || (size_t)n >= sizeof(expanded) - output) return xc_error(ctx, "ARM instruction is too long");
                            output += (size_t)n;
                        }
                    if (output + 1 >= sizeof(expanded)) return xc_error(ctx, "ARM instruction is too long");
                    expanded[output++] = '}';
                    input = close + 1;
                    continue;
                }
            }
            if (output + 1 >= sizeof(expanded)) return xc_error(ctx, "ARM instruction is too long");
            expanded[output++] = text[input++];
        }
        if (output >= capacity) return xc_error(ctx, "ARM instruction is too long");
        expanded[output] = 0;
        memcpy(text, expanded, output + 1);
    }
    return 1;
}

static int xc_arm_native_register(const char *text, char prefix)
{
    char *last;
    unsigned long number;
    while (isspace((unsigned char)*text)) ++text;
    if (prefix == 'x' && xc_equal(text, "xzr")) return 31;
    if (tolower((unsigned char)*text++) != prefix || !isdigit((unsigned char)*text)) return -1;
    number = strtoul(text, &last, 10);
    if (number > 31) return -1;
    if (prefix == 'v' && xc_equal(last, ".2d")) return (int)number;
    while (isspace((unsigned char)*last)) ++last;
    return *last ? -1 : (int)number;
}

/* These 34 descriptors are the complete native Apple inventory in cdisasm,
 * separate from the AARCHMRS instruction-leaf catalog. */
static int xc_arm_apple(xc_context *ctx, const xc_instruction *ins)
{
    size_t index;
    if (ctx->mode != CDISASM_ARM_MODE_A64 || ins->width == 1) return -1;
    for (index = 0; index < sizeof(xc_arm_apple_opcodes) / sizeof(xc_arm_apple_opcodes[0]); ++index) {
        const xc_arm_apple_opcode *op = &xc_arm_apple_opcodes[index];
        uint32_t word = op->value;
        int first = -1, second = -1;
        uint64_t immediate = 0;
        uint8_t bytes[4];
        unsigned byte;
        cdisasm_arm_instruction decoded;
        if (!xc_equal(ins->mnemonic, op->name) && !(xc_equal(op->name, "mul53lo") && xc_equal(ins->mnemonic, "mul53lo.2d")) &&
            !(xc_equal(op->name, "mul53hi") && xc_equal(ins->mnemonic, "mul53hi.2d")))
            continue;
        if (op->operand_form == 0) {
            if (ins->count) return -1;
        } else if (op->operand_form == 1 || op->operand_form == 5) {
            if (ins->count != 1 || (first = xc_arm_native_register(ins->operands[0], 'x')) < 0) return -1;
            word |= (uint32_t)first;
        } else if (op->operand_form == 2 || op->operand_form == 3) {
            char prefix = op->operand_form == 2 ? 'v' : 'x';
            if (ins->count != 2 || (first = xc_arm_native_register(ins->operands[0], prefix)) < 0 || (second = xc_arm_native_register(ins->operands[1], prefix)) < 0)
                return -1;
            word |= op->operand_form == 2 ? (uint32_t)first | ((uint32_t)second << 5) : (uint32_t)second | ((uint32_t)first << 5);
        } else if (op->operand_form == 4 || op->operand_form == 6) {
            const char *expression;
            if (ins->count != 1) return -1;
            expression = ins->operands[0];
            if (*expression == '#') ++expression;
            if (op->operand_form == 6 && (xc_equal(expression, "osh") || xc_equal(expression, "nsh") || xc_equal(expression, "ish") || xc_equal(expression, "sy"))) {
                immediate = xc_equal(expression, "osh") ? 0 : xc_equal(expression, "nsh") ? 1 : xc_equal(expression, "ish") ? 2 : 3;
            } else if (!xc_eval(ctx, expression, &immediate)) return 0;
            if (!ctx->unresolved && (op->operand_form == 4 ? ((int64_t)immediate < -16 || (int64_t)immediate > 15) : immediate > 3))
                return xc_error(ctx, op->operand_form == 4 ? "GENTER immediate must be -16..15" : "SDSB immediate must be 0..3");
            word |= (uint32_t)immediate & (op->operand_form == 4 ? 31u : 15u);
        } else {
            unsigned system_operand = op->operand_form == 7 ? 1u : 0u;
            if (ins->count != 2 || !xc_equal(ins->operands[system_operand], "cpm_ioacc_ctl_el3")) continue;
            first = xc_arm_native_register(ins->operands[1u - system_operand], 'x');
            if (first < 0) return -1;
            word |= (uint32_t)first;
        }
        for (byte = 0; byte < 4; ++byte) bytes[byte] = (uint8_t)(word >> (byte * 8));
        if (cdisasm_decode(ctx->processor, ctx->mode, bytes, 4, ctx->pc, NULL, &decoded) != 4 || decoded.name_id != op->name_id ||
            (decoded.instruction_flags & CDISASM_ARM_INSTRUCTION_FLAG_ILLEGAL))
            return xc_error(ctx, "Apple instruction is unavailable for the processor");
        return xc_emit(ctx, word, 4);
    }
    return -1;
}

static int xc_arm_named_sysreg(xc_context *ctx, const xc_instruction *ins)
{
    size_t index;
    int read = xc_equal(ins->mnemonic, "mrs");
    unsigned system_operand = read ? 1u : 0u;
    if (ctx->mode != CDISASM_ARM_MODE_A64 || ins->width == 1 || ins->count != 2 || (!read && !xc_equal(ins->mnemonic, "msr"))) return -1;
    for (index = 0; index < sizeof(xc_arm_sysregs) / sizeof(xc_arm_sysregs[0]); ++index) {
        const xc_arm_sysreg *system = &xc_arm_sysregs[index];
        int reg;
        uint32_t word;
        uint8_t bytes[4];
        unsigned byte;
        cdisasm_arm_instruction decoded;
        if (!xc_equal(ins->operands[system_operand], system->name)) continue;
        if (!(system->access & (read ? 1u : 2u))) return xc_error(ctx, "named system register does not support this access");
        reg = xc_arm_native_register(ins->operands[1u - system_operand], 'x');
        if (reg < 0) return -1;
        word = (read ? UINT32_C(0xd5200000) : UINT32_C(0xd5000000)) | ((uint32_t)system->code << 5) | (uint32_t)reg;
        for (byte = 0; byte < 4; ++byte) bytes[byte] = (uint8_t)(word >> (byte * 8));
        if (cdisasm_decode(ctx->processor, ctx->mode, bytes, 4, ctx->pc, NULL, &decoded) != 4 ||
            decoded.name_id != (read ? CDISASM_ARM_NAME_MRS : CDISASM_ARM_NAME_MSR) || (decoded.instruction_flags & CDISASM_ARM_INSTRUCTION_FLAG_ILLEGAL))
            return xc_error(ctx, "system-register instruction is unavailable for the processor");
        return xc_emit(ctx, word, 4);
    }
    return -1;
}

int xc_encode_arm_extra(xc_context *ctx, const xc_instruction *ins)
{
    char text[2048];
    char typed_mnemonic[32];
    xc_instruction typed_instruction;
    size_t index;
    unsigned pass, group_count = 0;
    unsigned preferred = ins->width == 2 || (ins->width == 0 && ctx->encoding == XXASM_ENCODING_LONGEST) ? 4 : 2;
    xc_arm_search search;
    if (ins->direction || ins->address_size || ins->rex || ins->lock || ins->repeat || ins->segment || ins->operand_size) return -1;
    {
        int native = xc_arm_native_vfp_barrier(ctx, ins);
        if (native != -1) return native;
    }
    if (ctx->mode == CDISASM_ARM_MODE_A64 && xc_equal(ins->mnemonic, "movt") && ins->count == 2 && xc_equal(ins->operands[0], "zt0")) {
        xc_instruction indexed = *ins;
        indexed.operands[0] = "zt0[0,mul vl]";
        return xc_encode_arm_extra(ctx, &indexed);
    }
    if (ctx->mode != CDISASM_ARM_MODE_A64 && ins->count == 2 && !strchr(ins->mnemonic, '.') && (strlen(ins->mnemonic) == 4 || strlen(ins->mnemonic) == 6) &&
        tolower((unsigned char)ins->mnemonic[0]) == 'v' && tolower((unsigned char)ins->mnemonic[1]) == 'm' && tolower((unsigned char)ins->mnemonic[2]) == 'o' &&
        tolower((unsigned char)ins->mnemonic[3]) == 'v') {
        const char *destination = ins->operands[0], *source = ins->operands[1];
        while (isspace((unsigned char)*destination)) ++destination;
        while (isspace((unsigned char)*source)) ++source;
        if (tolower((unsigned char)destination[0]) == 's' && isdigit((unsigned char)destination[1]) &&
            ((tolower((unsigned char)source[0]) == 's' && isdigit((unsigned char)source[1])) || source[0] == '#')) {
            (void)snprintf(typed_mnemonic, sizeof(typed_mnemonic), "%s.f32", ins->mnemonic);
            typed_instruction = *ins;
            typed_instruction.mnemonic = typed_mnemonic;
            ins = &typed_instruction;
        }
    }
    if (ctx->mode == CDISASM_ARM_MODE_T32 && ins->count == 2 &&
        (xc_equal(ins->mnemonic, "adcs") || xc_equal(ins->mnemonic, "sbcs") || xc_equal(ins->mnemonic, "ands") || xc_equal(ins->mnemonic, "eors") ||
         xc_equal(ins->mnemonic, "orrs") || xc_equal(ins->mnemonic, "bics") || xc_equal(ins->mnemonic, "lsls") || xc_equal(ins->mnemonic, "lsrs") ||
         xc_equal(ins->mnemonic, "asrs") || xc_equal(ins->mnemonic, "rors") || xc_equal(ins->mnemonic, "muls"))) {
        xc_instruction accumulated = *ins;
        accumulated.count = 3;
        accumulated.operands[1] = xc_equal(ins->mnemonic, "muls") ? ins->operands[1] : ins->operands[0];
        accumulated.operands[2] = xc_equal(ins->mnemonic, "muls") ? ins->operands[0] : ins->operands[1];
        return xc_encode_arm_extra(ctx, &accumulated);
    }
    if (ctx->mode == CDISASM_ARM_MODE_T32 && ins->count == 2 && xc_arm_native_register(ins->operands[0], 'r') >= 0 &&
        xc_arm_native_register(ins->operands[1], 'r') >= 0) {
        xc_instruction accumulated = *ins;
        int encoded;
        accumulated.count = 3;
        accumulated.operands[1] = ins->operands[0];
        accumulated.operands[2] = ins->operands[1];
        encoded = xc_encode_arm_extra(ctx, &accumulated);
        if (encoded > 0) return encoded;
    }
    {
        int native = xc_arm_apple(ctx, ins);
        if (native != -1) return native;
        native = xc_arm_named_sysreg(ctx, ins);
        if (native != -1) return native;
        native = xc_arm_sve_immediate(ctx, ins);
        if (native != -1) return native;
        native = xc_arm_scalar_extra(ctx, ins);
        if (native != -1) return native;
    }
    if (ctx->mode != CDISASM_ARM_MODE_A64 && xc_equal(ins->mnemonic, "isb")) {
        uint64_t option = 15;
        uint32_t word;
        unsigned form_id = ctx->mode == CDISASM_ARM_MODE_A32 ? 956u : 1846u;
        if (ins->width == 1 || ins->count > 1) return -1;
        if (ins->count && !xc_equal(ins->operands[0], "sy")) {
            const char *expression = ins->operands[0];
            if (*expression == '#') ++expression;
            if (!xc_eval(ctx, expression, &option)) return 0;
            if (option > 15 && !ctx->unresolved) return xc_error(ctx, "ISB option must fit 4 bits");
        }
        word = ctx->mode == CDISASM_ARM_MODE_A32 ? UINT32_C(0xf57ff060) | (uint32_t)(option & 15) : UINT32_C(0x8f60f3bf) | ((uint32_t)(option & 15) << 16);
        if (cdisasm_arm_validate_form(ctx->processor, ctx->mode, word, 4, (cdisasm_arm_form_id)form_id) != CDISASM_STATUS_OK)
            return xc_error(ctx, "ISB option is unavailable for the processor");
        ctx->catalog_verified = true;
        return xc_emit(ctx, word, 4);
    }
    if (ctx->mode == CDISASM_ARM_MODE_A64 && xc_equal(ins->mnemonic, "hinte")) {
        uint64_t immediate;
        uint32_t word;
        const char *expression;
        if (ins->count != 1 || ins->width == 1) return -1;
        expression = ins->operands[0];
        if (*expression == '#') ++expression;
        if (!xc_eval(ctx, expression, &immediate)) return 0;
        if (immediate > 65535 && !ctx->unresolved) return xc_error(ctx, "HINTE immediate must fit 16 bits");
        word = UINT32_C(0xd5002000) | (uint32_t)((immediate >> 15) & 1) << 21 | (uint32_t)((immediate >> 12) & 7) << 16 | (uint32_t)(immediate & 4095);
        if (cdisasm_arm_validate_form(ctx->processor, ctx->mode, word, 4, CDISASM_ARM_FORM_HINTE) != CDISASM_STATUS_OK)
            return xc_error(ctx, "HINTE immediate is reserved or unavailable for the processor");
        ctx->catalog_verified = true;
        return xc_emit(ctx, word, 4);
    }
    if (!xc_arm_source(ctx, ins, text, sizeof(text))) return 0;
    if (ctx->mode == CDISASM_ARM_MODE_A64 && !xc_equal(ins->mnemonic, "zero")) {
        char *group = strstr(text, ",vgx");
        if (group) {
            if ((group[4] != '2' && group[4] != '4') || group[5] != ']' || strstr(group + 5, ",vgx")) return xc_error(ctx, "invalid SME vector-group selector");
            group_count = (unsigned)(group[4] - '0');
            memmove(group, group + 5, strlen(group + 5) + 1);
        }
    }
    memset(&search, 0, sizeof(search));
    search.ctx = ctx;
    search.text = text;
    search.mnemonic_length = strlen(ins->mnemonic);
    for (pass = 0; pass < (ctx->mode == CDISASM_ARM_MODE_T32 && !ins->width ? 2u : 1u); ++pass) {
        for (index = 0; index < sizeof(xc_arm_forms) / sizeof(xc_arm_forms[0]); ++index) {
            const xc_arm_form *form = &xc_arm_forms[index];
            xc_arm_bits state;
            if (form->mode != ctx->mode || (ctx->mode == CDISASM_ARM_MODE_T32 && form->width != (pass ? 6u - preferred : preferred)) ||
                (ctx->mode != CDISASM_ARM_MODE_T32 && ins->width == 1) || (group_count && form->group_count != group_count))
                continue;
            memset(&state, 0, sizeof(state));
            if (!xc_arm_assign(&state, form->mask, form->value)) continue;
            /* Indexed SDOT and UDOT always accumulate into 32-bit lanes.
             * The operand recipe leaves size unbound for these two forms. */
            if (form->mode == CDISASM_ARM_MODE_A64 && (form->form_id == 6252u || form->form_id == 6274u) &&
                !xc_arm_assign(&state, UINT32_C(0x00c00000), UINT32_C(0x00800000)))
                continue;
            {
                size_t equation;
                int consistent = 1;
                for (equation = 0; equation < sizeof(xc_arm_form_equations) / sizeof(xc_arm_form_equations[0]); ++equation) {
                    const xc_arm_form_equation *binding = &xc_arm_form_equations[equation];
                    if (binding->form_id == form->form_id && !xc_arm_equation(&state, binding->row, binding->rhs)) {
                        consistent = 0;
                        break;
                    }
                }
                if (!consistent) continue;
            }
            if (form->alias_id) {
                size_t equation;
                int consistent = 1;
                for (equation = 0; equation < sizeof(xc_arm_alias_equations) / sizeof(xc_arm_alias_equations[0]); ++equation) {
                    const xc_arm_alias_equation *binding = &xc_arm_alias_equations[equation];
                    if (binding->alias_id == form->alias_id && !xc_arm_equation(&state, binding->row, binding->rhs)) {
                        consistent = 0;
                        break;
                    }
                }
                if (!consistent) continue;
            }
            search.form = form;
            if (xc_arm_solve(&search, &state, 0, 0)) {
                ctx->catalog_verified = true;
                return xc_emit(ctx, search.result, form->width);
            }
        }
    }
    return -1;
}

#else
int xc_encode_arm_extra(xc_context *ctx, const xc_instruction *ins)
{
    (void)ctx;
    (void)ins;
    return -1;
}
#endif
