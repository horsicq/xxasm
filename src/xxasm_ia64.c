/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * Bundle layout: Intel SDM Rev 2.3 Vol.1 section 3.3, Vol.3 Table 4-2.
 * Encodings, aliases and operand constraints come exclusively from the public
 * cdisasm recipe API. No external assembler tables are used here. */
#include "xxasm_internal.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if XXASM_ENABLE_IA64
#include <cdisasm/cdisasm_ia64.h>
#if !USE_ARCH_IA64
#error IA64 encoder requires the cdisasm IA64 public recipe API
#endif
#define IA_WINDOW 6
#define IA_TEXT 1024

typedef struct ia_encoding {
    const cdisasm_ia64_form *form;
    uint64_t word, extension, values[6];
    uint8_t qp;
    uint8_t frame_known, frame_pending, inputs, locals, outputs, rotating;
} ia_encoding;
typedef struct ia_item {
    xc_line *line;
    size_t end;
    unsigned stop, exact_stop;
    ia_encoding unit[6];
} ia_item;
typedef struct ia_dependency_state {
    /* The analysis is incremental: each emitted bundle is appended once. The
     * session mark sits before the newest bundle, which automatic layout may
     * still end with a stop. */
    cdisasm_ia64_dependency_session *session;
    cdisasm_ia64_bundle last;
    uint8_t last_taken[3];
    uint32_t last_entry;
    size_t (*lines)[3];
    size_t count, capacity;
    /* Newest known-taken short branch or rfi of the path, if any. */
    size_t break_bundle;
    unsigned break_slot;
    int has_break;
    int last_automatic;
    unsigned serial_found; /* unserialized requirements in the newest bundle */
} ia_dependency_state;
#define IA_DEP_DIAGNOSE 1u        /* report group-boundary dependencies */
#define IA_DEP_DIAGNOSE_SERIAL 2u /* report data/instruction serialization */
#define IA_DEP_AUTOMATIC 4u       /* stops may still be placed */
typedef struct ia_choice {
    unsigned template_value, count, padding, slot[3], item[3];
} ia_choice;

int xc_ia64_processor_valid(xc_context *ctx)
{
    if ((ctx->mode && ctx->mode != 64) || (ctx->processor & 0xffffu) >= 5 || ctx->big_endian || ctx->revision || ctx->variant)
        return xc_error(ctx, "IA-64 requires a known profile, mode 64 and little-endian instruction bytes");
    return 1;
}
static int ia_prefix(const char *s, const char *prefix)
{
    while (*prefix)
        if (tolower((unsigned char)*s++) != *prefix++) return 0;
    return 1;
}
int xc_ia64_is_code(const char *s)
{
    static const char *directives[] = {"processor", "cpu",   "org",    "encoding", "align", "db",      "dw",     "dd",    "dq",    ".byte",    ".word",
                                       ".long",     ".quad", ".align", ".p2align", ".text", ".global", ".globl", ".type", ".size", ".section",
                                       ".regstk", ".rotr", ".rotf", ".rotp", ".proc", ".endp", ".framecheck", ".explicit", ".auto", NULL};
    unsigned i;
    if (!*s) return 0;
    for (i = 0; directives[i]; ++i) {
        size_t n = strlen(directives[i]);
        if (ia_prefix(s, directives[i]) && (!s[n] || isspace((unsigned char)s[n]))) return 0;
    }
    return 1;
}
/* Named register facts: SDM Rev2.3 Vol.1 Table3-3 p1:28 and Vol.2
 * Table3-3 pp2:29-30.
 * Numeric arN/crN spelling remains available for implementation-defined names. */
static int ia_register(const char *text, const char *prefix, uint64_t *value)
{
    char *end;
    unsigned long n;
    size_t length = strlen(prefix);
    if (!ia_prefix(text, prefix) || !isdigit((unsigned char)text[length])) return 0;
    n = strtoul(text + length, &end, 10);
    if (*end || n > 127) return 0;
    *value = n;
    return 1;
}
typedef struct ia_rot_alias {
    struct ia_rot_alias *next;
    unsigned kind, base, count;
    char name[];
} ia_rot_alias;

void xc_ia64_reset(xc_context *ctx)
{
    ia_rot_alias *alias = (ia_rot_alias *)ctx->ia64_rot_aliases;
    while (alias) {
        ia_rot_alias *next = alias->next;
        xx_mem_free(alias);
        alias = next;
    }
    ctx->ia64_rot_aliases = NULL;
    if (ctx->ia64_dependencies) {
        ia_dependency_state *state = (ia_dependency_state *)ctx->ia64_dependencies;
        cdisasm_ia64_dependency_session_destroy(state->session);
        xx_mem_free(state->lines);
        xx_mem_free(state);
        ctx->ia64_dependencies = NULL;
    }
    ctx->ia64_explicit = false;
    ctx->ia64_frame_known = false;
    ctx->ia64_frame_pending = false;
    ctx->ia64_inputs = ctx->ia64_locals = ctx->ia64_outputs = ctx->ia64_rotating = 0;
    ctx->ia64_frame_check = ctx->ia64_default_frame_check;
}

/* GNU source aliases are not rotating physical registers. The encoding keeps
 * logical indices; SDM1 4.1.1 and 4.5.1 define their runtime interpretation. */
static int ia_source_register(xc_context *ctx, const char *text, unsigned kind, uint64_t *value)
{
    char prefix[2] = {"rfpb"[kind - 1], 0};
    ia_rot_alias *a;
    if (ia_register(text, prefix, value)) return 1;
    if (kind == CDISASM_IA64_OP_GR) {
        static const char *names[] = {"in", "loc", "out"};
        unsigned sizes[3] = {ctx->ia64_inputs, ctx->ia64_locals, ctx->ia64_outputs};
        unsigned bases[3] = {32, 32u + ctx->ia64_inputs, 32u + ctx->ia64_inputs + ctx->ia64_locals};
        unsigned i;
        for (i = 0; i < 3; ++i) if (ia_register(text, names[i], value)) {
            if (ctx->ia64_frame_pending && !ctx->final) ctx->unresolved = true;
            if (!ctx->ia64_frame_known && !ctx->unresolved) return xc_error(ctx, "No current frame for %s", text);
            if (!ctx->unresolved && ctx->ia64_frame_check != 2 && *value >= sizes[i])
                return sizes[i] ? xc_error(ctx, "Register number out of range 0..%u: %s", sizes[i] - 1, text) :
                                  xc_error(ctx, "No current frame for %s", text);
            *value += bases[i];
            return *value <= 127;
        }
    }
    for (a = (ia_rot_alias *)ctx->ia64_rot_aliases; a; a = a->next) {
        size_t length = strlen(a->name), n = strlen(text);
        char expression[IA_TEXT];
        uint64_t index;
        if (a->kind != kind || n <= length + 2 || strncmp(text, a->name, length) || text[length] != '[' || text[n - 1] != ']') continue;
        if (n - length - 2 >= sizeof(expression)) return 0;
        memcpy(expression, text + length + 1, n - length - 2);
        expression[n - length - 2] = 0;
        if (!xc_eval(ctx, expression, &index)) return 0;
        if (!ctx->unresolved && index >= a->count) return xc_error(ctx, "Index out of range 0..%u for %s", a->count - 1, a->name);
        *value = a->base + (ctx->unresolved ? 0 : index);
        return 1;
    }
    return 0;
}

