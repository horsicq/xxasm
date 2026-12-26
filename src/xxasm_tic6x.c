/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* TI TMS320C6000 (C62x, C64x, C64x+, C67x, C67x+, C674x) encoder.
 *
 * No catalog of its own: the mnemonic is looked up in cdisasm's form table
 * (cdisasm_tic6x_forms()), every operand is parsed by its kind and written
 * into the form's fields, and an encoding is accepted only when cdisasm, in
 * strict mode for the processor, decodes it again to the same condition,
 * unit and operands. The syntax is the one objdump and cdisasm print:
 *
 *   add .L1 a0,a4,a1                 one statement is one instruction;
 *   [!b0] ldw .D2T2 *+b15(4),b4      a condition; the unit may be left out
 *   || mvk .S1 -24635,a13            "||": in parallel with the previous
 *                                    instruction (sets its p-bit)
 *   b .S1 0x1234                     branch operands are absolute targets
 *                                    (numbers or labels)
 *   nop                              is "nop 1", "spkernel" is "spkernel 0,0",
 *                                    "*a4" is "*+a4(0)" and "*+b15[1]" is
 *                                    "*+b15(4)" for a word (as in gas)
 *
 * Of the encodings that print the same text the first form of the table
 * that fits is taken, with every bit the decoder ignores clear (but a
 * double-precision source in one register field as gas writes it).
 *
 * Compact (16-bit) instructions exist only in a fetch packet with a header
 * (C64x+, C674x), and the header says which words hold them and how they
 * decode. So the header is declared before the packet's first instruction
 * and written where it lies, as its last word:
 *
 *   .fphead 0xe8203000               at a 32-byte boundary: declares it
 *   mv .S1 a4,a5                     the words whose layout bit is set take
 *   || add .L1 a0,a1,a2              two compact instructions, the others
 *   ...                              one 32-bit instruction
 *   <fetch packet header 0xe8203000> at offset 28: emits it (".fphead" with
 *                                    or without the value does the same)
 *
 * The p-bit of a compact instruction is in the header: a "||" after one is
 * checked against it, not set. " || nop 5", which objdump appends to every
 * instruction of a packet whose header has PROT set, is accepted there.
 * In a big-endian packet the lower address is the low half of the
 * big-endian word, which is stored last: the first compact instruction of a
 * word reserves the word's first two bytes (so that a label before the
 * second one gets its address, word + 2) and the second one writes both
 * halves. The two must follow each other directly.
 *
 * "spkernel fstg,fcyc" is encoded for the iteration interval of the SPLOOP,
 * SPLOOPD or SPLOOPW assembled before it.
 *
 * Words and data are little-endian ("tic6x", "c62x", "c64x", "c64x+" or
 * "c64xp", "c67x", "c67x+" or "c67xp", "c674x") or big-endian (the "...be"
 * processors). The processor allows the forms, control registers, A0
 * conditions and registers 16..31 its gas accepts. */
#include "xxasm_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_TIC6X

#include <cdisasm/cdisasm_tic6x.h>

#define XT_TEXT 400
#define XT_OPERANDS 8

typedef struct xt_statement {
    char text[XT_TEXT];
    char *mnemonic;
    char *operand[XT_OPERANDS];
    uint32_t operand_count;
    uint32_t condition;
    int has_unit;
    uint32_t unit, unit_side, cross, data_side;
    /* context */
    uint32_t header; /* of the fetch packet, 0: none */
    uint32_t ii;
    cdisasm_tic6x_cpu_id cpu;
} xt_statement;

typedef struct xt_expect {
    cdisasm_tic6x_operand op;
    int loose_brackets; /* "*a4" for "*+a4(0)" or "*+a4[0]" */
} xt_expect;

static int xt_register(const char *text, uint32_t *side, uint32_t *number, const char **end)
{
    char c = (char)tolower((unsigned char)*text);
    unsigned long n;
    char *stop;
    if ((c != 'a' && c != 'b') || !isdigit((unsigned char)text[1])) return 0;
    n = strtoul(text + 1, &stop, 10);
    if (n > 63u || stop - text > 3) return 0;
    if (end) *end = stop;
    else if (*stop) return 0;
    *side = c == 'b';
    *number = (uint32_t)n;
    return 1;
}

static int xt_number(xc_context *ctx, const char *text, int64_t *value)
{
    uint64_t v = 0;
    uint32_t side, number;
    if (!*text || *text == '*' || xt_register(text, &side, &number, NULL)) return 0;
    if (!xc_eval(ctx, text, &v)) return 0;
    *value = (int64_t)v;
    return 1;
}

/* An immediate or address of the 32-bit machine: -2^31 ... 2^32 - 1; larger
 * values never wrap into range. */
static int xt_number32(xc_context *ctx, const char *text, int64_t *value)
{
    return xt_number(ctx, text, value) && *value >= -INT64_C(0x80000000) && *value <= INT64_C(0xFFFFFFFF);
}

static int xt_control(const char *text, uint32_t *index)
{
    uint32_t i;
    for (i = 0; i < cdisasm_tic6x_control_register_count(); ++i)
        if (xc_equal(text, cdisasm_tic6x_control_register_name(i))) {
            *index = i;
            return 1;
        }
    return 0;
}

