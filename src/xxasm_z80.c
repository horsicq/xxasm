/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* The public source-qualified cdisasm catalog is the sole opcode and
 * operand recipe source. Every candidate is verified by typed decode-back. */
#include "xxasm_internal.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_Z80
#include <cdisasm/cdisasm_z80.h>
#if !USE_ARCH_Z80
#error "XXASM_ENABLE_Z80 requires cdisasm built with USE_ARCH_Z80"
#elif defined(CDISASM_Z80_CPU_Z80_UNDOC)
#error "xxasm requires the cdisasm Z80 catalog with flag-based undocumented opcodes"
#endif

#define XZ_TEXT 1024

static int xz_intel_cpu(cdisasm_cpu_id cpu)
{
    return cpu == CDISASM_Z80_CPU_8080 || cpu == CDISASM_Z80_CPU_8085;
}

static int xz_ez80(cdisasm_cpu_id cpu)
{
    return cpu == CDISASM_Z80_CPU_EZ80 || cpu == CDISASM_Z80_CPU_EZ80_ADL;
}

int xc_z80_processor_valid(xc_context *ctx)
{
    if (!cdisasm_z80_cpu_mode_mask(ctx->processor))
        return xc_error(ctx,"unknown or source-gated Z80-family processor ID 0x%08x",(unsigned)ctx->processor);
    if (ctx->mode && ctx->mode != 16 && !(xz_ez80(ctx->processor) && ctx->mode == 24))
        return xc_error(ctx,"Z80-family profiles require 16-bit addressing; eZ80 also supports 24-bit ADL mode");
    if (ctx->big_endian || ctx->revision || ctx->variant || ctx->ppc_vle || ctx->mos65xx_state)
        return xc_error(ctx,"Z80-family profiles require little-endian storage and do not accept revision, variant or other-family state");
    if (ctx->z80_intel_syntax && !xz_intel_cpu(ctx->processor))
        return xc_error(ctx,"Intel syntax requires an 8080 or 8085 processor");
    if (!ctx->mode) ctx->mode = ctx->processor == CDISASM_Z80_CPU_EZ80_ADL ? 24 : 16;
    ctx->big_endian = false;
    return 1;
}

int xc_z80_directive(xc_context *ctx, const char *word, const char *text)
{
    if (xc_equal(word,".adl")) {
        if (!xz_ez80(ctx->processor)) return xc_error(ctx,".adl requires an eZ80 processor");
        if (xc_equal(text,"0")) ctx->mode = 16;
        else if (xc_equal(text,"1")) ctx->mode = 24;
        else return xc_error(ctx,".adl requires exactly 0 or 1");
        return xc_z80_processor_valid(ctx);
    }
    if (!xc_equal(word,".syntax")) return -1;
    if (xc_equal(text,"intel")) {
        if (!xz_intel_cpu(ctx->processor)) return xc_error(ctx,"Intel syntax requires an 8080 or 8085 processor");
        ctx->z80_intel_syntax = true;
    } else if (xc_equal(text,"zilog")) ctx->z80_intel_syntax = false;
    else return xc_error(ctx,".syntax requires exactly intel or zilog");
    return xc_z80_processor_valid(ctx);
}

/* Whitespace can surround addressing punctuation and complete register names. Keeping
 * expression text intact preserves character constants and symbol spelling. */
static int xz_word(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '\'';
}

static const char *xz_prefix(const char *text, const char *literal)
{
    while (*literal) {
        size_t length = 1, i;
        while (isspace((unsigned char)*text)) ++text;
        while (isspace((unsigned char)*literal)) ++literal;
        if (!*literal) break;
        if (xz_word(*literal)) while (xz_word(literal[length])) ++length;
        for (i = 0; i < length; ++i)
            if (tolower((unsigned char)text[i]) != tolower((unsigned char)literal[i])) return NULL;
        text += length;
        literal += length;
    }
    return text;
}

static int xz_literal(const char *text, const char *literal)
{
    text = xz_prefix(text, literal);
    if (!text) return 0;
    while (isspace((unsigned char)*text)) ++text;
    return !*text;
}

