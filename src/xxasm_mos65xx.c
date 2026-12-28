/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* MOS encoder: the public cdisasm catalog supplies every opcode, profile and
 * operand recipe. Manufacturer/community provenance is carried by that catalog.
 * The encoder verifies each candidate by typed decode at the same PC/state. */
#include "xxasm_internal.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#if XXASM_ENABLE_MOS65XX
#include <cdisasm/cdisasm_mos65xx.h>
#if !USE_ARCH_MOS65XX
#error "XXASM_ENABLE_MOS65XX requires cdisasm built with USE_ARCH_MOS65XX"
#elif defined(CDISASM_MOS65XX_CPU_6502_UNDOC)
#error "xxasm requires the cdisasm MOS65XX catalog with flag-based undocumented opcodes"
#endif

#define XM_TEXT 1024

static int xm_is816(cdisasm_cpu_id cpu)
{
    return cpu == CDISASM_MOS65XX_CPU_65816 || cpu == CDISASM_MOS65XX_CPU_65802;
}

static void xm_flags(const xc_context *ctx, cdisasm_decode_flags *flags)
{
    cdisasm_decode_flags_reset(flags);
    flags->bitmap[0] = ctx->mos65xx_state;
    if (ctx->undocumented && ctx->processor == CDISASM_MOS65XX_CPU_6502)
        flags->bitmap[0] |= CDISASM_MOS65XX_DECODE_UNDOCUMENTED;
}

int xc_mos65xx_processor_valid(xc_context *ctx)
{
    uint32_t mode = xm_is816(ctx->processor) ? 24u : 16u;
    if (!cdisasm_mos65xx_cpu_mode_mask(ctx->processor)) return xc_error(ctx, "unknown or source-gated MOS65XX processor ID 0x%08x", (unsigned)ctx->processor);
    if (ctx->mode && ctx->mode != mode) return xc_error(ctx, "MOS65XX profile requires %u-bit code addressing", mode);
    if (ctx->big_endian || ctx->revision || ctx->variant || ctx->ppc_vle)
        return xc_error(ctx, "MOS65XX requires little-endian storage and does not accept revision, variant or PPC options");
    if (ctx->mos65xx_state && !xm_is816(ctx->processor)) return xc_error(ctx, "MOS65XX width state requires a 65816 processor");
    if ((ctx->mos65xx_state & 6u) && !(ctx->mos65xx_state & 1u)) return xc_error(ctx, "16-bit accumulator/index declarations require native state");
    if (ctx->mos65xx_state & ~7u) return xc_error(ctx, "unknown MOS65XX state flags");
    ctx->mode = mode;
    ctx->big_endian = false;
    return 1;
}

int xc_mos65xx_directive(xc_context *ctx, const char *word, const char *text)
{
    uint32_t state = ctx->mos65xx_state;
    if (xc_equal(word, ".emulation")) state = 0;
    else if (xc_equal(word, ".native")) state |= 1u;
    else if (xc_equal(word, ".a8")) state &= ~2u;
    else if (xc_equal(word, ".a16")) state |= 2u;
    else if (xc_equal(word, ".i8")) state &= ~4u;
    else if (xc_equal(word, ".i16")) state |= 4u;
    else return -1;
    if (*text) return xc_error(ctx, "%s takes no operands", word);
    if (!xm_is816(ctx->processor)) return xc_error(ctx, "%s requires a 65816 processor", word);
    if ((state & 6u) && !(state & 1u)) return xc_error(ctx, "%s requires native state", word);
    ctx->mos65xx_state = state;
    return xc_mos65xx_processor_valid(ctx);
}

static int xm_suffix(char *text, char reg)
{
    size_t n = strlen(text);
    while (n && isspace((unsigned char)text[n - 1])) text[--n] = 0;
    if (!n || tolower((unsigned char)text[n - 1]) != reg) return 0;
    --n;
    while (n && isspace((unsigned char)text[n - 1])) --n;
    if (!n || text[n - 1] != ',') return 0;
    text[n - 1] = 0;
    return 1;
}

static int xm_wrap(char **text, char open, char close)
{
    char *p = xc_trim(*text);
    size_t n = strlen(p);
    if (n < 2 || p[0] != open || p[n - 1] != close) return 0;
    p[n - 1] = 0;
    *text = xc_trim(p + 1);
    return 1;
}

