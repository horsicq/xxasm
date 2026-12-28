/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* The public manufacturer-sourced cdisasm catalog supplies every opcode and
 * field. Postbyte resolution describes fields without decoding an instruction;
 * every encoded candidate then receives a complete typed decode-back check. */
#include "xxasm_internal.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_M680X
#include <cdisasm/cdisasm_m680x.h>
#if !USE_ARCH_M680X
#error "XXASM_ENABLE_M680X requires cdisasm built with USE_ARCH_M680X"
#endif
#define XT_TEXT 1024
#define XT_TOKENS 16

typedef struct xt_source {
    char text[XT_TEXT];
    char *token[XT_TOKENS];
    unsigned count;
} xt_source;
typedef struct xt_selectors {
    uint8_t opcode[3], postbyte[2];
    unsigned opcount, pbcount;
} xt_selectors;

int xc_m680x_processor_valid(xc_context *ctx)
{
    if (!cdisasm_m680x_cpu_mode_mask(ctx->processor))
        return xc_error(ctx,"unknown or source-gated M680X processor ID 0x%08x",(unsigned)ctx->processor);
    if (ctx->mode && ctx->mode != 16) return xc_error(ctx,"M680X requires 16-bit code addressing");
    if (ctx->revision || ctx->variant || ctx->ppc_vle || ctx->mos65xx_state || ctx->z80_intel_syntax)
        return xc_error(ctx,"M680X does not accept revision, variant or other-family state");
    ctx->mode = 16;
    ctx->big_endian = true;
    return 1;
}

int xc_m680x_directive(xc_context *ctx, const char *word, const char *text)
{
    uint64_t value;
    if (!xc_equal(word,".dp")) return -1;
    if (ctx->processor != CDISASM_M680X_CPU_6809 && ctx->processor != CDISASM_M680X_CPU_HD6309)
        return xc_error(ctx,".dp requires the 6809 direct-page register");
    if (!*text) return xc_error(ctx,".dp requires a page expression");
    if (!xc_eval(ctx,text,&value)) return 0;
    ctx->m680x_dp_pending = !ctx->final && ctx->unresolved;
    if (ctx->m680x_dp_pending) value = 0;
    if (value > 255) return xc_error(ctx,".dp requires a page number from 0 to 255");
    ctx->m680x_dp = (uint8_t)value;
    ctx->m680x_dp_known = true;
    return 1;
}

/* Unlike the common splitter, this retains an empty indexed displacement.
 * Parentheses/brackets and character literals still keep embedded commas. */
static int xt_split(xt_source *source, const xc_instruction *instruction)
{
    char *p, *begin, quote = 0, stack[64];
    unsigned depth = 0, i;
    size_t used = 0;
    memset(source,0,sizeof(*source));
    for (i = 0; i < instruction->count; ++i) {
        size_t n = strlen(instruction->operands[i]);
        if (used + n + 2 > sizeof(source->text)) return 0;
        if (i) source->text[used++] = ',';
        memcpy(source->text + used,instruction->operands[i],n);
        used += n;
    }
    source->text[used] = 0;
    begin = p = xc_trim(source->text);
    if (!*p) return 1;
    for (;;) {
        char c = *p;
        if (quote) {
            if (c == '\\' && p[1]) ++p;
            else if (c == quote) quote = 0;
            else if (!c) return 0;
        } else if (c == '\'' || c == '"') quote = c;
        else if (c == '(' || c == '[' || c == '{') {
            if (depth == sizeof(stack)) return 0;
            stack[depth++] = c;
        } else if (c == ')' || c == ']' || c == '}') {
            char expected = c == ')' ? '(' : c == ']' ? '[' : '{';
            if (!depth || stack[--depth] != expected) return 0;
        } else if ((!c || c == ',') && !depth) {
            if (source->count == XT_TOKENS) return 0;
            *p = 0;
            source->token[source->count++] = xc_trim(begin);
            if (!c) return 1;
            begin = p + 1;
        } else if (!c) return 0;
        ++p;
    }
}

static unsigned xt_reg(const char *text)
{
    unsigned r;
    if (xc_equal(text,"ccr")) return CDISASM_M680X_REG_CC;
    if (xc_equal(text,"pcr")) return CDISASM_M680X_REG_PC;
    for (r = CDISASM_M680X_REG_A; r <= CDISASM_M680X_REG_ZERO; ++r) {
        const char *name = cdisasm_m680x_register_name(r);
        if (name && xc_equal(text,name)) return r;
    }
    return 0;
}

