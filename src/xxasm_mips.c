/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* MIPS backend: catalog forms, operand placement learned from cdisasm.
 *
 * Every candidate form supplies fixed opcode bits plus probe units (sets of
 * instruction bits that move together). A decodable seed word is formatted by
 * cdisasm; flipping each unit shows which printed operand atom it controls and
 * by how much. Operands are then solved one printed atom at a time, affinely
 * where the probe deltas allow it and by bounded enumeration otherwise. A word
 * is accepted only when cdisasm decodes it under the selected CPU, revision,
 * encoding and byte order and prints exactly the requested operands. */
#include "xxasm_internal.h"
#include "xxasm_float.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_MIPS
#if !CDISASM_CONFIG_USE_ARCH_MIPS || !CDISASM_CONFIG_USE_DISASM_FORMAT
#error "XXASM_ENABLE_MIPS requires cdisasm built with USE_ARCH_MIPS and USE_DISASM_FORMAT"
#endif
#include <cdisasm/cdisasm_mips_v3.h>

typedef struct xc_mips_form {
    uint64_t mask, value;
    uint32_t mnemonic, printed, unit_first; /* printed: cdisasm's spelling of this form. */
    uint8_t unit_count, size, encoding, source, flags;
    uint64_t seed; /* Known decodable word for discovered spellings, or 0. */
} xc_mips_form;
#define XC_MIPS_FORM_R6 1u     /* Release 6 encoding only. */
#define XC_MIPS_FORM_PRE_R6 2u /* Removed or re-encoded in Release 6. */

#include "xxasm_mips_forms.inc"

#define XM_MAX_OPERANDS 8u
#define XM_MAX_ATOMS 3u
#define XM_MAX_SLOTS (XM_MAX_OPERANDS * XM_MAX_ATOMS)
#define XM_MAX_UNITS 64u
#define XM_TEXT 96u
#define XM_SEEDS 24u
#define XM_ENUMERATION_BITS 12u

typedef struct xm_atom {
    char text[XM_TEXT];
    bool numeric;
    bool has_number; /* Text atom ending in a decimal register number. */
    size_t prefix;   /* Length of the text before that number. */
    uint64_t value;  /* Numeric value, or the trailing register number. */
} xm_atom;

typedef struct xm_view {
    char mnemonic[32];
    unsigned count;
    unsigned atoms[XM_MAX_OPERANDS];
    char open[XM_MAX_OPERANDS][XM_MAX_ATOMS];
    xm_atom atom[XM_MAX_OPERANDS][XM_MAX_ATOMS];
    uint32_t flags;
} xm_view;

typedef struct xm_target {
    bool numeric;    /* Compare as a number (printed atom is numeric). */
    bool unresolved; /* Numeric expression not known in this pass. */
    bool has_number; /* Text target with a trailing register number. */
    size_t prefix;
    uint64_t value;
    char text[XM_TEXT];
} xm_target;

typedef struct xm_decoder {
    cdisasm_mips_decode_context_v3 context;
    uint32_t encoding;
    bool big;
    uint64_t pc;
    unsigned mode;
} xm_decoder;

/* ---- text helpers ---------------------------------------------------- */

static void xm_lower(char *text)
{
    for (; *text; ++text) *text = (char)tolower((unsigned char)*text);
}

static void xm_copy(char *out, size_t capacity, const char *begin, size_t length)
{
    while (length && isspace((unsigned char)*begin)) ++begin, --length;
    while (length && isspace((unsigned char)begin[length - 1])) --length;
    if (length >= capacity) length = capacity - 1;
    memcpy(out, begin, length);
    out[length] = 0;
}

static bool xm_parse_number(const char *text, uint64_t *value)
{
    bool negative = false;
    uint64_t result = 0;
    const char *p = text;
    if (*p == '+' || *p == '-') negative = *p++ == '-';
    if (!*p) return false;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!*p) return false;
        for (; *p; ++p) {
            int digit = isdigit((unsigned char)*p)                                                 ? *p - '0'
                        : (tolower((unsigned char)*p) >= 'a' && tolower((unsigned char)*p) <= 'f') ? tolower((unsigned char)*p) - 'a' + 10
                                                                                                   : -1;
            if (digit < 0) return false;
            result = result * 16u + (unsigned)digit;
        }
    } else {
        for (; *p; ++p) {
            if (!isdigit((unsigned char)*p)) return false;
            result = result * 10u + (unsigned)(*p - '0');
        }
    }
    *value = negative ? UINT64_C(0) - result : result;
    return true;
}

/* GPR ABI names: o32 for 32-bit standard code, n64 for 64-bit code and the
 * nanoMIPS p32 assignment for nanoMIPS. Other register files pass through. */