/* "*+b15(4)", "*a4++[a5]", "*--b3(8)", "*b4" */
static int xt_memory(xc_context *ctx, const char *text, xt_expect *e)
{
    uint32_t side = 0, number = 0, pre = 0, post = 0, mode;
    const char *p = text, *end;
    char inner[XT_TEXT];
    size_t n;
    if (*p != '*') return 0;
    ++p;
    while (isspace((unsigned char)*p)) ++p;
    if (p[0] == '-' && p[1] == '-') pre = 3, p += 2;
    else if (p[0] == '+' && p[1] == '+') pre = 4, p += 2;
    else if (*p == '-') pre = 1, ++p;
    else if (*p == '+') pre = 2, ++p;
    if (!xt_register(p, &side, &number, &end)) return 0;
    p = end;
    if (p[0] == '-' && p[1] == '-') post = 1, p += 2;
    else if (p[0] == '+' && p[1] == '+') post = 2, p += 2;
    if (pre && post) return 0;
    while (isspace((unsigned char)*p)) ++p;
    memset(e, 0, sizeof(*e));
    e->op.type = CDISASM_TIC6X_OP_MEM;
    e->op.reg = (uint8_t)number;
    e->op.side = (uint8_t)side;
    if (!*p) {
        if (pre > 2 || post) return 0; /* a pre/post modification needs its offset */
        if (pre) {
            e->op.mem_mode = pre == 1 ? CDISASM_TIC6X_MEM_NEG : CDISASM_TIC6X_MEM_POS;
            e->loose_brackets = 1;
        } else {
            e->op.mem_mode = CDISASM_TIC6X_MEM_PLAIN;
        }
        return 1;
    }
    if (*p != '(' && *p != '[') return 0;
    n = strlen(p);
    if (n < 3 || p[n - 1] != (*p == '(' ? ')' : ']') || n - 2 >= sizeof(inner)) return 0;
    memcpy(inner, p + 1, n - 2);
    inner[n - 2] = 0;
    mode = pre == 1 ? CDISASM_TIC6X_MEM_NEG
         : pre == 2 ? CDISASM_TIC6X_MEM_POS
         : pre == 3 ? CDISASM_TIC6X_MEM_PREDEC
         : pre == 4 ? CDISASM_TIC6X_MEM_PREINC
         : post == 1 ? CDISASM_TIC6X_MEM_POSTDEC
         : post == 2 ? CDISASM_TIC6X_MEM_POSTINC
                     : CDISASM_TIC6X_MEM_POS;
    if (*p == '[') e->op.flags |= CDISASM_TIC6X_OPF_BRACKETS;
    {
        char *t = xc_trim(inner);
        uint32_t index_side = 0, index = 0;
        if (xt_register(t, &index_side, &index, NULL)) {
            e->op.flags |= CDISASM_TIC6X_OPF_INDEX;
            e->op.index = (uint8_t)index;
            e->op.index_side = (uint8_t)index_side;
            mode |= 4u;
        } else if (!xt_number(ctx, t, &e->op.value)) {
            return 0;
        }
    }
    e->op.mem_mode = (uint8_t)mode;
    return 1;
}

static uint32_t xt_unit_bit(const char *text)
{
    static const char *const names[8] = {"L1", "L2", "S1", "S2", "D1", "D2", "M1", "M2"};
    uint32_t i;
    for (i = 0; i < 8; ++i)
        if (xc_equal(text, names[i])) return 1u << i;
    return 0;
}

