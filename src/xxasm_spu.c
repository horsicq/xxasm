/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* SPU encoder: the public cdisasm forms/aliases are the only opcode catalog.
 * IBM SPU ISA v1.2 and Assembly Language Specification v1.6 define the
 * recipes exposed there. Each candidate is decoded and compared as typed
 * operands, including raw fields, controls and local-store targets.
 * Instruction words are always BE; ctx->big_endian controls data only. */
#include "xxasm_internal.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_SPU
#include <cdisasm/cdisasm_spu.h>
#if !USE_ARCH_SPU
#error "XXASM_ENABLE_SPU requires cdisasm built with USE_ARCH_SPU"
#endif

#define XS_TEXT 256

static uint32_t xs_mask(unsigned bits)
{
    return bits == 32 ? UINT32_MAX : (UINT32_C(1) << bits) - 1u;
}

/* The common expression evaluator is unsigned modulo 2^64. Check a small
 * signed interval before converting, avoiding overflow in forward fixups. */
static int xs_signed(uint64_t value, int64_t low, int64_t high, int64_t *out)
{
    if (value <= (uint64_t)high) {
        *out = (int64_t)value;
        return 1;
    }
    if (low < 0 && value >= (uint64_t)low) {
        *out = -(int64_t)(UINT64_C(0) - value);
        return 1;
    }
    return 0;
}

static int xs_decimal(const char *text, uint64_t *value)
{
    uint64_t result = 0;
    if (!isdigit((unsigned char)*text)) return 0;
    for (; *text; ++text) {
        if (!isdigit((unsigned char)*text) || result > 127) return 0;
        result = result * 10u + (unsigned)(*text - '0');
    }
    if (result > 127) return 0;
    *value = result;
    return 1;
}

static int xs_register(xc_context *ctx, const char *text, uint64_t *value)
{
    if (*text == '$') {
        ++text;
        if (xc_equal(text, "lr")) {
            *value = 0;
            return 1;
        }
        if (xc_equal(text, "sp")) {
            *value = 1;
            return 1;
        }
        return xs_decimal(text, value);
    }
    if (!xc_eval(ctx, text, value)) return 0;
    if (!ctx->final && ctx->unresolved) *value = 0;
    return *value < 128;
}