/* Select syntax, independently of evaluating numeric operands. In particular,
 * a small absolute value never silently becomes a direct-page offset on816. */
static int xm_sources(xc_context *ctx, const xc_instruction *insn, const cdisasm_mos65xx_form *form,
                      char *storage, char **source, int *force)
{
    unsigned i;
    char *p;
    size_t used = 0;
    *force = 0;
    for (i = 0; i < insn->count; ++i) {
        size_t n = strlen(insn->operands[i]);
        if (used + n + 2 > XM_TEXT) return 0;
        if (i) storage[used++] = ',';
        memcpy(storage + used, insn->operands[i], n);
        used += n;
    }
    storage[used] = 0;
    p = xc_trim(storage);
    if (form->address_mode == CDISASM_MOS65XX_AM_IMP) return !*p;
    if (form->address_mode == CDISASM_MOS65XX_AM_ACC) {
        if (*p && !xc_equal(p, "a")) return 0;
        source[0] = p;
        return 1;
    }
    if (form->address_mode == CDISASM_MOS65XX_AM_IMM) {
        if (!*p && form->opcode == 0) { source[0] = (char *)"0"; return 1; }
        if (*p++ != '#') return 0;
        source[0] = xc_trim(p);
        return *source[0] != 0;
    }
    if (form->address_mode == CDISASM_MOS65XX_AM_TRANSFER ||
        form->address_mode == CDISASM_MOS65XX_AM_TSTDP || form->address_mode == CDISASM_MOS65XX_AM_TSTDPX ||
        form->address_mode == CDISASM_MOS65XX_AM_TSTABS || form->address_mode == CDISASM_MOS65XX_AM_TSTABSX) {
        unsigned count = form->operand_count;
        if ((form->address_mode == CDISASM_MOS65XX_AM_TSTDPX || form->address_mode == CDISASM_MOS65XX_AM_TSTABSX) && !xm_suffix(p, 'x')) return 0;
        if (xc_split(p, source, count) != (int)count) return 0;
        for (i = 0; i < count; ++i) {
            if (form->operand[i].kind == CDISASM_MOS65XX_OP_IMMEDIATE) {
                if (*source[i] == '#') ++source[i];
                else if (form->address_mode != CDISASM_MOS65XX_AM_TRANSFER) return 0;
            } else if (source[i][0] && source[i][0] != '\'' && source[i][1] == ':') {
                int c = tolower((unsigned char)source[i][0]);
                if ((c == 'z' ? 1 : c == 'a' ? 2 : 0) != form->operand[i].bytes) return 0;
                source[i] += 2;
            }
            if (!*source[i]) return 0;
        }
        return 1;
    }
    if (form->address_mode == CDISASM_MOS65XX_AM_BITBRANCH || form->address_mode == CDISASM_MOS65XX_AM_BLOCK) {
        if (xc_split(p, source, 2) != 2) return 0;
        for (i = 0; i < 2; ++i) {
            if (form->address_mode == CDISASM_MOS65XX_AM_BLOCK && *source[i] == '#') ++source[i];
            if (!i && form->address_mode == CDISASM_MOS65XX_AM_BITBRANCH && tolower((unsigned char)source[i][0]) == 'z' && source[i][1] == ':') source[i] += 2;
        }
        return 1;
    }
    switch (form->address_mode) {
        case CDISASM_MOS65XX_AM_DPX: case CDISASM_MOS65XX_AM_ABSX: case CDISASM_MOS65XX_AM_LONGX:
            if (!xm_suffix(p, 'x')) return 0;
            break;
        case CDISASM_MOS65XX_AM_DPY: case CDISASM_MOS65XX_AM_ABSY:
            if (!xm_suffix(p, 'y')) return 0;
            break;
        case CDISASM_MOS65XX_AM_INDX: case CDISASM_MOS65XX_AM_ABSINDX:
            if (!xm_wrap(&p, '(', ')') || !xm_suffix(p, 'x')) return 0;
            break;
        case CDISASM_MOS65XX_AM_INDZ:
            if (!xm_suffix(p, 'z') || !xm_wrap(&p, '(', ')')) return 0;
            break;
        case CDISASM_MOS65XX_AM_INDY:
            if (!xm_suffix(p, 'y') || !xm_wrap(&p, '(', ')')) return 0;
            break;
        case CDISASM_MOS65XX_AM_IND: case CDISASM_MOS65XX_AM_DPIND:
            if (!xm_wrap(&p, '(', ')')) return 0;
            break;
        case CDISASM_MOS65XX_AM_LIND: case CDISASM_MOS65XX_AM_ABSLIND:
            if (!xm_wrap(&p, '[', ']')) return 0;
            break;
        case CDISASM_MOS65XX_AM_LINDY:
            if (!xm_suffix(p, 'y') || !xm_wrap(&p, '[', ']')) return 0;
            break;
        case CDISASM_MOS65XX_AM_STACK:
            if (!xm_suffix(p, 's')) return 0;
            break;
        case CDISASM_MOS65XX_AM_STACKINDY:
            if (!xm_suffix(p, 'y') || !xm_wrap(&p, '(', ')') || !xm_suffix(p, 's')) return 0;
            break;
        default: break;
    }
    p = xc_trim(p);
    if (p[0] && p[0] != '\'' && p[1] == ':') {
        int c = tolower((unsigned char)p[0]);
        if (c == 'z') *force = 1;
        else if (c == 'a') *force = 2;
        else if (c == 'f') *force = 3;
        else return 0;
        p = xc_trim(p + 2);
        if (form->operand[0].kind != CDISASM_MOS65XX_OP_MEMORY && form->operand[0].kind != CDISASM_MOS65XX_OP_ADDRESS) return 0;
        if (form->operand[0].flags & CDISASM_MOS65XX_OPERAND_RELATIVE) return 0;
        if (form->operand[0].bytes != *force) return 0;
    }
    if (!*force && (xm_is816(ctx->processor) || ctx->processor == CDISASM_MOS65XX_CPU_65CE02) &&
        (form->address_mode == CDISASM_MOS65XX_AM_DP || form->address_mode == CDISASM_MOS65XX_AM_DPX || form->address_mode == CDISASM_MOS65XX_AM_DPY)) return 0;
    if (!*force && xm_is816(ctx->processor) && form->operand[0].kind == CDISASM_MOS65XX_OP_MEMORY &&
        (form->address_mode == CDISASM_MOS65XX_AM_LONG || form->address_mode == CDISASM_MOS65XX_AM_LONGX)) return 0;
    if (*p == '#' || *p == '[' || xc_last_unquoted(p, ",]")) return 0;
    /* Parentheses in a plain memory operand denote indirect addressing, not
     * an arithmetic grouping that may accidentally select a shorter form. */
    if (*p == '(' && (form->address_mode == CDISASM_MOS65XX_AM_DP || form->address_mode == CDISASM_MOS65XX_AM_DPX ||
                     form->address_mode == CDISASM_MOS65XX_AM_DPY || form->address_mode == CDISASM_MOS65XX_AM_ABS ||
                     form->address_mode == CDISASM_MOS65XX_AM_ABSX || form->address_mode == CDISASM_MOS65XX_AM_ABSY ||
                     form->address_mode == CDISASM_MOS65XX_AM_LONG || form->address_mode == CDISASM_MOS65XX_AM_LONGX)) return 0;
    source[0] = p;
    return *p != 0;
}