int xc_ia64_directive(xc_context *ctx, const char *name, char *text)
{
    char *parts[240];
    int count, i;
    if (xc_equal(name, ".explicit") || xc_equal(name, ".auto")) {
        if (*text) return xc_error(ctx, "%s does not take operands", name);
        ctx->ia64_explicit = xc_equal(name, ".explicit") != 0;
        return 1;
    }
    if (xc_equal(name, ".framecheck")) {
        if (xc_equal(text, "gnu")) ctx->ia64_frame_check = 0;
        else if (xc_equal(text, "strict")) ctx->ia64_frame_check = 1;
        else if (xc_equal(text, "off")) ctx->ia64_frame_check = 2;
        else return xc_error(ctx, ".framecheck requires gnu, strict or off");
        return 1;
    }
    if (xc_equal(name, ".proc") || xc_equal(name, ".endp")) {
        /* Source frame declarations, like GNU 2.40, survive these markers.
         * Flat binary output has no unwind or ELF procedure metadata. */
        if (!*text) return xc_error(ctx, "%s requires a procedure name", name);
        return 1;
    }
    if (xc_equal(name, ".regstk")) {
        uint64_t v[4];
        count = xc_split(text, parts, 4);
        if (count != 4) return xc_error(ctx, ".regstk requires inputs, locals, outputs, rotating");
        for (i = 0; i < 4; ++i) {
            if (!xc_eval(ctx, parts[i], &v[i])) return 0;
            if (ctx->unresolved || v[i] > 96) return xc_error(ctx, ".regstk counts must be known values in 0..96");
        }
        if (v[0] + v[1] + v[2] > 96 || v[3] > v[0] + v[1] + v[2])
            return xc_error(ctx, ".regstk frame exceeds 96 or rotating registers exceed frame size");
        if (ctx->ia64_frame_check == 1 && (v[3] & 7u)) return xc_error(ctx, ".regstk rotating size must be a multiple of 8 in strict mode");
        ctx->ia64_inputs = (uint8_t)v[0]; ctx->ia64_locals = (uint8_t)v[1];
        ctx->ia64_outputs = (uint8_t)v[2]; ctx->ia64_rotating = (uint8_t)v[3];
        ctx->ia64_frame_known = true;
        ctx->ia64_frame_pending = false;
        return 1;
    }
    if (xc_equal(name, ".rotr") || xc_equal(name, ".rotf") || xc_equal(name, ".rotp")) {
        unsigned kind = xc_equal(name, ".rotr") ? CDISASM_IA64_OP_GR : xc_equal(name, ".rotf") ? CDISASM_IA64_OP_FR : CDISASM_IA64_OP_PR;
        unsigned used = 0, base = kind == CDISASM_IA64_OP_PR ? 16 : 32;
        unsigned limit = kind == CDISASM_IA64_OP_GR ? (ctx->ia64_frame_known ? ctx->ia64_rotating : 0) : kind == CDISASM_IA64_OP_FR ? 96 : 48;
        count = xc_split(text, parts, 240);
        if (count <= 0) return xc_error(ctx, "%s requires name[count] declarations", name);
        for (i = 0; i < count; ++i) {
            char *part = xc_trim(parts[i]), *open = strchr(part, '['), *end;
            uint64_t n;
            ia_rot_alias *a;
            size_t length;
            if (!open || (end = strchr(open, ']')) == NULL || *xc_trim(end + 1)) return xc_error(ctx, "invalid rotating register declaration");
            *open = 0; *end = 0; part = xc_trim(part); length = strlen(part);
            if (!length || !(isalpha((unsigned char)*part) || *part == '_' || *part == '.')) return xc_error(ctx, "invalid rotating register name");
            for (size_t j = 0; j < length; ++j)
                if (!isalnum((unsigned char)part[j]) && part[j] != '_' && part[j] != '.') return xc_error(ctx, "invalid rotating register name");
            if (!xc_eval(ctx, open + 1, &n)) return 0;
            if (ctx->unresolved) return xc_error(ctx, "%s requires a known register count", name);
            if (!n) return xc_error(ctx, "Number of elements must be positive");
            if (n > limit - used) return xc_error(ctx, "Used more than the %s %u rotating registers",
                                                kind == CDISASM_IA64_OP_GR ? "declared" : "available", limit);
            for (a = (ia_rot_alias *)ctx->ia64_rot_aliases; a; a = a->next) if (!strcmp(a->name, part)) break;
            if (a && a->kind != kind) return xc_error(ctx, "Attempt to redefine register set '%s'", part);
            if (!a) {
                a = (ia_rot_alias *)xx_mem_alloc(sizeof(*a) + length + 1);
                if (!a) return xc_error(ctx, "out of memory");
                memcpy(a->name, part, length + 1);
                a->next = (ia_rot_alias *)ctx->ia64_rot_aliases;
                ctx->ia64_rot_aliases = a;
            }
            a->kind = kind; a->base = base + used; a->count = (unsigned)n;
            used += (unsigned)n;
        }
        return 1;
    }
    return -1;
}
static int ia_named_register(const char *text, unsigned kind, uint64_t *v)
{
    static const struct {
        const char *name;
        unsigned value;
    } ar[] = {{"rsc", 16}, {"bsp", 17}, {"bspstore", 18}, {"rnat", 19}, {"fcr", 21}, {"eflag", 24}, {"csd", 25}, {"ssd", 26}, {"cflg", 27}, {"fsr", 28}, {"fir", 29},
              {"fdr", 30}, {"ccv", 32}, {"unat", 36},     {"fpsr", 40}, {"itc", 44}, {"ruc", 45},   {"pfs", 64}, {"lc", 65},  {"ec", 66},   {NULL, 0}},
      cr[] = {{"dcr", 0},   {"itm", 1},   {"iva", 2},   {"ito", 4},   {"pta", 8},   {"ipsr", 16}, {"isr", 17},  {"iip", 19},  {"ifa", 20},  {"itir", 21},
              {"iipa", 22}, {"ifs", 23},  {"iim", 24},  {"iha", 25},  {"iib0", 26}, {"iib1", 27}, {"lid", 64},  {"ivr", 65},  {"tpr", 66},  {"eoi", 67},
              {"irr0", 68}, {"irr1", 69}, {"irr2", 70}, {"irr3", 71}, {"itv", 72},  {"pmv", 73},  {"cmcv", 74}, {"lrr0", 80}, {"lrr1", 81}, {NULL, 0}};
    unsigned i;
    const char *prefix = kind == CDISASM_IA64_OP_AR ? "ar" : "cr";
    if (ia_register(text, prefix, v)) return 1;
    if (!ia_prefix(text, prefix) || text[2] != '.') return 0;
    text += 3;
    if (kind == CDISASM_IA64_OP_AR) {
        if (ia_register(text, "k", v) && *v < 8) return 1;
        for (i = 0; ar[i].name; ++i)
            if (xc_equal(text, ar[i].name)) {
                *v = ar[i].value;
                return 1;
            }
    } else
        for (i = 0; cr[i].name; ++i)
            if (xc_equal(text, cr[i].name)) {
                *v = cr[i].value;
                return 1;
            }
    return 0;
}
static int ia_value(xc_context *ctx, char *text, unsigned kind, const char *mnemonic, uint64_t *v)
{
    static const char *indirect[] = {"rr", "dbr", "ibr", "pkr", "pmc", "pmd", "dtr", "itr", "cpuid", "dahr"};
    char compact[IA_TEXT];
    size_t n = 0;
    const char *p;
    unsigned i;
    for (p = text; *p; ++p)
        if (!isspace((unsigned char)*p)) {
            if (n + 1 == sizeof(compact)) return 0;
            compact[n++] = *p;
        }
    compact[n] = 0;
    if (kind >= 1 && kind <= 4) {
        if (kind == 1 && xc_equal(compact, "gp")) {
            *v = 1;
            return 1;
        }
        if (kind == 1 && xc_equal(compact, "sp")) {
            *v = 12;
            return 1;
        }
        return ia_source_register(ctx, compact, kind, v);
    }
    if (kind == CDISASM_IA64_OP_DAHR) return ia_register(compact, "dahr", v);
    if (kind == CDISASM_IA64_OP_AR || kind == CDISASM_IA64_OP_CR) return ia_named_register(compact, kind, v);
    if (kind == CDISASM_IA64_OP_PR_FILE || kind == CDISASM_IA64_OP_PR_ROT || kind == CDISASM_IA64_OP_IP ||
        (kind >= CDISASM_IA64_OP_PSR && kind <= CDISASM_IA64_OP_PSR_UM)) {
        const char *name = kind == 9 ? "pr" : kind == 10 ? "pr.rot" : kind == 11 ? "ip" : kind == 16 ? "psr" : kind == 17 ? "psr.l" : "psr.um";
        *v = 0;
        return xc_equal(compact, name);
    }
    if (kind == CDISASM_IA64_OP_MEMORY || (kind >= 19 && kind <= 28)) {
        size_t prefix = kind == CDISASM_IA64_OP_MEMORY ? 0 : strlen(indirect[kind - 19]);
        if (n < prefix + 4 || (prefix && !ia_prefix(compact, indirect[kind - 19])) || compact[prefix] != '[' || compact[n - 1] != ']') return 0;
        compact[n - 1] = 0;
        return ia_source_register(ctx, compact + prefix + 1, CDISASM_IA64_OP_GR, v);
    }
    if (*compact == '@') {
        char *part = compact;
        uint64_t result = 0;
        do {
            char *next = strchr(part, '|');
            int found = 0;
            if (next) *next = 0;
            for (i = 0; i < cdisasm_ia64_symbol_count(); ++i) {
                const cdisasm_ia64_symbol *s = &cdisasm_ia64_symbols()[i];
                size_t len = strlen(s->scope);
                if (s->kind == kind && ia_prefix(mnemonic, s->scope) && (!mnemonic[len] || mnemonic[len] == '.') && xc_equal(part, s->name)) {
                    result |= s->value;
                    found = 1;
                    break;
                }
            }
            if (!found || (next && !ia_prefix(mnemonic, "fclass"))) return 0;
            part = next ? next + 1 : NULL;
        } while (part);
        *v = result;
        return 1;
    }
    if (kind == CDISASM_IA64_OP_MUX_TYPE) return 0;
    /* Register tokens must not masquerade as unresolved immediate symbols on
     * early passes: that would invent A-unit candidates for I/M-only moves.
     * TARGET/TAG positions still resolve labels even when their names coincide
     * with registers, since those positions explicitly request addresses. */
    if (kind == CDISASM_IA64_OP_IMMEDIATE || kind == CDISASM_IA64_OP_ALLOC_OUT) {
        uint64_t reg;
        if (ia_register(compact, "r", &reg) || ia_register(compact, "f", &reg) || ia_register(compact, "p", &reg) || ia_register(compact, "b", &reg) ||
            ia_register(compact, "ar", &reg) || ia_register(compact, "cr", &reg) || ia_register(compact, "dahr", &reg) || ia_prefix(compact, "ar.") ||
            ia_prefix(compact, "cr.") || xc_equal(compact, "pr") || xc_equal(compact, "pr.rot") || xc_equal(compact, "ip") || xc_equal(compact, "psr") ||
            xc_equal(compact, "psr.l") || xc_equal(compact, "psr.um") || xc_equal(compact, "sp") || xc_equal(compact, "gp"))
            return 0;
    }
    /* A branch register name in a TARGET/TAG position is a label only when
     * the source declares one. Otherwise an early pass would take it for a
     * symbol that is not resolved yet and lay out another form than the final
     * pass does (brp b1,tag as the IP-relative B6 form instead of B7), which
     * hides the register's dependencies from automatic stop placement. */
    if (kind == CDISASM_IA64_OP_TARGET || kind == CDISASM_IA64_OP_TAG) {
        uint64_t reg;
        if ((ia_register(compact, "b", &reg) || xc_equal(compact, "rp")) && !xc_symbol_declared(ctx, compact)) return 0;
    }
    if (!xc_eval(ctx, text, v)) return 0;
    if (kind == CDISASM_IA64_OP_TARGET || kind == CDISASM_IA64_OP_TAG) {
        if (ctx->ia64_layout_probe) {
            *v = 0;
            return 1;
        }
        if (ctx->unresolved && !ctx->final) {
            *v = 0;
            return 1;
        }
        if (kind == CDISASM_IA64_OP_TARGET && (*v & 15u)) return 0;
        if (kind == CDISASM_IA64_OP_TAG) *v &= ~UINT64_C(15);
        *v -= ctx->pc;
    }
    return 1;
}
static int ia_encode(xc_context *ctx, const char *source, unsigned unit, ia_encoding *out)
{
    char copy[IA_TEXT], *name, *text, *parts[6], *equals, *selector;
    unsigned qp = 0, selected = 0, i, j;
    unsigned long long retained = 0, extension = 0;
    int count, destinations = -1;
    xxasm_error register_error = {0};
    const cdisasm_ia64_form *forms = cdisasm_ia64_forms();
    const cdisasm_ia64_alias *aliases = cdisasm_ia64_aliases();
    const unsigned form_count = (unsigned)cdisasm_ia64_form_count(), alias_count = (unsigned)cdisasm_ia64_alias_count();
    if (strlen(source) >= sizeof(copy)) return 0;
    strcpy(copy, source);
    text = xc_trim(copy);
    if (*text == '(') {
        char *end = strchr(text, ')');
        uint64_t p;
        if (!end) return 0;
        *end = 0;
        if (!ia_source_register(ctx, xc_trim(text + 1), CDISASM_IA64_OP_PR, &p) || p > 63) return 0;
        qp = (unsigned)p;
        text = xc_trim(end + 1);
    }
    name = text;
    while (*text && !isspace((unsigned char)*text)) ++text;
    if (*text) *text++ = 0;
    text = xc_trim(text);
    for (char *p = name; *p; ++p) *p = (char)tolower((unsigned char)*p);
    selector = strstr(name, ".enc");
    if (selector) {
        char *end, *next;
        unsigned long id;
        if (!isdigit((unsigned char)selector[4])) return 0;
        errno = 0;
        id = strtoul(selector + 4, &end, 10);
        if (errno || !id || id > UINT32_MAX || end[0] != '.' || end[1] != 'w') return 0;
        selected = (unsigned)id;
        next = end + 2;
        if (!isxdigit((unsigned char)*next)) return 0;
        errno = 0;
        retained = strtoull(next, &end, 16);
        if (errno || end[0] != '.' || end[1] != 'l') return 0;
        next = end + 2;
        if (!isxdigit((unsigned char)*next)) return 0;
        errno = 0;
        extension = strtoull(next, &end, 16);
        if (errno || *end) return 0;
        *selector = 0;
    }
    equals = strchr(text, '=');
    if (equals) {
        destinations = 1;
        for (char *p = text; p < equals; ++p)
            if (*p == ',') ++destinations;
        *equals = ',';
        if (strchr(equals + 1, '=')) return 0;
    }
    count = *text ? xc_split(text, parts, 6) : 0;
    if (count < 0) return 0;
    for (i = 0; i < form_count + alias_count; ++i) {
        const cdisasm_ia64_alias *alias = NULL;
        const cdisasm_ia64_form *f;
        uint64_t input[6] = {0}, values[6] = {0}, w, l;
        xc_context trial;
        xxasm_error error;
        unsigned inputs, dests;
        if (i < form_count) {
            f = &forms[i];
            inputs = f->operand_count;
            dests = f->destinations;
        } else {
            alias = &aliases[i - form_count];
            f = &forms[alias->form_id - 1];
            inputs = alias->input_count;
            dests = alias->destinations;
        }
        if (selected && (alias || f->id != selected)) continue;
        if (!(f->units & unit) || !xc_equal(name, alias ? alias->name : f->name) || inputs != (unsigned)count || (destinations >= 0 && (unsigned)destinations != dests) ||
            (destinations < 0 && dests && inputs > dests) || !(f->native_profile_mask & (1u << (ctx->processor & 0xffffu))))
            continue;
        /* The trial context and its error record are set up only for a
         * candidate that passed the filter above: this loop visits every
         * form and alias for every layout attempt. */
        trial = *ctx;
        memset(&error, 0, sizeof(error));
        trial.error = &error;
        trial.unresolved = false;
        /* alloc's destination sees the NEW frame, including source aliases.
         * SDM3 alloc pp3:16-17. Preserve i/l before canonicalizing sol. */
        if (!alias && !strcmp(f->format, "M34") && inputs == 6) {
            for (j = 2; j < 6; ++j)
                if (!ia_value(&trial, parts[j], f->operand[j].kind, name, &input[j])) break;
            if (j != 6 || (!trial.unresolved && (input[2] > 96 || input[3] > 96 || input[4] > 96 ||
                input[2] + input[3] + input[4] > 96 || input[5] > input[2] + input[3] + input[4]))) continue;
            trial.ia64_frame_known = !trial.unresolved;
            trial.ia64_frame_pending = trial.unresolved;
            trial.ia64_inputs = (uint8_t)input[2]; trial.ia64_locals = (uint8_t)input[3];
            trial.ia64_outputs = (uint8_t)input[4]; trial.ia64_rotating = (uint8_t)input[5];
        }
        for (j = 0; j < inputs; ++j)
            if (!ia_value(&trial, parts[j], alias ? alias->input_kind[j] : f->operand[j].kind, name, &input[j])) break;
        if (j != inputs) {
            /* Prefer the diagnostic from a recognized register spelling over
             * alternative immediate/label recipes tried later. */
            if (error.message[0] && (!register_error.message[0] ||
                (!strncmp(error.message, "No current frame", 16) || !strncmp(error.message, "Register number out of range", 28) ||
                 !strncmp(error.message, "Index out of range", 18)))) register_error = error;
            continue;
        }
        if (alias && !trial.unresolved) {
            if (!cdisasm_ia64_alias_expand_values(alias->id, input, inputs, (uint8_t)qp, values, f->operand_count)) continue;
        } else if (alias) {
            for (j = 0; j < f->operand_count; ++j) {
                const cdisasm_ia64_alias_operand *a = &alias->operand[j];
                values[j] = (a->input < 0 ? 0 : input[(unsigned)a->input]) * (uint64_t)(int64_t)a->scale + (uint64_t)(int64_t)a->offset;
            }
        } else memcpy(values, input, sizeof(values));
        /* SDM3 Table2-18 p3:43 permits the upper uint32 interval as source
         * notation for unsigned cmp4 immediates. The public form recipe keeps
         * its canonical sign-extended imm8 values; aliases normalize through
         * alias_expand_values after applying their documented transformations. */
        if (!alias && !strcmp(f->format, "A8") &&
            (!strcmp(f->name, "cmp4.ltu") || !strcmp(f->name, "cmp4.ltu.unc")) &&
            values[2] >= UINT64_C(0xffffff80) && values[2] <= UINT64_C(0xffffffff))
            values[2] |= UINT64_C(0xffffffff00000000);
        /* Intel alloc i/l are syntactic partitions of sol; decoder normalizes i=0. */
        if (!strcmp(f->format, "M34") && f->operand_count == 6) {
            if (values[2] > 96 || values[3] > 96 || values[2] + values[3] > 96) continue;
            values[3] += values[2];
            values[2] = 0;
        }
        if (!cdisasm_ia64_form_encode(f->id, values, f->operand_count, (uint8_t)qp, &w, &l)) {
            if (!trial.unresolved || ctx->final) continue;
            w = f->match | (f->predicated ? qp : 0);
            l = f->extension_match;
        }
        if (!trial.unresolved &&
            (cdisasm_ia64_check_operands(f->id, values, f->operand_count, (uint8_t)qp) & (CDISASM_IA64_OPERAND_BAD_VALUE | CDISASM_IA64_OPERAND_BAD_RELATION)))
            continue;
        if (!trial.unresolved && !(cdisasm_ia64_native_profiles(f->id, values, f->operand_count) & (1u << (ctx->processor & 0xffffu)))) continue;
        if ((retained & ~cdisasm_ia64_form_ignored_mask(f, 0)) || (extension & ~cdisasm_ia64_form_ignored_mask(f, 1))) continue;
        out->form = f;
        out->qp = (uint8_t)qp;
        out->word = w | retained;
        out->extension = l | extension;
        out->frame_known = (uint8_t)trial.ia64_frame_known;
        out->frame_pending = (uint8_t)trial.ia64_frame_pending;
        out->inputs = trial.ia64_inputs; out->locals = trial.ia64_locals;
        out->outputs = trial.ia64_outputs; out->rotating = trial.ia64_rotating;
        memcpy(out->values, values, sizeof(values));
        return 1;
    }
    if (register_error.message[0] && ctx->error) *ctx->error = register_error;
    return 0;
}
static void ia_source_frame(xc_context *ctx, const ia_encoding *e)
{
    if (strcmp(e->form->format, "M34")) return;
    ctx->ia64_frame_known = e->frame_known != 0;
    ctx->ia64_frame_pending = e->frame_pending != 0;
    ctx->ia64_inputs = e->inputs; ctx->ia64_locals = e->locals;
    ctx->ia64_outputs = e->outputs; ctx->ia64_rotating = e->rotating;
}
static int ia_check_source_frame(xc_context *ctx, const ia_encoding *e)
{
    cdisasm_ia64_frame frame = {0};
    unsigned j;
    if (!ctx->final || !ctx->ia64_frame_known || ctx->ia64_frame_check != 1) return 1;
    frame.sof = (uint32_t)ctx->ia64_inputs + ctx->ia64_locals + ctx->ia64_outputs;
    frame.sol = (uint32_t)ctx->ia64_inputs + ctx->ia64_locals;
    frame.sor = ctx->ia64_rotating;
    if (cdisasm_ia64_frame_validate(&frame)) return xc_error(ctx, "invalid IA-64 declared frame in strict mode");
    for (j = 0; j < e->form->operand_count; ++j) {
        cdisasm_ia64_register_state reg;
        if (cdisasm_ia64_frame_map_register(&frame, e->form->operand[j].kind, e->values[j], &reg) & CDISASM_IA64_STATE_OUT_OF_FRAME)
            return xc_error(ctx, "IA-64 stacked register r%u is out of frame (sof=%u)", (unsigned)e->values[j], frame.sof);
    }
    return 1;
}
static unsigned ia_unit_index(unsigned unit)
{
    unsigned i = 0;
    while (unit > 1) {
        unit >>= 1;
        ++i;
    }
    return i;
}
static void ia_pack(uint8_t *bytes, unsigned bit, unsigned width, uint64_t value)
{
    unsigned i;
    for (i = 0; i < width; ++i)
        if ((value >> i) & 1u) bytes[(bit + i) / 8] |= (uint8_t)(1u << ((bit + i) % 8));
}
/* Enumerate placements preserving order. Ordinary stops can cross padding
 * between the same source operations. A dependency on generated padding pins
 * its preceding stop immediately after the source operation. */