static int xs_operand(xc_context *ctx, const cdisasm_spu_form *form, unsigned index, const char *source, cdisasm_spu_operand *expected, uint32_t *word)
{
    const cdisasm_spu_form_operand *spec = &form->operand[index];
    uint64_t value = 0, base = 0;
    int64_t scaled, minimum, maximum, raw;
    uint32_t target;
    const char *name = cdisasm_spu_name(form->name_id);
    if (spec->kind == CDISASM_SPU_OP_REGISTER) {
        if (!xs_register(ctx, source, &value)) return 0;
    } else if (spec->kind == CDISASM_SPU_OP_SPR && *source == '$') {
        if (tolower((unsigned char)source[1]) != 's' || tolower((unsigned char)source[2]) != 'p' || !xs_decimal(source + 3, &value)) return 0;
    } else if (spec->kind == CDISASM_SPU_OP_CHANNEL) {
        cdisasm_cpu_id cpu = ctx->processor;
        int direction = !strcmp(name, "rchcnt") ? -1 : (spec->access & CDISASM_SPU_ACCESS_WRITE) != 0;
        int32_t number;
        if (ctx->spu_features_remove & CDISASM_SPU_FEATURE_MFC) cpu = CDISASM_SPU_CPU_SPU;
        number = cdisasm_spu_channel_from_name(cpu, source, direction);
        if (number >= 0) value = (uint32_t)number;
        else if (*source == '$' || !xc_eval(ctx, source, &value)) return 0;
    } else if (spec->kind == CDISASM_SPU_OP_MEMORY) {
        char text[XS_TEXT], *open, *end;
        size_t length = strlen(source);
        if (length >= sizeof(text)) return 0;
        memcpy(text, source, length + 1);
        end = text + length;
        while (end > text && isspace((unsigned char)end[-1])) --end;
        if (end == text || end[-1] != ')') return 0;
        end[-1] = 0;
        open = strrchr(text, '(');
        if (!open) return 0;
        *open++ = 0;
        if (!xs_register(ctx, xc_trim(open), &base)) return 0;
        if (*xc_trim(text) && !xc_eval(ctx, xc_trim(text), &value)) return 0;
    } else if (!xc_eval(ctx, source, &value)) return 0;

    /* Unknown expressions reserve the fixed four-byte slot; final pass
     * resolves every operand and performs the same complete verification. */
    if (!ctx->final && ctx->unresolved) value = 0;
    else if (spec->flags & CDISASM_SPU_OPERAND_RELATIVE) {
        uint64_t delta = value - ctx->pc;
        int64_t limit = INT64_C(1) << (spec->bits + spec->shift - 1u);
        if (!xs_signed(delta, -limit, limit - 1, &scaled) && !ctx->location_expression && value <= CDISASM_SPU_DEFAULT_LOCAL_STORE_MASK &&
            ctx->pc <= CDISASM_SPU_DEFAULT_LOCAL_STORE_MASK) {
            /* Absolute labels across the conventional local-store boundary.
             * Explicit .+/-displacements must retain their requested bits. */
            uint32_t wrapped = (uint32_t)delta & CDISASM_SPU_DEFAULT_LOCAL_STORE_MASK;
            delta = wrapped <= (CDISASM_SPU_DEFAULT_LOCAL_STORE_MASK >> 1) ? wrapped : (uint64_t)wrapped - ((uint64_t)CDISASM_SPU_DEFAULT_LOCAL_STORE_MASK + 1u);
        }
        value = delta;
    }
    /* Assembly Language Specification v1.6 section 2.5: @h/@l extract
     * 16-bit address fragments. Signed I16 fields retain those exact bits. */
    if (ctx->ppc_fragment && spec->bits == 16 && spec->shift == 0 && (spec->flags & CDISASM_SPU_OPERAND_SIGNED) && value >= 0x8000 && value <= 0xffff)
        value -= UINT64_C(0x10000);
    if (spec->flags & CDISASM_SPU_OPERAND_SCALE_NEGATE) {
        minimum = (int64_t)spec->bias - xs_mask(spec->bits);
        maximum = spec->bias;
    } else if (spec->flags & CDISASM_SPU_OPERAND_SIGNED) {
        minimum = -(INT64_C(1) << (spec->bits - 1u));
        maximum = (INT64_C(1) << (spec->bits - 1u)) - 1;
    } else {
        minimum = 0;
        maximum = xs_mask(spec->bits);
    }
    minimum *= INT64_C(1) << spec->shift;
    maximum *= INT64_C(1) << spec->shift;
    if (!xs_signed(value, minimum, maximum, &scaled) || (value & ((UINT64_C(1) << spec->shift) - 1u))) return 0;
    raw = scaled / (INT64_C(1) << spec->shift);
    if (spec->flags & CDISASM_SPU_OPERAND_SCALE_NEGATE) raw = spec->bias - raw;
    expected->raw = (uint32_t)raw & xs_mask(spec->bits);
    expected->value = scaled;
    expected->type = spec->kind;
    expected->access = spec->access;
    expected->bits = spec->bits;
    expected->shift = spec->shift;
    expected->flags = spec->flags;
    if ((spec->flags & CDISASM_SPU_OPERAND_SCALE_NEGATE) && (scaled < 0 || scaled > 127)) expected->flags |= CDISASM_SPU_OPERAND_EXECUTION_UNDEFINED;
    if (spec->kind == CDISASM_SPU_OP_REGISTER) {
        expected->reg = (uint8_t)expected->raw;
        expected->size = 16;
    } else if (spec->kind == CDISASM_SPU_OP_MEMORY) {
        uint32_t mask = xs_mask(spec->base_width) << spec->base_lsb;
        *word = (*word & ~mask) | ((uint32_t)base << spec->base_lsb);
        expected->base = (uint8_t)base;
        expected->size = (form->flags & (CDISASM_SPU_FLAG_LOAD | CDISASM_SPU_FLAG_STORE)) ? 16 : 0;
    } else if (spec->kind == CDISASM_SPU_OP_ADDRESS || spec->kind == CDISASM_SPU_OP_HINT) {
        target = (uint32_t)scaled;
        if (spec->flags & CDISASM_SPU_OPERAND_RELATIVE) target += (uint32_t)ctx->pc;
        target &= CDISASM_SPU_DEFAULT_LOCAL_STORE_MASK;
        if (spec->kind == CDISASM_SPU_OP_ADDRESS && (form->flags & (CDISASM_SPU_FLAG_LOAD | CDISASM_SPU_FLAG_STORE))) {
            target &= ~UINT32_C(15);
            expected->size = 16;
        } else target &= ~UINT32_C(3);
        expected->target = target;
    }
    return cdisasm_spu_field_set(word, spec, expected->raw);
}