static int xz_unwrap(char **text, const char *prefix, const char *suffix)
{
    char *p = xc_trim(*text), *end;
    const char *matched;
    size_t n;
    matched = xz_prefix(p, prefix);
    if (!matched) return 0;
    p = (char *)matched;
    end = p + strlen(p);
    for (n = strlen(suffix); n; --n) {
        while (end > p && isspace((unsigned char)end[-1])) --end;
        if (end == p || tolower((unsigned char)end[-1]) != tolower((unsigned char)suffix[n-1])) return 0;
        --end;
    }
    *end = 0;
    *text = xc_trim(p);
    return 1;
}

static int xz_operand(xc_context *ctx, const cdisasm_z80_form_operand *op,
                      const char *input, uint64_t *value)
{
    char storage[XZ_TEXT], *p;
    const char *prefix = op->prefix ? op->prefix : "";
    const char *suffix = op->suffix ? op->suffix : "";
    if (strlen(input) >= sizeof(storage)) return 0;
    strcpy(storage,input);
    p = xc_trim(storage);
    if (ctx->z80_intel_syntax && op->intel_text) {
        if (op->kind == CDISASM_Z80_OP_LITERAL) return xz_literal(p,op->intel_text);
        /* Fixed numeric Intel operands (RST n) have a presentation value
         * distinct from their Zilog vector. This comes from the public form. */
        if (!xc_eval(ctx,p,value)) return 0;
        if (!ctx->final && ctx->unresolved) *value = strtoul(op->intel_text,NULL,0);
        if (*value != strtoul(op->intel_text,NULL,0)) return 0;
        *value = (uint64_t)op->fixed_value;
        return 1;
    }
    if (op->kind == CDISASM_Z80_OP_LITERAL) {
        if (xz_ez80(ctx->processor) && xz_literal(prefix,"(bc)") && xz_literal(p,"(c)")) return 1;
        return xz_literal(p,prefix);
    }
    if (ctx->z80_intel_syntax) prefix = suffix = "";
    /* A leading parenthesis denotes memory in Zilog syntax, including when
     * the number would fit an immediate. It must not become arithmetic grouping. */
    if (!*prefix && !ctx->z80_intel_syntax && (*p == '(' || *p == '[')) return 0;
    if (!xz_unwrap(&p,prefix,suffix)) return 0;
    if (op->flags & CDISASM_Z80_OPERAND_INDEXED) {
        if (!*p) p = (char *)"0";
        else if (*p != '+' && *p != '-') return 0;
    }
    if (!*p || *p == '#' || xc_last_unquoted(p,",")) return 0;
    return xc_eval(ctx,p,value);
}