static int ia_candidate(xc_context *ctx, ia_item *items, unsigned n, unsigned t, unsigned pattern, ia_choice *choice)
{
    const cdisasm_ia64_template *tp = &cdisasm_ia64_templates()[t];
    unsigned slot, k = 0, last = 0, have = 0, padding = 0, stop_seen = 0;
    if (!tp->valid) return 0;
    memset(choice, 0, sizeof(*choice));
    choice->template_value = t;
    for (slot = 0; slot < 3; ++slot) {
        unsigned unit = tp->unit[slot], end = slot;
        ia_encoding *enc;
        if (unit == CDISASM_IA64_UNIT_L) {
            unit = CDISASM_IA64_UNIT_X;
            end = 2;
        }
        if (pattern & (1u << slot)) {
            unsigned before_mask = (1u << slot) - 1u;
            unsigned between = before_mask & ~((1u << (last + 1)) - 1u);
            if (k >= n) return 0;
            enc = &items[k].unit[ia_unit_index(unit)];
            if (!enc->form) return 0;
            if (have) {
                unsigned stops = tp->stop_mask & (between | (1u << last));
                if (!!stops != !!items[k - 1].stop || (stops && (stops & (stops - 1)))) return 0;
                if (items[k - 1].exact_stop && stops != (1u << last)) return 0;
                stop_seen |= stops;
            } else if (tp->stop_mask & before_mask) return 0;
            if (!cdisasm_ia64_check_placement(enc->form->id, (uint8_t)t, (uint8_t)slot, (uint8_t)ctx->ia64_previous_stop, enc->qp)) return 0;
            choice->slot[k] = slot;
            choice->item[k] = k;
            ++k;
            have = 1;
            last = end;
        } else ++padding;
        slot = end;
    }
    if (!k) return 0;
    {
        unsigned tail = tp->stop_mask & ~((1u << last) - 1u);
        if (!!tail != !!items[k - 1].stop || (tail && (tail & (tail - 1)))) return 0;
        if (items[k - 1].exact_stop && tail != (1u << last)) return 0;
        stop_seen |= tail;
    }
    if (stop_seen != tp->stop_mask) return 0;
    choice->count = k;
    choice->padding = padding;
    return 1;
}
static int ia_nop(xc_context *ctx, unsigned unit, ia_encoding *out)
{
    char text[16];
    const char *name = unit == 1 ? "nop.m" : unit == 2 ? "nop.i" : unit == 4 ? "nop.f" : unit == 8 ? "nop.b" : "nop.x";
    snprintf(text, sizeof(text), "%s 0", name);
    return ia_encode(ctx, text, unit, out);
}
static int ia_build_bundle(xc_context *ctx, ia_item *items, const ia_choice *choice,
                           uint8_t bytes[16], cdisasm_ia64_bundle *decoded)
{
    memset(bytes, 0, 16);
    ia_encoding expected[3];
    unsigned slots[3], logical = 0, slot, k = 0;
    const cdisasm_ia64_template *tp = &cdisasm_ia64_templates()[choice->template_value];
    if (ctx->pc & 15u) return xc_error(ctx, "IA-64 bundle address must be aligned to 16 bytes");
    ia_pack(bytes, 0, 5, choice->template_value);
    for (slot = 0; slot < 3; ++slot) {
        unsigned unit = tp->unit[slot], end = slot;
        ia_encoding *e = &expected[logical];
        if (unit == CDISASM_IA64_UNIT_L) {
            unit = CDISASM_IA64_UNIT_X;
            end = 2;
        }
        if (k < choice->count && choice->slot[k] == slot) {
            ctx->line = items[k].line->number;
            if (!ia_encode(ctx, items[k].line->body, unit, e)) return xc_error(ctx, "invalid IA-64 operands or unavailable form: %s", items[k].line->body);
            ia_source_frame(ctx, e);
            if (!ia_check_source_frame(ctx, e)) return 0;
            ++k;
        } else if (!ia_nop(ctx, unit, e)) return xc_error(ctx, "cannot encode IA-64 padding nop");
        if (!cdisasm_ia64_check_placement(e->form->id, (uint8_t)choice->template_value, (uint8_t)slot, (uint8_t)ctx->ia64_previous_stop, e->qp))
            return xc_error(ctx, "IA-64 selected form violates slot/group/stop requirements");
        slots[logical++] = slot;
        ia_pack(bytes, 5 + 41 * end, 41, e->word);
        if (end != slot) ia_pack(bytes, 46, 41, e->extension);
        slot = end;
    }
    if (cdisasm_ia64_decode_bundle(ctx->processor, 64, bytes, 16, ctx->pc, NULL, decoded) != 16 || decoded->template_value != choice->template_value ||
        decoded->stop_mask != tp->stop_mask || decoded->logical_count != logical) {
        /* An unresolved operand may use the form's placeholder bits during
         * layout. Those bits need not encode legal operands (e.g. alloc's new
         * frame). The converged final pass always decodes and checks them. */
        if (!ctx->final) { decoded->stop_mask = tp->stop_mask; return 2; }
        return xc_error(ctx, "IA-64 bundle failed decode-back verification");
    }
    if (ctx->final) {
        unsigned i, j;
        for (i = 0; i < logical; ++i) {
            const ia_encoding *e = &expected[i];
            const cdisasm_ia64_instruction *d = &decoded->instruction[i];
            if (d->form_id != e->form->id || d->qp != e->qp || d->word != e->word || d->extension != e->extension || d->slot_index != slots[i] ||
                d->operand_count != e->form->operand_count)
                return xc_error(ctx, "IA-64 slot identity failed decode-back verification");
            for (j = 0; j < d->operand_count; ++j)
                if (d->operand[j].kind != e->form->operand[j].kind || d->operand[j].value != e->values[j] || d->operand[j].bits != e->form->operand[j].bits ||
                    d->operand[j].is_signed != e->form->operand[j].is_signed || d->operand[j].shift != e->form->operand[j].shift ||
                    ((d->operand[j].kind == 6 || d->operand[j].kind == 29) && d->operand[j].target != ctx->pc + e->values[j]))
                    return xc_error(ctx, "IA-64 typed operand failed decode-back verification");
        }
    }
    return 1;
}