static int xs_same(const cdisasm_spu_operand *a, const cdisasm_spu_operand *b)
{
    return a->type == b->type && a->access == b->access && a->size == b->size && a->reg == b->reg && a->base == b->base && a->bits == b->bits && a->shift == b->shift &&
           a->flags == b->flags && a->raw == b->raw && a->value == b->value && a->target == b->target;
}

static int xs_try(xc_context *ctx, const xc_instruction *instruction, uint32_t form_id, const cdisasm_spu_alias *alias, uint32_t controls)
{
    const cdisasm_spu_form *form = &cdisasm_spu_forms()[form_id];
    cdisasm_spu_instruction decoded;
    cdisasm_spu_operand expected[CDISASM_SPU_MAX_OPERANDS];
    uint32_t word = form->match | controls;
    uint64_t branch_target = 0;
    unsigned i, count = alias ? alias->operand_count : form->operand_count;
    uint8_t bytes[4];
    if (instruction->count != count || !cdisasm_spu_form_available(form, ctx->processor, ctx->mode, NULL)) return 0;
    if ((ctx->spu_features_remove & CDISASM_SPU_FEATURE_DP_COMPARE) && !cdisasm_spu_form_available(form, CDISASM_SPU_CPU_SPU, ctx->mode, NULL)) return 0;
    if (alias) word = (word & ~alias->mask) | alias->match;
    memset(expected, 0, sizeof(expected));
    for (i = 0; i < form->operand_count; ++i) {
        const char *source = NULL;
        char literal[32];
        unsigned j;
        if (!alias) source = instruction->operands[i];
        else
            for (j = 0; j < count; ++j)
                if (alias->operand_index[j] == i) source = instruction->operands[j];
        if (!source) {
            /* Omitted alias operands are fixed by its public predicate. All
             * current projections omit zero registers/immediates only. */
            uint32_t raw = cdisasm_spu_field_get(word, &form->operand[i]);
            if (raw || form->operand[i].kind == CDISASM_SPU_OP_MEMORY || (form->operand[i].flags & CDISASM_SPU_OPERAND_SCALE_NEGATE)) return 0;
            snprintf(literal, sizeof(literal), "%s", (form->operand[i].flags & CDISASM_SPU_OPERAND_RELATIVE) ? "." : "0");
            source = literal;
        }
        if (!xs_operand(ctx, form, i, source, &expected[i], &word)) return 0;
        if ((form->flags & CDISASM_SPU_FLAG_JUMP) && expected[i].type == CDISASM_SPU_OP_ADDRESS) branch_target = expected[i].target;
    }
    if (alias && (word & alias->mask) != alias->match) return 0;
    if (!cdisasm_spu_form_valid(form, ctx->processor, ctx->mode, NULL, word)) return 0;
    bytes[0] = (uint8_t)(word >> 24);
    bytes[1] = (uint8_t)(word >> 16);
    bytes[2] = (uint8_t)(word >> 8);
    bytes[3] = (uint8_t)word;
    if (cdisasm_spu_decode(ctx->processor, ctx->mode, bytes, 4, ctx->pc, NULL, &decoded) != 4 || decoded.form_id != form_id || decoded.name_id != form->name_id ||
        decoded.word != word || decoded.controls != (word & form->control_mask) || decoded.flags != form->flags || decoded.operand_count != form->operand_count ||
        decoded.branch_target != branch_target)
        return 0;
    for (i = 0; i < form->operand_count; ++i)
        if (!xs_same(&expected[i], &decoded.operand[i])) return 0;
    memcpy(ctx->bytes, bytes, 4);
    ctx->size = 4;
    ctx->catalog_verified = true;
    return 1;
}