static int xt_number(xc_context *ctx, const char *text, uint64_t *value)
{
    if (!*text || *text == '#' || *text == '[' || xc_last_unquoted(text,"],")) return 0;
    return xc_eval(ctx,text,value);
}

/* Decode the source's indexed syntax to independent typed controls, then match
 * the public resolved field. No bytes or formatted decoder text are consulted. */
static int xt_index(xc_context *ctx, const cdisasm_m680x_form_operand *op,
                    const xt_source *source, unsigned *at, uint64_t *value, unsigned length)
{
    char storage[XT_TEXT], regtext[64], *offset, *base;
    const char *comma;
    unsigned indirect = 0, pre = 0, reg, offset_reg, count = 0;
    int update = 0;
    size_t n;
    if (*at >= source->count || strlen(source->token[*at]) >= sizeof(storage)) return 0;
    strcpy(storage,source->token[(*at)++]);
    offset = xc_trim(storage);
    n = strlen(offset);
    if (n && offset[0] == '[') {
        if (n < 2 || offset[n-1] != ']') return 0;
        offset[n-1] = 0;
        offset = xc_trim(offset+1);
        indirect = 1;
        comma = xc_last_unquoted(offset,",");
        if (comma) {
            n = (size_t)(comma - offset);
            offset[n] = 0;
            base = xc_trim(offset+n+1);
        } else base = NULL;
    } else {
        if (*at >= source->count) return 0;
        base = source->token[(*at)++];
    }
    if (indirect != op->indirect) return 0;
    if (!base) {
        if (op->index || op->offset_reg || op->update) return 0;
        return xt_number(ctx,xc_trim(offset),value);
    }
    if (strlen(base) >= sizeof(regtext)) return 0;
    strcpy(regtext,base);
    base = xc_trim(regtext);
    n = strlen(base);
    if (*base == '+' || *base == '-') {
        char sign = *base++;
        pre = 1;
        while (*base == sign) { ++count; ++base; }
        ++count;
        update = sign == '+' ? (int)count : -(int)count;
    } else if (n && (base[n-1] == '+' || base[n-1] == '-')) {
        char sign = base[n-1];
        while (n && base[n-1] == sign) { base[--n] = 0; ++count; }
        update = sign == '+' ? (int)count : -(int)count;
    }
    base = xc_trim(base);
    reg = xt_reg(base);
    if (reg != op->index || !reg) return 0;
    offset = xc_trim(offset);
    offset_reg = xt_reg(offset);
    if (offset_reg == CDISASM_M680X_REG_ZERO) offset_reg = 0;
    if (offset_reg) {
        if (offset_reg != op->offset_reg || update || op->update) return 0;
        *value = (uint64_t)op->fixed_value;
        return 1;
    }
    if (op->offset_reg) return 0;
    if (update) {
        uint64_t amount = (uint64_t)abs(update);
        if (ctx->processor != CDISASM_M680X_CPU_68HC12) {
            if (update != op->update || pre != !!(op->flags & CDISASM_M680X_OPERAND_PRE_UPDATE)) return 0;
            if (op->bits) return xt_number(ctx,offset,value);
            if (*offset) return 0;
            *value = (uint64_t)op->fixed_value;
            return 1;
        }
        if (*offset) {
            if (count != 1 || !xt_number(ctx,offset,&amount)) return 0;
            if (!ctx->final && ctx->unresolved) amount = (uint64_t)abs(op->update);
            if (amount < 1 || amount > 8) return 0;
            update = update < 0 ? -(int)amount : (int)amount;
        }
        if (update != op->update || pre != !!(op->flags & CDISASM_M680X_OPERAND_PRE_UPDATE)) return 0;
        *value = (uint64_t)op->fixed_value;
        return 1;
    }
    if (op->update || (op->flags & CDISASM_M680X_OPERAND_PRE_UPDATE)) return 0;
    if (!*offset) {
        *value = (op->flags & CDISASM_M680X_OPERAND_RELATIVE) ? (ctx->pc + (op->pc_base == CDISASM_M680X_PC_END ? length : op->pc_base)) & 0xffffu : 0;
        return !op->bytes && op->fixed_value == 0 && (op->bits == 0 || ctx->processor == CDISASM_M680X_CPU_68HC12);
    }
    return xt_number(ctx,offset,value);
}