/* The decoder owns the dependency rules. This source map and the decoder's
 * incremental session let the assembler reuse its predicate relationships
 * across bundles and stops. Only pairs ending in the newest bundle are
 * diagnosed, during the final assembly pass. */
static void ia_dependency_restart(ia_dependency_state *state)
{
    cdisasm_ia64_dependency_session_destroy(state->session);
    state->session = NULL;
    state->count = 0;
    state->has_break = 0;
    state->last_automatic = 0;
}

static ia_dependency_state *ia_dependency_state_get(xc_context *ctx)
{
    ia_dependency_state *state = (ia_dependency_state *)ctx->ia64_dependencies;
    if (!state) {
        state = (ia_dependency_state *)xx_mem_alloc(sizeof(*state));
        if (!state) { xc_error(ctx, "out of memory"); return NULL; }
        memset(state, 0, sizeof(*state));
        ctx->ia64_dependencies = state;
    }
    if (state->count && state->last.address + 16 != ctx->pc) ia_dependency_restart(state);
    if (!state->session) {
        cdisasm_ia64_dependency_options options = {0};
        options.flags = CDISASM_IA64_DEP_OPTION_SERIALIZER_ADVICE;
        if (cdisasm_ia64_dependency_session_create(&options, &state->session)) { xc_error(ctx, "out of memory"); return NULL; }
    }
    if (state->count == state->capacity) {
        size_t capacity = state->capacity ? state->capacity * 2 : 16;
        size_t (*lines)[3];
        if (capacity > SIZE_MAX / sizeof(*lines)) {
            xc_error(ctx, "IA-64 dependency sequence is too large"); return NULL;
        }
        lines = (size_t (*)[3])xx_mem_realloc(state->lines, capacity * sizeof(*lines));
        if (!lines) { xc_error(ctx, "out of memory"); return NULL; }
        state->lines = lines;
        state->capacity = capacity;
    }
    return state;
}