static int xm_try(xc_context *ctx, const xc_instruction *insn, uint32_t id)
{
    const cdisasm_mos65xx_form *form = &cdisasm_mos65xx_forms()[id];
    cdisasm_decode_flags flags;
    cdisasm_mos65xx_instruction decoded;
    uint32_t raw[CDISASM_MOS65XX_MAX_OPERANDS] = {0};
    uint64_t target[CDISASM_MOS65XX_MAX_OPERANDS] = {0};
    int64_t values[CDISASM_MOS65XX_MAX_OPERANDS] = {0};
    char storage[XM_TEXT], *source[CDISASM_MOS65XX_MAX_OPERANDS] = {0};
    uint8_t bytes[CDISASM_MOS65XX_MAX_LENGTH] = {0};
    uint32_t n, i, j;
    uint64_t branch_target = 0;
    int force;
    xm_flags(ctx, &flags);
    n = cdisasm_mos65xx_form_length(form, ctx->processor, ctx->mode, &flags);
    if (!n || !xm_sources(ctx, insn, form, storage, source, &force)) return 0;
    if (ctx->pc > (ctx->mode == 24 ? UINT64_C(0xffffff) : UINT64_C(0xffff))) return 0;
    if (xm_is816(ctx->processor) && (ctx->pc & 0xffffu) + n > 0x10000u)
        return xc_error(ctx, "instruction straddles a 65816 program-bank boundary");
    bytes[0] = form->opcode;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_mos65xx_form_operand *op = &form->operand[i];
        uint64_t value = 0;
        uint32_t count = cdisasm_mos65xx_operand_bytes(op, ctx->processor, &flags);
        if (op->kind == CDISASM_MOS65XX_OP_REGISTER) continue;
        if (!source[i] || !xc_eval(ctx, source[i], &value)) return 0;
        if (!ctx->final && ctx->unresolved) value = (op->flags & CDISASM_MOS65XX_OPERAND_RELATIVE) ? ctx->pc : 0;
        if (op->flags & CDISASM_MOS65XX_OPERAND_RELATIVE) {
            uint64_t bank = ctx->pc & UINT64_C(0xff0000);
            uint32_t base = ((uint32_t)ctx->pc + (op->pc_base == CDISASM_MOS65XX_PC_END ? n : op->pc_base)) & 0xffffu;
            uint32_t delta;
            if (value > (ctx->mode == 24 ? UINT64_C(0xffffff) : UINT64_C(0xffff)) || (value & UINT64_C(0xff0000)) != bank) return 0;
            target[i] = value;
            delta = ((uint32_t)value - base) & 0xffffu;
            if (count == 1 && delta > 127u && delta < 0xff80u) return 0;
            values[i] = delta & 0x8000u ? (int64_t)delta - 0x10000 : delta;
            value = delta & (count == 1 ? 0xffu : 0xffffu);
        } else {
            if (!count || count > 3 || value > ((UINT64_C(1) << (count * 8)) - 1)) return 0;
            values[i] = (int64_t)value;
            if (op->kind == CDISASM_MOS65XX_OP_ADDRESS && !op->indirect)
                target[i] = count == 3 ? value : (ctx->pc & UINT64_C(0xff0000)) | value;
        }
        if (op->kind == CDISASM_MOS65XX_OP_ADDRESS && (!(op->flags & CDISASM_MOS65XX_OPERAND_RELATIVE) || (form->flags & CDISASM_MOS65XX_FLAG_BRANCH)))
            branch_target = target[i];
        raw[i] = (uint32_t)value;
        for (j = 0; j < count; ++j) bytes[op->offset + j] = (uint8_t)(value >> (8 * j));
    }
    if (cdisasm_mos65xx_decode(ctx->processor, ctx->mode, bytes, n, ctx->pc, &flags, &decoded) != n || decoded.status != CDISASM_STATUS_OK ||
        decoded.form_id != id || decoded.name_id != form->name_id || decoded.flags != form->flags || decoded.state != flags.bitmap[0] ||
        decoded.operand_count != form->operand_count || decoded.address != ctx->pc || decoded.cpu_id != ctx->processor || decoded.mode != ctx->mode ||
        decoded.e != !(ctx->mos65xx_state & 1u) || decoded.m != !(ctx->mos65xx_state & 2u) || decoded.x != !(ctx->mos65xx_state & 4u) ||
        decoded.branch_target != branch_target || memcmp(decoded.bytes, bytes, n)) return 0;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_mos65xx_form_operand *op = &form->operand[i];
        const cdisasm_mos65xx_operand *actual = &decoded.operand[i];
        uint32_t count = cdisasm_mos65xx_operand_bytes(op, ctx->processor, &flags);
        uint16_t expected_flags = op->flags;
        if ((op->flags & CDISASM_MOS65XX_OPERAND_RELATIVE) || op->kind == CDISASM_MOS65XX_OP_ADDRESS) expected_flags |= CDISASM_MOS65XX_OPERAND_TARGET_KNOWN;
        if (actual->size || actual->flags != expected_flags) return 0;
        if (actual->type != op->kind || actual->reg != op->reg || actual->index != op->index || actual->indirect != op->indirect ||
            actual->address_mode != form->address_mode || actual->bits != count * 8 || actual->raw != raw[i] || actual->value != values[i] ||
            actual->target != target[i]) return 0;
        if (op->flags & CDISASM_MOS65XX_OPERAND_RELATIVE) {
            uint64_t base = (ctx->pc & UINT64_C(0xff0000)) | ((ctx->pc + (op->pc_base == CDISASM_MOS65XX_PC_END ? n : op->pc_base)) & 0xffffu);
            if (actual->pc_base != base || !(actual->flags & CDISASM_MOS65XX_OPERAND_TARGET_KNOWN)) return 0;
        } else if (actual->pc_base) return 0;
    }
    memcpy(ctx->bytes, bytes, n);
    ctx->size = n;
    ctx->catalog_verified = true;
    return 1;
}