static int xt_operand(xc_context *ctx, const cdisasm_m680x_form_operand *op,
                      const xt_source *source, unsigned *at, uint64_t *value, unsigned length)
{
    const char *p;
    int force = 0;
    if (*at >= source->count) return 0;
    if (op->kind == CDISASM_M680X_OP_REGLIST) {
        static const unsigned regs[] = {CDISASM_M680X_REG_CC,CDISASM_M680X_REG_A,CDISASM_M680X_REG_B,
            CDISASM_M680X_REG_DP,CDISASM_M680X_REG_X,CDISASM_M680X_REG_Y,0,CDISASM_M680X_REG_PC};
        uint32_t mask = 0;
        while (*at < source->count) {
            unsigned r = xt_reg(source->token[(*at)++]), bit;
            /* A zero mask is useful for lossless assembly of a documented
             * empty push/pull list; other numeric masks are not syntax. */
            if ((!r || r == CDISASM_M680X_REG_ZERO) && *at == source->count && !mask && xc_equal(source->token[*at-1],"0")) { *value = 0; return 1; }
            for (bit = 0; bit < 8; ++bit) {
                unsigned expected = bit == 6 ? (op->index == CDISASM_M680X_REG_S ? CDISASM_M680X_REG_U : CDISASM_M680X_REG_S) : regs[bit];
                if (r == expected) break;
            }
            if (bit == 8 || (mask & (1u << bit))) return 0;
            mask |= 1u << bit;
        }
        *value = mask;
        return 1;
    }
    if (op->kind == CDISASM_M680X_OP_REGISTER) {
        char regtext[32];
        const char *token = source->token[(*at)++];
        size_t n = strlen(token);
        unsigned reg;
        if (n >= sizeof(regtext)) return 0;
        memcpy(regtext,token,n+1);
        if (op->update) {
            if (!n || regtext[n-1] != (op->update > 0 ? '+' : '-')) return 0;
            regtext[--n] = 0;
        }
        reg = xt_reg(regtext);
        *value = (uint64_t)op->fixed_value;
        return reg && reg == op->reg;
    }
    if (op->address_mode == CDISASM_M680X_AM_INDEXED)
        return xt_index(ctx,op,source,at,value,length);
    p = source->token[(*at)++];
    if (op->kind == CDISASM_M680X_OP_IMMEDIATE) {
        if (*p++ != '#') return 0;
    } else {
        if (*p == '#') return 0;
        if (*p == '<' || *p == '>') { force = *p++ == '<' ? 1 : 2; }
        if (force && op->address_mode != (force == 1 ? CDISASM_M680X_AM_DIRECT : CDISASM_M680X_AM_EXTENDED)) return 0;
        if (*p == '(' || *p == '[') return 0;
    }
    if (!xt_number(ctx,p,value)) return 0;
    if (op->address_mode == CDISASM_M680X_AM_DIRECT && (ctx->processor == CDISASM_M680X_CPU_6809 || ctx->processor == CDISASM_M680X_CPU_HD6309)) {
        if (ctx->m680x_dp_known) {
            /* A forward .dp expression is execution context for every later
             * direct operand, not just for the declaration statement. */
            if (ctx->m680x_dp_pending) {
                if (ctx->final) return 0;
                ctx->unresolved = true;
                *value = 0;
                return 1;
            }
            if (!ctx->final && ctx->unresolved) *value = (uint64_t)ctx->m680x_dp << 8;
            if (*value > 0xffffu || (*value >> 8) != ctx->m680x_dp) return 0;
            *value &= 0xffu;
        } else if (force != 1) return 0;
    }
    return 1;
}

static int64_t xt_signed(uint32_t raw, unsigned bits)
{
    return (raw & (UINT32_C(1) << (bits-1))) ? (int64_t)raw - (INT64_C(1) << bits) : raw;
}