typedef struct ia_dependency_scan {
    xc_context *ctx;
    ia_dependency_state *state;
    const cdisasm_ia64_bundle *bundle; /* the newest bundle */
    const uint8_t *taken;
    size_t count, serial;
    unsigned first_slot;
    unsigned mode;
} ia_dependency_scan;

/* Source order is not an execution path across an unconditional transfer.
 * In-flight state from before a known-taken short branch or rfi is not
 * carried to the instructions listed after it. */
static int ia_breaks_path(const cdisasm_ia64_instruction *instruction, const uint8_t *taken)
{
    return taken[instruction->slot_index] == CDISASM_IA64_EFFECT_TRUE ||
           !strcmp(cdisasm_ia64_forms()[instruction->form_id - 1].name, "rfi");
}

/* Is there such a transfer strictly between the two instructions? Only the
 * newest one before the second instruction has to be looked at. */
static int ia_path_broken(const ia_dependency_scan *scan, const cdisasm_ia64_dependency *dependency)
{
    const ia_dependency_state *state = scan->state;
    size_t bundle = 0;
    unsigned i, slot = 0;
    int found = 0;
    for (i = 0; i < scan->bundle->logical_count; ++i) {
        const cdisasm_ia64_instruction *instruction = &scan->bundle->instruction[i];
        if (instruction->slot_index >= dependency->second.slot || !ia_breaks_path(instruction, scan->taken)) continue;
        found = 1; bundle = state->count; slot = instruction->slot_index;
    }
    if (!found && state->has_break) { found = 1; bundle = state->break_bundle; slot = state->break_slot; }
    return found && (bundle > dependency->first.bundle_index ||
                     (bundle == dependency->first.bundle_index && slot > dependency->first.slot));
}