/* The operand text as the operand the form's descriptor would decode. */
static int xt_expect_operand(xc_context *ctx, const cdisasm_tic6x_operand_desc *d, const char *text, xt_expect *e)
{
    uint32_t side = 0, number = 0, index = 0;
    const char *end;
    memset(e, 0, sizeof(*e));
    switch (d->kind) {
        case CDISASM_TIC6X_OPK_REG:
            if (!xt_register(text, &side, &number, NULL)) return 0;
            e->op.type = CDISASM_TIC6X_OP_REG;
            e->op.reg = (uint8_t)number;
            e->op.side = (uint8_t)side;
            return 1;
        case CDISASM_TIC6X_OPK_PAIR: {
            uint32_t side2 = 0, low = 0;
            if (!xt_register(text, &side, &number, &end) || *end != ':' || !xt_register(end + 1, &side2, &low, NULL)) return 0;
            if (side != side2 || (low & 1u) || number != low + 1u) return 0;
            e->op.type = CDISASM_TIC6X_OP_PAIR;
            e->op.reg = (uint8_t)low;
            e->op.side = (uint8_t)side;
            return 1;
        }
        case CDISASM_TIC6X_OPK_IMM:
        case CDISASM_TIC6X_OPK_FSTG:
        case CDISASM_TIC6X_OPK_FCYC:
            e->op.type = CDISASM_TIC6X_OP_IMM;
            return xt_number32(ctx, text, &e->op.value);
        case CDISASM_TIC6X_OPK_TARGET:
        case CDISASM_TIC6X_OPK_TARGETH:
            e->op.type = CDISASM_TIC6X_OP_TARGET;
            if (!xt_number32(ctx, text, &e->op.value)) return 0;
            e->op.value &= INT64_C(0xFFFFFFFF);
            return 1;
        case CDISASM_TIC6X_OPK_NAME:
        case CDISASM_TIC6X_OPK_CTRLR:
        case CDISASM_TIC6X_OPK_CTRLW:
            if (!xt_control(text, &index) || (d->kind == CDISASM_TIC6X_OPK_NAME && index != d->attr)) return 0;
            e->op.type = CDISASM_TIC6X_OP_CTRL;
            e->op.value = index;
            return 1;
        case CDISASM_TIC6X_OPK_MEMC:
        case CDISASM_TIC6X_OPK_MEMR:
        case CDISASM_TIC6X_OPK_MEM32:
        case CDISASM_TIC6X_OPK_MEMN:
        case CDISASM_TIC6X_OPK_MEM15:
            if (!xt_memory(ctx, text, e)) return 0;
            if (e->op.mem_mode == CDISASM_TIC6X_MEM_PLAIN) { /* "*a4" is "*+a4(0)" */
                e->op.mem_mode = CDISASM_TIC6X_MEM_POS;
                e->loose_brackets = 1;
            }
            if ((d->kind == CDISASM_TIC6X_OPK_MEM32 || d->kind == CDISASM_TIC6X_OPK_MEM15) && (e->op.flags & CDISASM_TIC6X_OPF_BRACKETS) &&
                !(e->op.flags & CDISASM_TIC6X_OPF_INDEX)) {
                /* "*+b15[1]": the constant counts elements, as in gas; cdisasm prints the bytes, "*+b15(4)" */
                if (e->op.value < 0 || e->op.value > 0x7FFF) return 0;
                e->op.value *= INT64_C(1) << d->attr;
                e->op.flags &= (uint8_t)~CDISASM_TIC6X_OPF_BRACKETS;
            }
            return 1;
        case CDISASM_TIC6X_OPK_ATOM: return xt_memory(ctx, text, e) && e->op.mem_mode == CDISASM_TIC6X_MEM_PLAIN;
        default: return 0;
    }
}

static int xt_same(const xt_expect *e, const cdisasm_tic6x_operand *op)
{
    if (e->op.type != op->type) return 0;
    switch (op->type) {
        case CDISASM_TIC6X_OP_REG:
        case CDISASM_TIC6X_OP_PAIR: return e->op.reg == op->reg && e->op.side == op->side;
        case CDISASM_TIC6X_OP_IMM:
        case CDISASM_TIC6X_OP_TARGET: return (uint32_t)e->op.value == (uint32_t)op->value;
        case CDISASM_TIC6X_OP_CTRL:
        case CDISASM_TIC6X_OP_UNITS: return e->op.value == op->value;
        case CDISASM_TIC6X_OP_MEM: {
            uint8_t ignore = e->loose_brackets ? CDISASM_TIC6X_OPF_BRACKETS : 0u;
            if (e->op.mem_mode != op->mem_mode || e->op.reg != op->reg || e->op.side != op->side) return 0;
            if ((e->op.flags | ignore) != (op->flags | ignore)) return 0;
            if (op->flags & CDISASM_TIC6X_OPF_INDEX) return e->op.index == op->index && e->op.index_side == op->index_side;
            return e->op.value == op->value;
        }
        default: return 0;
    }
}

static int xt_put(uint32_t slot, int64_t value, uint32_t *in)
{
    return cdisasm_tic6x_slot_encode(slot, value, in) || cdisasm_tic6x_slot_encode(slot, (int64_t)(int32_t)(uint32_t)value, in) ||
           cdisasm_tic6x_slot_encode(slot, (int64_t)(uint32_t)value, in);
}

static uint32_t xt_lowest(uint32_t mask)
{
    uint32_t n = 0;
    while (n < 31u && !((mask >> n) & 1u)) ++n;
    return n;
}