static int xt_try(xc_context *ctx, const xt_source *source, uint32_t id,
                  const cdisasm_m680x_form *form, const uint8_t *postbytes)
{
    cdisasm_m680x_instruction decoded, expected;
    cdisasm_decode_flags flags;
    uint8_t bytes[CDISASM_M680X_MAX_LENGTH] = {0};
    unsigned i, j, at = 0, n = form->length;
    if (!n || n > sizeof(bytes) || ctx->pc > 0xffffu) return 0;
    memset(&expected,0,sizeof(expected));
    expected.address = ctx->pc;
    expected.cpu_id = ctx->processor;
    expected.mode = 16;
    expected.length = n;
    expected.form_id = id;
    expected.name_id = form->name_id;
    expected.flags = form->flags;
    expected.status = CDISASM_STATUS_OK;
    expected.operand_count = form->operand_count;
    expected.postbyte_count = form->postbyte_count;
    for (i = 0; i < form->opcode_count; ++i) bytes[form->opcode_offsets[i]] = form->opcode_bytes[i];
    for (i = 0; i < form->postbyte_count; ++i) {
        bytes[form->postbyte_offsets[i]] = postbytes[i];
        expected.postbytes[i] = postbytes[i];
    }
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_m680x_form_operand *op = &form->operand[i];
        cdisasm_m680x_operand *want = &expected.operand[i];
        uint64_t value;
        uint32_t raw, mask = op->bits == 32 ? UINT32_MAX : op->bits ? ((UINT32_C(1) << op->bits)-1u) : 0;
        int64_t semantic;
        if (!xt_operand(ctx,op,source,&at,&value,n)) return 0;
        if (!ctx->final && ctx->unresolved)
            value = (op->flags & CDISASM_M680X_OPERAND_RELATIVE) ? (ctx->pc+n+(int64_t)op->fixed_value) & 0xffffu : (uint64_t)op->fixed_value;
        want->type = op->kind; want->bits = op->bits; want->size = op->size;
        want->reg = op->reg; want->index = op->index; want->offset_reg = op->offset_reg;
        want->indirect = op->indirect; want->address_mode = op->address_mode;
        want->update = op->update; want->reg_class = op->reg_class; want->flags = op->flags;
        if (op->flags & CDISASM_M680X_OPERAND_RELATIVE) {
            uint32_t delta;
            if (value > 0xffffu || !op->bits) return 0;
            want->pc_base = (ctx->pc + (op->pc_base == CDISASM_M680X_PC_END ? n : op->pc_base)) & 0xffffu;
            want->target = value;
            want->flags |= CDISASM_M680X_OPERAND_TARGET_KNOWN;
            delta = ((uint32_t)value - (uint32_t)want->pc_base) & 0xffffu;
            semantic = delta & 0x8000u ? (int64_t)delta - 65536 : delta;
            if (semantic < -(INT64_C(1) << (op->bits-1)) || semantic >= (INT64_C(1) << (op->bits-1))) return 0;
            raw = delta & mask;
        } else if (op->flags & CDISASM_M680X_OPERAND_SIGNED) {
            if (!op->bits) { if (value) return 0; semantic = 0; raw = 0; }
            else {
                uint64_t max = (UINT64_C(1) << (op->bits-1))-1u;
                if (value > max && value < UINT64_MAX-max &&
                    !(ctx->processor == CDISASM_M680X_CPU_68HC12 && op->address_mode == CDISASM_M680X_AM_INDEXED && op->bits == 16 && value <= 65535u)) return 0;
                raw = (uint32_t)value & mask;
                semantic = xt_signed(raw,op->bits);
            }
        } else {
            if (op->bits && value > mask) return 0;
            raw = (uint32_t)value;
            semantic = (int64_t)value;
        }
        if (!op->bytes && semantic != op->fixed_value) return 0;
        if (op->bytes == 1 && op->bits == 9 && (semantic < 0 ? -256 : 0) != op->fixed_value) return 0;
        want->raw = raw; want->value = semantic;
        if ((op->kind == CDISASM_M680X_OP_ADDRESS && !(op->flags & CDISASM_M680X_OPERAND_RELATIVE)) ||
            (op->kind == CDISASM_M680X_OP_MEMORY && op->address_mode == CDISASM_M680X_AM_EXTENDED)) {
            want->target = raw;
            want->flags |= CDISASM_M680X_OPERAND_TARGET_KNOWN;
        }
        if (op->kind == CDISASM_M680X_OP_ADDRESS &&
            (form->flags & (CDISASM_M680X_FLAG_BRANCH | CDISASM_M680X_FLAG_JUMP | CDISASM_M680X_FLAG_CALL))) expected.branch_target = want->target;
        for (j = 0; j < op->bytes; ++j) bytes[op->offset+j] = (uint8_t)(raw >> (8*(op->bytes-1-j)));
    }
    if (at != source->count) return 0;
    memcpy(expected.bytes,bytes,n);
    cdisasm_decode_flags_reset(&flags);
    if (cdisasm_m680x_decode(ctx->processor,16,bytes,n,ctx->pc,&flags,&decoded) != n ||
        decoded.status != expected.status || decoded.address != expected.address || decoded.branch_target != expected.branch_target ||
        decoded.state != expected.state || decoded.cpu_id != expected.cpu_id || decoded.mode != expected.mode || decoded.length != n ||
        decoded.form_id != id || decoded.name_id != expected.name_id || decoded.flags != expected.flags ||
        decoded.operand_count != expected.operand_count || decoded.postbyte_count != expected.postbyte_count ||
        memcmp(decoded.postbytes,expected.postbytes,sizeof(expected.postbytes)) || memcmp(decoded.bytes,bytes,n)) return 0;
    for (i = 0; i < form->operand_count; ++i) {
        const cdisasm_m680x_operand *a = &decoded.operand[i], *b = &expected.operand[i];
        if (a->raw != b->raw || a->value != b->value || a->target != b->target || a->pc_base != b->pc_base ||
            a->type != b->type || a->bits != b->bits || a->size != b->size || a->reg != b->reg || a->index != b->index ||
            a->offset_reg != b->offset_reg || a->indirect != b->indirect || a->address_mode != b->address_mode ||
            a->update != b->update || a->reg_class != b->reg_class || a->flags != b->flags) return 0;
    }
    memcpy(ctx->bytes,bytes,n);
    ctx->size = n;
    ctx->catalog_verified = true;
    return 1;
}