static int xz_try(xc_context *ctx, const xc_instruction *insn, uint32_t id)
{
    const cdisasm_z80_form *form = &cdisasm_z80_forms()[id];
    cdisasm_z80_instruction decoded;
    cdisasm_decode_flags flags;
    uint8_t bytes[CDISASM_Z80_MAX_LENGTH] = {0};
    uint32_t raw[CDISASM_Z80_MAX_OPERANDS] = {0};
    int64_t values[CDISASM_Z80_MAX_OPERANDS] = {0};
    uint64_t target[CDISASM_Z80_MAX_OPERANDS] = {0};
    uint64_t bases[CDISASM_Z80_MAX_OPERANDS] = {0};
    uint64_t branch_target = 0;
    uint32_t address_mask = ctx->mode == 24 ? 0xffffffu : 0xffffu;
    uint32_t i, j, n, source = 0;
    cdisasm_decode_flags_reset(&flags);
    if (ctx->undocumented && ctx->processor == CDISASM_Z80_CPU_Z80)
        flags.bitmap[0] = CDISASM_Z80_DECODE_UNDOCUMENTED;
    n = cdisasm_z80_form_length(form,ctx->processor,ctx->mode,&flags);
    if (!n || n > sizeof(bytes) || ctx->pc > address_mask) return 0;
    for (i = 0; i < form->opcode_count; ++i) bytes[form->opcode_offsets[i]] = form->opcode_bytes[i];
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_z80_form_operand *op = &form->operand[i];
        uint64_t value = (uint64_t)op->fixed_value;
        if (!(ctx->z80_intel_syntax && op->intel_hidden)) {
            if (source >= insn->count || !xz_operand(ctx,op,insn->operands[source++],&value)) return 0;
        }
        if (op->kind == CDISASM_Z80_OP_LITERAL) {
            raw[i] = (uint32_t)op->fixed_value;
            values[i] = op->fixed_value;
            continue;
        }
        if (!ctx->final && ctx->unresolved)
            value = !op->bytes ? (uint64_t)op->fixed_value : (op->flags & CDISASM_Z80_OPERAND_RELATIVE) ? ctx->pc : 0;
        if (!op->bytes) {
            if (value != (uint64_t)op->fixed_value) return 0;
            raw[i] = (uint32_t)value;
            values[i] = op->fixed_value;
        } else if (op->flags & CDISASM_Z80_OPERAND_RELATIVE) {
            uint32_t delta;
            if (value > address_mask) return 0;
            bases[i] = (ctx->pc + (op->pc_base == CDISASM_Z80_PC_END ? n : op->pc_base)) & address_mask;
            target[i] = value;
            delta = ((uint32_t)value - (uint32_t)bases[i]) & address_mask;
            if (delta > 127u && delta < address_mask - 127u) return 0;
            raw[i] = delta & 0xffu;
            values[i] = (raw[i] & 0x80u) ? (int64_t)raw[i] - 256 : raw[i];
        } else if (op->flags & CDISASM_Z80_OPERAND_SIGNED) {
            if (op->bytes != 1 || (value > 127u && value < UINT64_MAX - 127u)) return 0;
            raw[i] = (uint32_t)value & 0xffu;
            values[i] = (raw[i] & 0x80u) ? (int64_t)raw[i] - 256 : raw[i];
        } else {
            if (op->bytes > 3 || value > ((UINT64_C(1) << (op->bytes * 8)) - 1u)) return 0;
            raw[i] = (uint32_t)value;
            values[i] = (int64_t)value;
        }
        if (op->kind == CDISASM_Z80_OP_ADDRESS && !(op->flags & CDISASM_Z80_OPERAND_RELATIVE)) target[i] = (uint64_t)values[i];
        if (op->kind == CDISASM_Z80_OP_MEMORY && op->address_mode == CDISASM_Z80_AM_ABSOLUTE) target[i] = raw[i];
        if (op->kind == CDISASM_Z80_OP_MEMORY && (op->flags & CDISASM_Z80_OPERAND_HIGH_IO)) target[i] = 0xff00u + raw[i];
        if (xz_ez80(ctx->processor) && op->kind == CDISASM_Z80_OP_MEMORY &&
            op->address_mode == CDISASM_Z80_AM_ABSOLUTE &&
            (form->width_prefix ? (form->width_prefix == 0x40 || form->width_prefix == 0x52) : ctx->mode == 16))
            target[i] &= 0xffffu;
        if (op->kind == CDISASM_Z80_OP_ADDRESS && (form->flags & (CDISASM_Z80_FLAG_BRANCH | CDISASM_Z80_FLAG_JUMP | CDISASM_Z80_FLAG_CALL)))
            branch_target = target[i];
        for (j = 0; j < op->bytes; ++j) bytes[op->offset + j] = (uint8_t)(raw[i] >> (8*j));
    }
    if (source != insn->count) return 0;
    if (cdisasm_z80_decode(ctx->processor,ctx->mode,bytes,n,ctx->pc,&flags,&decoded) != n ||
        decoded.status != CDISASM_STATUS_OK || decoded.length != n || decoded.form_id != id || decoded.name_id != form->name_id ||
        decoded.flags != form->flags || decoded.state != flags.bitmap[0] || decoded.operand_count != form->operand_count ||
        decoded.address != ctx->pc || decoded.cpu_id != ctx->processor || decoded.mode != ctx->mode ||
        decoded.branch_target != branch_target || memcmp(decoded.bytes,bytes,n)) return 0;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_z80_form_operand *op = &form->operand[i];
        const cdisasm_z80_operand *actual = &decoded.operand[i];
        uint16_t expected_flags = op->flags;
        if (op->kind == CDISASM_Z80_OP_ADDRESS) expected_flags |= CDISASM_Z80_OPERAND_TARGET_KNOWN;
        if (op->kind == CDISASM_Z80_OP_MEMORY &&
            (op->address_mode == CDISASM_Z80_AM_ABSOLUTE || (op->flags & CDISASM_Z80_OPERAND_HIGH_IO)))
            expected_flags |= CDISASM_Z80_OPERAND_TARGET_KNOWN;
        if (xz_ez80(ctx->processor) && (expected_flags & CDISASM_Z80_OPERAND_TARGET_KNOWN)) {
            int data_short = form->width_prefix ? (form->width_prefix == 0x40 || form->width_prefix == 0x52) : ctx->mode == 16;
            int needs_mbase = (op->flags & CDISASM_Z80_OPERAND_RELATIVE) ? ctx->mode == 16 :
                op->kind == CDISASM_Z80_OP_MEMORY ? data_short :
                op->kind == CDISASM_Z80_OP_ADDRESS ? (op->bytes ? op->bytes == 2 : data_short) : 0;
            if (needs_mbase) expected_flags = (uint16_t)((expected_flags & ~CDISASM_Z80_OPERAND_TARGET_KNOWN) | CDISASM_Z80_OPERAND_MBASE_DEPENDENT);
        }
        uint8_t type = op->kind == CDISASM_Z80_OP_LITERAL ? op->literal_type : op->kind;
        unsigned bits = type == CDISASM_Z80_OP_REGISTER ? op->reg_class : op->bytes*8;
        if (actual->type != type || actual->bits != bits || actual->size != op->size ||
            actual->reg != op->reg || actual->index != op->index || actual->indirect != op->indirect ||
            actual->address_mode != op->address_mode || actual->flags != expected_flags ||
            actual->reg_class != op->reg_class || actual->update != op->update ||
            actual->raw != raw[i] || actual->value != values[i] || actual->target != target[i] || actual->pc_base != bases[i]) return 0;
    }
    memcpy(ctx->bytes,bytes,n);
    ctx->size = n;
    ctx->catalog_verified = true;
    return 1;
}