static int xm_gpr_name(const char *name, unsigned mode, uint32_t encoding)
{
    static const char *const common[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                                           "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
    static const char *const o32[8] = {"t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7"};
    static const char *const n64[8] = {"a4", "a5", "a6", "a7", "t0", "t1", "t2", "t3"};
    unsigned index;
    if (!strcmp(name, "s8")) return 30;
    if (encoding == CDISASM_MIPS_ENCODING_NANOMIPS) {
        static const char *const nano[32] = {"zero", "at", "t4", "t5", "a0", "a1", "a2", "a3", "a4", "a5", "a6", "a7", "t0", "t1", "t2", "t3",
                                             "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
        for (index = 0; index < 32; ++index)
            if (!strcmp(name, nano[index])) return (int)index;
        return -1;
    }
    for (index = 0; index < 32; ++index)
        if (common[index] && !strcmp(name, common[index])) return (int)index;
    for (index = 0; index < 8; ++index) {
        if (!strcmp(name, (mode == 64 ? n64 : o32)[index])) return (int)index + 8;
        if (mode == 64 && name[0] == 't' && name[1] == 'a' && name[2] == (char)('0' + index) && !name[3] && index < 4) return (int)index + 8;
    }
    return -1;
}

static void xm_normalize_register(char *text, unsigned mode, uint32_t encoding)
{
    if (text[0] == '$' && !isdigit((unsigned char)text[1])) {
        int number = xm_gpr_name(text + 1, mode, encoding);
        if (number >= 0) snprintf(text, XM_TEXT, "$%d", number);
        /* FPU control registers print as $fcrN; GNU/LLVM write $N. */
        else if (!strncmp(text, "$fcr", 4) && isdigit((unsigned char)text[4])) memmove(text + 1, text + 4, strlen(text + 4) + 1);
    }
}

/* Normalizes one register, or each element of a comma-separated list. */
static void xm_normalize_text(char *text, unsigned mode, uint32_t encoding)
{
    char result[XM_TEXT], item[XM_TEXT];
    const char *p = text;
    size_t used = 0;
    xm_lower(text);
    if (!strchr(text, ',')) {
        xm_normalize_register(text, mode, encoding);
        return;
    }
    result[0] = 0;
    while (*p) {
        const char *end = strchr(p, ',');
        size_t length = end ? (size_t)(end - p) : strlen(p);
        xm_copy(item, sizeof(item), p, length);
        xm_normalize_register(item, mode, encoding);
        used += (size_t)snprintf(result + used, used < sizeof(result) ? sizeof(result) - used : 0, "%s%s", used ? ", " : "", item);
        p += length;
        if (*p == ',') ++p;
    }
    if (used < sizeof(result)) memcpy(text, result, used + 1);
}

/* A register-like atom: text, a decimal number, and an optional alphabetic
 * suffix (R5900 VU vf5yzw). prefix is the length before the number; the
 * suffix must also match for the number to be compared. */
static void xm_number_suffix(const char *text, bool *has_number, size_t *prefix, uint64_t *value)
{
    size_t length = strlen(text), end = length, start;
    while (end && isalpha((unsigned char)text[end - 1])) --end;
    start = end;
    while (start && isdigit((unsigned char)text[start - 1])) --start;
    *has_number = start < end && end - start <= 4 && (start > 0 || end == length);
    *prefix = start;
    *value = 0;
    if (*has_number) *value = strtoull(text + start, NULL, 10);
}

static bool xm_same_frame(const char *a, const char *b, size_t prefix)
{
    const char *sa = a + prefix, *sb = b + prefix;
    if (strncmp(a, b, prefix)) return false;
    while (isdigit((unsigned char)*sa)) ++sa;
    while (isdigit((unsigned char)*sb)) ++sb;
    return !strcmp(sa, sb);
}

static void xm_make_atom(xm_atom *atom, const char *begin, size_t length, unsigned mode, uint32_t encoding)
{
    memset(atom, 0, sizeof(*atom));
    xm_copy(atom->text, sizeof(atom->text), begin, length);
    if (xm_parse_number(atom->text, &atom->value)) {
        atom->numeric = true;
        return;
    }
    xm_normalize_text(atom->text, mode, encoding);
    xm_number_suffix(atom->text, &atom->has_number, &atom->prefix, &atom->value);
}

#define XM_SUFFIX '#' /* view->open marker: letters directly after a group */

static char xm_close(char open)
{
    return open == '(' ? ')' : open == '[' ? ']' : '}';
}

/* Parses cdisasm's printed form: mnemonic, comma-separated operands, each a
 * head followed by up to two bracket groups. */
static bool xm_parse_view(const char *text, xm_view *view, unsigned mode, uint32_t encoding)
{
    const char *p = text, *start;
    memset(view, 0, sizeof(*view));
    while (isspace((unsigned char)*p)) ++p;
    start = p;
    while (*p && !isspace((unsigned char)*p)) ++p;
    if (p == start || (size_t)(p - start) >= sizeof(view->mnemonic)) return false;
    memcpy(view->mnemonic, start, (size_t)(p - start));
    xm_lower(view->mnemonic);
    while (isspace((unsigned char)*p)) ++p;
    while (*p) {
        unsigned op = view->count, atoms = 0;
        const char *head;
        if (op == XM_MAX_OPERANDS) return false;
        head = p;
        while (*p && *p != ',' && *p != '(' && *p != '[' && *p != '{') ++p;
        xm_make_atom(&view->atom[op][atoms], head, (size_t)(p - head), mode, encoding);
        view->open[op][atoms++] = 0;
        while (*p == '(' || *p == '[' || *p == '{') {
            char open = *p++, close = xm_close(open);
            const char *inner = p;
            if (atoms == XM_MAX_ATOMS) return false;
            while (*p && *p != close) ++p;
            if (*p != close) return false;
            xm_make_atom(&view->atom[op][atoms], inner, (size_t)(p - inner), mode, encoding);
            view->open[op][atoms++] = open;
            ++p;
        }
        if (atoms > 1 && isalpha((unsigned char)*p)) {
            /* A field suffix after a group: R5900 VU vilwr.z vi1, (vi2)z. */
            const char *suffix = p;
            if (atoms == XM_MAX_ATOMS) return false;
            while (isalnum((unsigned char)*p)) ++p;
            xm_make_atom(&view->atom[op][atoms], suffix, (size_t)(p - suffix), mode, encoding);
            view->open[op][atoms++] = XM_SUFFIX;
        }
        while (isspace((unsigned char)*p)) ++p;
        if (*p && *p != ',') return false;
        view->atoms[op] = atoms;
        view->count++;
        if (*p == ',') {
            ++p;
            while (isspace((unsigned char)*p)) ++p;
            if (!*p) return false;
        }
    }
    return true;
}

/* ---- cdisasm access --------------------------------------------------- */

static void xm_serialize(uint64_t word, unsigned size, uint32_t encoding, bool big, uint8_t *out)
{
    unsigned i;
    if (encoding == CDISASM_MIPS_ENCODING_STANDARD && size == 4) {
        for (i = 0; i < 4; ++i) out[i] = (uint8_t)(word >> (big ? 8u * (3u - i) : 8u * i));
        return;
    }
    for (i = 0; i < size / 2u; ++i) {
        uint16_t half = (uint16_t)(word >> (16u * (size / 2u - 1u - i)));
        out[2u * i] = (uint8_t)(big ? half >> 8 : half);
        out[2u * i + 1u] = (uint8_t)(big ? half : half >> 8);
    }
}

static const char *const xm_family_names[] = {NULL,
                                              "fpu",
                                              "dsp",
                                              "dspr2",
                                              "mt",
                                              "msa",
                                              "vz",
                                              "eva",
                                              "xpa",
                                              "dspr3",
                                              "mips3d",
                                              "mdmx",
                                              "smartmips",
                                              "mcu",
                                              "crc",
                                              "ginv",
                                              "cop2",
                                              "cop3",
                                              "paired_single",
                                              "cnmips",
                                              "cnmipsp",
                                              "loongson",
                                              "allegrex",
                                              "r5900",
                                              "mxu",
                                              "mips16e2",
                                              "loongson2e",
                                              "loongson2f",
                                              "loongson_ext",
                                              "loongson_ext2",
                                              "loongson_cam",
                                              "dsp64",
                                              "mxu2",
                                              "mxu3",
                                              "loongsimd",
                                              "r5900_vu0",
                                              "r5900_vu1",
                                              "mxu3_1",
                                              "loongasx",
                                              "xlr",
                                              "xlp",
                                              "interaptiv_mr2",
                                              "cnmips2",
                                              "cnmips3"};

int xc_mips_family_directive(xc_context *ctx, char *text, bool add)
{
    char *parts[16];
    int count = xc_split(text, parts, 16), i;
    if (CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_MIPS) return xc_error(ctx, "family applies to MIPS processors");
    if (count < 1) return xc_error(ctx, "family requires one or more cdisasm family names");
    for (i = 0; i < count; ++i) {
        char name[32];
        size_t k, id;
        xm_copy(name, sizeof(name), parts[i], strlen(parts[i]));
        for (k = 0; name[k]; ++k) name[k] = name[k] == '-' ? '_' : (char)tolower((unsigned char)name[k]);
        for (id = 1; id < sizeof(xm_family_names) / sizeof(xm_family_names[0]); ++id)
            if (!strcmp(name, xm_family_names[id])) break;
        if (id == sizeof(xm_family_names) / sizeof(xm_family_names[0])) return xc_error(ctx, "unknown MIPS family '%s'", name);
        if (add) {
            ctx->mips_family_add |= UINT64_C(1) << (id - 1);
            ctx->mips_family_remove &= ~(UINT64_C(1) << (id - 1));
        } else {
            ctx->mips_family_remove |= UINT64_C(1) << (id - 1);
            ctx->mips_family_add &= ~(UINT64_C(1) << (id - 1));
        }
    }
    ctx->mips_last_flags = 0;
    return xc_mips_processor_valid(ctx);
}

static int xm_apply_families(xc_context *ctx, cdisasm_mips_decode_context_v3 *context)
{
    unsigned id;
    for (id = 1; id < sizeof(xm_family_names) / sizeof(xm_family_names[0]); ++id) {
        uint64_t bit = UINT64_C(1) << (id - 1);
        if ((ctx->mips_family_add & bit) && !cdisasm_mips_decode_context_add_family_v3(context, (cdisasm_mips_family_id)id))
            return xc_error(ctx, "MIPS family %s is not available for this processor and revision", xm_family_names[id]);
        if ((ctx->mips_family_remove & bit) && !cdisasm_mips_decode_context_remove_family_v3(context, (cdisasm_mips_family_id)id))
            return xc_error(ctx, "MIPS family %s cannot be removed for this processor", xm_family_names[id]);
    }
    return 1;
}

static int xm_decoder_init(xc_context *ctx, xm_decoder *decoder)
{
    cdisasm_status status;
    memset(decoder, 0, sizeof(*decoder));
    status = cdisasm_mips_cpu_decode_context_v3(ctx->processor, ctx->mode, ctx->revision, ctx->variant, &decoder->context);
    if (status != CDISASM_STATUS_OK) return xc_error(ctx, "invalid MIPS processor, revision or encoding combination (%s)", cdisasm_status_string(status));
    if (!xm_apply_families(ctx, &decoder->context)) return 0;
    decoder->encoding = ctx->variant;
    decoder->big = ctx->big_endian;
    if (decoder->big) decoder->context.flags.bitmap[0] |= CDISASM_MIPS_DECODE_FLAG_BIG_ENDIAN;
    decoder->pc = ctx->pc;
    decoder->mode = ctx->mode;
    return 1;
}

static bool xm_render(const xm_decoder *decoder, uint64_t word, unsigned size, xm_view *view)
{
    uint8_t bytes[8];
    char text[256];
    cdisasm_mips_instruction_v3 instruction;
    xm_serialize(word, size, decoder->encoding, decoder->big, bytes);
    if (cdisasm_mips_decode_with_context_v3(&decoder->context, bytes, size, decoder->pc, &instruction) != size) return false;
    if (cdisasm_mips_instruction_is_unverified_v3(&instruction)) return false;
    /* The v3 formatter replays the decode under CPU_ANY; fall back to the
     * stable v1 formatter for results that replay differently (Octeon+). */
    if (!cdisasm_mips_format_v3(&instruction, 0, text, sizeof(text)) && !cdisasm_mips_format(&instruction.instruction, 0, text, sizeof(text))) return false;
    if (!xm_parse_view(text, view, decoder->mode, decoder->encoding)) return false;
    view->flags = instruction.instruction.instruction_flags;
    return true;
}

static bool xm_same_shape(const xm_view *a, const xm_view *b)
{
    unsigned op, atom;
    if (strcmp(a->mnemonic, b->mnemonic) || a->count != b->count) return false;
    for (op = 0; op < a->count; ++op) {
        if (a->atoms[op] != b->atoms[op]) return false;
        for (atom = 0; atom < a->atoms[op]; ++atom)
            if (a->open[op][atom] != b->open[op][atom] || a->atom[op][atom].numeric != b->atom[op][atom].numeric) return false;
    }
    return true;
}

/* ---- source operands -------------------------------------------------- */

/* Splits a source operand into the printed operand's head and groups. */
static bool xm_split_source(const char *source, const xm_view *view, unsigned op, char parts[XM_MAX_ATOMS][XM_TEXT])
{
    char text[XM_TEXT];
    size_t length;
    unsigned atom;
    xm_copy(text, sizeof(text), source, strlen(source));
    for (atom = view->atoms[op]; atom-- > 1;) {
        char open = view->open[op][atom], close = xm_close(open);
        int depth = 0;
        size_t i;
        length = strlen(text);
        if (open == XM_SUFFIX) {
            size_t start = length;
            while (start && isalnum((unsigned char)text[start - 1])) --start;
            if (start == length || !start || text[start - 1] != ')') return false;
            xm_copy(parts[atom], XM_TEXT, text + start, length - start);
            text[start] = 0;
            continue;
        }
        if (!length || text[length - 1] != close) return false;
        for (i = length; i-- > 0;) {
            char ch = text[i];
            if (ch == ')' || ch == ']' || ch == '}') ++depth;
            else if (ch == '(' || ch == '[' || ch == '{') {
                if (--depth == 0) {
                    if (ch != open) return false;
                    break;
                }
            }
            if (i == 0) return false;
        }
        xm_copy(parts[atom], XM_TEXT, text + i + 1, length - i - 2);
        text[i] = 0;
        xm_copy(text, sizeof(text), text, strlen(text));
    }
    xm_copy(parts[0], XM_TEXT, text, strlen(text));
    return true;
}

static int xm_build_targets(xc_context *ctx, const xm_view *view, char **operands, size_t count, xm_target *targets, xxasm_error *eval_error)
{
    unsigned op, atom;
    char joined[XM_TEXT * 2];
    char *rebuilt[XM_MAX_OPERANDS + 1];
    /* A printed register list ({$16, $17, $31}) spans several source operands. */
    if (view->count >= 1 && view->atoms[0] == 2 && view->open[0][1] == '{' && !view->atom[0][0].text[0] && count > view->count) {
        size_t extra = count - view->count, i, used = 0;
        char *last;
        joined[0] = 0;
        for (i = 0; i <= extra; ++i) used += (size_t)snprintf(joined + used, used < sizeof(joined) ? sizeof(joined) - used : 0, "%s%s", i ? ", " : "", operands[i]);
        if (used + 3 >= sizeof(joined)) return -1;
        last = joined;
        if (last[0] != '{') {
            memmove(joined + 1, joined, used + 1);
            joined[0] = '{';
            joined[used + 1] = '}';
            joined[used + 2] = 0;
        }
        rebuilt[0] = joined;
        for (i = extra + 1; i < count; ++i) rebuilt[i - extra] = operands[i];
        operands = rebuilt;
        count = view->count;
    }
    for (op = 0; op < view->count; ++op) {
        char parts[XM_MAX_ATOMS][XM_TEXT];
        memset(parts, 0, sizeof(parts));
        if (op < count) {
            if (!xm_split_source(operands[op], view, op, parts)) return -1;
        } else if (!ctx->mips_optional_operands || view->atoms[op] != 1 || !view->atom[op][0].numeric) {
            /* Only trailing numeric operands are optional (zero), and only after
             * no form takes the operands as written. */
            return -1;
        }
        for (atom = 0; atom < view->atoms[op]; ++atom) {
            xm_target *target = &targets[op * XM_MAX_ATOMS + atom];
            const xm_atom *printed = &view->atom[op][atom];
            memset(target, 0, sizeof(*target));
            if (printed->numeric) {
                bool saved = ctx->unresolved;
                target->numeric = true;
                if (op >= count || !parts[atom][0]) target->value = 0;
                else if (parts[atom][0] == '$' && parts[atom][1] && strspn(parts[atom] + 1, "0123456789") == strlen(parts[atom] + 1)) {
                    /* Coprocessor/hardware register numbers print as plain numbers. */
                    target->value = strtoull(parts[atom] + 1, NULL, 10);
                } else {
                    xxasm_error *error = ctx->error, scratch = {0};
                    ctx->unresolved = false;
                    ctx->error = &scratch;
                    if (!xc_eval(ctx, parts[atom], &target->value)) {
                        ctx->error = error;
                        ctx->unresolved = saved;
                        if (eval_error && !eval_error->message[0]) *eval_error = scratch;
                        return -1;
                    }
                    ctx->error = error;
                    target->unresolved = ctx->unresolved;
                    ctx->unresolved = saved || ctx->unresolved;
                    /* nanoMIPS lui takes the raw 20-bit upper immediate (GNU); cdisasm
                     * prints the resulting sign-extended value. */
                    if (op == 1 && ctx->variant == CDISASM_MIPS_ENCODING_NANOMIPS && !strcmp(view->mnemonic, "lui") && target->value <= 0xfffffu)
                        target->value = (uint64_t)(int64_t)(int32_t)(uint32_t)(target->value << 12);
                    /* auipc/aluipc take the raw upper immediate; cdisasm prints the result. */
                    if (op == 1 && ctx->variant == CDISASM_MIPS_ENCODING_STANDARD && (!strcmp(view->mnemonic, "auipc") || !strcmp(view->mnemonic, "aluipc"))) {
                        uint64_t pc = ctx->pc + ctx->size;
                        target->value = pc + (target->value << 16);
                        if (!strcmp(view->mnemonic, "aluipc")) target->value &= ~UINT64_C(0xffff);
                        if (ctx->mode != 64) target->value &= UINT64_C(0xffffffff);
                    }
                }
            } else {
                xm_copy(target->text, sizeof(target->text), parts[atom], strlen(parts[atom]));
                xm_normalize_text(target->text, ctx->mode, ctx->variant);
                if (xm_parse_number(target->text, &target->value)) return -1;
                xm_number_suffix(target->text, &target->has_number, &target->prefix, &target->value);
            }
        }
    }
    return 1;
}

static bool xm_atom_matches(const xm_atom *atom, const xm_target *target)
{
    if (target->numeric) return target->unresolved || (atom->numeric && atom->value == target->value);
    return !atom->numeric && !strcmp(atom->text, target->text);
}

static bool xm_view_matches(const xm_view *view, const xm_target *targets)
{
    unsigned op, atom;
    for (op = 0; op < view->count; ++op)
        for (atom = 0; atom < view->atoms[op]; ++atom)
            if (!xm_atom_matches(&view->atom[op][atom], &targets[op * XM_MAX_ATOMS + atom])) return false;
    return true;
}

/* ---- solver ----------------------------------------------------------- */

typedef struct xm_solver {
    const xm_decoder *decoder;
    const xc_mips_form *form;
    unsigned size;
    xm_view seed_view;
    uint64_t units[XM_MAX_UNITS];
    unsigned unit_count;
    uint32_t influence[XM_MAX_UNITS];
    uint32_t nonaffine[XM_MAX_UNITS];
    uint64_t delta[XM_MAX_UNITS][XM_MAX_SLOTS];
    uint64_t seeds[XM_MAX_UNITS + 8]; /* Decodable words with the seed's printed shape. */
    unsigned seed_count;
    uint64_t seed;
    bool polymorphic; /* Some operand changes spelling or shape with other fields. */
} xm_solver;

static unsigned xm_ctz(uint64_t value)
{
    unsigned count = 0;
    if (!value) return 64;
    while (!(value & 1u)) value >>= 1, ++count;
    return count;
}

static uint64_t xm_rand(uint64_t *state)
{
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return *state = x;
}

static bool xm_slot_number(const xm_atom *atom, const xm_atom *reference, uint64_t *value)
{
    if (atom->numeric) {
        *value = atom->value;
        return reference->numeric;
    }
    if (!atom->has_number || !reference->has_number || atom->prefix != reference->prefix || !xm_same_frame(atom->text, reference->text, atom->prefix)) return false;
    *value = atom->value;
    return true;
}

static bool xm_valid_like(const xm_solver *solver, uint64_t word, xm_view *view)
{
    return xm_render(solver->decoder, word, solver->size, view) && xm_same_shape(view, &solver->seed_view);
}

static bool xm_slot_ok(const xm_solver *solver, uint64_t word, unsigned op, unsigned atom, const xm_target *target, xm_view *view)
{
    return xm_valid_like(solver, word, view) && xm_atom_matches(&view->atom[op][atom], target);
}

static int xm_solve_slot(const xm_solver *solver, uint64_t *word, unsigned op, unsigned atom, const xm_target *target, uint64_t *fixed)
{
    unsigned slot = op * XM_MAX_ATOMS + atom, u, list[XM_MAX_UNITS], count = 0;
    bool affine = true;
    xm_view view;
    uint64_t current;
    if (target->unresolved) return 1;
    for (u = 0; u < solver->unit_count; ++u) {
        if ((*fixed >> u) & 1u) continue;
        if (!((solver->influence[u] >> slot) & 1u)) continue;
        list[count++] = u;
        if ((solver->nonaffine[u] >> slot) & 1u) affine = false;
    }
    if (!xm_valid_like(solver, *word, &view)) return 0;
    if (xm_atom_matches(&view.atom[op][atom], target)) goto done;
    if (!count) return 0;
    if (affine && xm_slot_number(&view.atom[op][atom], &solver->seed_view.atom[op][atom], &current) &&
        (target->numeric || (target->has_number && target->prefix == solver->seed_view.atom[op][atom].prefix &&
                             xm_same_frame(target->text, solver->seed_view.atom[op][atom].text, target->prefix)))) {
        /* Solve D = sum(z_u * delta_u) mod 2^64, lowest trailing-zero first. */
        /* 32-bit code prints wrapped addresses: solve modulo the mode width. */
        uint64_t width = solver->decoder->mode == 64 ? ~UINT64_C(0) : UINT64_C(0xffffffff);
        uint64_t remaining = (target->value - current) & width, toggle = 0;
        unsigned order[XM_MAX_UNITS], i, j;
        bool used[XM_MAX_UNITS];
        memcpy(order, list, sizeof(unsigned) * count);
        for (i = 1; i < count; ++i)
            for (j = i; j > 0 && xm_ctz(solver->delta[order[j]][slot] & width) < xm_ctz(solver->delta[order[j - 1]][slot] & width); --j) {
                unsigned swap = order[j];
                order[j] = order[j - 1];
                order[j - 1] = swap;
            }
        memset(used, 0, sizeof(used));
        for (i = 0; i < count && remaining; ++i) {
            uint64_t unit = solver->units[order[i]];
            uint64_t delta = ((*word & unit) == unit ? UINT64_C(0) - solver->delta[order[i]][slot] : solver->delta[order[i]][slot]) & width;
            unsigned tz = xm_ctz(delta);
            if (tz == 64) continue;
            if (xm_ctz(remaining) < tz) break;
            if (xm_ctz(remaining) == tz) {
                remaining = (remaining - delta) & width;
                toggle ^= solver->units[order[i]];
            }
        }
        if (!remaining && xm_slot_ok(solver, *word ^ toggle, op, atom, target, &view)) {
            *word ^= toggle;
            goto done;
        }
    }
    if (count <= XM_ENUMERATION_BITS) {
        uint32_t combination, limit = UINT32_C(1) << count;
        for (combination = 1; combination < limit; ++combination) {
            uint64_t toggle = 0;
            unsigned bit;
            for (bit = 0; bit < count; ++bit)
                if ((combination >> bit) & 1u) toggle ^= solver->units[list[bit]];
            if (xm_slot_ok(solver, *word ^ toggle, op, atom, target, &view)) {
                *word ^= toggle;
                goto done;
            }
        }
    }
    return 0;
done:
    for (u = 0; u < count; ++u) *fixed |= UINT64_C(1) << list[u];
    return 1;
}

/* Coupled atoms (for example ins size = msb - lsb + 1) can be invalid when
 * solved one at a time: enumerate the units of two adjacent atoms together. */
static int xm_solve_joint(const xm_solver *solver, uint64_t *word, unsigned op0, unsigned atom0, unsigned op1, unsigned atom1, const xm_target *targets, uint64_t *fixed)
{
    unsigned slot0 = op0 * XM_MAX_ATOMS + atom0, slot1 = op1 * XM_MAX_ATOMS + atom1, u, list[XM_MAX_UNITS], count = 0;
    uint32_t combination, limit;
    xm_view view;
    for (u = 0; u < solver->unit_count; ++u)
        if (!((*fixed >> u) & 1u) && (((solver->influence[u] >> slot0) | (solver->influence[u] >> slot1)) & 1u)) list[count++] = u;
    if (!count || count > 12) return 0;
    limit = UINT32_C(1) << count;
    for (combination = 0; combination < limit; ++combination) {
        uint64_t toggle = 0;
        unsigned bit;
        for (bit = 0; bit < count; ++bit)
            if ((combination >> bit) & 1u) toggle ^= solver->units[list[bit]];
        if (xm_valid_like(solver, *word ^ toggle, &view) && xm_atom_matches(&view.atom[op0][atom0], &targets[slot0]) &&
            xm_atom_matches(&view.atom[op1][atom1], &targets[slot1])) {
            *word ^= toggle;
            for (u = 0; u < count; ++u) *fixed |= UINT64_C(1) << list[u];
            return 1;
        }
    }
    return 0;
}

static bool xm_spelling_related(const char *printed, const char *requested)
{
    size_t a = strlen(printed), b = strlen(requested);
    if (!a || !b) return false;
    return !strncmp(printed, requested, a < b ? a : b);
}

/* Seed search, tied-unit merging and probing for one form. The result does
 * not depend on the PC (deltas are differences; current values are rendered
 * again while solving), so it is cached per assembly. Returns 0 if no seed. */
static int xm_prepare(const xm_decoder *decoder, const xc_mips_form *form, const char *mnemonic, size_t count, xm_solver *out, const uint64_t *forced)
{
    xm_solver solver;
    uint64_t union_units = 0, state, seed = 0;
    unsigned u, op, atom, attempt;
    bool found = false, exact;
    xm_view view;
    memset(&solver, 0, sizeof(solver));
    solver.decoder = decoder;
    solver.form = form;
    solver.size = form->size;
    if (form->unit_count) {
        for (u = 0; u < form->unit_count && u < XM_MAX_UNITS; ++u) solver.units[solver.unit_count++] = xc_mips_units[form->unit_first + u];
    } else {
        uint64_t free_bits = ~form->mask & (form->size >= 8 ? ~UINT64_C(0) : ((UINT64_C(1) << (8u * form->size)) - 1u));
        for (u = 0; u < 64 && solver.unit_count < XM_MAX_UNITS; ++u)
            if ((free_bits >> u) & 1u) solver.units[solver.unit_count++] = UINT64_C(1) << u;
    }
    for (u = 0; u < solver.unit_count; ++u) union_units |= solver.units[u];
    /* Seed: a decodable word of this form, preferably printed with the
     * requested mnemonic. LLVM-keyed records may print a canonical alias. */
    state = UINT64_C(0x9e3779b97f4a7c15) ^ (uint64_t)(form - xc_mips_forms) * UINT64_C(0x100000001b3);
    {
        /* Rank: printed mnemonic equal to the source, then the source's operand count. */
        int best = -1;
        if (forced && xm_render(decoder, *forced, form->size, &view)) {
            /* Reseeding (xm_reseed): the caller chose a word printed in the source's shape. */
            best = 3;
            found = true;
            seed = *forced;
            solver.seed_view = view;
        }
        for (attempt = 0; attempt < XM_SEEDS * 3 && best < 3; ++attempt) {
            uint64_t random = xm_rand(&state), candidate;
            int rank;
            if (attempt >= XM_SEEDS * 2) {
                /* Tied register fields (for example rs = rt in R6 compact
                 * branches): replicate one 5-bit value at every position of
                 * one residue class modulo 5. */
                uint64_t pattern = 0;
                unsigned shift, phase = attempt % 5u, value = (unsigned)(random >> 40) & 31u;
                for (shift = phase; shift < 64; shift += 5) pattern |= (uint64_t)value << shift;
                random = pattern;
            }
            candidate = form->value | (attempt ? (random & union_units) : 0);
            if (attempt == 1 && form->seed) candidate = form->seed;
            if ((candidate & form->mask) != form->value) continue;
            if (!xm_render(decoder, candidate, form->size, &view)) continue;
            exact = !strcmp(view.mnemonic, mnemonic) || !strcmp(view.mnemonic, xc_mips_names[form->printed]);
            /* An LLVM record may print under cdisasm's spelling of the same
             * instruction (addiur2 as addiu, lw16 as lw, lwsp as lw): one name
             * must extend the other. A different instruction (lwc3 printed as
             * pref on MIPS32, where the opcode was reassigned) is rejected. */
            if (!exact && (form->source != 0 || !xm_spelling_related(view.mnemonic, mnemonic))) continue;
            rank = (exact ? 2 : 0) + (view.count == count || (view.count < count && view.count && view.open[0][1] == '{') ? 1 : 0);
            if (rank <= best) continue;
            best = rank;
            found = true;
            seed = candidate;
            solver.seed_view = view;
        }
    }
    /* Alternate decodable seeds of the same printed shape, for probing units
     * whose flip is invalid at the primary seed. */
    for (attempt = 0; found && attempt < XM_SEEDS * 2 && solver.seed_count < 8; ++attempt) { /* fresh counter */
        uint64_t candidate = form->value | (xm_rand(&state) & union_units);
        if (candidate == seed || (candidate & form->mask) != form->value) continue;
        if (!xm_render(decoder, candidate, form->size, &view) || !xm_same_shape(&view, &solver.seed_view)) continue;
        solver.seeds[solver.seed_count++] = candidate;
    }
    if (!found) return 0;
    /* Units valid only together (tied fields) are merged before probing. */
    {
        unsigned invalid[XM_MAX_UNITS], invalid_count = 0, i, j, kept = 0;
        for (u = 0; u < solver.unit_count; ++u) {
            unsigned alternate;
            bool alone = xm_valid_like(&solver, seed ^ solver.units[u], &view);
            /* Invalid only at this seed (rs = 30, rt = 28: flipping bit 1 makes
             * rs = rt, another instruction) is not a tied field. */
            for (alternate = 0; !alone && alternate < solver.seed_count; ++alternate) alone = xm_valid_like(&solver, solver.seeds[alternate] ^ solver.units[u], &view);
            if (!alone) invalid[invalid_count++] = u;
        }
        if (invalid_count >= 2 && invalid_count <= 24) {
            for (i = 0; i < invalid_count; ++i) {
                if (!solver.units[invalid[i]]) continue;
                for (j = i + 1; j < invalid_count; ++j) {
                    uint64_t other = solver.units[invalid[j]];
                    if (!other) continue;
                    unsigned alternate;
                    bool together = xm_valid_like(&solver, seed ^ solver.units[invalid[i]] ^ other, &view);
                    /* A pair may be invalid only at this seed (rs = rt = 0 is another instruction). */
                    for (alternate = 0; !together && alternate < solver.seed_count; ++alternate)
                        together = !xm_valid_like(&solver, solver.seeds[alternate] ^ solver.units[invalid[i]], &view) &&
                                   !xm_valid_like(&solver, solver.seeds[alternate] ^ other, &view) &&
                                   xm_valid_like(&solver, solver.seeds[alternate] ^ solver.units[invalid[i]] ^ other, &view);
                    if (together) {
                        solver.units[invalid[i]] |= other;
                        solver.units[invalid[j]] = 0;
                        break;
                    }
                }
            }
            for (u = 0; u < solver.unit_count; ++u)
                if (solver.units[u]) solver.units[kept++] = solver.units[u];
            solver.unit_count = kept;
        }
    }
    /* Probe: which printed atoms does each unit change, and by how much? */
    /* Neighbouring seeds (one unit flipped) let a unit be probed where the
     * primary seed sits on a special value (for example rs = rt = 0). */
    for (u = 0; u < solver.unit_count && solver.seed_count < sizeof(solver.seeds) / sizeof(solver.seeds[0]); ++u)
        if (xm_valid_like(&solver, seed ^ solver.units[u], &view)) solver.seeds[solver.seed_count++] = seed ^ solver.units[u];
    for (u = 0; u < solver.unit_count; ++u) {
        /* Probe at the primary seed; a unit that is invalid there, or that
         * changes nothing visible there (a list start register while the list
         * is empty), is probed at alternate and neighbouring seeds as well. */
        unsigned alternate, limit = solver.seed_count < 4u ? solver.seed_count : 4u;
        /* Union over a few seeds: a unit can be invisible at one seed for one
         * atom (a list starting at $0 ignores its count field). */
        for (alternate = 0; alternate <= solver.seed_count && (alternate <= limit || !solver.influence[u]); ++alternate) {
            xm_view reference_view;
            uint64_t base = alternate ? solver.seeds[alternate - 1] : seed;
            if (alternate) {
                if (!xm_valid_like(&solver, base, &reference_view)) continue;
            } else {
                reference_view = solver.seed_view;
            }
            if (!xm_valid_like(&solver, base ^ solver.units[u], &view)) continue;
            for (op = 0; op < view.count; ++op)
                for (atom = 0; atom < view.atoms[op]; ++atom) {
                    const xm_atom *now = &view.atom[op][atom], *before = &reference_view.atom[op][atom];
                    unsigned slot = op * XM_MAX_ATOMS + atom;
                    uint64_t a, b;
                    if (now->numeric == before->numeric && now->value == before->value && !strcmp(now->text, before->text)) continue;
                    if ((solver.influence[u] >> slot) & 1u) continue; /* first measurement wins */
                    solver.influence[u] |= UINT32_C(1) << slot;
                    if (xm_slot_number(now, before, &a) && xm_slot_number(before, before, &b)) {
                        /* Normalized: value with the unit set minus value with it clear. */
                        uint64_t delta = a - b;
                        solver.delta[u][slot] = (base & solver.units[u]) == solver.units[u] ? UINT64_C(0) - delta : delta;
                    } else {
                        solver.nonaffine[u] |= UINT32_C(1) << slot;
                        solver.polymorphic = true;
                    }
                }
        }
    }
    solver.seed = seed;
    *out = solver;
    return 1;
}

typedef struct xm_cache_entry {
    uint32_t key;
    int status;
    xm_solver solver;
} xm_cache_entry;

typedef struct xm_cache {
    cdisasm_cpu_id processor;
    uint32_t mode, revision, variant;
    bool big;
    uint64_t family_add, family_remove;
    size_t capacity, used;
    xm_cache_entry **slots;
} xm_cache;

static void xm_cache_clear(xm_cache *cache)
{
    size_t i;
    for (i = 0; i < cache->capacity; ++i) xx_mem_free(cache->slots[i]);
    xx_mem_free(cache->slots);
    cache->slots = NULL;
    cache->capacity = cache->used = 0;
}

void xc_mips_release(xc_context *ctx)
{
    xm_cache *cache = (xm_cache *)ctx->mips_cache;
    if (!cache) return;
    xm_cache_clear(cache);
    xx_mem_free(cache);
    ctx->mips_cache = NULL;
}

/* Returns the prepared solver (decoder updated), or NULL if the form has no
 * usable seed. Memory exhaustion falls back to an uncached local result. */
static const xm_solver *xm_prepared(xc_context *ctx, const xm_decoder *decoder, const xc_mips_form *form, uint32_t form_key, const char *mnemonic, size_t count,
                                    xm_solver *scratch)
{
    xm_cache *cache = (xm_cache *)ctx->mips_cache;
    uint32_t key = form_key * 16u + (uint32_t)(count < 15 ? count : 15);
    size_t index;
    if (!cache) {
        cache = (xm_cache *)xx_mem_alloc(sizeof(*cache));
        if (cache) {
            memset(cache, 0, sizeof(*cache));
            ctx->mips_cache = cache;
        }
    }
    if (cache && (cache->processor != ctx->processor || cache->mode != ctx->mode || cache->revision != ctx->revision || cache->variant != ctx->variant ||
                  cache->big != ctx->big_endian || cache->family_add != ctx->mips_family_add || cache->family_remove != ctx->mips_family_remove)) {
        xm_cache_clear(cache);
        cache->processor = ctx->processor;
        cache->mode = ctx->mode;
        cache->revision = ctx->revision;
        cache->variant = ctx->variant;
        cache->big = ctx->big_endian;
        cache->family_add = ctx->mips_family_add;
        cache->family_remove = ctx->mips_family_remove;
    }
    if (cache && cache->used * 4 >= cache->capacity * 3) {
        size_t capacity = cache->capacity ? cache->capacity * 2 : 256, i;
        xm_cache_entry **slots = (xm_cache_entry **)xx_mem_alloc(capacity * sizeof(*slots));
        if (slots) {
            memset(slots, 0, capacity * sizeof(*slots));
            for (i = 0; i < cache->capacity; ++i)
                if (cache->slots[i]) {
                    size_t j = (cache->slots[i]->key * 2654435761u) & (capacity - 1);
                    while (slots[j]) j = (j + 1) & (capacity - 1);
                    slots[j] = cache->slots[i];
                }
            xx_mem_free(cache->slots);
            cache->slots = slots;
            cache->capacity = capacity;
        }
    }
    if (cache && cache->capacity) {
        index = (key * 2654435761u) & (cache->capacity - 1);
        while (cache->slots[index]) {
            if (cache->slots[index]->key == key) {
                xm_cache_entry *entry = cache->slots[index];
                if (!entry->status) return NULL;
                entry->solver.decoder = decoder;
                return &entry->solver;
            }
            index = (index + 1) & (cache->capacity - 1);
        }
        if (cache->used * 4 < cache->capacity * 3) {
            xm_cache_entry *entry = (xm_cache_entry *)xx_mem_alloc(sizeof(*entry));
            if (entry) {
                memset(entry, 0, sizeof(*entry));
                entry->key = key;
                entry->status = xm_prepare(decoder, form, mnemonic, count, &entry->solver, NULL);
                cache->slots[index] = entry;
                cache->used++;
                if (!entry->status) return NULL;
                entry->solver.decoder = decoder;
                return &entry->solver;
            }
        }
    }
    return xm_prepare(decoder, form, mnemonic, count, scratch, NULL) ? scratch : NULL;
}

/* Returns 1 with *out on success, 0 when this form cannot express the
 * operands, -1 when the source operands do not have the form's shape. */
static int xm_solve_prepared(xc_context *ctx, const xm_solver *prepared, char **operands, size_t count, uint64_t *out, uint32_t *flags, xxasm_error *eval_error);

/* A non-register-list atom keeps its spelling frame ($ / $f / $ac / vfNxy);
 * a list keeps its length. */
static bool xm_frame_compatible(const xm_atom *atom, const xm_target *target)
{
    const char *a, *b;
    size_t commas_a = 0, commas_b = 0;
    if (target->numeric || atom->numeric) return target->numeric == atom->numeric;
    for (a = atom->text; *a; ++a) commas_a += *a == ',';
    for (b = target->text; *b; ++b) commas_b += *b == ',';
    if (commas_a || commas_b) return commas_a == commas_b;
    if (!strcmp(atom->text, target->text)) return true;
    return atom->has_number && target->has_number && atom->prefix == target->prefix && xm_same_frame(atom->text, target->text, atom->prefix);
}

/* Shape-directed reseeding for polymorphic forms (MT mttr/mftr register file
 * chosen by u/sel, R5900 VU field suffixes, MIPS16 save/restore lists): find
 * decodable words printed in the source's spelling frames and solve from
 * there. Only reached after the primary solve failed. */
static int xm_reseed(xc_context *ctx, const xm_solver *prepared, const char *mnemonic, char **operands, size_t count, uint64_t *out, uint32_t *flags)
{
    /* Candidates ranked by how many operands already print as requested:
     * selector fields (sel, u, list counts) then hold the source's values. */
    enum {
        KEEP = 4
    };
    uint64_t state = prepared->seed ^ UINT64_C(0xd1b54a32d192ed03), free_bits, best[KEEP];
    int best_score[KEEP];
    unsigned attempt, kept = 0, op, atom, i, list_units[XM_MAX_UNITS], list_count = 0, list_limit = 0;
    const xc_mips_form *form = prepared->form;
    /* A register-list selector can be rare (MIPS16 SAVE/RESTORE has two
     * coupled lists). Exhaust the small, decoder-derived selector domain
     * before random reseeding so every list combination is considered. */
    for (i = 0; i < prepared->unit_count; ++i) {
        bool changes_list = false;
        for (op = 0; op < prepared->seed_view.count; ++op)
            for (atom = 0; atom < prepared->seed_view.atoms[op]; ++atom)
                if (prepared->seed_view.open[op][atom] == '{' &&
                    ((prepared->influence[i] >> (op * XM_MAX_ATOMS + atom)) & 1u)) changes_list = true;
        if (changes_list) list_units[list_count++] = i;
    }
    if (list_count && list_count <= XM_ENUMERATION_BITS) list_limit = 1u << list_count;
    free_bits = ~form->mask & (form->size >= 8 ? ~UINT64_C(0) : ((UINT64_C(1) << (8u * form->size)) - 1u));
    for (attempt = 0; attempt < list_limit + 1024u; ++attempt) {
        uint64_t candidate;
        if (attempt < list_limit) {
            candidate = prepared->seed;
            for (i = 0; i < list_count; ++i)
                if ((attempt >> i) & 1u) candidate ^= prepared->units[list_units[i]];
        } else candidate = form->value | (xm_rand(&state) & free_bits);
        xm_view view;
        xm_target targets[XM_MAX_SLOTS];
        bool compatible = true;
        int score = 0;
        if (!xm_render(prepared->decoder, candidate, form->size, &view) || strcmp(view.mnemonic, prepared->seed_view.mnemonic)) continue;
        if (count > view.count && !(view.count && view.open[0][1] == '{')) continue;
        if (xm_build_targets(ctx, &view, operands, count, targets, NULL) < 0) continue;
        for (op = 0; op < view.count && compatible; ++op)
            for (atom = 0; atom < view.atoms[op] && compatible; ++atom) {
                const xm_target *target = &targets[op * XM_MAX_ATOMS + atom];
                compatible = xm_frame_compatible(&view.atom[op][atom], target);
                score += xm_atom_matches(&view.atom[op][atom], target) ? (target->numeric ? 2 : 1) : 0;
            }
        if (!compatible) continue;
        if (xm_view_matches(&view, targets)) {
            *out = candidate;
            *flags = view.flags;
            return 1;
        }
        for (i = 0; i < kept && best[i] != candidate; ++i) {
        }
        if (i < kept) continue;
        if (kept < KEEP) {
            best[kept] = candidate;
            best_score[kept++] = score;
        } else {
            unsigned worst = 0;
            for (i = 1; i < KEEP; ++i)
                if (best_score[i] < best_score[worst]) worst = i;
            if (score <= best_score[worst]) continue;
            best[worst] = candidate;
            best_score[worst] = score;
        }
    }
    while (kept) {
        unsigned top = 0;
        xm_solver *alternate;
        int result;
        for (i = 1; i < kept; ++i)
            if (best_score[i] > best_score[top]) top = i;
        alternate = (xm_solver *)xx_mem_alloc(sizeof(*alternate));
        if (!alternate) return 0;
        result = xm_prepare(prepared->decoder, form, mnemonic, count, alternate, &best[top]) ? xm_solve_prepared(ctx, alternate, operands, count, out, flags, NULL) : 0;
        xx_mem_free(alternate);
        if (result > 0) return 1;
        best[top] = best[--kept];
        best_score[top] = best_score[kept];
    }
    return 0;
}

static int xm_try_form(xc_context *ctx, const xm_decoder *decoder, const xc_mips_form *form, uint32_t form_key, const char *mnemonic, char **operands, size_t count,
                       uint64_t *out, uint32_t *flags, xm_view *hint, xxasm_error *eval_error)
{
    xm_solver scratch;
    const xm_solver *prepared = xm_prepared(ctx, decoder, form, form_key, mnemonic, count, &scratch);
    unsigned op;
    char *tied[XM_MAX_OPERANDS + 1];
    int result;
    if (!prepared) return 0;
    if (hint && !hint->mnemonic[0]) *hint = prepared->seed_view;
    if (count == prepared->seed_view.count + 1u && count >= 3u && prepared->seed_view.count >= 2u && form->size == 2u &&
        form->encoding != CDISASM_MIPS_ENCODING_STANDARD) {
        /* GNU three-operand syntax for a 16-bit two-operand form with a tied
         * destination (microMIPS and16/or16, nanoMIPS compact forms). Only
         * 16-bit forms: rdhwr $4,$4,5 must not become rdhwr $4,5. */
        char first[XM_TEXT], second[XM_TEXT];
        xm_copy(first, sizeof(first), operands[0], strlen(operands[0]));
        xm_copy(second, sizeof(second), operands[1], strlen(operands[1]));
        xm_normalize_text(first, ctx->mode, ctx->variant);
        xm_normalize_text(second, ctx->mode, ctx->variant);
        if (strcmp(first, second)) return -1;
        tied[0] = operands[0];
        for (op = 2; op < count; ++op) tied[op - 1] = operands[op];
        operands = tied;
        count -= 1u;
    }
    result = xm_solve_prepared(ctx, prepared, operands, count, out, flags, eval_error);
    /* A selector may add an operand (RDHWR's optional select), so the
     * primary seed can have the wrong count even without a nonaffine atom. */
    if ((result == 0 && prepared->polymorphic) || (result < 0 && count != prepared->seed_view.count))
        result = xm_reseed(ctx, prepared, mnemonic, operands, count, out, flags);
    return result;
}

static int xm_solve_prepared(xc_context *ctx, const xm_solver *prepared, char **operands, size_t count, uint64_t *out, uint32_t *flags, xxasm_error *eval_error)
{
    xm_target targets[XM_MAX_SLOTS];
    uint64_t word, fixed = 0;
    unsigned op, atom;
    xm_view view;
    if (ctx->mips_optional_operands && count >= prepared->seed_view.count) return -1; /* tried in the first pass */
    if (count > prepared->seed_view.count && !(prepared->seed_view.count && prepared->seed_view.open[0][1] == '{')) return -1;
    if (xm_build_targets(ctx, &prepared->seed_view, operands, count, targets, eval_error) < 0) return -1;
#define solver (*prepared)
    {
        /* Solve atoms in printed order. If atom k fails, retry from the seed
         * with atoms k-1 and k solved together (fields shared by two printed
         * operands, such as the microMIPS movep register-pair code). */
        unsigned order_op[XM_MAX_SLOTS], order_atom[XM_MAX_SLOTS], slots = 0, i, retry, joint_at = XM_MAX_SLOTS;
        for (op = 0; op < solver.seed_view.count; ++op)
            for (atom = 0; atom < solver.seed_view.atoms[op]; ++atom) {
                order_op[slots] = op;
                order_atom[slots++] = atom;
            }
        for (retry = 0; retry < 3; ++retry) {
            unsigned failed = XM_MAX_SLOTS;
            word = prepared->seed;
            fixed = 0;
            for (i = 0; i < slots; ++i) {
                const xm_target *target = &targets[order_op[i] * XM_MAX_ATOMS + order_atom[i]];
                if (i == joint_at && i + 1 < slots && xm_solve_joint(&solver, &word, order_op[i], order_atom[i], order_op[i + 1], order_atom[i + 1], targets, &fixed)) {
                    ++i;
                    continue;
                }
                if (xm_solve_slot(&solver, &word, order_op[i], order_atom[i], target, &fixed)) continue;
                if (i + 1 < slots && xm_solve_joint(&solver, &word, order_op[i], order_atom[i], order_op[i + 1], order_atom[i + 1], targets, &fixed)) {
                    ++i;
                    continue;
                }
                failed = i;
                break;
            }
            if (failed == XM_MAX_SLOTS) break;
            if (failed == 0 || failed - 1 == joint_at) return 0;
            joint_at = failed - 1;
        }
        if (retry == 3) return 0;
    }
    if (!xm_valid_like(&solver, word, &view) || !xm_view_matches(&view, targets)) return 0;
    *out = word;
    *flags = view.flags;
    return 1;
#undef solver
}

static int xm_compare_name(const char *name, uint32_t index)
{
    return strcmp(name, xc_mips_names[index]);
}

static void xm_form_range(const char *name, size_t *first, size_t *last)
{
    size_t low = 0, high = XC_MIPS_FORM_COUNT;
    while (low < high) {
        size_t mid = (low + high) / 2;
        if (xm_compare_name(name, xc_mips_forms[mid].mnemonic) > 0) low = mid + 1;
        else high = mid;
    }
    *first = low;
    while (low < XC_MIPS_FORM_COUNT && !xm_compare_name(name, xc_mips_forms[low].mnemonic)) ++low;
    *last = low;
}

static int xm_emit_word(xc_context *ctx, uint64_t word, unsigned size, uint32_t flags)
{
    uint8_t bytes[8];
    unsigned i;
    if (ctx->size + size > sizeof(ctx->bytes)) return xc_error(ctx, "MIPS instruction sequence too long");
    if (ctx->final) {
        unsigned align = ctx->variant == CDISASM_MIPS_ENCODING_STANDARD ? 4u : 2u;
        uint64_t pc = ctx->pc + ctx->size;
        if (pc & (align - 1u)) return xc_error(ctx, "MIPS instruction address is misaligned");
        if ((ctx->mips_last_flags & CDISASM_MIPS_INSTRUCTION_FLAG_DELAY_SLOT) &&
            (flags & (CDISASM_MIPS_INSTRUCTION_FLAG_DELAY_SLOT | CDISASM_MIPS_INSTRUCTION_FLAG_COMPACT_BRANCH)))
            return xc_error(ctx, "branch or jump in a delay slot");
    }
    xm_serialize(word, size, ctx->variant, ctx->big_endian, bytes);
    for (i = 0; i < size; ++i) ctx->bytes[ctx->size++] = bytes[i];
    ctx->mips_last_flags = flags;
    return 1;
}

/* Assembles one machine instruction at ctx->pc + ctx->size. */
static int xm_instruction_limited(xc_context *ctx, const char *mnemonic, char **operands, size_t count, size_t minimum_size, size_t maximum_size);

static int xm_instruction(xc_context *ctx, const char *mnemonic, char **operands, size_t count, size_t minimum_size)
{
    return xm_instruction_limited(ctx, mnemonic, operands, count, minimum_size, 8);
}

static int xm_instruction_limited(xc_context *ctx, const char *mnemonic, char **operands, size_t count, size_t minimum_size, size_t maximum_size)
{
    xm_decoder decoder;
    size_t first, last, index;
    bool any = false, shaped = false, longest = ctx->encoding == XXASM_ENCODING_LONGEST, release6, commutative;
    xm_view hint;
    xxasm_error eval_error = {0};
    char name[32];
    if (!mnemonic[0] || strlen(mnemonic) >= sizeof(name)) return xc_error(ctx, "invalid MIPS mnemonic");
    snprintf(name, sizeof(name), "%s", mnemonic);
    xm_lower(name);
    if (!xm_decoder_init(ctx, &decoder)) return 0;
    decoder.pc = ctx->pc + ctx->size;
    xm_form_range(name, &first, &last);
    memset(&hint, 0, sizeof(hint));
    commutative = !strcmp(name, "and") || !strcmp(name, "or") || !strcmp(name, "xor") || !strcmp(name, "nor") || !strcmp(name, "addu") || !strcmp(name, "daddu") ||
                  !strcmp(name, "add") || !strcmp(name, "dadd") || !strcmp(name, "mul") || !strcmp(name, "muh") || !strcmp(name, "mulu") || !strcmp(name, "muhu");
    {
        cdisasm_mips_revision revision = ctx->revision ? ctx->revision : cdisasm_mips_cpu_revision(ctx->processor);
        release6 = revision == CDISASM_MIPS_REVISION_32R6 || revision == CDISASM_MIPS_REVISION_64R6;
    }
    /* Shortest policy: ascending size (the catalog order); longest: descending.
     * Layout is grow-only: forms shorter than the previous pass are skipped. */
    for (index = 0; index < 6 * (last - first); ++index) {
        /* On Release 6: R6-specific records first (cdisasm still decodes some
         * superseded encodings, such as microMIPS clz), then neutral records,
         * then records LLVM marks pre-R6 (cdisasm keeps some, such as
         * microMIPS64 lwu, MD00594 p308). cdisasm verifies every candidate. */
        size_t position = index % (last - first);
        unsigned round = (unsigned)(index / (last - first)) % 3u;
        const xc_mips_form *form = &xc_mips_forms[longest ? last - 1 - position : first + position];
        unsigned form_round = !release6 ? 1u : (form->flags & XC_MIPS_FORM_R6) ? 0u : (form->flags & XC_MIPS_FORM_PRE_R6) ? 2u : 1u;
        uint64_t word;
        uint32_t flags;
        int result;
        if (round != form_round) continue;
        /* Second sweep (index >= 3 rounds): forms printing more trailing numeric operands. */
        ctx->mips_optional_operands = index >= 3 * (last - first);
        if (form->encoding != ctx->variant || form->size < minimum_size || form->size > maximum_size) continue;
        if ((form->flags & XC_MIPS_FORM_R6) && !release6) continue;
        any = true;
        result = xm_try_form(ctx, &decoder, form, (uint32_t)(form - xc_mips_forms) * 32u, name, operands, count, &word, &flags, &hint, &eval_error);
        if (result <= 0 && count == 3 && commutative) {
            /* Commutative three-register operations: the same form may print
             * its source registers in the other order (nanoMIPS and[16]). */
            char *swapped[3];
            int other;
            swapped[0] = operands[0];
            swapped[1] = operands[2];
            swapped[2] = operands[1];
            other = xm_try_form(ctx, &decoder, form, (uint32_t)(form - xc_mips_forms) * 32u, name, swapped, count, &word, &flags, &hint, &eval_error);
            if (other >= 0 || result < 0) result = other;
        }
        ctx->mips_optional_operands = false;
        if (result >= 0) shaped = true;
        if (result > 0) return xm_emit_word(ctx, word, form->size, flags);
    }
    ctx->mips_optional_operands = false;
    if (first == last && ctx->variant == CDISASM_MIPS_ENCODING_STANDARD) {
        /* R5900 VU macro-mode instructions spell the COP2 dest field (bits
         * 24..21 = x, y, z, w) in the mnemonic: vabs.xyw. The catalog holds
         * the spellings its sources saw; derive the others from any form of
         * the same base whose dest bits are fixed. */
        static const uint64_t dest_bits = UINT64_C(0xf) << 21;
        const char *dot = strchr(name, '.'), *p;
        unsigned dest = 0, last_lane = 0;
        bool ok = name[0] == 'v' && dot && !strchr(dot + 1, '.');
        for (p = dot ? dot + 1 : ""; ok && *p; ++p) {
            const char *lane = strchr("xyzw", *p);
            unsigned position = lane && *p ? (unsigned)(lane - "xyzw") + 1u : 0u;
            ok = position > last_lane;
            last_lane = position;
            if (ok) dest |= 8u >> (position - 1u);
        }
        if (ok) {
            size_t base_length = (size_t)(dot - name) + 1, low = 0, high = XC_MIPS_FORM_COUNT, i, k, derived_count = 0;
            xc_mips_form derived[8];
            uint32_t derived_key[8];
            while (low < high) {
                size_t mid = (low + high) / 2;
                if (strncmp(xc_mips_names[xc_mips_forms[mid].mnemonic], name, base_length) < 0) low = mid + 1;
                else high = mid;
            }
            for (i = low; i < XC_MIPS_FORM_COUNT && !strncmp(xc_mips_names[xc_mips_forms[i].mnemonic], name, base_length) && derived_count < 8; ++i) {
                const xc_mips_form *form = &xc_mips_forms[i];
                if (form->encoding != CDISASM_MIPS_ENCODING_STANDARD || form->size != 4 || (form->mask & dest_bits) != dest_bits) continue;
                if (strchr(xc_mips_names[form->mnemonic] + base_length, '.')) continue;
                for (k = 0; k < derived_count && !(derived[k].mask == form->mask && (derived[k].value & ~dest_bits) == (form->value & ~dest_bits)); ++k) {
                }
                if (k < derived_count) continue;
                derived[derived_count] = *form;
                derived[derived_count].value = (form->value & ~dest_bits) | ((uint64_t)dest << 21);
                derived[derived_count].seed = 0;
                derived[derived_count].unit_count = 0;
                derived_key[derived_count++] = (uint32_t)i * 32u + 1u + dest;
            }
            for (k = 0; k < derived_count; ++k) {
                uint64_t word;
                uint32_t flags;
                int result;
                any = true;
                result = xm_try_form(ctx, &decoder, &derived[k], derived_key[k], name, operands, count, &word, &flags, &hint, &eval_error);
                if (result >= 0) shaped = true;
                if (result > 0) return xm_emit_word(ctx, word, 4, flags);
            }
        }
    }
    if (!any) return -1;
    if (!shaped && eval_error.message[0]) {
        if (ctx->error && !ctx->error->message[0]) *ctx->error = eval_error;
        return 0;
    }
    if (hint.mnemonic[0]) {
        char example[160] = {0};
        unsigned op, atom;
        size_t used = (size_t)snprintf(example, sizeof(example), "%s", hint.mnemonic);
        for (op = 0; op < hint.count && used < sizeof(example); ++op)
            for (atom = 0; atom < hint.atoms[op] && used < sizeof(example); ++atom) {
                if (atom && hint.open[op][atom] == XM_SUFFIX) used += (size_t)snprintf(example + used, sizeof(example) - used, "%s", hint.atom[op][atom].text);
                else if (atom)
                    used +=
                        (size_t)snprintf(example + used, sizeof(example) - used, "%c%s%c", hint.open[op][atom], hint.atom[op][atom].text, xm_close(hint.open[op][atom]));
                else used += (size_t)snprintf(example + used, sizeof(example) - used, "%s%s", op ? ", " : " ", hint.atom[op][atom].text);
            }
        return xc_error(ctx, "%s: %s (operand form like: %s)", mnemonic, shaped ? "operands are out of range or not encodable" : "unsupported operand syntax", example);
    }
    return xc_error(ctx, "%s is not available for this MIPS processor, revision or encoding", mnemonic);
}

/* ---- pseudo-instructions ---------------------------------------------- */

static int xm_text(xc_context *ctx, const char *mnemonic, const char *a, const char *b, const char *c)
{
    char storage[3][XM_TEXT * 3];
    char *operands[3];
    size_t count = 0;
    const char *items[3];
    int result;
    items[0] = a;
    items[1] = b;
    items[2] = c;
    for (count = 0; count < 3 && items[count]; ++count) {
        snprintf(storage[count], sizeof(storage[count]), "%s", items[count]);
        operands[count] = storage[count];
    }
    result = xm_instruction(ctx, mnemonic, operands, count, 0);
    if (result < 0) return xc_error(ctx, "%s is not available for this MIPS processor, revision or encoding", mnemonic);
    return result;
}

static bool xm_is(const char *a, const char *b)
{
    return xc_equal(a, b) != 0;
}

static int xm_eval(xc_context *ctx, const char *text, uint64_t *value, bool *unresolved)
{
    bool saved = ctx->unresolved;
    int ok;
    ctx->unresolved = false;
    ok = xc_eval(ctx, text, value);
    *unresolved = ctx->unresolved;
    ctx->unresolved = saved || ctx->unresolved;
    return ok;
}

static bool xm_fits_s16(uint64_t value)
{
    return value + UINT64_C(0x8000) < UINT64_C(0x10000);
}

/* Loads a constant. Sign-extended 32-bit values use the GNU/LLVM choices:
 * addiu (simm16), ori (uimm16), lui (low half zero) or lui+ori. 64-bit
 * values that are not sign-extended 32-bit values require dli. */
static int xm_load_immediate(xc_context *ctx, const char *reg, uint64_t value, bool unresolved, bool wide, size_t minimum_size)
{
    char a[32], b[32];
    bool fits32 = value + UINT64_C(0x80000000) < UINT64_C(0x100000000);
    if (ctx->variant == CDISASM_MIPS_ENCODING_MIPS16 && !unresolved && fits32) {
        /* MIPS16 li takes 0..0xffff; GNU loads small negatives as li + neg. */
        uint32_t low = (uint32_t)value;
        if (low > 0xffffu && (uint32_t)(0u - low) <= 0xffffu) {
            snprintf(a, sizeof(a), "%u", (unsigned)(0u - low));
            if (!xm_text(ctx, "li", reg, a, NULL)) return 0;
            return xm_text(ctx, "neg", reg, reg, NULL);
        }
    }
    if (!wide || fits32) {
        uint32_t low = (uint32_t)value;
        if (ctx->final && !unresolved && !fits32 && !(ctx->mode == 32 && value <= UINT32_MAX)) return xc_error(ctx, "li value does not fit 32 bits; use dli");
        if (!unresolved && minimum_size <= 4) {
            if (xm_fits_s16(fits32 ? value : (uint64_t)(int64_t)(int32_t)low)) {
                snprintf(a, sizeof(a), "%lld", (long long)(int64_t)(int32_t)low);
                return xm_text(ctx, "addiu", reg, "$0", a);
            }
            if (low <= 0xffffu) {
                snprintf(a, sizeof(a), "0x%x", (unsigned)low);
                return xm_text(ctx, "ori", reg, "$0", a);
            }
            if (!(low & 0xffffu)) {
                snprintf(a, sizeof(a), "0x%x", (unsigned)(low >> 16));
                return xm_text(ctx, "lui", reg, a, NULL);
            }
        }
        snprintf(a, sizeof(a), "0x%x", (unsigned)(low >> 16));
        snprintf(b, sizeof(b), "0x%x", (unsigned)(low & 0xffffu));
        if (!xm_text(ctx, "lui", reg, a, NULL)) return 0;
        return xm_text(ctx, "ori", reg, reg, b);
    }
    /* Full 64-bit: lui/ori/dsll/ori/dsll/ori. */
    snprintf(a, sizeof(a), "0x%x", (unsigned)((value >> 48) & 0xffffu));
    if (!xm_text(ctx, "lui", reg, a, NULL)) return 0;
    snprintf(a, sizeof(a), "0x%x", (unsigned)((value >> 32) & 0xffffu));
    if (!xm_text(ctx, "ori", reg, reg, a) || !xm_text(ctx, "dsll", reg, reg, "16")) return 0;
    snprintf(a, sizeof(a), "0x%x", (unsigned)((value >> 16) & 0xffffu));
    if (!xm_text(ctx, "ori", reg, reg, a) || !xm_text(ctx, "dsll", reg, reg, "16")) return 0;
    snprintf(a, sizeof(a), "0x%x", (unsigned)(value & 0xffffu));
    return xm_text(ctx, "ori", reg, reg, a);
}

static int xm_pseudo(xc_context *ctx, const char *name, char **operands, size_t count, size_t minimum_size)
{
    char a[XM_TEXT * 2];
    if ((xm_is(name, "nop") || xm_is(name, "ssnop") || xm_is(name, "ehb")) && count == 0) {
        static const uint64_t standard[3] = {0x00000000u, 0x00000040u, 0x000000c0u};
        unsigned which = xm_is(name, "nop") ? 0 : xm_is(name, "ssnop") ? 1 : 2;
        if (ctx->variant == CDISASM_MIPS_ENCODING_STANDARD) return xm_emit_word(ctx, standard[which], 4, 0);
        if (ctx->variant == CDISASM_MIPS_ENCODING_MICROMIPS) {
            static const uint64_t micro[3] = {0x00000000u, 0x00000800u, 0x00001800u};
            if (which == 0 && ctx->encoding != XXASM_ENCODING_LONGEST && minimum_size <= 2) return xm_emit_word(ctx, 0x0c00u, 2, 0);
            return xm_emit_word(ctx, micro[which], 4, 0);
        }
        if (ctx->variant == CDISASM_MIPS_ENCODING_MIPS16 && which == 0) return xm_emit_word(ctx, 0x6500u, 2, 0);
        if (ctx->variant == CDISASM_MIPS_ENCODING_NANOMIPS && which == 0) {
            if (ctx->encoding != XXASM_ENCODING_LONGEST && minimum_size <= 2) return xm_emit_word(ctx, 0x9008u, 2, 0);
            return xm_emit_word(ctx, 0x8000c000u, 4, 0);
        }
        return -1;
    }
    if (xm_is(name, "move") && count == 2) return xm_text(ctx, "or", operands[0], operands[1], "$0"); /* GNU and LLVM */
    if ((xm_is(name, "li") || xm_is(name, "dli")) && count == 2) {
        uint64_t value;
        bool unresolved;
        if (!xm_eval(ctx, operands[1], &value, &unresolved)) return 0;
        if (xm_is(name, "dli") && ctx->mode != 64) return xc_error(ctx, "dli requires a 64-bit MIPS processor");
        return xm_load_immediate(ctx, operands[0], value, unresolved, xm_is(name, "dli"), minimum_size);
    }
    if ((xm_is(name, "la") || xm_is(name, "dla")) && count == 2) {
        uint64_t value;
        bool unresolved;
        if (!xm_eval(ctx, operands[1], &value, &unresolved)) return 0;
        if (xm_is(name, "dla")) {
            /* No relocations: a 64-bit address loads exactly like dli. */
            if (ctx->mode != 64) return xc_error(ctx, "dla requires a 64-bit MIPS processor");
            return xm_load_immediate(ctx, operands[0], value, unresolved, true, minimum_size);
        }
        /* No relocations: an address loads exactly like a constant (as llvm-mc
         * does for constant addresses); %hi/%lo remain available explicitly. */
        if (ctx->final && !unresolved && value + UINT64_C(0x80000000) >= UINT64_C(0x100000000) && !(ctx->mode == 32 && value <= UINT32_MAX))
            return xc_error(ctx, "la address does not fit 32 bits; use dla");
        return xm_load_immediate(ctx, operands[0], value, unresolved, false, minimum_size);
    }
    if (xm_is(name, "b") && count == 1) {
        if (ctx->variant == CDISASM_MIPS_ENCODING_NANOMIPS) return xm_text(ctx, "bc", operands[0], NULL, NULL);
        return xm_text(ctx, "beq", "$0", "$0", operands[0]);
    }
    if (xm_is(name, "bal") && count == 1) {
        if (ctx->variant == CDISASM_MIPS_ENCODING_NANOMIPS) return xm_text(ctx, "balc", operands[0], NULL, NULL);
        return xm_text(ctx, "bgezal", "$0", operands[0], NULL);
    }
    if ((xm_is(name, "beqz") || xm_is(name, "bnez")) && count == 2) return xm_text(ctx, xm_is(name, "beqz") ? "beq" : "bne", operands[0], "$0", operands[1]);
    if ((xm_is(name, "beqzl") || xm_is(name, "bnezl")) && count == 2) return xm_text(ctx, xm_is(name, "beqzl") ? "beql" : "bnel", operands[0], "$0", operands[1]);
    if ((xm_is(name, "neg") || xm_is(name, "negu") || xm_is(name, "dneg") || xm_is(name, "dnegu")) && (count == 1 || count == 2)) {
        const char *sub = xm_is(name, "neg") ? "sub" : xm_is(name, "negu") ? "subu" : xm_is(name, "dneg") ? "dsub" : "dsubu";
        if (ctx->variant == CDISASM_MIPS_ENCODING_MIPS16 && xm_is(name, "neg")) return xm_text(ctx, "neg", operands[0], operands[count - 1], NULL);
        return xm_text(ctx, sub, operands[0], "$0", operands[count - 1]);
    }
    if (xm_is(name, "not") && (count == 1 || count == 2)) return xm_text(ctx, "nor", operands[0], operands[count - 1], "$0");
    /* sll $0, $0, n is printed as nop/ssnop/ehb/pause: encode it directly. */
    if (xm_is(name, "sll") && count == 3 && (xm_is(operands[0], "$0") || xm_is(operands[0], "$zero")) && (xm_is(operands[1], "$0") || xm_is(operands[1], "$zero")) &&
        (ctx->variant == CDISASM_MIPS_ENCODING_STANDARD || ctx->variant == CDISASM_MIPS_ENCODING_MICROMIPS)) {
        uint64_t shift;
        bool unresolved;
        if (!xm_eval(ctx, operands[2], &shift, &unresolved)) return 0;
        if (shift > 31) return xc_error(ctx, "sll shift must be 0..31");
        return xm_emit_word(ctx, shift << (ctx->variant == CDISASM_MIPS_ENCODING_STANDARD ? 6 : 11), 4, 0);
    }
    /* GNU/LLVM spellings that cdisasm prints differently. */
    if ((xm_is(name, "break") || xm_is(name, "sdbbp")) && count == 2) {
        uint64_t high, low;
        bool unresolved;
        if (!xm_eval(ctx, operands[0], &high, &unresolved) || !xm_eval(ctx, operands[1], &low, &unresolved)) return 0;
        if (high > 1023 || low > 1023) return xc_error(ctx, "%s codes must be 0..1023", name);
        snprintf(a, sizeof(a), "0x%llx", (unsigned long long)((high << 10) | low));
        return xm_text(ctx, name, a, NULL, NULL);
    }
    if ((xm_is(name, "div") || xm_is(name, "divu") || xm_is(name, "ddiv") || xm_is(name, "ddivu")) && count == 3 &&
        (xm_is(operands[0], "$0") || xm_is(operands[0], "$zero")))
        return xm_text(ctx, name, operands[1], operands[2], NULL);
    if ((xm_is(name, "jr") || xm_is(name, "jr.hb")) && count == 1) return xm_text(ctx, xm_is(name, "jr") ? "jalr" : "jalr.hb", "$0", operands[0], NULL);
    if ((xm_is(name, "mfc2") || xm_is(name, "mtc2") || xm_is(name, "dmfc2") || xm_is(name, "dmtc2") || xm_is(name, "mfhc2") || xm_is(name, "mthc2")) && count == 3) {
        /* GNU/LLVM rd, sel syntax for the 16-bit implementation field. */
        uint64_t reg, sel;
        bool unresolved;
        const char *text = operands[1][0] == '$' ? operands[1] + 1 : operands[1];
        if (!xm_eval(ctx, text, &reg, &unresolved) || !xm_eval(ctx, operands[2], &sel, &unresolved)) return 0;
        if (reg > 31 || sel > 7) return xc_error(ctx, "%s register must be 0..31 and select 0..7", name);
        snprintf(a, sizeof(a), "0x%llx", (unsigned long long)((reg << 11) | sel));
        return xm_text(ctx, name, operands[0], a, NULL);
    }
    if ((xm_is(name, "beqc") || xm_is(name, "bnec") || xm_is(name, "bovc") || xm_is(name, "bnvc")) && count == 3)
        return xm_text(ctx, name, operands[1], operands[0], operands[2]); /* commutative compare */
    return -1;
}

/* ---- GNU spellings ---------------------------------------------------- */

typedef struct xm_rewrite {
    char mnemonic[32];
    char storage[XM_MAX_OPERANDS][XM_TEXT * 2];
    char *operands[XM_MAX_OPERANDS];
    size_t count;
} xm_rewrite;

static void xm_rewrite_add(xm_rewrite *out, const char *text)
{
    if (out->count < XM_MAX_OPERANDS) {
        xm_copy(out->storage[out->count], sizeof(out->storage[0]), text, strlen(text));
        out->operands[out->count] = out->storage[out->count];
        ++out->count;
    }
}

/* GNU CP0 register names (MIPS32 PRA and MT ASE): register, select. */
static int xm_cp0_name(const char *name, unsigned *reg, unsigned *sel)
{
    static const struct {
        const char *name;
        unsigned char reg, sel;
    } names[] = {{"index", 0, 0},       {"mvpcontrol", 0, 1}, {"mvpconf0", 0, 2},  {"mvpconf1", 0, 3},    {"random", 1, 0},       {"vpecontrol", 1, 1},
                 {"vpeconf0", 1, 2},    {"vpeconf1", 1, 3},   {"yqmask", 1, 4},    {"vpeschedule", 1, 5}, {"vpeschefback", 1, 6}, {"entrylo0", 2, 0},
                 {"tcstatus", 2, 1},    {"tcbind", 2, 2},     {"tcrestart", 2, 3}, {"tchalt", 2, 4},      {"tccontext", 2, 5},    {"tcschedule", 2, 6},
                 {"tcschefback", 2, 7}, {"entrylo1", 3, 0},   {"context", 4, 0},   {"userlocal", 4, 2},   {"pagemask", 5, 0},     {"pagegrain", 5, 1},
                 {"wired", 6, 0},       {"hwrena", 7, 0},     {"badvaddr", 8, 0},  {"badinstr", 8, 1},    {"count", 9, 0},        {"entryhi", 10, 0},
                 {"compare", 11, 0},    {"status", 12, 0},    {"intctl", 12, 1},   {"srsctl", 12, 2},     {"srsmap", 12, 3},      {"cause", 13, 0},
                 {"epc", 14, 0},        {"prid", 15, 0},      {"ebase", 15, 1},    {"config", 16, 0},     {"config1", 16, 1},     {"config2", 16, 2},
                 {"config3", 16, 3},    {"lladdr", 17, 0},    {"watchlo", 18, 0},  {"watchhi", 19, 0},    {"xcontext", 20, 0},    {"debug", 23, 0},
                 {"depc", 24, 0},       {"perfcnt", 25, 0},   {"errctl", 26, 0},   {"cacheerr", 27, 0},   {"taglo", 28, 0},       {"datalo", 28, 1},
                 {"taghi", 29, 0},      {"datahi", 29, 1},    {"errorepc", 30, 0}, {"desave", 31, 0}};
    size_t i;
    if (strncmp(name, "c0_", 3)) return 0;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (!strcmp(name + 3, names[i].name)) {
            *reg = names[i].reg;
            *sel = names[i].sel;
            return 1;
        }
    return 0;
}

/* Expands GNU register lists ($ra, $s0-$s3, $fp) to register numbers. */
static int xm_register_list(xc_context *ctx, char **items, size_t count, unsigned char *numbers, size_t *used)
{
    size_t i;
    *used = 0;
    for (i = 0; i < count; ++i) {
        char text[XM_TEXT], *dash;
        int first, last, n;
        xm_copy(text, sizeof(text), items[i], strlen(items[i]));
        xm_lower(text);
        dash = strchr(text + 1, '-');
        if (dash) *dash = 0;
        xm_normalize_register(text, ctx->mode, ctx->variant);
        if (text[0] != '$' || !isdigit((unsigned char)text[1])) return 0;
        first = atoi(text + 1);
        last = first;
        if (dash) {
            char end[XM_TEXT];
            xm_copy(end, sizeof(end), dash + 1, strlen(dash + 1));
            xm_normalize_register(end, ctx->mode, ctx->variant);
            if (end[0] != '$' || !isdigit((unsigned char)end[1])) return 0;
            last = atoi(end + 1);
        }
        if (first > 31 || last > 31 || last < first) return 0;
        for (n = first; n <= last && *used < 32; ++n) numbers[(*used)++] = (unsigned char)n;
    }
    return 1;
}

static void xm_list_text(const unsigned char *numbers, size_t count, int sorted, char *out, size_t capacity)
{
    unsigned char copy[32];
    size_t i, j, used = 0;
    memcpy(copy, numbers, count);
    if (sorted)
        for (i = 1; i < count; ++i)
            for (j = i; j > 0 && copy[j] < copy[j - 1]; --j) {
                unsigned char t = copy[j];
                copy[j] = copy[j - 1];
                copy[j - 1] = t;
            }
    used += (size_t)snprintf(out + used, capacity - used, "{");
    for (i = 0; i < count && used < capacity; ++i) used += (size_t)snprintf(out + used, capacity - used, "%s$%u", i ? ", " : "", copy[i]);
    if (used < capacity) snprintf(out + used, capacity - used, "}");
}

/* Returns 1 when a GNU spelling was rewritten into cdisasm's (variant 0/1
 * selects list orders for save/restore). */
static int xm_gnu_rewrite(xc_context *ctx, const char *name, char **operands, size_t count, int variant, xm_rewrite *out)
{
    size_t i;
    unsigned reg, sel;
    memset(out, 0, sizeof(*out));
    snprintf(out->mnemonic, sizeof(out->mnemonic), "%s", name);
    if (variant == 0 && (xm_is(name, "mfc0") || xm_is(name, "mtc0") || xm_is(name, "dmfc0") || xm_is(name, "dmtc0") || xm_is(name, "mfhc0") || xm_is(name, "mthc0")) &&
        count == 2) {
        char lowered[XM_TEXT], number[16];
        xm_copy(lowered, sizeof(lowered), operands[1], strlen(operands[1]));
        xm_lower(lowered);
        if (!xm_cp0_name(lowered, &reg, &sel)) return 0;
        xm_rewrite_add(out, operands[0]);
        snprintf(number, sizeof(number), "$%u", reg);
        xm_rewrite_add(out, number);
        snprintf(number, sizeof(number), "%u", sel);
        xm_rewrite_add(out, number);
        return 1;
    }
    if (variant == 0 && xm_is(name, "rdhwr") && count >= 2) {
        static const struct {
            const char *name;
            unsigned number;
        } hw[] = {{"hwr_cpunum", 0}, {"hwr_synci_step", 1}, {"hwr_cc", 2}, {"hwr_ccres", 3}, {"hwr_ulr", 29}};
        char lowered[XM_TEXT], number[16];
        size_t k;
        xm_copy(lowered, sizeof(lowered), operands[1], strlen(operands[1]));
        xm_lower(lowered);
        for (k = 0; k < sizeof(hw) / sizeof(hw[0]) && strcmp(lowered, hw[k].name); ++k) {
        }
        if (k == sizeof(hw) / sizeof(hw[0])) return 0;
        xm_rewrite_add(out, operands[0]);
        snprintf(number, sizeof(number), "$%u", hw[k].number);
        xm_rewrite_add(out, number);
        for (i = 2; i < count; ++i) xm_rewrite_add(out, operands[i]);
        return 1;
    }
    if (variant == 0 && (xm_is(name, "cfc1") || xm_is(name, "ctc1")) && count == 2 && (operands[1][0] == '$') && tolower((unsigned char)operands[1][1]) == 'f' &&
        isdigit((unsigned char)operands[1][2])) {
        char number[16];
        xm_rewrite_add(out, operands[0]);
        snprintf(number, sizeof(number), "$%s", operands[1] + 2);
        xm_rewrite_add(out, number);
        return 1;
    }
    if (variant == 0 && count == 0 &&
        (xm_is(name, "di") || xm_is(name, "ei") || xm_is(name, "dvp") || xm_is(name, "evp") || xm_is(name, "dmt") || xm_is(name, "emt") || xm_is(name, "dvpe") ||
         xm_is(name, "evpe"))) {
        xm_rewrite_add(out, "$0");
        return 1;
    }
    if (variant == 0 && count == 1 && (xm_is(name, "jrc.hb") || xm_is(name, "jalrc.hb") || xm_is(name, "jalrc"))) {
        snprintf(out->mnemonic, sizeof(out->mnemonic), "%s", xm_is(name, "jalrc") ? "jalrc" : "jalrc.hb");
        xm_rewrite_add(out, xm_is(name, "jrc.hb") ? "$0" : "$31");
        xm_rewrite_add(out, operands[0]);
        return 1;
    }
    if (variant == 0 && count == 0) {
        static const struct {
            const char *name;
            const char *stype;
        } syncs[] = {{"synciobdma", "2"}, {"syncw", "4"}, {"syncws", "5"}, {"syncs", "6"}};
        size_t k;
        for (k = 0; k < sizeof(syncs) / sizeof(syncs[0]); ++k)
            if (xm_is(name, syncs[k].name)) {
                snprintf(out->mnemonic, sizeof(out->mnemonic), "sync");
                xm_rewrite_add(out, syncs[k].stype);
                return 1;
            }
    }
    if ((xm_is(name, "save") || xm_is(name, "restore") || xm_is(name, "restore.jrc")) && count >= 1 && !strchr(operands[0], '{')) {
        unsigned char args[32], regs[32];
        size_t args_count = 0, regs_count = 0, size_index = 0;
        char list[XM_TEXT * 2];
        /* MIPS16e: leading argument registers before the frame size. */
        if (ctx->variant == CDISASM_MIPS_ENCODING_MIPS16) {
            while (size_index < count && operands[size_index][0] == '$') ++size_index;
            if (size_index == count || !xm_register_list(ctx, operands, size_index, args, &args_count)) return 0;
        }
        if (!xm_register_list(ctx, operands + size_index + 1, count - size_index - 1, regs, &regs_count)) return 0;
        if (ctx->variant == CDISASM_MIPS_ENCODING_MIPS16) {
            xm_list_text(args, args_count, 1, list, sizeof(list));
            xm_rewrite_add(out, list);
        }
        xm_rewrite_add(out, operands[size_index]);
        xm_list_text(regs, regs_count, variant == 0, list, sizeof(list));
        xm_rewrite_add(out, list);
        return variant <= 1;
    }
    return 0;
}

static int xm_encode_core(xc_context *ctx, const xc_instruction *instruction);
static int xm_gpr_number(const xc_context *ctx, const char *text);

/* GNU macros that use $at as a temporary (`.set noat` rejects them). */
static int xm_at_macro(xc_context *ctx, const char *name, char **operands, size_t count)
{
    static const struct {
        const char *name;
        const char *compare;
        int swap;
        const char *branch;
    } branches[] = {{"blt", "slt", 0, "bne"},   {"bge", "slt", 0, "beq"},   {"bgt", "slt", 1, "bne"},   {"ble", "slt", 1, "beq"},
                    {"bltu", "sltu", 0, "bne"}, {"bgeu", "sltu", 0, "beq"}, {"bgtu", "sltu", 1, "bne"}, {"bleu", "sltu", 1, "beq"}};
    size_t i;
    char a[XM_TEXT * 3], b[XM_TEXT * 3];
    for (i = 0; i < sizeof(branches) / sizeof(branches[0]); ++i) {
        if (!xm_is(name, branches[i].name) || count != 3) continue;
        if (!branches[i].compare[3]) {
            /* GNU: a signed compare with zero is one branch (bltz/bgez/bgtz/blez). */
            static const char *const zero_right[4] = {"bltz", "bgez", "bgtz", "blez"}, *const zero_left[4] = {"bgtz", "blez", "bltz", "bgez"};
            uint64_t value;
            bool unresolved = true;
            if (operands[1][0] != '$') xm_eval(ctx, operands[1], &value, &unresolved);
            if (xm_gpr_number(ctx, operands[1]) == 0 || (operands[1][0] != '$' && !unresolved && !value))
                return xm_text(ctx, zero_right[i], operands[0], operands[2], NULL);
            if (xm_gpr_number(ctx, operands[0]) == 0 && operands[1][0] == '$') return xm_text(ctx, zero_left[i], operands[1], operands[2], NULL);
        }
        if (ctx->mips_noat) return xc_error(ctx, "%s needs $at (.set at)", name);
        if (operands[1][0] == '$') {
            if (!xm_text(ctx, branches[i].compare, "$1", branches[i].swap ? operands[1] : operands[0], branches[i].swap ? operands[0] : operands[1])) return 0;
        } else {
            /* Immediate comparand: slt(i)u for rs < imm, else li $at, imm first. */
            uint64_t value;
            bool unresolved;
            if (!xm_eval(ctx, operands[1], &value, &unresolved)) return 0;
            uint64_t mask = ctx->mode == 64 ? UINT64_MAX : UINT64_C(0xffffffff);
            bool is_unsigned = branches[i].compare[3] != 0;
            if (!branches[i].swap && !unresolved && xm_fits_s16(value)) {
                if (!xm_text(ctx, is_unsigned ? "sltiu" : "slti", "$1", operands[0], operands[1])) return 0;
            } else if (branches[i].swap && !unresolved && xm_fits_s16(value + 1u) && ((value + 1u) & mask) && (is_unsigned || (value & mask) != (mask >> 1))) {
                /* GNU: bgt rs, imm = slti $at, rs, imm + 1; beq $at, $0 (ble: bne). */
                char next[32];
                snprintf(next, sizeof(next), "%lld", (long long)(value + 1u));
                if (!xm_text(ctx, is_unsigned ? "sltiu" : "slti", "$1", operands[0], next)) return 0;
                return xm_text(ctx, branches[i].branch[0] == 'b' && branches[i].branch[1] == 'n' ? "beq" : "bne", "$1", "$0", operands[2]);
            } else {
                if (!xm_load_immediate(ctx, "$1", value, unresolved, false, 8) ||
                    !xm_text(ctx, branches[i].compare, "$1", branches[i].swap ? "$1" : operands[0], branches[i].swap ? operands[0] : "$1"))
                    return 0;
            }
        }
        return xm_text(ctx, branches[i].branch, "$1", "$0", operands[2]);
    }
    if ((xm_is(name, "ulw") || xm_is(name, "usw") || xm_is(name, "uld") || xm_is(name, "usd")) && count == 2) {
        /* Unaligned word/doubleword: lwl/lwr (ldl/ldr) pairs before Release 6;
         * Release 6 loads and stores handle unaligned addresses directly. */
        cdisasm_mips_revision revision = ctx->revision ? ctx->revision : cdisasm_mips_cpu_revision(ctx->processor);
        bool doubleword = name[1] == 'd' || name[2] == 'd';
        bool store = name[1] == 's';
        const char *left = doubleword ? (store ? "sdl" : "ldl") : (store ? "swl" : "lwl");
        const char *right = doubleword ? (store ? "sdr" : "ldr") : (store ? "swr" : "lwr");
        unsigned span = doubleword ? 7u : 3u;
        char *open = strrchr(operands[1], '(');
        char offset[XM_TEXT], base[XM_TEXT];
        if (revision == CDISASM_MIPS_REVISION_32R6 || revision == CDISASM_MIPS_REVISION_64R6)
            return xm_text(ctx, doubleword ? (store ? "sd" : "ld") : (store ? "sw" : "lw"), operands[0], operands[1], NULL);
        if (!open) return xc_error(ctx, "%s requires offset(base)", name);
        xm_copy(offset, sizeof(offset), operands[1], (size_t)(open - operands[1]));
        xm_copy(base, sizeof(base), open, strlen(open));
        if (!offset[0]) snprintf(offset, sizeof(offset), "0");
        /* Big-endian: left part at the lower address; little-endian: at offset+span. */
        snprintf(a, sizeof(a), "(%s) + %u%s", offset, ctx->big_endian ? 0u : span, base);
        snprintf(b, sizeof(b), "(%s) + %u%s", offset, ctx->big_endian ? span : 0u, base);
        if (!xm_text(ctx, left, operands[0], a, NULL)) return 0;
        return xm_text(ctx, right, operands[0], b, NULL);
    }
    if ((xm_is(name, "li.s") || xm_is(name, "li.d")) && count == 2) {
        /* No literal pool in a flat binary: build the bits in $at and move
         * them (zero halves come from $0). */
        char *end;
        double number = xc_strtod_c(operands[1], &end);
        uint32_t half[2];
        int f, k;
        if (end == operands[1] || *xc_trim(end)) return xc_error(ctx, "%s requires a floating-point literal", name);
        if (xm_is(name, "li.s")) {
            float single = (float)number;
            memcpy(&half[0], &single, sizeof(half[0]));
            half[1] = 0;
        } else {
            uint64_t bits;
            memcpy(&bits, &number, sizeof(bits));
            half[0] = (uint32_t)bits;
            half[1] = (uint32_t)(bits >> 32);
        }
        if ((half[0] || (xm_is(name, "li.d") && half[1])) && ctx->mips_noat) return xc_error(ctx, "%s needs $at (.set at)", name);
        f = operands[0][0] == '$' && operands[0][1] == 'f' ? atoi(operands[0] + 2) : -1;
        for (k = 0; k < (xm_is(name, "li.d") ? 2 : 1); ++k) {
            cdisasm_mips_revision revision = ctx->revision ? ctx->revision : cdisasm_mips_cpu_revision(ctx->processor);
            bool pre_r2 = revision <= CDISASM_MIPS_REVISION_V || revision == CDISASM_MIPS_REVISION_32R1 || revision == CDISASM_MIPS_REVISION_64R1;
            const char *source = half[k] ? "$1" : "$0";
            char odd[16];
            if (half[k] && !xm_load_immediate(ctx, "$1", half[k], false, false, 0)) return 0;
            if (!k) {
                if (!xm_text(ctx, "mtc1", source, operands[0], NULL)) return 0;
            } else if (pre_r2) {
                /* FR=0 register pair: the high word goes to the odd register. */
                if (f < 0 || (f & 1)) return xc_error(ctx, "li.d requires an even FPU register here");
                snprintf(odd, sizeof(odd), "$f%d", f + 1);
                if (!xm_text(ctx, "mtc1", source, odd, NULL)) return 0;
            } else if (!xm_text(ctx, "mthc1", source, operands[0], NULL)) {
                return 0;
            }
        }
        return 1;
    }
    if ((xm_is(name, "ulh") || xm_is(name, "ulhu") || xm_is(name, "ush")) && count == 2) {
        /* Unaligned halfword through byte accesses (GNU/LLVM sequences). */
        cdisasm_mips_revision revision = ctx->revision ? ctx->revision : cdisasm_mips_cpu_revision(ctx->processor);
        char *open = strrchr(operands[1], '(');
        char offset[XM_TEXT], base[XM_TEXT];
        unsigned low = ctx->big_endian ? 1u : 0u, high = ctx->big_endian ? 0u : 1u;
        if (revision == CDISASM_MIPS_REVISION_32R6 || revision == CDISASM_MIPS_REVISION_64R6)
            return xm_text(ctx, xm_is(name, "ush") ? "sh" : xm_is(name, "ulh") ? "lh" : "lhu", operands[0], operands[1], NULL);
        if (!open) return xc_error(ctx, "%s requires offset(base)", name);
        if (ctx->mips_noat) return xc_error(ctx, "%s needs $at (.set at)", name);
        xm_copy(offset, sizeof(offset), operands[1], (size_t)(open - operands[1]));
        xm_copy(base, sizeof(base), open, strlen(open));
        if (!offset[0]) snprintf(offset, sizeof(offset), "0");
        if (xm_is(name, "ush")) {
            snprintf(a, sizeof(a), "(%s) + %u%s", offset, low, base);
            snprintf(b, sizeof(b), "(%s) + %u%s", offset, high, base);
            return xm_text(ctx, "sb", operands[0], a, NULL) && xm_text(ctx, "srl", "$1", operands[0], "8") && xm_text(ctx, "sb", "$1", b, NULL);
        }
        snprintf(a, sizeof(a), "(%s) + %u%s", offset, high, base);
        snprintf(b, sizeof(b), "(%s) + %u%s", offset, low, base);
        return xm_text(ctx, xm_is(name, "ulh") ? "lb" : "lbu", "$1", a, NULL) && xm_text(ctx, "lbu", operands[0], b, NULL) && xm_text(ctx, "sll", "$1", "$1", "8") &&
               xm_text(ctx, "or", operands[0], operands[0], "$1");
    }
    return -1;
}

/* GPR number of a register operand ("$8", "$t0"), or -1. */
static int xm_gpr_number(const xc_context *ctx, const char *text)
{
    char copy[XM_TEXT];
    char *end;
    long number;
    snprintf(copy, sizeof(copy), "%s", text);
    xm_lower(copy);
    xm_normalize_register(copy, ctx->mode, ctx->variant);
    if (copy[0] != '$' || !isdigit((unsigned char)copy[1])) return -1;
    number = strtol(copy + 1, &end, 10);
    return *end || number > 31 ? -1 : (int)number;
}

/* Loads/stores whose address does not fit offset(base), as GNU and LLVM:
 * lui tmp, %hi(off); addu tmp, tmp, base; op rt, %lo(off)(tmp). A GPR load
 * uses rt as tmp when it is not the base; everything else needs $at. A bare
 * address (`lw $8, addr`) is offset(base $0). */
static int xm_large_offset(xc_context *ctx, const char *name, char **operands, size_t count)
{
    static const char *const memory[] = {"lb", "lbu", "lh", "lhu", "lw", "lwu", "ld", "sb", "sh", "sw", "sd", "lwc1", "swc1", "ldc1", "sdc1"};
    size_t i;
    char *open;
    char offset[XM_TEXT], base[XM_TEXT], a[XM_TEXT * 2];
    const char *temp = "$1";
    uint64_t value;
    bool unresolved, gpr_load;
    int rt, rb;
    for (i = 0; i < sizeof(memory) / sizeof(memory[0]) && !xm_is(name, memory[i]); ++i) {
    }
    if (i == sizeof(memory) / sizeof(memory[0]) || count != 2 || ctx->variant != CDISASM_MIPS_ENCODING_STANDARD) return -1;
    open = strrchr(operands[1], '(');
    if (open && operands[1][strlen(operands[1]) - 1] == ')') {
        xm_copy(offset, sizeof(offset), operands[1], (size_t)(open - operands[1]));
        xm_copy(base, sizeof(base), open + 1, strlen(open + 1) - 1);
        if (!offset[0]) return -1;
    } else if (!open && operands[1][0] != '$') {
        xm_copy(offset, sizeof(offset), operands[1], strlen(operands[1]));
        snprintf(base, sizeof(base), "$0");
    } else {
        return -1;
    }
    if (!xm_eval(ctx, offset, &value, &unresolved)) return -1;
    rb = xm_gpr_number(ctx, base);
    if (!unresolved && xm_fits_s16(value)) {
        if (rb != 0 || open) return -1;
        snprintf(a, sizeof(a), "%s($0)", offset);
        return xm_text(ctx, name, operands[0], a, NULL);
    }
    rt = xm_gpr_number(ctx, operands[0]);
    gpr_load = name[0] == 'l' && !strstr(name, "c1");
    if (gpr_load && rt > 0 && rt != rb) temp = operands[0];
    else if (ctx->mips_noat) return xc_error(ctx, "%s offset needs $at (.set at)", name);
    snprintf(a, sizeof(a), "%%hi(%s)", offset);
    if (!xm_text(ctx, "lui", temp, a, NULL)) return 0;
    if (rb != 0 && !xm_text(ctx, ctx->mode == 64 ? "daddu" : "addu", temp, temp, base)) return 0;
    snprintf(a, sizeof(a), "%%lo(%s)(%s)", offset, temp);
    return xm_text(ctx, name, operands[0], a, NULL);
}

/* Size of the nop `.set reorder` appends after the delay-slot instruction just
 * encoded, or 0. microMIPS short-delay forms ("s", "s16") take nop16. */
static unsigned xm_reorder_nop(const xc_context *ctx, const char *name)
{
    size_t length = strlen(name);
    if (!ctx->mips_reorder || !(ctx->mips_last_flags & CDISASM_MIPS_INSTRUCTION_FLAG_DELAY_SLOT)) return 0;
    if (ctx->variant == CDISASM_MIPS_ENCODING_MIPS16) return 2;
    if (ctx->variant == CDISASM_MIPS_ENCODING_MICROMIPS && length > 1 && (name[length - 1] == 's' || (length > 3 && !strcmp(name + length - 3, "s16")))) return 2;
    return 4;
}

int xc_encode_mips(xc_context *ctx, const xc_instruction *instruction)
{
    size_t previous = ctx->previous_size;
    unsigned nop;
    int result;
    if (!ctx->mips_reorder) return xm_encode_core(ctx, instruction);
    /* previous_size covers the appended nop: size the instruction without it. */
    ctx->previous_size = 0;
    result = xm_encode_core(ctx, instruction);
    nop = result > 0 ? xm_reorder_nop(ctx, instruction->mnemonic) : 0;
    if (result > 0 && ctx->size + nop < previous) {
        ctx->previous_size = previous > nop ? previous - nop : 0;
        result = xm_encode_core(ctx, instruction);
        nop = result > 0 ? xm_reorder_nop(ctx, instruction->mnemonic) : 0;
    }
    ctx->previous_size = previous;
    if (result <= 0 || !nop) return result;
    /* Fill the delay slot as GNU as does when it cannot schedule (xxasm never
     * moves instructions). */
    ctx->mips_last_flags = 0;
    return xm_emit_word(ctx, ctx->variant == CDISASM_MIPS_ENCODING_MIPS16 ? 0x6500u : nop == 2 ? 0x0c00u : 0u, nop, 0);
}

static int xm_encode_core(xc_context *ctx, const xc_instruction *instruction)
{
    char *operands[XM_MAX_OPERANDS + 1];
    size_t count = instruction->count, i, minimum = ctx->previous_size;
    int result;
    ctx->size = 0;
    ctx->catalog_verified = true;
    if (count > XM_MAX_OPERANDS) return xc_error(ctx, "too many MIPS operands");
    for (i = 0; i < count; ++i) operands[i] = instruction->operands[i];
    /* nanoMIPS li: li[16], then one 32-bit addiu/ori/lui (as GNU), then li[48]. */
    if (ctx->variant == CDISASM_MIPS_ENCODING_NANOMIPS && xm_is(instruction->mnemonic, "li") && count == 2 && ctx->encoding != XXASM_ENCODING_LONGEST) {
        xxasm_error *error = ctx->error, scratch = {0};
        ctx->error = &scratch;
        result = xm_instruction_limited(ctx, "li", operands, count, minimum, 2);
        if (result <= 0) {
            ctx->size = 0;
            scratch.message[0] = 0;
            result = xm_pseudo(ctx, "li", operands, count, minimum);
            if (result > 0 && ctx->size > 4) result = 0;
        }
        ctx->error = error;
        if (result > 0) return 1;
        ctx->size = 0;
    }
    /* Real instructions first (some pseudo names are real on newer ISAs). */
    if (!xm_is(instruction->mnemonic, "nop")) {
        xxasm_error *error = ctx->error, scratch = {0};
        ctx->error = &scratch;
        result = xm_instruction(ctx, instruction->mnemonic, operands, count, minimum);
        ctx->error = error;
        if (result > 0) return 1;
        /* GNU shorthands: two-operand ALU forms and one-operand jalr. */
        if (count == 2 || (count == 1 && (xm_is(instruction->mnemonic, "jalr") || xm_is(instruction->mnemonic, "jalr.hb")))) {
            char *wider[XM_MAX_OPERANDS + 1];
            char link[] = "$31";
            xxasm_error shorthand = {0};
            if (count == 2) {
                wider[0] = operands[0];
                wider[1] = operands[0];
                wider[2] = operands[1];
            } else {
                wider[0] = link;
                wider[1] = operands[0];
            }
            ctx->size = 0;
            ctx->error = &shorthand;
            result = xm_instruction(ctx, instruction->mnemonic, wider, count + 1, minimum);
            ctx->error = error;
            if (result > 0) return 1;
        }
        {
            /* GNU spellings (named CP0/hardware registers, save/restore lists,
             * implied operands, Octeon sync aliases). */
            xm_rewrite rewrite;
            int variant;
            for (variant = 0; variant < 2; ++variant) {
                xxasm_error gnu = {0};
                if (!xm_gnu_rewrite(ctx, instruction->mnemonic, operands, count, variant, &rewrite)) continue;
                ctx->size = 0;
                ctx->error = &gnu;
                result = xm_instruction(ctx, rewrite.mnemonic, rewrite.operands, rewrite.count, minimum);
                ctx->error = error;
                if (result > 0) return 1;
            }
        }
        ctx->size = 0;
        result = xm_pseudo(ctx, instruction->mnemonic, operands, count, minimum);
        if (result >= 0) return result;
        ctx->size = 0;
        result = xm_large_offset(ctx, instruction->mnemonic, operands, count);
        if (result >= 0) return result;
        ctx->size = 0;
        result = xm_at_macro(ctx, instruction->mnemonic, operands, count);
        if (result >= 0) return result;
        if (error && scratch.message[0]) {
            *error = scratch;
            return 0;
        }
        return xc_error(ctx, "unknown MIPS instruction: %s", instruction->mnemonic);
    }
    result = xm_pseudo(ctx, instruction->mnemonic, operands, count, minimum);
    if (result < 0) return xc_error(ctx, "invalid operands for %s", instruction->mnemonic);
    return result;
}

int xc_mips_processor_valid(xc_context *ctx)
{
    cdisasm_mips_decode_context_v3 context;
    cdisasm_status status = cdisasm_mips_cpu_decode_context_v3(ctx->processor, ctx->mode, ctx->revision, ctx->variant, &context);
    if (status != CDISASM_STATUS_OK) return xc_error(ctx, "invalid MIPS processor, mode, revision or encoding (%s)", cdisasm_status_string(status));
    return xm_apply_families(ctx, &context);
}

#else
int xc_encode_mips(xc_context *ctx, const xc_instruction *instruction)
{
    (void)instruction;
    return xc_error(ctx, "MIPS support is disabled in this xxasm build");
}

int xc_mips_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "MIPS support is disabled in this xxasm build");
}

void xc_mips_release(xc_context *ctx)
{
    (void)ctx;
}

int xc_mips_family_directive(xc_context *ctx, char *text, bool add)
{
    (void)text;
    (void)add;
    return xc_error(ctx, "MIPS support is disabled in this xxasm build");
}
#endif