/* Writes the operand into the form's input bits. */
static int xt_encode_operand(const xt_statement *st, const cdisasm_tic6x_operand_desc *d, const xt_expect *e, uint64_t address, uint32_t *in)
{
    uint32_t read = 0, write = 0, crlo, offset;
    int64_t displacement;
    switch (d->kind) {
        case CDISASM_TIC6X_OPK_REG:
        case CDISASM_TIC6X_OPK_ATOM: return cdisasm_tic6x_slot_encode(d->slot, e->op.reg, in);
        case CDISASM_TIC6X_OPK_PAIR: return cdisasm_tic6x_slot_encode(d->slot, e->op.reg, in) || cdisasm_tic6x_slot_encode(d->slot, e->op.reg | 1u, in);
        case CDISASM_TIC6X_OPK_IMM: return xt_put(d->slot, e->op.value, in);
        case CDISASM_TIC6X_OPK_TARGET:
        case CDISASM_TIC6X_OPK_TARGETH:
            displacement = (int64_t)(int32_t)((uint32_t)e->op.value - (uint32_t)(address & ~UINT64_C(31)));
            if (d->kind == CDISASM_TIC6X_OPK_TARGETH && st->header) displacement *= 2;
            return xt_put(d->slot, displacement, in);
        case CDISASM_TIC6X_OPK_UNITS: return cdisasm_tic6x_slot_encode(d->slot, e->op.value, in);
        case CDISASM_TIC6X_OPK_NAME: return 1;
        case CDISASM_TIC6X_OPK_MEMC:
            return cdisasm_tic6x_slot_encode(d->slot, e->op.reg, in) && !(e->op.flags & CDISASM_TIC6X_OPF_INDEX) && xt_put(d->slot2, e->op.value, in);
        case CDISASM_TIC6X_OPK_MEMR:
            return cdisasm_tic6x_slot_encode(d->slot, e->op.reg, in) && (e->op.flags & CDISASM_TIC6X_OPF_INDEX) &&
                   cdisasm_tic6x_slot_encode(d->slot2, e->op.index, in);
        case CDISASM_TIC6X_OPK_MEM32:
        case CDISASM_TIC6X_OPK_MEMN:
            if (e->op.mem_mode > 15u || e->op.reg > 31u) return 0;
            if (e->op.flags & CDISASM_TIC6X_OPF_INDEX) {
                if (e->op.index_side != e->op.side) return 0;
                offset = e->op.index;
            } else if (d->kind == CDISASM_TIC6X_OPK_MEMN) {
                if (e->op.value < 0 || e->op.value > 31) return 0;
                offset = (uint32_t)e->op.value;
            } else {
                if (e->op.value < 0 || (e->op.value & ((INT64_C(1) << d->attr) - 1)) || (e->op.value >> d->attr) > 31) return 0;
                offset = (uint32_t)(e->op.value >> d->attr);
            }
            if (offset > 31u) return 0;
            *in &= ~(15u << 9 | 31u << 18 | 31u << 13 | 1u << 7);
            *in |= (uint32_t)e->op.mem_mode << 9 | (uint32_t)e->op.reg << 18 | offset << 13 | (uint32_t)e->op.side << 7;
            if (d->kind == CDISASM_TIC6X_OPK_MEMN) {
                *in &= ~(1u << 23);
                if ((e->op.flags & CDISASM_TIC6X_OPF_BRACKETS) && !e->loose_brackets) *in |= 1u << 23;
            }
            return 1;
        case CDISASM_TIC6X_OPK_MEM15:
            if (e->op.side != 1u || (e->op.reg != 14u && e->op.reg != 15u) || (e->op.flags & CDISASM_TIC6X_OPF_INDEX)) return 0;
            if (e->op.value < 0 || (e->op.value & ((INT64_C(1) << d->attr) - 1)) || (e->op.value >> d->attr) > 0x7FFF) return 0;
            *in &= ~(0x7FFFu << 8 | 1u << 7);
            *in |= (uint32_t)(e->op.value >> d->attr) << 8 | (uint32_t)(e->op.reg - 14u) << 7;
            return 1;
        case CDISASM_TIC6X_OPK_CTRLR:
        case CDISASM_TIC6X_OPK_CTRLW:
            crlo = cdisasm_tic6x_control_register_info((uint32_t)e->op.value, &read, &write);
            if (d->kind == CDISASM_TIC6X_OPK_CTRLR) {
                if (!read) return 0;
                *in &= ~(31u << 18 | 31u << 13);
                *in |= crlo << 18 | xt_lowest(read) << 13;
            } else {
                if (!write) return 0;
                *in &= ~(31u << 23 | 31u << 13);
                *in |= crlo << 23 | xt_lowest(write) << 13;
            }
            return 1;
        default: return 0;
    }
}

static void xt_side_bits(const cdisasm_tic6x_side_desc *side, uint32_t fixed, uint8_t *bits, uint32_t *count)
{
    uint32_t k, i;
    for (k = 0; k < 2; ++k) {
        uint8_t bit = k ? side->b2 : side->b1;
        if (side->kind < 2u || (k && side->kind != 4u) || bit > 31u || ((fixed >> bit) & 1u)) continue;
        for (i = 0; i < *count; ++i)
            if (bits[i] == bit) break;
        if (i == *count && *count < 8u) bits[(*count)++] = bit;
    }
}

/* cdisasm, strict for the processor, decodes the bits to this form and to the statement. */
static int xt_verify(const xt_statement *st, uint32_t id, const xt_expect *expect, uint32_t bits, uint64_t address)
{
    const cdisasm_tic6x_form *form = &cdisasm_tic6x_forms()[id];
    int compact = (form->form_flags & CDISASM_TIC6X_FORM_COMPACT) != 0;
    cdisasm_tic6x_slot slot;
    uint32_t i;
    if (!cdisasm_tic6x_decode_slot(st->cpu, CDISASM_TIC6X_MODE_STRICT | CDISASM_TIC6X_MODE_II(st->ii), bits, compact, st->header, address, &slot) ||
        slot.form_id != id)
        return 0;
    if (slot.condition != st->condition || slot.operand_count != form->operand_count) return 0;
    if (st->has_unit && (slot.unit != st->unit || slot.unit_side != st->unit_side || slot.cross != st->cross || slot.data_side != st->data_side)) return 0;
    for (i = 0; i < slot.operand_count; ++i)
        if (!xt_same(&expect[i], &slot.operand[i])) return 0;
    return 1;
}