static void CDISASM_CALL ia_dependency_found(const cdisasm_ia64_dependency *dependency, void *user)
{
    ia_dependency_scan *scan = (ia_dependency_scan *)user;
    xc_context *ctx = scan->ctx;
    xxasm_diagnostic message;
    const char *name;
    int serial = dependency->kind == CDISASM_IA64_DEP_SERIALIZER || dependency->semantics >= CDISASM_IA64_DEP_DATA;
    if (dependency->second.bundle_index != scan->state->count) return;
    if (serial && ia_path_broken(scan, dependency)) return;
    /* A serialization requirement is met by srlz.d/srlz.i, never by a stop
     * alone (SDM2 section3.2 pp2:17-19). Automatic layout places only the
     * stops an already written srlz needs; it never adds instructions. */
    if (serial && !((scan->mode & IA_DEP_AUTOMATIC) && dependency->remedy == CDISASM_IA64_DEP_REMEDY_GROUP)) {
        if (dependency->kind == CDISASM_IA64_DEP_SERIALIZER) return;
        ++scan->serial;
        if (!(scan->mode & IA_DEP_DIAGNOSE_SERIAL) || !ctx->final) return;
    } else {
        ++scan->count;
        if (dependency->second.slot < scan->first_slot) scan->first_slot = dependency->second.slot;
        if (!(scan->mode & IA_DEP_DIAGNOSE) || !ctx->final) return;
    }
    memset(&message, 0, sizeof(message));
    message.line = scan->state->lines[dependency->second.bundle_index][dependency->second.slot];
    message.related_line = scan->state->lines[dependency->first.bundle_index][dependency->first.slot];
    message.resource_id = dependency->resource_id;
    message.resource_index = dependency->resource_index;
    message.kind = dependency->kind;
    message.confidence = dependency->confidence;
    message.semantics = dependency->semantics;
    message.severity = ctx->ia64_dependency_error ? XXASM_DIAGNOSTIC_ERROR : XXASM_DIAGNOSTIC_WARNING;
    name = cdisasm_ia64_dependency_resource_name(dependency->resource_id);
    snprintf(message.message, sizeof(message.message), "IA-64 %s %s dependency on %s[%u] with line %zu%s (SDM%s p%s:%u)",
             dependency->confidence == CDISASM_IA64_DEP_POSSIBLE ? "possible" : "definite",
             dependency->kind == CDISASM_IA64_DEP_RAW ? "RAW" : dependency->kind == CDISASM_IA64_DEP_WAW ? "WAW" : "WAR",
             name ? name : "resource", (unsigned)dependency->resource_index, message.related_line,
             !serial ? "" : dependency->semantics == CDISASM_IA64_DEP_INSTR ? " needs instruction serialization (srlz.i)" :
             dependency->semantics == CDISASM_IA64_DEP_DATA ? " needs data serialization (srlz.d)" :
             " needs data serialization (srlz.d, special case)",
             dependency->source_update ? "-U" : "3", dependency->source_update ? "" : "3", (unsigned)dependency->manual_page);
    if (ctx->diagnostic) ctx->diagnostic(&message, ctx->diagnostic_user);
    if (ctx->ia64_dependency_error && ctx->error && !ctx->error->message[0]) {
        ctx->error->line = message.line;
        snprintf(ctx->error->message, sizeof(ctx->error->message), "%s", message.message);
    }
}

/* Analyzes the bundle after the retained path. With commit it becomes part
 * of that path (ia_dependency_keep completes this); otherwise the path is
 * left as it was. */
static int ia_dependency_check(xc_context *ctx, ia_item *items, const ia_choice *choice,
                               const cdisasm_ia64_bundle *bundle, unsigned mode,
                               unsigned *first_slot, int commit)
{
    ia_dependency_state *state = ia_dependency_state_get(ctx);
    ia_dependency_scan scan;
    uint8_t taken[3];
    /* A label is a possible branch target: what was learned on the way down
     * to it (predicate values and relations, index registers) need not hold
     * for the other way in. The group and unserialized writers of the
     * fall-through path remain. Padding bundles carry no label. */
    uint32_t issues, entry = items && ctx->ia64_entry_join ? CDISASM_IA64_DEP_APPEND_JOIN : 0;
    unsigned i;
    if (!state) return -1;
    memset(state->lines[state->count], 0, sizeof(*state->lines));
    for (i = 0; i < choice->count; ++i) state->lines[state->count][choice->slot[i]] = items[i].line->number;
    /* Padding participates in the architectural dependency rules. Attribute
     * its diagnostics to the following source operation, or the preceding one
     * for trailing padding, rather than exposing synthetic line zero. */
    for (i = 0; i < 3; ++i) if (!state->lines[state->count][i]) {
        unsigned k;
        size_t line = ctx->line;
        for (k = 0; k < choice->count; ++k) {
            line = items[k].line->number;
            if (choice->slot[k] > i) break;
        }
        state->lines[state->count][i] = line;
    }
    memset(taken, CDISASM_IA64_EFFECT_UNKNOWN, sizeof(taken));
    for (i = 0; i < bundle->logical_count; ++i) {
        const cdisasm_ia64_instruction *instruction = &bundle->instruction[i];
        const char *name = cdisasm_ia64_forms()[instruction->form_id - 1].name;
        /* SDM1 3.4 p1:40: only a taken short branch creates an implicit
         * boundary. Loop branches depend on LC/EC and brl needs its stop.
         * br.ia is taken unconditionally (SDM3 br p3:21). */
        if (!instruction->qp && (!strncmp(name, "br.cond", 7) || !strncmp(name, "br.call", 7) ||
            !strncmp(name, "br.ret", 6) || !strncmp(name, "br.ia", 5)))
            taken[instruction->slot_index] = CDISASM_IA64_EFFECT_TRUE;
    }
    memset(&scan, 0, sizeof(scan));
    scan.ctx = ctx; scan.state = state; scan.first_slot = 3; scan.mode = mode;
    scan.bundle = bundle; scan.taken = taken;
    if (commit && cdisasm_ia64_dependency_session_mark(state->session)) {
        xc_error(ctx, "IA-64 dependency analysis failed"); return -1;
    }
    issues = cdisasm_ia64_dependency_session_append(state->session, bundle, taken, entry | (commit ? 0 : CDISASM_IA64_DEP_APPEND_PROBE),
                                                    ia_dependency_found, &scan, NULL);
    if (issues & (CDISASM_IA64_DEP_BAD_ARGUMENT | CDISASM_IA64_DEP_BAD_INSTRUCTION | CDISASM_IA64_DEP_NO_MEMORY)) {
        /* Nothing was appended, or memory ran out part way: start afresh. */
        ia_dependency_restart(state);
        xc_error(ctx, "IA-64 dependency analysis failed (0x%x)", (unsigned)issues); return -1;
    }
    if (commit) {
        state->last = *bundle;
        memcpy(state->last_taken, taken, sizeof(taken));
        state->last_entry = entry;
    }
    /* INCOMPLETE is not a dependency-free certificate. The supported subset is
     * documented; this encoder cannot establish execution-state legality. */
    *first_slot = scan.first_slot;
    state->serial_found = scan.serial ? 1u : 0u;
    return scan.count ? 1 : 0;
}