/* MOVE's one-byte indexed fields are independent. Resolve each against its
 * typed source operand in at most 256 steps, avoiding a 65,536-pair search.
 * Full source cardinality, profile and decode-back checks still run in xt_try. */
static int xt_move_controls(xc_context *ctx, const xt_source *source,
                           const cdisasm_m680x_form *form, uint8_t *selected)
{
    unsigned i, at = 0, k = 0;
    selected[0] = selected[1] = 0;
    for (i = 0; i < form->operand_count; ++i) {
        if (form->operand[i].address_mode != CDISASM_M680X_AM_INDEXED) { ++at; continue; }
        unsigned p;
        for (p = 0; p < 256; ++p) {
            cdisasm_m680x_form resolved;
            const cdisasm_m680x_form_operand *op;
            xc_context trial = *ctx;
            xxasm_error error = {0};
            uint64_t value;
            int64_t semantic;
            unsigned end = at;
            selected[k] = (uint8_t)p;
            if (!cdisasm_m680x_resolve_form(form,selected,form->postbyte_count,&resolved)) continue;
            op = &resolved.operand[i];
            trial.error = &error;
            if (!xt_operand(&trial,op,source,&end,&value,resolved.length)) continue;
            if (!trial.final && trial.unresolved) semantic = op->fixed_value;
            else if (op->flags & CDISASM_M680X_OPERAND_RELATIVE) {
                unsigned base = (unsigned)(ctx->pc + (op->pc_base == CDISASM_M680X_PC_END ? resolved.length : op->pc_base)) & 0xffffu;
                unsigned delta;
                if (value > 65535u) continue;
                delta = ((unsigned)value-base) & 0xffffu;
                semantic = delta & 0x8000u ? (int64_t)delta-65536 : delta;
            } else semantic = (int64_t)value;
            if (op->bytes || semantic != op->fixed_value) continue;
            at = end;
            break;
        }
        if (p == 256 || ++k > 2) return 0;
    }
    return k == form->postbyte_count;
}

static int xt_selector(char *mnemonic, xt_selectors *selectors)
{
    char *p = strchr(mnemonic,'.');
    memset(selectors,0,sizeof(*selectors));
    if (!p) return 1;
    *p++ = 0;
    if (!*p) return 0;
    while (*p) {
        unsigned n = 0, max;
        uint8_t *bytes;
        char *end = strchr(p,'.');
        if (end) *end = 0;
        if (p[0] == 'o' && p[1] == 'p' && !selectors->opcount && !selectors->pbcount) { bytes = selectors->opcode; max = 3; }
        else if (p[0] == 'p' && p[1] == 'b' && !selectors->pbcount) { bytes = selectors->postbyte; max = 2; }
        else return 0;
        p += 2;
        while (*p) {
            unsigned a, b;
            if (n == max || !isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1])) return 0;
            a = isdigit((unsigned char)p[0]) ? (unsigned)(p[0]-'0') : (unsigned)(p[0]-'a'+10);
            b = isdigit((unsigned char)p[1]) ? (unsigned)(p[1]-'0') : (unsigned)(p[1]-'a'+10);
            bytes[n++] = (uint8_t)(16*a+b);
            p += 2;
        }
        if (!n) return 0;
        if (bytes == selectors->opcode) selectors->opcount = n; else selectors->pbcount = n;
        if (!end) break;
        p = end+1;
        if (!*p) return 0;
    }
    return 1;
}