/* One form: 1 and the instruction bits when it holds the statement. */
static int xt_try_form(xc_context *ctx, const xt_statement *st, uint32_t id, uint32_t *result)
{
    const cdisasm_tic6x_form *form = &cdisasm_tic6x_forms()[id];
    const cdisasm_tic6x_operand_desc *descs = cdisasm_tic6x_operand_descs() + form->operand_first;
    int compact = (form->form_flags & CDISASM_TIC6X_FORM_COMPACT) != 0;
    uint32_t base = form->match, valid = compact ? 0x3FFFFFu : 0xFFFFFFFFu, i, combo, side_count = 0;
    uint8_t side_bits[8];
    xt_expect expect[CDISASM_TIC6X_MAX_OPERANDS];
    int spkernel = 0, units = 0;
    memset(expect, 0, sizeof(expect));
    if (compact) {
        uint32_t expansion = ((st->header >> 14) & 0x3Fu) << 16;
        if ((expansion ^ form->match) & form->mask & 0x3F0000u) return 0;
        base |= expansion;
    }
    if (form->condition == 1u) {
        if (st->condition == 1u || st->condition > 13u) return 0;
        base |= st->condition << 28;
    } else if (form->condition != st->condition) {
        return 0;
    }
    if (st->has_unit && (form->unit != st->unit || (form->has_data_side != 0) != (st->data_side != 0))) return 0;
    for (i = 0; i < form->operand_count; ++i) {
        if (descs[i].kind == CDISASM_TIC6X_OPK_UNITS) units = 1;
        if (descs[i].kind == CDISASM_TIC6X_OPK_FSTG) spkernel = 1;
    }
    if (units) {
        /* SPMASK: the list of units is one operand */
        if (form->operand_count != 1u) return 0;
        expect[0].op.type = CDISASM_TIC6X_OP_UNITS;
        for (i = 0; i < st->operand_count; ++i) {
            uint32_t bit = xt_unit_bit(st->operand[i]);
            if (!bit || (expect[0].op.value & bit)) return 0;
            expect[0].op.value |= bit;
        }
    } else {
        if (form->operand_count != st->operand_count) return 0;
        for (i = 0; i < form->operand_count; ++i)
            if (!xt_expect_operand(ctx, &descs[i], st->operand[i], &expect[i])) return 0;
    }
    if (spkernel) {
        /* fstg and fcyc share a 6-bit field, split by the SPLOOP's interval */
        uint32_t n, fstg, fcyc, field, reversed = 0;
        if (form->operand_count != 2u || !st->ii) return 0;
        n = cdisasm_tic6x_fcyc_bits(st->ii);
        fstg = (uint32_t)expect[0].op.value;
        fcyc = (uint32_t)expect[1].op.value;
        if (expect[0].op.value < 0 || expect[1].op.value < 0 || fcyc >> n || fstg >> (6u - n)) return 0;
        for (i = 0; i < 6u - n; ++i)
            if ((fstg >> i) & 1u) reversed |= 1u << (5u - n - i);
        field = fcyc | reversed << n;
        if (compact) base |= (field & 1u) | ((field >> 1) & 7u) << 7 | ((field >> 4) & 3u) << 14;
        else base |= field << 22;
    }
    xt_side_bits(&form->unit_side, form->mask, side_bits, &side_count);
    xt_side_bits(&form->cross, form->mask, side_bits, &side_count);
    xt_side_bits(&form->data_side, form->mask, side_bits, &side_count);
    for (i = 0; i < form->operand_count; ++i) {
        xt_side_bits(&descs[i].side, form->mask, side_bits, &side_count);
        xt_side_bits(&descs[i].side2, form->mask, side_bits, &side_count);
    }
    for (combo = 0; combo < (1u << side_count); ++combo) {
        uint32_t in = base, bits;
        int ok = 1;
        for (i = 0; i < side_count; ++i)
            if ((combo >> i) & 1u) in |= 1u << side_bits[i];
        for (i = 0; ok && i < form->operand_count; ++i)
            if (!spkernel && !xt_encode_operand(st, &descs[i], &expect[i], ctx->pc, &in)) ok = 0;
        if (!ok || ((in ^ form->match) & form->mask & valid)) continue;
        bits = compact ? in & 0xFFFFu : in;
        if (!xt_verify(st, id, expect, bits, ctx->pc)) continue;
        /* gas writes a double-precision source that has one register field (bits 22..18, bits
         * 17..13 ignored) as the low register in bits 17..13 and the high one in bits 22..18 */
        for (i = 0; !compact && i < form->operand_count; ++i) {
            uint32_t k, others = 0, alternative;
            if (descs[i].kind != CDISASM_TIC6X_OPK_PAIR || cdisasm_tic6x_slot_bits(descs[i].slot) != 31u << 18 || (form->mask & (31u << 13))) continue;
            for (k = 0; k < form->operand_count; ++k)
                if (k != i) others |= cdisasm_tic6x_slot_bits(descs[k].slot) | cdisasm_tic6x_slot_bits(descs[k].slot2);
            for (k = 0; k < side_count; ++k) others |= 1u << side_bits[k];
            if (others & (31u << 13)) continue;
            alternative = (bits & ~(31u << 13 | 31u << 18)) | (uint32_t)expect[i].op.reg << 13 | ((uint32_t)expect[i].op.reg | 1u) << 18;
            if (xt_verify(st, id, expect, alternative, ctx->pc)) bits = alternative;
        }
        *result = bits;
        return 1;
    }
    return 0;
}