/* Takes back the bundle a committing ia_dependency_check appended. */
static void ia_dependency_drop(ia_dependency_state *state)
{
    if (state->session && cdisasm_ia64_dependency_session_rollback(state->session)) ia_dependency_restart(state);
    state->last_automatic = 0; /* state->last no longer describes the path */
}

static void ia_dependency_keep(ia_dependency_state *state, int automatic)
{
    unsigned i;
    for (i = 0; i < state->last.logical_count; ++i)
        if (ia_breaks_path(&state->last.instruction[i], state->last_taken)) {
            state->has_break = 1;
            state->break_bundle = state->count;
            state->break_slot = state->last.instruction[i].slot_index;
        }
    ++state->count;
    state->last_automatic = automatic;
}

static int ia_emit_bundle(xc_context *ctx, ia_item *items, const ia_choice *choice, int automatic)
{
    uint8_t bytes[16];
    cdisasm_ia64_bundle decoded;
    unsigned first_slot;
    int dependencies, built;
    ia_dependency_state *state;
    built = ia_build_bundle(ctx, items, choice, bytes, &decoded);
    if (!built) return 0;
    if (built == 2) {
        state = (ia_dependency_state *)ctx->ia64_dependencies;
        if (state) ia_dependency_restart(state);
        ctx->ia64_previous_stop = (decoded.stop_mask & 4u) != 0;
        return xc_append(ctx, bytes, 16);
    }
    dependencies = ia_dependency_check(ctx, items, choice, &decoded,
                                       (automatic ? IA_DEP_AUTOMATIC : IA_DEP_DIAGNOSE) | IA_DEP_DIAGNOSE_SERIAL, &first_slot, 1);
    if (dependencies < 0) return 0;
    state = (ia_dependency_state *)ctx->ia64_dependencies;
    if (dependencies && !automatic && ctx->final && ctx->ia64_dependency_error) { ia_dependency_drop(state); return 0; }
    if (dependencies && automatic) {
        ia_dependency_drop(state);
        return xc_error(ctx, "IA-64 automatic bundle still has an unresolved dependency");
    }
    /* A missing srlz is reported in both layout modes; the error option
     * rejects it as it rejects a missing stop under .explicit. */
    if ((state->serial_found && ctx->final && ctx->ia64_dependency_error) || !xc_append(ctx, bytes, 16)) {
        ia_dependency_drop(state);
        return 0;
    }
    ia_dependency_keep(state, automatic);
    ctx->ia64_previous_stop = (decoded.stop_mask & 4u) != 0;
    return 1;
}

static int ia_stop_before(xc_context *ctx)
{
    ia_dependency_state *state = (ia_dependency_state *)ctx->ia64_dependencies;
    if (ctx->ia64_previous_stop) return xc_error(ctx, "IA-64 dependency cannot be resolved by another preceding stop");
    if (state && state->count && state->last_automatic) {
        cdisasm_ia64_bundle *previous = &state->last;
        uint32_t issues;
        if (!xc_ia64_patch_stop(ctx)) return 0;
        previous->bytes[0] |= 1u;
        previous->template_value |= 1u;
        previous->stop_mask |= 4u;
        previous->instruction[previous->logical_count - 1].stop_after = 1;
        /* Replace the newest bundle of the analyzed path by its patched
         * form. Its own reports were already handled when it was emitted. */
        issues = cdisasm_ia64_dependency_session_rollback(state->session);
        if (!issues) issues = cdisasm_ia64_dependency_session_append(state->session, previous, state->last_taken, state->last_entry, NULL, NULL, NULL);
        if (issues & (CDISASM_IA64_DEP_BAD_ARGUMENT | CDISASM_IA64_DEP_BAD_INSTRUCTION | CDISASM_IA64_DEP_NO_MEMORY)) {
            ia_dependency_restart(state);
            return xc_error(ctx, "IA-64 dependency analysis failed (0x%x)", (unsigned)issues);
        }
        ctx->ia64_previous_stop = true;
        return 1;
    }
    /* An explicit bundle is immutable. A padding-only boundary is usable only
     * if those nops can legally share its final group. For example, the CFM
     * rows still apply to predicated nop instructions (SDM3 pp3:376,389,394). */
    {
        ia_choice padding = {0};
        uint8_t bytes[16];
        cdisasm_ia64_bundle decoded;
        xc_context probe = *ctx;
        unsigned first_slot;
        int dependencies;
        padding.template_value = 1;
        if (!ia_build_bundle(&probe, NULL, &padding, bytes, &decoded)) return 0;
        dependencies = ia_dependency_check(ctx, NULL, &padding, &decoded, IA_DEP_AUTOMATIC, &first_slot, 0);
        if (dependencies < 0) return 0;
        if (dependencies)
            return xc_error(ctx, "IA-64 automatic boundary after explicit code has a dependency; end the explicit bundle with ;;");
        return ia_emit_bundle(ctx, NULL, &padding, 1);
    }
}

static int ia_prepare(xc_context *ctx, ia_item *item)
{
    unsigned i, found = 0;
    xc_context probe = *ctx;
    xxasm_error error = {0}, saved = {0};
    probe.error = &error;
    probe.ia64_layout_probe = true;
    ctx->line = item->line->number;
    probe.line = ctx->line;
    for (i = 0; i < 6; ++i) {
        memset(&item->unit[i], 0, sizeof(item->unit[i]));
        if (i != 4 && ia_encode(&probe, item->line->body, 1u << i, &item->unit[i])) found = 1;
        if (error.message[0]) saved = error;
    }
    if (!found && saved.message[0]) return xc_error(ctx, "%s", saved.message);
    return found ? 1 : xc_error(ctx, "invalid IA-64 mnemonic, operands or profile: %s", item->line->body);
}
/* A bounded six-instruction lookahead minimizes bundle count, padding, then
 * template/slot order. Each recursive step consumes at least one operation. */