int xc_encode_mos65xx(xc_context *ctx, const xc_instruction *insn)
{
    const cdisasm_mos65xx_form *forms = cdisasm_mos65xx_forms();
    const cdisasm_mos65xx_alias *aliases = cdisasm_mos65xx_aliases();
    char mnemonic[64], *selector;
    int exact = -1, named = 0, found = 0, best_duplicate = 0;
    uint32_t i;
    xc_context best = *ctx;
    xxasm_error saved = {0};
    if (strlen(insn->mnemonic) >= sizeof(mnemonic)) return xc_error(ctx, "MOS65XX mnemonic is too long");
    for (i = 0; insn->mnemonic[i]; ++i) mnemonic[i] = (char)tolower((unsigned char)insn->mnemonic[i]);
    mnemonic[i] = 0;
    selector = strchr(mnemonic, '.');
    if (selector) {
        unsigned a, b;
        if (strlen(selector) != 5 || selector[1] != 'o' || selector[2] != 'p' || !isxdigit((unsigned char)selector[3]) || !isxdigit((unsigned char)selector[4]))
            return xc_error(ctx, "exact MOS65XX selector requires .op followed by two hexadecimal digits");
        a = isdigit((unsigned char)selector[3]) ? (unsigned)(selector[3] - '0') : (unsigned)(selector[3] - 'a' + 10);
        b = isdigit((unsigned char)selector[4]) ? (unsigned)(selector[4] - '0') : (unsigned)(selector[4] - 'a' + 10);
        exact = (int)(16 * a + b);
        *selector = 0;
    }
    for (i = 0; i < cdisasm_mos65xx_form_count() + cdisasm_mos65xx_alias_count(); ++i) {
        uint32_t id = i;
        xc_context trial = *ctx;
        xxasm_error error = {0};
        if (i < cdisasm_mos65xx_form_count()) {
            if (!xc_equal(mnemonic, cdisasm_mos65xx_name(forms[i].name_id))) continue;
        } else {
            const cdisasm_mos65xx_alias *alias = &aliases[i - cdisasm_mos65xx_form_count()];
            if (!xc_equal(mnemonic, alias->name)) continue;
            id = alias->form_id;
        }
        named = 1;
        if (exact >= 0 && forms[id].opcode != exact) continue;
        trial.error = &error;
        trial.size = 0;
        if (xm_try(&trial, insn, id)) {
            int duplicate = forms[id].exact_selector != 0;
            if (!found || (best_duplicate && !duplicate) || (best_duplicate == duplicate &&
                (ctx->encoding == XXASM_ENCODING_SHORTEST ? trial.size < best.size : trial.size > best.size))) {
                best = trial;
                best_duplicate = duplicate;
                found = 1;
            }
        } else if (error.message[0] && !saved.message[0]) saved = error;
    }
    if (found) {
        memcpy(ctx->bytes, best.bytes, best.size);
        ctx->size = best.size;
        ctx->unresolved = best.unresolved;
        ctx->catalog_verified = true;
        return 1;
    }
    if (saved.message[0]) return xc_error(ctx, "%s", saved.message);
    return xc_error(ctx, named ? "%s: operands, state or exact opcode are unavailable on this MOS65XX profile" : "unknown MOS65XX instruction: %s", insn->mnemonic);
}
#else
int xc_encode_mos65xx(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "MOS65XX support is disabled in this xxasm build");
}
int xc_mos65xx_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "MOS65XX support is disabled in this xxasm build");
}
int xc_mos65xx_directive(xc_context *ctx, const char *word, const char *text)
{
    (void)word; (void)text;
    return xc_error(ctx, "MOS65XX support is disabled in this xxasm build");
}
#endif