int xc_encode_m680x(xc_context *ctx, const xc_instruction *instruction)
{
    const cdisasm_m680x_form *forms = cdisasm_m680x_forms();
    const cdisasm_m680x_alias *aliases = cdisasm_m680x_aliases();
    cdisasm_decode_flags flags;
    xt_source source;
    xt_selectors selectors;
    char mnemonic[64];
    unsigned i, named = 0, found = 0;
    xc_context best = *ctx;
    xxasm_error saved = {0};
    if (strlen(instruction->mnemonic) >= sizeof(mnemonic)) return xc_error(ctx,"M680X mnemonic is too long");
    for (i = 0; instruction->mnemonic[i]; ++i) mnemonic[i] = (char)tolower((unsigned char)instruction->mnemonic[i]);
    mnemonic[i] = 0;
    if (!xt_selector(mnemonic,&selectors)) return xc_error(ctx,"invalid M680X exact .op/.pb selector");
    if (!xt_split(&source,instruction)) return xc_error(ctx,"malformed M680X operands");
    cdisasm_decode_flags_reset(&flags);
    for (i = 0; i < cdisasm_m680x_form_count()+cdisasm_m680x_alias_count(); ++i) {
        uint32_t id = i, control, limit;
        uint8_t move_controls[2] = {0};
        int selected_move = 0;
        const cdisasm_m680x_form *form;
        if (i < cdisasm_m680x_form_count()) { if (!xc_equal(mnemonic,cdisasm_m680x_name(forms[i].name_id))) continue; }
        else { const cdisasm_m680x_alias *a = &aliases[i-cdisasm_m680x_form_count()]; if (!xc_equal(mnemonic,a->name)) continue; id = a->form_id; }
        named = 1;
        form = &forms[id];
        if (!cdisasm_m680x_form_available(form,ctx->processor,16,&flags)) continue;
        if (selectors.opcount && (form->opcode_count != selectors.opcount || memcmp(form->opcode_bytes,selectors.opcode,selectors.opcount))) continue;
        if (selectors.pbcount && selectors.pbcount != form->postbyte_count) continue;
        if (!selectors.pbcount && form->recipe == CDISASM_M680X_RECIPE_MOVE_CPU12) {
            if (!xt_move_controls(ctx,&source,form,move_controls)) continue;
            selected_move = 1;
        }
        limit = (selectors.pbcount || selected_move) ? 1u : (1u << (8*form->postbyte_count));
        for (control = 0; control < limit; ++control) {
            uint8_t postbytes[2] = {(uint8_t)control,(uint8_t)(control >> 8)};
            cdisasm_m680x_form resolved;
            xc_context trial = *ctx;
            xxasm_error error = {0};
            if (selectors.pbcount) memcpy(postbytes,selectors.postbyte,selectors.pbcount);
            else if (selected_move) memcpy(postbytes,move_controls,form->postbyte_count);
            if (!cdisasm_m680x_resolve_form(form,postbytes,form->postbyte_count,&resolved)) continue;
            if (found && (ctx->encoding == XXASM_ENCODING_SHORTEST ? resolved.length >= best.size : resolved.length <= best.size)) continue;
            trial.error = &error;
            trial.size = 0;
            if (xt_try(&trial,&source,id,&resolved,postbytes)) { best = trial; found = 1; }
            else if (error.message[0] && !saved.message[0]) saved = error;
        }
    }
    if (found) {
        memcpy(ctx->bytes,best.bytes,best.size);
        ctx->size = best.size;
        ctx->unresolved = best.unresolved;
        ctx->catalog_verified = true;
        return 1;
    }
    if (saved.message[0]) return xc_error(ctx,"%s",saved.message);
    return xc_error(ctx,named ? "%s: operands or exact encoding are unavailable on this M680X profile" : "unknown M680X instruction: %s",instruction->mnemonic);
}
#else
int xc_encode_m680x(xc_context *ctx, const xc_instruction *instruction)
{ (void)instruction; return xc_error(ctx,"M680X-family support is disabled in this xxasm build"); }
int xc_m680x_processor_valid(xc_context *ctx)
{ return xc_error(ctx,"M680X-family support is disabled in this xxasm build"); }
int xc_m680x_directive(xc_context *ctx, const char *word, const char *text)
{ (void)word; (void)text; return xc_error(ctx,"M680X-family support is disabled in this xxasm build"); }
#endif