typedef struct ia_memo {
    unsigned score, pads;
    ia_choice choice;
} ia_memo;
static unsigned ia_plan_inner(xc_context *ctx, ia_item *items, unsigned n, unsigned *pads, ia_choice *first, ia_memo memo[IA_WINDOW + 1][2])
{
    unsigned best = 100, bestpad = 100, t, pattern;
    ia_memo *entry = &memo[n][ctx->ia64_previous_stop ? 1 : 0];
    if (entry->score) {
        *pads = entry->pads;
        *first = entry->choice;
        return entry->score;
    }
    for (t = 0; t < 32; ++t)
        for (pattern = 1; pattern < 8; ++pattern) {
            ia_choice choice, next;
            unsigned restpad = 0, score, pad;
            xc_context tail = *ctx;
            /* Do not introduce an L+X operation solely as automatic padding. */
            if ((t == 4 || t == 5) && !(pattern & 2u)) continue;
            if (!ia_candidate(ctx, items, n, t, pattern, &choice)) continue;
            tail.ia64_previous_stop = (cdisasm_ia64_templates()[t].stop_mask & 4u) != 0;
            score = 1 + (choice.count < n ? ia_plan_inner(&tail, items + choice.count, n - choice.count, &restpad, &next, memo) : 0);
            pad = choice.padding + restpad;
            if (score < best || (score == best && pad < bestpad)) {
                best = score;
                bestpad = pad;
                *first = choice;
            }
        }
    *pads = bestpad;
    entry->score = best;
    entry->pads = bestpad;
    if (best < 100) entry->choice = *first;
    return best;
}
static unsigned ia_plan(xc_context *ctx, ia_item *items, unsigned n, unsigned *pads, ia_choice *first)
{
    ia_memo memo[IA_WINDOW + 1][2] = {0};
    return ia_plan_inner(ctx, items, n, pads, first, memo);
}
int xc_ia64_run(xc_context *ctx, xc_line *lines, size_t count, size_t *used)
{
    ia_item items[IA_WINDOW];
    unsigned n = 0, i, pads;
    size_t pos = 0;
    uint64_t start = ctx->pc;
    ia_choice choice;
    int explicit_bundle = !strcmp(lines[0].body, "{");
    const char *template_name = NULL;
    xc_context scan;
    /* Branch targets are bundle addresses, so a label inside a braced bundle
     * joins only when it names slot 0 (handled below). */
    ctx->ia64_entry_join = xc_ia64_entry_label(ctx, lines, start) != 0;
    scan = *ctx;
    memset(items, 0, sizeof(items));
    if (explicit_bundle) {
        pos = 1;
        if (pos >= count || lines[pos].body[0] != '.') return xc_error(ctx, "explicit IA-64 bundle requires a template");
        template_name = lines[pos++].body + 1;
    }
    while (pos < count) {
        xc_line *line = &lines[pos];
        if (line->equ || (!explicit_bundle && pos && line->symbol != SIZE_MAX)) break;
        if (!*line->body) {
            ++pos;
            continue;
        }
        if (!strcmp(line->body, ";;")) {
            if (!n || items[n - 1].stop) return xc_error(ctx, "IA-64 stop requires a preceding instruction");
            items[n - 1].stop = 1;
            items[n - 1].end = ++pos;
            continue;
        }
        if (explicit_bundle && !strcmp(line->body, "}")) {
            ++pos;
            break;
        }
        if (!xc_ia64_is_code(line->body) || !strcmp(line->body, "{")) break;
        if (!strcmp(line->body, "}")) return xc_error(ctx, "unmatched IA-64 closing brace");
        if (n == IA_WINDOW) break;
        items[n].line = line;
        items[n].end = pos + 1;
        if (!ia_prepare(&scan, &items[n])) return 0;
        for (i = 0; i < 6; ++i) if (items[n].unit[i].form) {
            ia_source_frame(&scan, &items[n].unit[i]);
            break;
        }
        ++n;
        ++pos;
    }
    if (explicit_bundle) {
        int found = 0;
        if (!pos || strcmp(lines[pos - 1].body, "}")) return xc_error(ctx, "unterminated or overfull IA-64 bundle");
        if (n > 3) return xc_error(ctx, "too many instructions in IA-64 bundle");
        for (i = 0; i < 32; ++i) {
            const cdisasm_ia64_template *t = &cdisasm_ia64_templates()[i];
            unsigned pattern = 0, slot = 0, j;
            if (!t->valid || !xc_equal(template_name, t->name)) continue;
            for (j = 0; j < n && slot < 3; ++j) {
                pattern |= 1u << slot;
                slot += t->unit[slot] == 16 ? 2 : 1;
            }
            if (j != n) continue;
            if (!n) {
                memset(&choice, 0, sizeof(choice));
                choice.template_value = i;
                if (t->stop_mask) continue;
                found = 1;
                break;
            }
            if (ia_candidate(ctx, items, n, i, pattern, &choice) && choice.count == n) {
                found = 1;
                break;
            }
        }
        if (!found) return xc_error(ctx, "invalid IA-64 template, slot placement or stop pattern");
        for (size_t label = 1; label < pos; ++label)
            if (lines[label].symbol != SIZE_MAX) {
                unsigned logical = 0;
                while (logical < n && items[logical].line < &lines[label]) ++logical;
                if (logical >= n) return xc_error(ctx, "label must identify an instruction slot inside a bundle");
                xc_bind_symbol(ctx, lines[label].symbol, ctx->pc + choice.slot[logical]);
                if (!choice.slot[logical]) ctx->ia64_entry_join = true;
            }
        *used = pos;
    } else {
        if (!n) return xc_error(ctx, "expected IA-64 instruction");
        /* Supply the public recipe's mandatory trailing stops before layout.
         * SDM3 Rev2.3 brl pp3:30-31, bsw p3:34, clrrrb p3:37,
         * cover p3:48, itc pp3:147-148, ptc.g/ga pp3:231-232 and
         * rfi pp3:236-237; SDM-U V3-E pp149-150 confirms itc's stop.
         * This supplies group boundaries, not instruction/data serialization.
         * The placement checker still requires the stop
         * immediately after the instruction; it cannot move across padding.
         * Wait until source stops have been parsed so an explicit ;; remains
         * valid. Explicit mode and braced bundles retain their written stops. */
        if (!ctx->ia64_explicit)
            for (i = 0; i < n; ++i) {
                unsigned requirements = 0;
                for (unsigned unit = 0; unit < 6; ++unit)
                    if (items[i].unit[unit].form) requirements |= items[i].unit[unit].form->requirements;
                if (requirements & CDISASM_IA64_REQUIRE_STOP_AFTER) items[i].stop = 1;
                /* alloc/loadrs/flushrs must begin a group (SDM3 pp3:16,
                 * 3:167,3:76). Supply this boundary before placement search:
                 * an impossible layout cannot reach dependency analysis.
                 * Preserve an existing boundary and explicit bundle bytes. */
                if (requirements & CDISASM_IA64_REQUIRE_GROUP_FIRST) {
                    if (i) items[i - 1].stop = 1;
                    else if (!ctx->ia64_previous_stop && !ia_stop_before(ctx)) return 0;
                }
            }
        for (;;) {
            unsigned slot, k;
            int dependencies;
            uint8_t bytes[16];
            cdisasm_ia64_bundle decoded;
            xc_context probe;
            if (ia_plan(ctx, items, n, &pads, &choice) >= 100)
                return xc_error(ctx, "IA-64 placement or required stop cannot be represented; write ;; explicitly");
            if (ctx->ia64_explicit) break;
            probe = *ctx;
            dependencies = ia_build_bundle(&probe, items, &choice, bytes, &decoded);
            if (!dependencies) return 0;
            if (dependencies == 2) break;
            dependencies = ia_dependency_check(ctx, items, &choice, &decoded, IA_DEP_AUTOMATIC, &slot, 0);
            if (dependencies < 0) return 0;
            if (!dependencies) break;
            for (k = 0; k < choice.count && choice.slot[k] < slot; ++k) { }
            if (k) {
                int padding = k == choice.count || choice.slot[k] != slot;
                /* A stop requested for a source consumer may float past
                 * padding. If the padding itself depends on the producer,
                 * strengthen the request and retry with an immediate stop. */
                if (items[k - 1].stop && (!padding || items[k - 1].exact_stop))
                    return xc_error(ctx, "IA-64 dependency cannot be resolved by another stop");
                items[k - 1].stop = 1;
                if (padding) items[k - 1].exact_stop = 1;
            }
            else if (!ia_stop_before(ctx)) return 0;
        }
        xc_ia64_bind_prefix(ctx, lines, start);
        *used = items[choice.count - 1].end;
    }
    return ia_emit_bundle(ctx, items, &choice, !explicit_bundle && !ctx->ia64_explicit);
}
#else
void xc_ia64_reset(xc_context *ctx) { (void)ctx; }
int xc_ia64_directive(xc_context *ctx, const char *name, char *text)
{
    (void)ctx; (void)name; (void)text;
    return -1;
}
int xc_ia64_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "IA-64 backend is disabled");
}
int xc_ia64_is_code(const char *text)
{
    (void)text;
    return 0;
}
int xc_ia64_run(xc_context *ctx, xc_line *lines, size_t count, size_t *used)
{
    (void)lines;
    (void)count;
    (void)used;
    return xc_error(ctx, "IA-64 backend is disabled");
}
#endif