/* ".L1", ".S2X", ".D1T2" */
static int xt_unit(const char *text, xt_statement *st)
{
    static const char letters[] = "LSMD";
    const char *p = text + 1, *at = *p ? strchr(letters, toupper((unsigned char)*p)) : NULL;
    if (*text != '.' || !at || (p[1] != '1' && p[1] != '2')) return 0;
    st->unit = (uint32_t)(at - letters) + CDISASM_TIC6X_UNIT_L;
    st->unit_side = (uint32_t)(p[1] - '0');
    p += 2;
    if (toupper((unsigned char)*p) == 'T' && (p[1] == '1' || p[1] == '2')) {
        st->data_side = (uint32_t)(p[1] - '0');
        p += 2;
    }
    if (toupper((unsigned char)*p) == 'X') {
        st->cross = 1;
        ++p;
    }
    if (*p) return 0;
    st->has_unit = 1;
    return 1;
}

/* Splits "[cond] name .unit op,op,..." in st->text. */
static int xt_parse(xc_context *ctx, xt_statement *st)
{
    char *p = xc_trim(st->text), *end;
    int depth = 0;
    if (*p == '[') {
        uint32_t c;
        static const char *const names[14] = {"", "", "b0", "!b0", "b1", "!b1", "b2", "!b2", "a1", "!a1", "a2", "!a2", "a0", "!a0"};
        end = strchr(p, ']');
        if (!end) return xc_error(ctx, "unterminated TMS320C6000 condition");
        *end = 0;
        /* by the creg/z value (cdisasm's names belong to its optional formatter) */
        for (c = 2; c <= 13u; ++c)
            if (xc_equal(xc_trim(p + 1), names[c])) break;
        if (c > 13u) return xc_error(ctx, "unknown TMS320C6000 condition '[%s]'", p + 1);
        st->condition = c;
        p = xc_trim(end + 1);
    }
    st->mnemonic = p;
    while (*p && !isspace((unsigned char)*p)) ++p;
    if (*p) *p++ = 0;
    p = xc_trim(p);
    if (*p == '.' && isalpha((unsigned char)p[1])) {
        char *unit = p;
        while (*p && !isspace((unsigned char)*p)) ++p;
        if (*p) *p++ = 0;
        if (!xt_unit(unit, st)) return xc_error(ctx, "invalid TMS320C6000 functional unit '%s'", unit);
        p = xc_trim(p);
    }
    while (*p) {
        if (st->operand_count == XT_OPERANDS) return xc_error(ctx, "too many TMS320C6000 operands");
        st->operand[st->operand_count++] = p;
        for (; *p; ++p) {
            if (*p == '(' || *p == '[') ++depth;
            else if (*p == ')' || *p == ']') --depth;
            else if (*p == ',' && depth <= 0) break;
        }
        if (*p) {
            *p++ = 0;
            if (!*xc_trim(p)) return xc_error(ctx, "empty TMS320C6000 operand");
        }
        st->operand[st->operand_count - 1] = xc_trim(st->operand[st->operand_count - 1]);
        if (!*st->operand[st->operand_count - 1]) return xc_error(ctx, "empty TMS320C6000 operand");
    }
    return 1;
}

static uint32_t xt_header(const xc_context *ctx)
{
    return ctx->tic6x_header && (ctx->pc & ~UINT64_C(31)) == ctx->tic6x_packet ? ctx->tic6x_header : 0u;
}

static int xt_word(xc_context *ctx, uint32_t word)
{
    unsigned i;
    for (i = 0; i < 4; ++i) ctx->bytes[ctx->size++] = (uint8_t)(word >> ((ctx->mode & 1u) ? 24u - 8u * i : 8u * i));
    return 1;
}

/* ".fphead VALUE" / "<fetch packet header VALUE>" */
static int xt_fphead(xc_context *ctx, const char *text, int has_value)
{
    uint64_t value = 0;
    uint32_t position = (uint32_t)(ctx->pc & 31u);
    if (has_value && !xc_eval(ctx, text, &value)) return 0;
    if (value > UINT32_C(0xFFFFFFFF)) return xc_error(ctx, "a fetch packet header is a 32-bit value");
    if (ctx->processor != CDISASM_TIC6X_CPU_C64XP && ctx->processor != CDISASM_TIC6X_CPU_C674X)
        return xc_error(ctx, "fetch packet headers need a C64x+ or C674x processor");
    if (ctx->tic6x_half) return xc_error(ctx, "the second compact instruction of the word is missing");
    if (position == 0u) {
        if (!has_value) return xc_error(ctx, ".fphead needs the header value");
        if (!CDISASM_TIC6X_IS_HEADER((uint32_t)value))
            return xc_error(ctx, "a fetch packet header has 1110 in bits 31..28");
        ctx->tic6x_header = (uint32_t)value;
        ctx->tic6x_packet = ctx->pc;
        return 1;
    }
    if (position != 28u) return xc_error(ctx, "a fetch packet header is declared at offset 0 of the packet and emitted at offset 28");
    if (!xt_header(ctx)) return xc_error(ctx, "no fetch packet header was declared (.fphead VALUE at the packet's start)");
    if (has_value && (uint32_t)value != ctx->tic6x_header) return xc_error(ctx, "the header differs from the one declared for this fetch packet");
    xt_word(ctx, ctx->tic6x_header);
    if (ctx->tic6x_prev && ctx->tic6x_end == ctx->pc) {
        ctx->tic6x_end = ctx->pc + 4u;
        ctx->tic6x_back = (uint8_t)(ctx->tic6x_back + 4u);
    }
    return 1;
}