int xc_encode_z80(xc_context *ctx, const xc_instruction *insn)
{
    const cdisasm_z80_form *forms = cdisasm_z80_forms();
    xc_instruction alternate;
    /* IN (C) and IN F,(C) name the same flag-only operation. This spelling
     * normalization supplies no opcode recipe; the public catalog does that. */
    if (ctx->undocumented && ctx->processor == CDISASM_Z80_CPU_Z80 &&
        (xc_equal(insn->mnemonic,"in") ||
         (tolower((unsigned char)insn->mnemonic[0]) == 'i' &&
          tolower((unsigned char)insn->mnemonic[1]) == 'n' && insn->mnemonic[2] == '.')) && insn->count == 1 && xz_literal(insn->operands[0],"(c)")) {
        alternate = *insn;
        alternate.count = 2;
        alternate.operands[1] = alternate.operands[0];
        alternate.operands[0] = (char *)"f";
        insn = &alternate;
    }
    const cdisasm_z80_alias *aliases = cdisasm_z80_aliases();
    char mnemonic[64], *selector;
    uint8_t exact[4] = {0};
    uint32_t exact_count = 0, i, width_prefix = 0;
    int named = 0, found = 0, best_duplicate = 0;
    xc_context best = *ctx;
    xxasm_error saved = {0};
    if (strlen(insn->mnemonic) >= sizeof(mnemonic)) return xc_error(ctx,"Z80 mnemonic is too long");
    for (i = 0; insn->mnemonic[i]; ++i) mnemonic[i] = (char)tolower((unsigned char)insn->mnemonic[i]);
    mnemonic[i] = 0;
    if (xz_ez80(ctx->processor) &&
        !strncmp(mnemonic,"tst",3) &&
        (!mnemonic[3] || mnemonic[3] == '.') && insn->count == 1) {
        alternate = *insn; alternate.count = 2;
        alternate.operands[1] = alternate.operands[0]; alternate.operands[0] = (char *)"a"; insn = &alternate;
    }
    selector = strchr(mnemonic,'.');
    if (selector && xz_ez80(ctx->processor) && strncmp(selector,".op",3)) {
        char suffix[8], *end = strchr(selector+1,'.');
        size_t count = end ? (size_t)(end-selector-1) : strlen(selector+1);
        if (!count || count >= sizeof(suffix)) return xc_error(ctx,"invalid eZ80 width suffix");
        memcpy(suffix,selector+1,count); suffix[count] = 0;
        if (!strcmp(suffix,"sis")) width_prefix=0x40;
        else if (!strcmp(suffix,"lis")) width_prefix=0x49;
        else if (!strcmp(suffix,"sil")) width_prefix=0x52;
        else if (!strcmp(suffix,"lil")) width_prefix=0x5b;
        else if (!strcmp(suffix,"s")) width_prefix=ctx->mode==24?0x52:0x40;
        else if (!strcmp(suffix,"l")) width_prefix=ctx->mode==24?0x5b:0x49;
        else if (!strcmp(suffix,"is")) width_prefix=ctx->mode==24?0x49:0x40;
        else if (!strcmp(suffix,"il")) width_prefix=ctx->mode==24?0x5b:0x52;
        else return xc_error(ctx,"invalid eZ80 width suffix");
        if (end) memmove(selector,end,strlen(end)+1); else *selector=0;
        selector = strchr(mnemonic,'.');
    }
    if (selector) {
        size_t n = strlen(selector), k;
        if (n < 5 || n > 11 || !(n & 1u) || selector[1] != 'o' || selector[2] != 'p')
            return xc_error(ctx,"exact Z80 selector requires .op followed by one to four hexadecimal bytes");
        for (k = 3; k < n; k += 2) {
            unsigned a, b;
            if (!isxdigit((unsigned char)selector[k]) || !isxdigit((unsigned char)selector[k+1]))
                return xc_error(ctx,"invalid exact Z80 opcode selector");
            a = isdigit((unsigned char)selector[k]) ? (unsigned)(selector[k]-'0') : (unsigned)(selector[k]-'a'+10);
            b = isdigit((unsigned char)selector[k+1]) ? (unsigned)(selector[k+1]-'0') : (unsigned)(selector[k+1]-'a'+10);
            exact[exact_count++] = (uint8_t)(16*a+b);
        }
        *selector = 0;
    }
    for (i = 0; i < cdisasm_z80_form_count() + (ctx->z80_intel_syntax ? 0 : cdisasm_z80_alias_count()); ++i) {
        uint32_t id = i;
        xc_context trial = *ctx;
        xxasm_error error = {0};
        if (i < cdisasm_z80_form_count()) {
            const char *name = ctx->z80_intel_syntax ? forms[i].intel_name : cdisasm_z80_name(forms[i].name_id);
            if (!name || !xc_equal(mnemonic,name)) continue;
        } else {
            const cdisasm_z80_alias *alias = &aliases[i-cdisasm_z80_form_count()];
            if (!xc_equal(mnemonic,alias->name)) continue;
            id = alias->form_id;
        }
        named = 1;
        if (forms[id].width_prefix != width_prefix) continue;
        if (exact_count && (forms[id].opcode_count != exact_count || memcmp(forms[id].opcode_bytes,exact,exact_count))) continue;
        trial.error = &error;
        trial.size = 0;
        if (xz_try(&trial,insn,id)) {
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
        memcpy(ctx->bytes,best.bytes,best.size);
        ctx->size = best.size;
        ctx->unresolved = best.unresolved;
        ctx->catalog_verified = true;
        return 1;
    }
    if (saved.message[0]) return xc_error(ctx,"%s",saved.message);
    return xc_error(ctx,named ? "%s: operands or exact opcode are unavailable on this Z80-family profile" : "unknown Z80-family instruction: %s",insn->mnemonic);
}
#else
int xc_encode_z80(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx,"Z80-family support is disabled in this xxasm build");
}
int xc_z80_processor_valid(xc_context *ctx)
{
    return xc_error(ctx,"Z80-family support is disabled in this xxasm build");
}
int xc_z80_directive(xc_context *ctx, const char *word, const char *text)
{
    (void)word; (void)text;
    return xc_error(ctx,"Z80-family support is disabled in this xxasm build");
}
#endif