int xc_encode_spu(xc_context *ctx, const xc_instruction *instruction)
{
    const cdisasm_spu_form *forms = cdisasm_spu_forms();
    const cdisasm_spu_alias *aliases = cdisasm_spu_aliases();
    uint32_t i;
    int named = 0;
    xxasm_error saved = {0};
    ctx->size = 0;
    if (ctx->pc & 3u) return xc_error(ctx, "SPU instruction address must be aligned to four bytes");
    for (i = 0; i < cdisasm_spu_form_count() + cdisasm_spu_alias_count(); ++i) {
        uint32_t form_id = i, controls = 0;
        const cdisasm_spu_alias *alias = NULL;
        xc_context trial = *ctx;
        xxasm_error error = {0};
        if (i < cdisasm_spu_form_count()) {
            const char *base = cdisasm_spu_name(forms[i].name_id);
            size_t length = strlen(base);
            if (!xc_equal(instruction->mnemonic, base)) {
                char spelling[64];
                char suffix = 0;
                if (forms[i].constraint == CDISASM_SPU_CONSTRAINT_DE) {
                    if (strlen(instruction->mnemonic) == length + 1u) {
                        suffix = (char)tolower((unsigned char)instruction->mnemonic[length]);
                        controls = suffix == 'd' ? CDISASM_SPU_CONTROL_DISABLE : suffix == 'e' ? CDISASM_SPU_CONTROL_ENABLE : 0;
                    }
                } else if (forms[i].control_mask & CDISASM_SPU_CONTROL_PREFETCH) {
                    suffix = forms[i].constraint == CDISASM_SPU_CONSTRAINT_HBR ? 'p' : 'c';
                    controls = CDISASM_SPU_CONTROL_PREFETCH;
                }
                if (!controls) continue;
                snprintf(spelling, sizeof(spelling), "%s%c", base, suffix);
                if (!xc_equal(instruction->mnemonic, spelling)) continue;
            }
        } else {
            alias = &aliases[i - cdisasm_spu_form_count()];
            if (!xc_equal(instruction->mnemonic, alias->name)) continue;
            form_id = alias->form_id;
        }
        named = 1;
        trial.error = &error;
        if (xs_try(&trial, instruction, form_id, alias, controls)) {
            memcpy(ctx->bytes, trial.bytes, trial.size);
            ctx->size = trial.size;
            ctx->unresolved = trial.unresolved;
            ctx->catalog_verified = true;
            return 1;
        }
        if (error.message[0] && !saved.message[0]) saved = error;
    }
    if (saved.message[0]) return xc_error(ctx, "%s", saved.message);
    return xc_error(ctx, named ? "%s: operands are not encodable on this SPU profile" : "unknown SPU instruction: %s", instruction->mnemonic);
}

int xc_spu_processor_valid(xc_context *ctx)
{
    if (!cdisasm_spu_cpu_features(ctx->processor)) return xc_error(ctx, "unknown SPU processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode && ctx->mode != 32) return xc_error(ctx, "SPU supports only 32-bit addressing mode");
    if (ctx->revision || ctx->variant || ctx->ppc_vle) return xc_error(ctx, "SPU does not accept revision, encoding variant or PPC VLE options");
    return 1;
}

int xc_spu_option(xc_context *ctx, const char *option, const char *value)
{
    uint32_t feature = xc_equal(option, "mfc") ? CDISASM_SPU_FEATURE_MFC : CDISASM_SPU_FEATURE_DP_COMPARE;
    if (!xc_equal(value, "on") && !xc_equal(value, "off")) return xc_error(ctx, "SPU %s requires on or off", option);
    if (!(cdisasm_spu_cpu_features(ctx->processor) & feature)) return xc_error(ctx, "SPU %s facility is unavailable on this profile", option);
    if (xc_equal(value, "off")) ctx->spu_features_remove |= feature;
    else ctx->spu_features_remove &= ~feature;
    return 1;
}
#else
int xc_encode_spu(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "SPU support is disabled in this xxasm build");
}
int xc_spu_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "SPU support is disabled in this xxasm build");
}
int xc_spu_option(xc_context *ctx, const char *option, const char *value)
{
    (void)option;
    (void)value;
    return xc_error(ctx, "SPU support is disabled in this xxasm build");
}
#endif