int xc_encode_tic6x(xc_context *ctx, const char *word, const char *text)
{
    xt_statement st;
    const cdisasm_tic6x_form *forms = cdisasm_tic6x_forms();
    uint32_t id, bits = 0, position = (uint32_t)(ctx->pc & 31u), named = 0, sized = 0, slot_index = 0;
    int parallel = 0, protect = 0, compact = 0, found = 0;
    char one[2] = "1", zero[2] = "0"; /* operands of the bare "nop" and "spkernel" */
    char *p;
    size_t n;
    ctx->size = 0;
    if (xc_equal(word, ".fphead") || xc_equal(word, "fphead")) return xt_fphead(ctx, text, *text != 0);
    memset(&st, 0, sizeof(st));
    if (strlen(word) + strlen(text) + 2 > sizeof(st.text)) return xc_error(ctx, "TMS320C6000 statement too long");
    n = strlen(word);
    memcpy(st.text, word, n);
    st.text[n] = ' ';
    memcpy(st.text + n + 1, text, strlen(text) + 1);
    p = xc_trim(st.text);
    if (!strncmp(p, "<fetch packet header", 20)) {
        char *end = strchr(p, '>');
        if (!end || end[1]) return xc_error(ctx, "invalid fetch packet header statement");
        *end = 0;
        return xt_fphead(ctx, xc_trim(p + 20), 1);
    }
    if (p[0] == '|' && p[1] == '|') {
        parallel = 1;
        p = xc_trim(p + 2);
    }
    /* objdump's mark of an instruction in a packet with PROT set */
    n = strlen(p);
    if (n > 5 && xc_equal(p + n - 5, "nop 5")) {
        char *q = p + n - 5;
        while (q > p && isspace((unsigned char)q[-1])) --q;
        if (q - p > 2 && q[-1] == '|' && q[-2] == '|') {
            q[-2] = 0;
            protect = 1;
        }
    }
    memmove(st.text, p, strlen(p) + 1);
    if (!xt_parse(ctx, &st)) return 0;
    if (!*st.mnemonic) return xc_error(ctx, "missing TMS320C6000 instruction");
    st.header = xt_header(ctx);
    st.ii = ctx->tic6x_ii;
    st.cpu = ctx->processor;
    if (st.header) {
        if (position >= 28u) return xc_error(ctx, "the fetch packet header belongs here (.fphead)");
        compact = (int)((CDISASM_TIC6X_HEADER_LAYOUT(st.header) >> (position / 4u)) & 1u);
    }
    /* big-endian: the second compact instruction of a word comes right after the first */
    if (ctx->tic6x_half && (!compact || ctx->tic6x_end != ctx->pc || (ctx->pc & 3u) != 2u))
        return xc_error(ctx, "the second compact instruction of the word is missing");
    if (compact && (ctx->mode & 1u) && !ctx->tic6x_half && (ctx->pc & 3u))
        return xc_error(ctx, "a big-endian pair of compact TMS320C6000 instructions starts at a multiple of 4");
    if (!compact && (ctx->pc & 3u)) return xc_error(ctx, "a 32-bit TMS320C6000 instruction starts at a multiple of 4");
    if (compact && (ctx->pc & 1u)) return xc_error(ctx, "a compact TMS320C6000 instruction starts at an even address");
    if (protect && !(st.header && CDISASM_TIC6X_HEADER_PROT(st.header)))
        return xc_error(ctx, "'|| nop 5' marks an instruction of a fetch packet whose header has PROT set");
    if (!st.operand_count && xc_equal(st.mnemonic, "nop")) {
        /* "nop" is "nop 1" */
        st.operand[st.operand_count++] = one;
    }
    if (!st.operand_count && xc_equal(st.mnemonic, "spkernel")) {
        /* "spkernel" is "spkernel 0,0" */
        st.operand[st.operand_count++] = zero;
        st.operand[st.operand_count++] = zero;
    }
    for (id = 0; id < cdisasm_tic6x_form_count() && !found; ++id) {
        if (!xc_equal(st.mnemonic, cdisasm_tic6x_name(forms[id].name_id))) continue;
        ++named;
        if (((forms[id].form_flags & CDISASM_TIC6X_FORM_COMPACT) != 0) != compact) continue;
        ++sized;
        found = xt_try_form(ctx, &st, id, &bits);
    }
    if (!found) {
        if (!named) return xc_error(ctx, "unknown TMS320C6000 instruction '%s'", st.mnemonic);
        if (!sized)
            return xc_error(ctx, compact ? "'%s' has no compact form, and the header declares compact instructions for this word"
                                         : "'%s' has only compact forms: they need a fetch packet header (.fphead)",
                            st.mnemonic);
        if (ctx->unresolved && !ctx->final) {
            /* a forward reference: the size is known */
            bits = 0;
        } else {
            return xc_error(ctx, "no %sTMS320C6000 form of '%s' takes these operands on this processor", compact ? "compact " : "", st.mnemonic);
        }
    }
    /* "||": the previous instruction's p-bit */
    if (compact) slot_index = position / 2u;
    {
        int adjacent = ctx->tic6x_prev && ctx->tic6x_end == ctx->pc;
        if (parallel) {
            if (!adjacent) return xc_error(ctx, "'||' needs an instruction right before it");
            if (ctx->tic6x_prev == 1u) {
                if (!xc_tic6x_set_parallel(ctx, ctx->tic6x_back)) return 0;
            } else if (!ctx->tic6x_prev_p) {
                return xc_error(ctx, "'||' after a compact instruction whose p-bit is clear in the fetch packet header");
            }
        } else if (adjacent && ctx->tic6x_prev == 2u && ctx->tic6x_prev_p) {
            return xc_error(ctx, "the fetch packet header's p-bit makes this instruction parallel to the previous one: write '||'");
        }
    }
    if (found) {
        cdisasm_tic6x_slot slot;
        if (cdisasm_tic6x_decode_slot(st.cpu, CDISASM_TIC6X_MODE_STRICT | CDISASM_TIC6X_MODE_II(st.ii), bits, compact, st.header, ctx->pc, &slot) &&
            (slot.flags & CDISASM_TIC6X_FORM_SPLOOP) && slot.operand[0].value >= 1 && slot.operand[0].value <= 14)
            ctx->tic6x_ii = (uint8_t)slot.operand[0].value;
    }
    if (!compact) {
        xt_word(ctx, bits);
        ctx->tic6x_prev = 1;
        ctx->tic6x_back = (ctx->mode & 1u) ? 1u : 4u; /* from the end to the byte with bit 0 */
        ctx->tic6x_end = ctx->pc + 4u;
        return 1;
    }
    ctx->tic6x_prev = 2;
    ctx->tic6x_prev_p = (uint8_t)((CDISASM_TIC6X_HEADER_PBITS(st.header) >> slot_index) & 1u);
    ctx->tic6x_end = ctx->pc + 2u;
    if (!(ctx->mode & 1u)) {
        ctx->bytes[ctx->size++] = (uint8_t)bits;
        ctx->bytes[ctx->size++] = (uint8_t)(bits >> 8);
    } else if (!ctx->tic6x_half) {
        /* big-endian: the lower address is the low half of the word, stored last. The two
         * bytes reserved here are the high half, which the second instruction fills in. */
        ctx->tic6x_low = (uint16_t)bits;
        ctx->tic6x_half = 1;
        ctx->bytes[ctx->size++] = 0;
        ctx->bytes[ctx->size++] = 0;
    } else {
        if (!xc_tic6x_set_high_half(ctx, (uint16_t)bits)) return 0;
        ctx->bytes[ctx->size++] = (uint8_t)(ctx->tic6x_low >> 8);
        ctx->bytes[ctx->size++] = (uint8_t)ctx->tic6x_low;
        ctx->tic6x_half = 0;
    }
    return 1;
}

void xc_tic6x_reset(xc_context *ctx)
{
    ctx->tic6x_header = 0;
    ctx->tic6x_packet = 0;
    ctx->tic6x_end = 0;
    ctx->tic6x_prev = 0;
    ctx->tic6x_prev_p = 0;
    ctx->tic6x_back = 0;
    ctx->tic6x_ii = 0;
    ctx->tic6x_half = 0;
    ctx->tic6x_low = 0;
}

int xc_tic6x_finish(xc_context *ctx)
{
    if (ctx->tic6x_half) return xc_error(ctx, "the second compact instruction of the last word is missing");
    return 1;
}

int xc_tic6x_processor_valid(xc_context *ctx)
{
    if (!cdisasm_tic6x_cpu_name(ctx->processor))
        return xc_error(ctx, "unknown TMS320C6000 processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode > 1u) return xc_error(ctx, "TMS320C6000 mode is 0 (little-endian) or 1 (big-endian)");
    return 1;
}

#else

int xc_encode_tic6x(xc_context *ctx, const char *word, const char *text)
{
    (void)word;
    (void)text;
    return xc_error(ctx, "TMS320C6000 support is disabled in this xxasm build");
}

void xc_tic6x_reset(xc_context *ctx)
{
    (void)ctx;
}

int xc_tic6x_finish(xc_context *ctx)
{
    (void)ctx;
    return 1;
}

int xc_tic6x_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "TMS320C6000 support is disabled in this xxasm build");
}

#endif
