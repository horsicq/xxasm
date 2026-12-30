/* Copyright (c) 2026 hors<horsicq@gmail.com> */

#include "xxasm_internal.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>
#include <stdlib.h>

#define XC_DEFAULT_LIMIT ((size_t)64 * 1024 * 1024)
#define XC_SOURCE_LIMIT ((size_t)16 * 1024 * 1024)
#define XC_PASS_LIMIT 128

typedef struct xc_symbol {
    char *name;
    uint64_t value;
    bool known;
    size_t local_line; /* SPU numeric label definition; zero for named symbols. */
    size_t length;     /* strlen(name). */
    uint64_t hash;     /* xc_symbol_hash(name, length). */
    size_t next;       /* Next symbol of the same name in definition order, or SIZE_MAX. */
    size_t last;       /* First symbol of a name only: the last symbol of that name. */
    bool named;        /* First symbol of a name only: one of them is not a numeric label. */
    size_t scan;       /* First numeric label of a number only: the last one at or before */
    size_t scan_line;  /* ... this source line (SIZE_MAX: none), see xc_expr_atom. */
    bool bound;        /* A parsed source line defines this symbol ... */
    bool equ;          /* ... as an `equ` constant (else as a label). */
} xc_symbol;



typedef struct xc_program {
    xc_line *lines;
    size_t count;
    size_t line_capacity;
    xc_symbol *symbols;
    size_t symbol_count;
    size_t symbol_capacity;
    size_t *symbol_index; /* Open-addressing hash of names: index + 1 of the first symbol of a name, 0 = free. */
    size_t symbol_slots;  /* Power of two, at least twice the number of distinct names. */
    xxasm_options options;
    uint8_t *output;
    size_t capacity;
    size_t offset;
    uint64_t origin;
    uint64_t motorola_location_reads; /* Accumulates across nested lists and count expressions. */
    bool org_seen;
    bool changed;
} xc_program;

typedef struct xc_expr {
    xc_context *ctx;
    const char *cursor;
    unsigned depth;
} xc_expr;

int xc_error(xc_context *ctx, const char *format, ...)
{
    if (ctx->error && !ctx->error->message[0]) {
        va_list args;
        ctx->error->line = ctx->line;
        va_start(args, format);
        vsnprintf(ctx->error->message, sizeof(ctx->error->message), format, args);
        va_end(args);
    }
    return 0;
}

static char *xc_copy_n(const char *text, size_t size)
{
    char *copy = (char *)xx_mem_alloc(size + 1);
    if (copy) {
        xx_mem_copy(copy, text, size);
        copy[size] = 0;
    }
    return copy;
}

int xc_equal(const char *left, const char *right)
{
    while (*left && *right) {
        if (tolower((unsigned char)*left++) != tolower((unsigned char)*right++)) return 0;
    }
    return *left == *right;
}

char *xc_trim(char *text)
{
    size_t length;
    while (isspace((unsigned char)*text)) ++text;
    length = strlen(text);
    while (length && isspace((unsigned char)text[length - 1])) text[--length] = 0;
    return text;
}

static bool xc_name_first(char ch)
{
    return isalpha((unsigned char)ch) || ch == '_' || ch == '.' || ch == '?';
}

static bool xc_name_char(char ch)
{
    return xc_name_first(ch) || isdigit((unsigned char)ch);
}

static bool xc_dot_location(const xc_context *ctx)
{
    uint32_t group = CDISASM_CPU_GROUP_OF(ctx->processor);
    return group == CDISASM_CPU_GROUP_PPC || group == CDISASM_CPU_GROUP_SPU || group == CDISASM_CPU_GROUP_CRIS;
}

static void xc_parse_processor_context(xc_context *ctx, const char *text);

/* AF' is a register token only when bounded as a whole operand. */
static int xc_af_prime(const char *begin, const char *quote)
{
    return quote - begin >= 2 && tolower((unsigned char)quote[-2]) == 'a' &&
           tolower((unsigned char)quote[-1]) == 'f' &&
           (quote - begin == 2 || isspace((unsigned char)quote[-3]) || quote[-3] == ',') &&
           (!quote[1] || isspace((unsigned char)quote[1]) || quote[1] == ',' || quote[1] == ';' ||
            (quote[1] == '/' && quote[2] == '/'));
}

#if XXASM_USE_XLM
#define XC_XLM_LINE(ctx) XC_IS_XLM(ctx)
#else
#define XC_XLM_LINE(ctx) 0
#endif
#if XXASM_USE_ELC
#define XC_ELC_LINE(ctx) XC_IS_ELC(ctx)
#else
#define XC_ELC_LINE(ctx) 0
#endif
/* The initial parser preserves '#' as a comment: ARM immediates use it. */
static int xc_strip_comment(xc_context *ctx, char *text)
{
    const char *begin = text;
#if XXASM_USE_FCODE
    if (XC_IS_FCODE(ctx)) {
        /* FCode: a comment starts at a ';' that begins a word, a string at a
         * '"' that begins a word (token names hold both: b(;), b(")). */
        int word_start = 1;
        for (; *text; ++text) {
            if (word_start && *text == ';') {
                *text = 0;
                return 1;
            }
            if (word_start && *text == '"') {
                for (++text; *text && *text != '"'; ++text)
                    if (*text == '\\' && text[1]) ++text;
                if (!*text) return xc_error(ctx, "unterminated string");
            }
            word_start = isspace((unsigned char)*text) || *text == ',';
        }
        return 1;
    }
#endif
#if XXASM_USE_LUAU
    if (XC_IS_LUAU(ctx)) {
        /* Luau listings quote string annotations without escapes ("['a;b']"):
         * a "['" annotation runs to the last quote of the line. ';' and '//'
         * start comments elsewhere. */
        char *last = strrchr(text, '\'');
        char *p;
        for (p = text; *p; ++p) {
            if (*p == '[' && p[1] == '\'' && last != NULL && last > p + 1) {
                p = last;
                continue;
            }
            if (*p == ';' || (*p == '/' && p[1] == '/')) {
                *p = 0;
                break;
            }
        }
        (void)begin;
        return 1;
    }
#endif
#if XXASM_USE_TCL
    if (XC_IS_TCL(ctx)) {
        /* Tcl: the disassembler's comment ('#', any text) or ';' */
        for (; *text; ++text) {
            if (*text == '#' || *text == ';') {
                *text = 0;
                break;
            }
        }
        return 1;
    }
#endif
#if XXASM_USE_XLM
    if (XC_IS_XLM(ctx)) {
        int in_string = 0;
        for (; *text; ++text) {
            if (*text == '"') in_string = !in_string;
            else if (*text == ';' && !in_string) {
                *text = 0;
                return 1;
            }
        }
        return in_string ? xc_error(ctx, "unterminated string") : 1;
    }
#endif
    {
        /* Motorola: a line whose first non-blank character is '*' is a comment. */
        char *p = text;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '*') {
            *text = 0;
            return 1;
        }
    }
    char quote = 0;
    for (; *text; ++text) {
        if (quote) {
            if (*text == '\\' && text[1]) ++text;
            else if (*text == quote) quote = 0;
        } else if (*text == '\'' && xc_af_prime(begin, text)) {
            /* Preserve the bounded AF token before processor expressions resolve.
             * Only the Z80 operand parser accepts it as a register. */
        } else if (*text == '\'' || *text == '"') quote = *text;
        else if ((*text == ';' && CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_IA64 &&
                  CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_HEXAGON) || (*text == '/' && text[1] == '/') || (*text == '!' && CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPARC) || (*text == '!' && CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SH) ||
                 (*text == '#' && (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_PPC || CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPU || CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_IA64))) {
            *text = 0;
            return 1;
        }
    }
    return quote ? xc_error(ctx, "unterminated string") : 1;
}

static int xc_split_impl(char *text, char **parts, size_t capacity, int af_prime)
{
    char stack[64], quote = 0;
    size_t depth = 0, count = 0;
    char *start = text;
    if (!*xc_trim(text)) return 0;
    for (;;) {
        char ch = *text;
        if (quote) {
            if (ch == '\\' && text[1]) ++text;
            else if (ch == quote) quote = 0;
            else if (!ch) return -1;
        } else if (ch == '\'' && af_prime && xc_af_prime(start, text)) {
            /* Z80 alternate AF register. */
        } else if (ch == '\'' || ch == '"') quote = ch;
        else if (ch == '(' || ch == '[' || ch == '{') {
            if (depth == sizeof(stack)) return -1;
            stack[depth++] = ch;
        } else if (ch == ')' || ch == ']' || ch == '}') {
            char expected = ch == ')' ? '(' : ch == ']' ? '[' : '{';
            if (!depth || stack[--depth] != expected) return -1;
        } else if ((!ch || ch == ',') && !depth) {
            if (count == capacity) return -1;
            *text = 0;
            parts[count] = xc_trim(start);
            if (!*parts[count++]) return -1;
            if (!ch) return (int)count;
            start = text + 1;
        } else if (!ch) return -1;
        ++text;
    }
}

int xc_split(char *text, char **parts, size_t capacity)
{
    return xc_split_impl(text, parts, capacity, 0);
}

const char *xc_last_unquoted(const char *text, const char *delimiters)
{
    const char *last = NULL;
    char quote = 0;
    for (; *text; ++text) {
        if (quote) {
            if (*text == '\\' && text[1]) ++text;
            else if (*text == quote) quote = 0;
        } else if (*text == '\'' || *text == '"') quote = *text;
        else if (strchr(delimiters, *text)) last = text;
    }
    return last;
}

int xc_emit(xc_context *ctx, uint64_t value, unsigned size)
{
    unsigned index;
    if (size > 8 || ctx->size + size > sizeof(ctx->bytes)) return xc_error(ctx, "instruction too long");
    for (index = 0; index < size; ++index) ctx->bytes[ctx->size++] = (uint8_t)(value >> (index * 8));
    return 1;
}

static void xc_space(xc_expr *expr)
{
    while (isspace((unsigned char)*expr->cursor)) ++expr->cursor;
}

static int xc_digit(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    ch = (char)tolower((unsigned char)ch);
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

static int xc_escape(xc_context *ctx, const char **cursor, uint8_t *value)
{
    unsigned char ch = (unsigned char)*(*cursor)++;
    if (!ch) return xc_error(ctx, "unterminated string escape");
    if (ch != '\\') {
        *value = ch;
        return 1;
    }
    ch = (unsigned char)*(*cursor)++;
    switch (ch) {
        case 'n': *value = '\n'; break;
        case 'r': *value = '\r'; break;
        case 't': *value = '\t'; break;
        case '0': *value = 0; break;
        case '\\':
        case '\'':
        case '"': *value = ch; break;
        case 'x': {
            int a = xc_digit((*cursor)[0]);
            int b = (*cursor)[0] ? xc_digit((*cursor)[1]) : -1;
            if (a < 0 || b < 0) return xc_error(ctx, "\\x requires two hexadecimal digits");
            *value = (uint8_t)(a * 16 + b);
            *cursor += 2;
            break;
        }
        default: return xc_error(ctx, "unknown string escape");
    }
    return 1;
}

static int xc_expr_binary(xc_expr *expr, int minimum, uint64_t *value);

/* Symbol names are case-sensitive; FNV-1a over the bytes. */
static uint64_t xc_symbol_hash(const char *name, size_t length)
{
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    size_t index;
    for (index = 0; index < length; ++index) hash = (hash ^ (unsigned char)name[index]) * UINT64_C(0x100000001b3);
    return hash;
}

/* The first symbol (in definition order) of this exact name, or SIZE_MAX.
 * Later symbols of the same name (SPU numeric labels) follow through `next`. */
static size_t xc_symbol_find(const xc_program *program, const char *name, size_t length)
{
    uint64_t hash;
    size_t slot;
    if (!program->symbol_slots) return SIZE_MAX;
    hash = xc_symbol_hash(name, length);
    for (slot = (size_t)hash & (program->symbol_slots - 1);; slot = (slot + 1) & (program->symbol_slots - 1)) {
        size_t entry = program->symbol_index[slot];
        const xc_symbol *symbol;
        if (!entry) return SIZE_MAX;
        symbol = &program->symbols[entry - 1];
        if (symbol->hash == hash && symbol->length == length && !memcmp(symbol->name, name, length)) return entry - 1;
    }
}

/* Leading-zero integer literals ("0777", "-0953") follow the reference
 * assembler of the processor family. GNU as and LLVM read them as octal (an 8
 * or 9 is an error) for every family listed here. All other families keep
 * decimal: x86 (NASM syntax), the Motorola/MOS/Zilog 8-bit families, the
 * targets whose GNU assembler reads suffixed numbers and plain decimal (RL78,
 * RX, TMS320C3x/C4x, TMS320C54x, Z80), families without a checked reference,
 * and all bytecode formats. Explicit forms (0x, 0o, 0b, ...h, ...b) are the
 * same for every processor. */
static bool xc_leading_zero_octal(const xc_context *ctx)
{
    switch (CDISASM_CPU_GROUP_OF(ctx->processor)) {
        case CDISASM_CPU_GROUP_ARM: case CDISASM_CPU_GROUP_MIPS: case CDISASM_CPU_GROUP_M68K: case CDISASM_CPU_GROUP_PPC:
        case CDISASM_CPU_GROUP_SPU: case CDISASM_CPU_GROUP_IA64: case CDISASM_CPU_GROUP_XGATE: case CDISASM_CPU_GROUP_TIC6X:
        case CDISASM_CPU_GROUP_S12Z: case CDISASM_CPU_GROUP_OR1K: case CDISASM_CPU_GROUP_MICROBLAZE: case CDISASM_CPU_GROUP_M32C:
        case CDISASM_CPU_GROUP_CSKY: case CDISASM_CPU_GROUP_ARC: case CDISASM_CPU_GROUP_Z8000: case CDISASM_CPU_GROUP_XTENSA:
        case CDISASM_CPU_GROUP_VE: case CDISASM_CPU_GROUP_VAX: case CDISASM_CPU_GROUP_V850: case CDISASM_CPU_GROUP_SPARC:
        case CDISASM_CPU_GROUP_SH: case CDISASM_CPU_GROUP_PDP11: case CDISASM_CPU_GROUP_MSP430: case CDISASM_CPU_GROUP_M32R:
        case CDISASM_CPU_GROUP_LANAI: case CDISASM_CPU_GROUP_HPPA: case CDISASM_CPU_GROUP_HEXAGON: case CDISASM_CPU_GROUP_H8300:
        case CDISASM_CPU_GROUP_CRIS: case CDISASM_CPU_GROUP_AVR: case CDISASM_CPU_GROUP_AMDGPU: case CDISASM_CPU_GROUP_ALPHA:
        case CDISASM_CPU_GROUP_LOONGARCH: case CDISASM_CPU_GROUP_S390X: case CDISASM_CPU_GROUP_RISCV:
            return true;
        default: return false;
    }
}

static int xc_expr_atom(xc_expr *expr, uint64_t *value)
{
    const char *start, *end;
    xc_program *program = (xc_program *)expr->ctx->user;
    char ch;
    xc_space(expr);
    if (++expr->depth > 64) return xc_error(expr->ctx, "expression nesting limit exceeded");
    ch = *expr->cursor;
    if (ch == '+' || ch == '-' || ch == '~' ||
        ((ch == '<' || ch == '>') && (CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_MOS65XX ||
                                         CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_M680X))) {
        ++expr->cursor;
        if (!xc_expr_atom(expr, value)) return 0;
        if (ch == '-') *value = UINT64_C(0) - *value;
        if (ch == '~') *value = ~*value;
        if (ch == '<') *value &= 0xffu;
        if (ch == '>') *value = (*value >> 8) & 0xffu;
    } else if (ch == '(') {
        ++expr->cursor;
        if (!xc_expr_binary(expr, 1, value)) return 0;
        xc_space(expr);
        if (*expr->cursor++ != ')') return xc_error(expr->ctx, "expected ')' in expression");
    } else if ((CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_M68K ||
                CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_MOS65XX ||
                CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_M680X) &&
               ((ch == '$' && isxdigit((unsigned char)expr->cursor[1])) || (ch == '%' && (expr->cursor[1] == '0' || expr->cursor[1] == '1')) ||
                (ch == '@' && CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_M68K && expr->cursor[1] >= '0' && expr->cursor[1] <= '7'))) {
        /* Motorola literals: $hex, %binary, @octal. */
        unsigned base = ch == '$' ? 16u : ch == '%' ? 2u : 8u;
        int digit;
        ++expr->cursor;
        *value = 0;
        while ((digit = xc_digit(*expr->cursor)) >= 0 && (unsigned)digit < base) {
            if (*value > (UINT64_MAX - (unsigned)digit) / base) return xc_error(expr->ctx, "integer literal exceeds 64 bits");
            *value = *value * base + (unsigned)digit;
            ++expr->cursor;
        }
        if (isalnum((unsigned char)*expr->cursor) || *expr->cursor == '_') return xc_error(expr->ctx, "invalid number");
    } else if (ch == '*' && (CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_M68K ||
                              CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_MOS65XX ||
                              CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_M680X)) {
        /* Motorola location counter. */
        ++expr->cursor;
        *value = expr->ctx->pc;
        ++program->motorola_location_reads;
    } else if (ch == '.' && !xc_name_char(expr->cursor[1]) && xc_dot_location(expr->ctx)) {
        ++expr->cursor;
        *value = expr->ctx->pc;
        expr->ctx->location_expression = true;
    } else if (ch == '$') {
        ++expr->cursor;
        if (*expr->cursor == '$') {
            ++expr->cursor;
            *value = program->origin;
        } else {
            *value = expr->ctx->pc;
            expr->ctx->location_expression = true;
        }
    } else if (ch == '\'') {
        uint8_t byte;
        ++expr->cursor;
        if (!*expr->cursor || *expr->cursor == '\'' || !xc_escape(expr->ctx, &expr->cursor, &byte)) return xc_error(expr->ctx, "expected one character");
        if (*expr->cursor++ != '\'') return xc_error(expr->ctx, "character literal must contain one byte");
        *value = byte;
    } else if (isdigit((unsigned char)ch)) {
        unsigned base = 10;
        const char *suffix;
        bool hex_suffix, has_digit = false;
        *value = 0;
        start = expr->cursor;
        while (isalnum((unsigned char)*expr->cursor) || *expr->cursor == '_') ++expr->cursor;
        end = expr->cursor;
        if (CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_SPU && end > start + 1 && (end[-1] == 'f' || end[-1] == 'b')) {
            const char *digit = start;
            size_t index, selected = SIZE_MAX, distance = SIZE_MAX;
            while (digit < end - 1 && isdigit((unsigned char)*digit)) ++digit;
            if (digit == end - 1) {
                size_t first = xc_symbol_find(program, start, (size_t)(digit - start));
                if (first != SIZE_MAX && !program->symbols[first].named) {
                    /* Only numeric labels have this name, and they are in line
                     * order: the nearest one at or before this line (`b`) and
                     * the nearest one after it (`f`) are neighbours. The scan
                     * position is kept, since lines are evaluated in order. */
                    xc_symbol *head = &program->symbols[first];
                    size_t next;
                    if (expr->ctx->line < head->scan_line) head->scan = SIZE_MAX;
                    next = head->scan == SIZE_MAX ? first : program->symbols[head->scan].next;
                    while (next != SIZE_MAX && program->symbols[next].local_line <= expr->ctx->line) {
                        head->scan = next;
                        next = program->symbols[next].next;
                    }
                    head->scan_line = expr->ctx->line;
                    selected = end[-1] == 'b' ? head->scan : next;
                    first = SIZE_MAX;
                }
                for (index = first; index != SIZE_MAX; index = program->symbols[index].next) {
                    xc_symbol *symbol = &program->symbols[index];
                    size_t line = symbol->local_line, delta;
                    if (!line) continue;
                    if (end[-1] == 'b') {
                        if (line > expr->ctx->line) continue;
                        delta = expr->ctx->line - line;
                    } else {
                        if (line <= expr->ctx->line) continue;
                        delta = line - expr->ctx->line;
                    }
                    if (delta < distance) {
                        selected = index;
                        distance = delta;
                    }
                }
                if (selected != SIZE_MAX && program->symbols[selected].known) *value = program->symbols[selected].value;
                else {
                    expr->ctx->unresolved = true;
                    if (expr->ctx->final) return xc_error(expr->ctx, "undefined local label '%.*s'", (int)(end - start), start);
                }
                goto postfix;
            }
        }
        /* A NASM hex suffix makes the leading B a hex digit (0BEEFh),
         * rather than the beginning of a binary radix prefix. */
        suffix = end;
        if (suffix > start && tolower((unsigned char)suffix[-1]) == 'u') --suffix;
        hex_suffix = suffix > start + 1 && tolower((unsigned char)suffix[-1]) == 'h';
        if (hex_suffix) {
            base = 16;
            end = suffix - 1;
        } else if (end - start > 2 && start[0] == '0') {
            switch (tolower((unsigned char)start[1])) {
                case 'x':
                    base = 16;
                    start += 2;
                    break;
                case 'b':
                    base = 2;
                    start += 2;
                    break;
                case 'o':
                    base = 8;
                    start += 2;
                    break;
                default: break;
            }
        }
        /* C-style unsigned suffixes occur in radare's x86 assembly corpus.
         * They change the type of a constant, not its encoded bit pattern. */
        if (!hex_suffix && end > start && tolower((unsigned char)end[-1]) == 'u') --end;
        if (base == 10 && end > start + 1) {
            if (tolower((unsigned char)end[-1]) == 'b') {
                base = 2;
                --end;
            }
        }
        if (start == end) return xc_error(expr->ctx, "empty number");
        /* No radix prefix or suffix: a leading zero selects octal where the
         * family's reference assembler reads it so (xc_leading_zero_octal). */
        if (base == 10 && end > start + 1 && start[0] == '0' && xc_leading_zero_octal(expr->ctx)) {
            const char *digit = start;
            for (; digit < end; ++digit)
                if (*digit == '8' || *digit == '9')
                    return xc_error(expr->ctx, "invalid digit '%c' in octal number '%.*s' (a leading 0 selects octal for this processor)", *digit,
                                    (int)(end - start), start);
            base = 8;
        }
        for (; start < end; ++start) {
            int digit;
            if (*start == '_') continue;
            digit = xc_digit(*start);
            if (digit < 0 || (unsigned)digit >= base) return xc_error(expr->ctx, "invalid number");
            has_digit = true;
            if (*value > (UINT64_MAX - (unsigned)digit) / base) return xc_error(expr->ctx, "integer literal exceeds 64 bits");
            *value = *value * base + (unsigned)digit;
        }
        if (!has_digit) return xc_error(expr->ctx, "empty number");
    } else if (ch == '%' && isalpha((unsigned char)expr->cursor[1])) {
        /* MIPS relocation operators, resolved at assembly time. */
        char name[8];
        size_t length = 0;
        uint64_t inner;
        ++expr->cursor;
        while (isalpha((unsigned char)*expr->cursor) && length + 1 < sizeof(name)) name[length++] = (char)tolower((unsigned char)*expr->cursor++);
        name[length] = 0;
        xc_space(expr);
        if (*expr->cursor++ != '(') return xc_error(expr->ctx, "expected '(' after %%%s", name);
        if (!xc_expr_binary(expr, 1, &inner)) return 0;
        xc_space(expr);
        if (*expr->cursor++ != ')') return xc_error(expr->ctx, "expected ')' after %%%s operand", name);
        if (CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_MIPS && expr->ctx->variant == 3u && (!strcmp(name, "lo") || !strcmp(name, "hi"))) {
            /* nanoMIPS: lui takes bits 31:12 and ori/addiu the low 12 bits (no carry). */
            *value = !strcmp(name, "lo") ? (inner & 0xfffu) : ((inner >> 12) & 0xfffffu);
        } else if (!strcmp(name, "lo")) *value = (uint64_t)(int64_t)(int16_t)(uint16_t)(inner & 0xffffu);
        else if (!strcmp(name, "hi")) *value = ((inner + UINT64_C(0x8000)) >> 16) & 0xffffu;
        else if (!strcmp(name, "higher")) *value = ((inner + UINT64_C(0x80008000)) >> 32) & 0xffffu;
        else if (!strcmp(name, "highest")) *value = ((inner + UINT64_C(0x800080008000)) >> 48) & 0xffffu;
        else return xc_error(expr->ctx, "unknown operator %%%s (use %%hi, %%lo, %%higher or %%highest)", name);
    } else if (xc_name_first(ch)) {
        size_t index, length;
        start = expr->cursor++;
        while (xc_name_char(*expr->cursor)) ++expr->cursor;
        length = (size_t)(expr->cursor - start);
        index = xc_symbol_find(program, start, length);
        if (index != SIZE_MAX) {
            xc_symbol *symbol = &program->symbols[index];
            if (!symbol->known) {
                expr->ctx->unresolved = true;
                if (expr->ctx->final) return xc_error(expr->ctx, "unresolved symbol '%s'", symbol->name);
            }
            *value = symbol->known ? symbol->value : 0;
            goto postfix;
        }
        expr->ctx->unresolved = true;
        if (expr->ctx->final) return xc_error(expr->ctx, "undefined symbol '%.*s'", (int)length, start);
        *value = 0;
    } else return xc_error(expr->ctx, "expected expression near '%s'", expr->cursor);
postfix:
    if (CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_PPC || CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_SPU) {
        bool spu = CDISASM_CPU_GROUP_OF(expr->ctx->processor) == CDISASM_CPU_GROUP_SPU;
        xc_space(expr);
        while (*expr->cursor == '@') {
            const char *modifier = ++expr->cursor;
            size_t length;
            while (isalnum((unsigned char)*expr->cursor) || *expr->cursor == '_') ++expr->cursor;
            length = (size_t)(expr->cursor - modifier);
            if (length == 1 && tolower((unsigned char)modifier[0]) == 'l') *value &= UINT64_C(0xffff);
            else if (length == 1 && tolower((unsigned char)modifier[0]) == 'h') *value = (*value >> 16) & UINT64_C(0xffff);
            else if (!spu && length == 2 && tolower((unsigned char)modifier[0]) == 'h' && tolower((unsigned char)modifier[1]) == 'a')
                *value = ((*value + UINT64_C(0x8000)) >> 16) & UINT64_C(0xffff);
            else if (spu) return xc_error(expr->ctx, "unsupported SPU relocation modifier '@%.*s' (use @l or @h)", (int)length, modifier);
            else return xc_error(expr->ctx, "unsupported PPC relocation modifier '@%.*s' (use @l, @h or @ha)", (int)length, modifier);
            expr->ctx->ppc_fragment = true;
            xc_space(expr);
        }
    }
    --expr->depth;
    return 1;
}

static int xc_operator(const char *cursor, int *length)
{
    *length = 1;
    if (cursor[0] == '|' && cursor[1] != '|') return 1;
    if (cursor[0] == '^') return 2;
    if (cursor[0] == '&' && cursor[1] != '&') return 3;
    if ((cursor[0] == '<' && cursor[1] == '<') || (cursor[0] == '>' && cursor[1] == '>')) {
        *length = 2;
        return 4;
    }
    if (cursor[0] == '+' || cursor[0] == '-') return 5;
    if (cursor[0] == '*' || cursor[0] == '/' || cursor[0] == '%') return 6;
    return 0;
}

/* Every operator works on uint64_t, so no operand can cause undefined
 * behaviour: unary - and binary + - * wrap modulo 2^64; ~ & ^ | are bitwise;
 * << and >> are logical and reject a count of 64 or more (which a negative
 * count is); / and % are unsigned and reject a zero divisor. The one pair
 * whose signed reading overflows, 0x8000000000000000 (INT64_MIN) divided by
 * 0xFFFFFFFFFFFFFFFF (-1), is rejected for both / and % instead of yielding
 * the unsigned quotient 0 or remainder INT64_MIN. While a symbol is still
 * unresolved in a layout pass these errors are deferred (the value is 0). */
static int xc_expr_binary(xc_expr *expr, int minimum, uint64_t *value)
{
    if (!xc_expr_atom(expr, value)) return 0;
    for (;;) {
        int length, precedence;
        char op;
        uint64_t right;
        xc_space(expr);
        precedence = xc_operator(expr->cursor, &length);
        if (precedence < minimum) return 1;
        op = *expr->cursor;
        expr->cursor += length;
        if (!xc_expr_binary(expr, precedence + 1, &right)) return 0;
        switch (op) {
            case '|': *value |= right; break;
            case '^': *value ^= right; break;
            case '&': *value &= right; break;
            case '<':
            case '>':
                if (right >= 64) {
                    if (!expr->ctx->final && expr->ctx->unresolved) {
                        *value = 0;
                        break;
                    }
                    return xc_error(expr->ctx, "shift count must be below 64");
                }
                *value = op == '<' ? *value << (unsigned)right : *value >> (unsigned)right;
                break;
            case '+': *value += right; break;
            case '-': *value -= right; break;
            case '*': *value *= right; break;
            case '/':
            case '%':
                if (!right) {
                    if (!expr->ctx->final && expr->ctx->unresolved) {
                        *value = 0;
                        break;
                    }
                    return xc_error(expr->ctx, "division by zero");
                }
                if (*value == (UINT64_C(1) << 63) && right == UINT64_MAX) {
                    if (!expr->ctx->final && expr->ctx->unresolved) {
                        *value = 0;
                        break;
                    }
                    return xc_error(expr->ctx, "division overflow (INT64_MIN %c -1)", op);
                }
                *value = op == '/' ? *value / right : *value % right;
                break;
            default: return 0;
        }
    }
}

static int xc_evaluate(xc_context *ctx, const char *text, uint64_t *value)
{
    xc_expr expr = {ctx, text, 0};
    if (!xc_expr_binary(&expr, 1, value)) return 0;
    xc_space(&expr);
    if (*expr.cursor) return xc_error(ctx, "unexpected expression text '%s'", expr.cursor);
    return 1;
}

int xc_eval(xc_context *ctx, const char *text, uint64_t *value)
{
    ctx->ppc_fragment = false;
    ctx->location_expression = false;
    while (isspace((unsigned char)*text)) ++text;
    if (*text == '#') ++text;
    return ctx->evaluate(ctx, text, value);
}

/* Appends a symbol (definition order is kept) in amortised constant time.
 * local_line is the source line of an SPU numeric label, 0 for a named symbol.
 * A name may be defined once; numeric labels may repeat, but not a name that a
 * named symbol already has. */
static int xc_add_symbol(xc_context *ctx, xc_program *program, const char *name, size_t local_line, size_t *index)
{
    size_t length = strlen(name);
    size_t first = xc_symbol_find(program, name, length);
    xc_symbol *symbol;
    if (first != SIZE_MAX && program->symbols[first].named) return xc_error(ctx, "duplicate symbol '%s'", name);
    if (program->symbol_count == program->symbol_capacity) {
        size_t capacity = program->symbol_capacity ? program->symbol_capacity * 2 : 64;
        xc_symbol *symbols = capacity > SIZE_MAX / sizeof(*symbols) ? NULL : (xc_symbol *)xx_mem_realloc(program->symbols, capacity * sizeof(*symbols));
        if (!symbols) return xc_error(ctx, "out of memory");
        program->symbols = symbols;
        program->symbol_capacity = capacity;
    }
    if (first == SIZE_MAX && program->symbol_count >= program->symbol_slots / 2) {
        /* Keep the name index at most half full; only first symbols are in it. */
        size_t slots = program->symbol_slots ? program->symbol_slots * 2 : 128, slot, old;
        size_t *table = slots > SIZE_MAX / sizeof(*table) ? NULL : (size_t *)xx_mem_alloc(slots * sizeof(*table));
        if (!table) return xc_error(ctx, "out of memory");
        memset(table, 0, slots * sizeof(*table));
        for (old = 0; old < program->symbol_slots; ++old) {
            size_t entry = program->symbol_index[old];
            if (!entry) continue;
            for (slot = (size_t)program->symbols[entry - 1].hash & (slots - 1); table[slot]; slot = (slot + 1) & (slots - 1)) {}
            table[slot] = entry;
        }
        xx_mem_free(program->symbol_index);
        program->symbol_index = table;
        program->symbol_slots = slots;
    }
    symbol = &program->symbols[program->symbol_count];
    memset(symbol, 0, sizeof(*symbol));
    symbol->name = xc_copy_n(name, length);
    if (!symbol->name) return xc_error(ctx, "out of memory");
    symbol->length = length;
    symbol->hash = xc_symbol_hash(name, length);
    symbol->local_line = local_line;
    symbol->next = SIZE_MAX;
    symbol->scan = SIZE_MAX;
    symbol->last = program->symbol_count;
    symbol->named = !local_line;
    if (first == SIZE_MAX) {
        size_t slot = (size_t)symbol->hash & (program->symbol_slots - 1);
        while (program->symbol_index[slot]) slot = (slot + 1) & (program->symbol_slots - 1);
        program->symbol_index[slot] = program->symbol_count + 1;
    } else {
        program->symbols[program->symbols[first].last].next = program->symbol_count;
        program->symbols[first].last = program->symbol_count;
        if (!local_line) program->symbols[first].named = true;
    }
    *index = program->symbol_count++;
    return 1;
}

static int xc_parse(xc_context *ctx, xc_program *program, const char *source)
{
    size_t number = 1;
    const char *start = source;
    if (!strncmp(start, "\xEF\xBB\xBF", 3)) start += 3;
    while (*start) {
        const char *end = strchr(start, '\n');
        bool ia_token = CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_IA64;
        if (ia_token) {
            while (*start == ' ' || *start == '\t' || *start == '\r' || *start == ';' || *start == '\n') {
                if (start[0] == ';' && start[1] == ';') break;
                if (*start == '\n') ++number;
                ++start;
            }
            if (!*start) break;
            if (*start == '#' || (start[0] == '/' && start[1] == '/')) {
                start = strchr(start, '\n');
                if (!start) break;
                continue;
            }
            if (*start == '{' || *start == '}') end = start + 1;
            else if (start[0] == ';' && start[1] == ';') end = start + 2;
            else {
                char quote = 0;
                end = start;
                while (*end && *end != '\n') {
                    if (quote) {
                        if (*end == '\\' && end[1] && end[1] != '\n') ++end;
                        else if (*end == quote) quote = 0;
                    } else if (*end == '\'' || *end == '"') quote = *end;
                    else if (*end == ';' || *end == '{' || *end == '}' || *end == '#' || (end[0] == '/' && end[1] == '/')) break;
                    ++end;
                }
                if (*start == '.' && strlen(start) >= 4 && strchr("mMbB", start[1]) &&
                    strchr("mMiIfFbBlL", start[2]) && strchr("iIfFbBxX", start[3]) && isspace((unsigned char)start[4])) end = start + 4;
            }
        }
        char *copy, *body, *name_end;
        xc_line line;
        xc_line *lines;
        size_t length = end ? (size_t)(end - start) : strlen(start);
        memset(&line, 0, sizeof(line));
        line.symbol = SIZE_MAX;
        line.number = number;
        ctx->line = number;
        copy = xc_copy_n(start, length);
        if (!copy) return xc_error(ctx, "out of memory");
        xc_parse_processor_context(ctx, copy);
        if (!xc_strip_comment(ctx, copy)) {
            xx_mem_free(copy);
            return 0;
        }
        body = xc_trim(copy);
        /* GNU symbol definitions: `.set sym, value`, `.equ sym, value`,
         * `.equiv sym, value` and `sym = value` become `sym equ value`. */
        {
            char *rest = NULL;
            if (*body == '.') {
                char directive[7];
                size_t n = 0;
                while (n + 1 < sizeof(directive) && body[n] && !isspace((unsigned char)body[n])) {
                    directive[n] = body[n];
                    ++n;
                }
                directive[n] = 0;
                if (isspace((unsigned char)body[n]) &&
                    (xc_equal(directive, ".set") || xc_equal(directive, ".equ") || xc_equal(directive, ".equiv"))) rest = body + n;
            }
            if (rest) {
                char *comma = strchr(rest, ',');
                if (comma) {
                    char *name = xc_trim(rest), *value;
                    *comma = 0;
                    name = xc_trim(name);
                    value = xc_trim(comma + 1);
                    if (xc_name_first(*name)) {
                        memmove(body, name, strlen(name) + 1);
                        strcat(body, " equ ");
                        memmove(body + strlen(body), value, strlen(value) + 1);
                    }
                }
            } else {
                char *equals = (XC_XLM_LINE(ctx) || XC_ELC_LINE(ctx)) ? NULL : strchr(body, '=');
                if (equals && equals > body && equals[1] != '=' && strchr("<>!", equals[-1]) == NULL &&
                    CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_HEXAGON) {
                    char *p = body;
                    while (xc_name_char(*p)) ++p;
                    if (p > body && xc_name_first(*body) && xc_trim(p) == equals) {
                        size_t needed;
                        char *rewritten, *value = xc_trim(equals + 1);
                        *p = 0;
                        needed = strlen(body) + strlen(value) + 6;
                        rewritten = (char *)xx_mem_alloc(needed);
                        if (!rewritten) {
                            xx_mem_free(copy);
                            return xc_error(ctx, "out of memory");
                        }
                        snprintf(rewritten, needed, "%s equ %s", body, value);
                        xx_mem_free(copy);
                        copy = body = rewritten;
                    }
                }
            }
        }
        name_end = body;
        if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPU && isdigit((unsigned char)*body)) {
            while (isdigit((unsigned char)*name_end)) ++name_end;
            if (*name_end == ':') {
                *name_end = 0;
                if (!xc_add_symbol(ctx, program, body, number, &line.symbol)) {
                    xx_mem_free(copy);
                    return 0;
                }
                body = xc_trim(name_end + 1);
                name_end = body;
            }
        }
        if (xc_name_first(*body)) {
#if XXASM_ENABLE_M32C
            /* M16C / M32C "mov.b:g": a format suffix of the mnemonic, not a label */
            if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M32C) {
                char *suffix = body;
                while (xc_name_char(*suffix)) ++suffix;
                if (*suffix == ':' && suffix[1] && strchr("gqszGQSZ", suffix[1]) && (!suffix[2] || isspace((unsigned char)suffix[2])))
                    name_end = suffix + 2;
            }
#endif
            while (xc_name_char(*name_end)) ++name_end;
            if (*name_end == ':' && !(CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_HEXAGON && isdigit((unsigned char)name_end[1]))) {
                if (line.symbol != SIZE_MAX) {
                    xx_mem_free(copy);
                    return xc_error(ctx, "only one label is allowed on a source line");
                }
                *name_end = 0;
                if (!xc_add_symbol(ctx, program, body, 0, &line.symbol)) {
                    xx_mem_free(copy);
                    return 0;
                }
                body = xc_trim(name_end + 1);
            } else if (isspace((unsigned char)*name_end)) {
                char *word = name_end;
                while (isspace((unsigned char)*word)) ++word;
                if (tolower((unsigned char)word[0]) == 'e' && word[0] && word[1] && word[2] && tolower((unsigned char)word[1]) == 'q' &&
                    tolower((unsigned char)word[2]) == 'u' && isspace((unsigned char)word[3])) {
                    if (line.symbol != SIZE_MAX) {
                        xx_mem_free(copy);
                        return xc_error(ctx, "a symbol definition cannot follow another label on the same source line");
                    }
                    *name_end = 0;
                    if (!xc_add_symbol(ctx, program, body, 0, &line.symbol)) {
                        xx_mem_free(copy);
                        return 0;
                    }
                    line.equ = true;
                    body = xc_trim(word + 3);
                }
            }
        }
        if (*body || line.symbol != SIZE_MAX) {
            line.body = xc_copy_n(body, strlen(body));
            xx_mem_free(copy);
            if (!line.body) return xc_error(ctx, "out of memory");
            if (program->count == program->line_capacity) {
                size_t capacity = program->line_capacity ? program->line_capacity * 2 : 256;
                lines = capacity > SIZE_MAX / sizeof(*lines) ? NULL : (xc_line *)xx_mem_realloc(program->lines, capacity * sizeof(*lines));
                if (!lines) {
                    xx_mem_free(line.body);
                    return xc_error(ctx, "out of memory");
                }
                program->lines = lines;
                program->line_capacity = capacity;
            }
            if (line.symbol != SIZE_MAX) {
                program->symbols[line.symbol].bound = true;
                program->symbols[line.symbol].equ = line.equ;
            }
            program->lines[program->count++] = line;
        } else xx_mem_free(copy);
        if (!end) break;
        if (ia_token) { start = end; }
        else { start = end + 1; ++number; }
    }
    return 1;
}

int xc_append(xc_context *ctx, const void *bytes, size_t size)
{
    xc_program *program = (xc_program *)ctx->user;
    size_t limit = program->options.max_output_size;
    if (size > limit - program->offset) return xc_error(ctx, "output size limit exceeded");
    if (ctx->final && (program->offset > program->capacity || size > program->capacity - program->offset)) return xc_error(ctx, "layout changed during final emission");
    if ((uint64_t)(program->offset + size) > UINT64_MAX - program->origin) return xc_error(ctx, "address overflow");
    if (program->output && size) xx_mem_copy(program->output + program->offset, bytes, size);
    program->offset += size;
    ctx->pc = program->origin + (uint64_t)program->offset;
    return 1;
}

static int xc_grow(xc_context *ctx, size_t size)
{
    xc_program *program = (xc_program *)ctx->user;
    if (size > program->options.max_output_size - program->offset) return xc_error(ctx, "output size limit exceeded");
    if (ctx->final && (program->offset > program->capacity || size > program->capacity - program->offset)) return xc_error(ctx, "layout changed during final emission");
    if ((uint64_t)(program->offset + size) > UINT64_MAX - program->origin) return xc_error(ctx, "address overflow");
    program->offset += size;
    ctx->pc = program->origin + (uint64_t)program->offset;
    return 1;
}

static bool xc_whole_string(const char *text)
{
    char delimiter = *text++;
    if (delimiter != '\'' && delimiter != '"') return false;
    for (; *text; ++text) {
        if (*text == '\\' && text[1]) ++text;
        else if (*text == delimiter) {
            ++text;
            while (isspace((unsigned char)*text)) ++text;
            return !*text;
        }
    }
    return false;
}

static int xc_data(xc_context *ctx, char *text, unsigned width, unsigned depth)
{
    char *parts[256];
    int count, index;
    xc_program *program = (xc_program *)ctx->user;
    if (depth > 32) return xc_error(ctx, "dup nesting limit exceeded");
    count = xc_split(text, parts, 256);
    if (count <= 0) return xc_error(ctx, "invalid data list (maximum 256 items per list)");
    for (index = 0; index < count; ++index) {
        char *item = parts[index], *p = item, quote = 0, *dup = NULL;
        unsigned nesting = 0;
        for (; *p; ++p) {
            if (quote) {
                if (*p == '\\' && p[1]) ++p;
                else if (*p == quote) quote = 0;
            } else if (*p == '\'' || *p == '"') quote = *p;
            else if (*p == '(') ++nesting;
            else if (*p == ')' && nesting) --nesting;
            else if (!nesting && (p == item || isspace((unsigned char)p[-1])) && tolower((unsigned char)p[0]) == 'd' && p[1] && p[2] &&
                     tolower((unsigned char)p[1]) == 'u' && tolower((unsigned char)p[2]) == 'p' && (p[3] == '(' || isspace((unsigned char)p[3]))) {
                dup = p;
                break;
            }
        }
        if (dup) {
            uint64_t repeat, location_reads;
            size_t begin, unit, total;
            char *inner, *copy;
            size_t length;
            *dup = 0;
            {
                bool saved = ctx->unresolved, count_unresolved;
                int ok;
                ctx->unresolved = false;
                ok = xc_eval(ctx, xc_trim(item), &repeat);
                count_unresolved = ctx->unresolved;
                ctx->unresolved = saved || count_unresolved;
                if (!ok) return 0;
                /* A provisional count can wrap (forward_count - 1). */
                if (!ctx->final && count_unresolved) repeat = 0;
            }
            inner = xc_trim(dup + 3);
            length = strlen(inner);
            if (length < 2 || *inner != '(' || inner[length - 1] != ')') return xc_error(ctx, "dup requires '(data list)'");
            inner[length - 1] = 0;
            ++inner;
            if (repeat > program->options.max_output_size) return xc_error(ctx, "dup count exceeds output limit");
            if (!repeat) continue;
            begin = program->offset;
            location_reads = program->motorola_location_reads;
            copy = xc_copy_n(inner, strlen(inner));
            if (!copy) return xc_error(ctx, "out of memory");
            if (!xc_data(ctx, copy, width, depth + 1)) {
                xx_mem_free(copy);
                return 0;
            }
            xx_mem_free(copy);
            unit = program->offset - begin;
            if (program->motorola_location_reads == location_reads && !strchr(inner, '$') && !(xc_dot_location(ctx) && strchr(inner, '.'))) {
                /* Only a fixed-size body can be checked as repeat * unit. */
                if (unit && repeat > (program->options.max_output_size - begin) / unit) return xc_error(ctx, "dup exceeds output size limit");
                total = unit * (size_t)repeat;
                if (!xc_grow(ctx, total - unit)) return 0;
                if (program->output && unit) {
                    size_t done = unit;
                    while (done < total) {
                        size_t chunk = done < total - done ? done : total - done;
                        xx_mem_copy(program->output + begin + done, program->output + begin, chunk);
                        done += chunk;
                    }
                }
            } else {
                uint64_t iteration;
                for (iteration = 1; iteration < repeat; ++iteration) {
                    copy = xc_copy_n(inner, strlen(inner));
                    if (!copy) return xc_error(ctx, "out of memory");
                    if (!xc_data(ctx, copy, width, depth + 1)) {
                        xx_mem_free(copy);
                        return 0;
                    }
                    xx_mem_free(copy);
                }
            }
        } else if (width == 1 && xc_whole_string(item)) {
            const char *cursor = item + 1;
            char delimiter = *item;
            while (*cursor && *cursor != delimiter) {
                uint8_t byte;
                if (!xc_escape(ctx, &cursor, &byte) || !xc_append(ctx, &byte, 1)) return 0;
            }
            if (*cursor++ != delimiter || *xc_trim((char *)cursor)) return xc_error(ctx, "invalid string data");
        } else {
            uint64_t value;
            uint8_t bytes[8];
            unsigned j, bits = width * 8;
            if (!xc_eval(ctx, item, &value)) return 0;
            if (ctx->final && bits < 64 && value > ((UINT64_C(1) << bits) - 1) && value < UINT64_MAX - ((UINT64_C(1) << (bits - 1)) - 1))
                return xc_error(ctx, "data value does not fit %u bits", bits);
            for (j = 0; j < width; ++j) bytes[ctx->big_endian ? width - 1 - j : j] = (uint8_t)(value >> (j * 8));
            if (!xc_append(ctx, bytes, width)) return 0;
        }
    }
    return 1;
}

static char *xc_word(char **text)
{
    char *word = xc_trim(*text), *end = word;
    while (*end && !isspace((unsigned char)*end)) ++end;
    if (*end) *end++ = 0;
    *text = xc_trim(end);
    return word;
}

static int xc_processor_valid(xc_context *ctx)
{
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_IA64) return xc_ia64_processor_valid(ctx);
#if XXASM_USE_AMX
    if (XC_IS_AMX(ctx)) return xc_amx_processor_valid(ctx);
#endif
#if XXASM_USE_ANGELSCRIPT
    if (XC_IS_ANGELSCRIPT(ctx)) return xc_angelscript_processor_valid(ctx);
#endif
#if XXASM_USE_BTCSCRIPT
    if (XC_IS_BTCSCRIPT(ctx)) return xc_btcscript_processor_valid(ctx);
#endif
#if XXASM_USE_CBPF
    if (XC_IS_CBPF(ctx)) return xc_cbpf_processor_valid(ctx);
#endif
#if XXASM_USE_CFF
    if (XC_IS_CFF(ctx)) return xc_cff_processor_valid(ctx);
#endif
#if XXASM_USE_DART
    if (XC_IS_DART(ctx)) return xc_dart_processor_valid(ctx);
#endif
#if XXASM_USE_ELC
    if (XC_IS_ELC(ctx)) return xc_elc_processor_valid(ctx);
#endif
#if XXASM_USE_FAS
    if (XC_IS_FAS(ctx)) return xc_fas_processor_valid(ctx);
#endif
#if XXASM_USE_GAMEMAKER
    if (XC_IS_GAMEMAKER(ctx)) return xc_gamemaker_processor_valid(ctx);
#endif
#if XXASM_USE_GLULX
    if (XC_IS_GLULX(ctx)) return xc_glulx_processor_valid(ctx);
#endif
#if XXASM_USE_HARBOUR
    if (XC_IS_HARBOUR(ctx)) return xc_harbour_processor_valid(ctx);
#endif
#if XXASM_USE_HASHLINK
    if (XC_IS_HASHLINK(ctx)) return xc_hashlink_processor_valid(ctx);
#endif
#if XXASM_USE_JAVACARD
    if (XC_IS_JAVACARD(ctx)) return xc_javacard_processor_valid(ctx);
#endif
#if XXASM_USE_JSC
    if (XC_IS_JSC(ctx)) return xc_jsc_processor_valid(ctx);
#endif
#if XXASM_USE_LINGO
    if (XC_IS_LINGO(ctx)) return xc_lingo_processor_valid(ctx);
#endif
#if XXASM_USE_LLVMBC
    if (XC_IS_LLVMBC(ctx)) return xc_llvmbc_processor_valid(ctx);
#endif
#if XXASM_USE_LUAU
    if (XC_IS_LUAU(ctx)) return xc_luau_processor_valid(ctx);
#endif
#if XXASM_USE_MOVE
    if (XC_IS_MOVE(ctx)) return xc_move_processor_valid(ctx);
#endif
#if XXASM_USE_NEKO
    if (XC_IS_NEKO(ctx)) return xc_neko_processor_valid(ctx);
#endif
#if XXASM_USE_PICKLE
    if (XC_IS_PICKLE(ctx)) return xc_pickle_processor_valid(ctx);
#endif
#if XXASM_USE_SBPF
    if (XC_IS_SBPF(ctx)) return xc_sbpf_processor_valid(ctx);
#endif
#if XXASM_USE_SPIDERMONKEY
    if (XC_IS_SPIDERMONKEY(ctx)) return xc_spidermonkey_processor_valid(ctx);
#endif
#if XXASM_USE_SPIRV
    if (XC_IS_SPIRV(ctx)) return xc_spirv_processor_valid(ctx);
#endif
#if XXASM_USE_TCL
    if (XC_IS_TCL(ctx)) return xc_tcl_processor_valid(ctx);
#endif
#if XXASM_USE_TRUETYPE
    if (XC_IS_TRUETYPE(ctx)) return xc_truetype_processor_valid(ctx);
#endif
#if XXASM_USE_ZMACHINE
    if (XC_IS_ZMACHINE(ctx)) return xc_zmachine_processor_valid(ctx);
#endif
#if XXASM_USE_AML
    if (XC_IS_AML(ctx)) return xc_aml_processor_valid(ctx);
#endif
#if XXASM_USE_FCODE
    if (XC_IS_FCODE(ctx)) return xc_fcode_processor_valid(ctx);
#endif
#if XXASM_USE_IFR
    if (XC_IS_IFR(ctx)) return xc_ifr_processor_valid(ctx);
#endif
#if XXASM_USE_XLM
    if (XC_IS_XLM(ctx)) return xc_xlm_processor_valid(ctx);
#endif
#if XXASM_USE_VBAPCODE
    if (XC_IS_VBA(ctx)) return xc_vbapcode_processor_valid(ctx);
#endif
#if XXASM_USE_VBPCODE
    if (XC_IS_VB(ctx)) return ctx->mode == (ctx->processor & 0xFFu) && !ctx->revision && !ctx->variant && !ctx->big_endian
        ? 1 : xc_error(ctx, "invalid VB P-code mode/options");
#endif
    if (ctx->z80_intel_syntax && CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_Z80)
        return xc_error(ctx, "Intel syntax flags require an 8080 or 8085 processor");
    if (ctx->mos65xx_state && CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_MOS65XX)
        return xc_error(ctx, "MOS65XX state flags require a 65816 processor");
#if XXASM_ENABLE_X86
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_X86) {
        uint32_t bit = 0;
        uint32_t mask = cdisasm_x86_cpu_mode_mask(ctx->processor);
        if (ctx->mode == CDISASM_MODE_16) bit = CDISASM_X86_MODE_MASK_16;
        if (ctx->mode == CDISASM_MODE_32) bit = CDISASM_X86_MODE_MASK_32;
        if (ctx->mode == CDISASM_MODE_64) bit = CDISASM_X86_MODE_MASK_64;
        if (ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "revision, encoding variant and big-endian apply to MIPS only");
        return (mask & bit) ? 1 : xc_error(ctx, "processor does not support the requested mode");
    }
#endif
#if XXASM_ENABLE_ARM
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_ARM) {
        uint32_t bit = 0;
        uint32_t mask = cdisasm_arm_decoder_mode_mask(ctx->processor);
        if (ctx->mode == CDISASM_ARM_MODE_A32) bit = CDISASM_ARM_MODE_MASK_A32;
        if (ctx->mode == CDISASM_ARM_MODE_T32) bit = CDISASM_ARM_MODE_MASK_T32;
        if (ctx->mode == CDISASM_ARM_MODE_A64) bit = CDISASM_ARM_MODE_MASK_A64;
        if (ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "revision, encoding variant and big-endian apply to MIPS only");
        return (mask & bit) ? 1 : xc_error(ctx, "processor does not support the requested mode");
    }
#endif
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MIPS) {
        return xc_mips_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M68K) {
        return xc_m68k_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_PPC) {
        return xc_ppc_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_RISCV) {
        return xc_riscv_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_S390X) {
        return xc_s390x_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_LOONGARCH) {
        return xc_loongarch_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_ALPHA) {
        return xc_alpha_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_AMDGPU) {
        return xc_amdgpu_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_AVR) {
        return xc_avr_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_CRIS) {
        return xc_cris_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_H8300) {
        return xc_h8300_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_HEXAGON) {
        return xc_hexagon_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_HPPA) {
        return xc_hppa_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_LANAI) {
        return xc_lanai_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M32R) {
        return xc_m32r_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MCS51) {
        return xc_mcs51_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MSP430) {
        return xc_msp430_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_NS32K) {
        return xc_ns32k_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_PDP11) {
        return xc_pdp11_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_RL78) {
        return xc_rl78_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_RX) {
        return xc_rx_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SH) {
        return xc_sh_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPARC) {
        return xc_sparc_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TRICORE) {
        return xc_tricore_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_V850) {
        return xc_v850_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_VAX) {
        return xc_vax_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_VE) {
        return xc_ve_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_XCORE) {
        return xc_xcore_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_XTENSA) {
        return xc_xtensa_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_Z8000) {
        return xc_z8000_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_ARC) {
        return xc_arc_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_CSKY) {
        return xc_csky_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M32C) {
        return xc_m32c_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MICROBLAZE) {
        return xc_microblaze_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_OR1K) {
        return xc_or1k_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_S12Z) {
        return xc_s12z_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TIC4X) {
        return xc_tic4x_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TIC54X) {
        return xc_tic54x_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TIC6X) {
        return xc_tic6x_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_XGATE) {
        return xc_xgate_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M680X) {
        return xc_m680x_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_Z80) {
        return xc_z80_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MOS65XX) {
        return xc_mos65xx_processor_valid(ctx);
    } else if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPU) {
        return xc_spu_processor_valid(ctx);
    } else return xc_error(ctx, "unknown or disabled cdisasm processor ID 0x%08x", (unsigned)ctx->processor);
}

typedef struct xc_named_processor {
    const char *name;
    cdisasm_cpu_id processor;
    uint32_t mode;
    uint32_t revision;
    uint32_t variant;
    uint8_t big; /* MIPS default byte order: 1 big, 0 little. */
    const char *description;
} xc_named_processor;

#define XC_MIPS_ANY (CDISASM_CPU_GROUP_MIPS | UINT32_C(0))
#define XC_MIPS_ID(n) (CDISASM_CPU_GROUP_MIPS | UINT32_C(n))
static const xc_named_processor xc_processors[] = {
#if XXASM_ENABLE_RISCV
    {"riscv64", CDISASM_CPU_GROUP_RISCV | 1u, 0, 0, 0, 0, "RISC-V RV64 with every ratified extension"},
    {"riscv", CDISASM_CPU_GROUP_RISCV | 1u, 0, 0, 0, 0, NULL},
    {"riscv32", CDISASM_CPU_GROUP_RISCV | 0u, 0, 0, 0, 0, "RISC-V RV32 with every ratified extension"},
    {"rv32i", CDISASM_CPU_GROUP_RISCV | 2u, 0, 0, 0, 0, "RV32I (+Zicsr)"},
    {"rv32e", CDISASM_CPU_GROUP_RISCV | 3u, 0, 0, 0, 0, "RV32E (+Zicsr)"},
    {"rv32imac", CDISASM_CPU_GROUP_RISCV | 4u, 0, 0, 0, 0, "RV32IMAC"},
    {"rv32imafc", CDISASM_CPU_GROUP_RISCV | 5u, 0, 0, 0, 0, "RV32IMAFC"},
    {"rv32gc", CDISASM_CPU_GROUP_RISCV | 6u, 0, 0, 0, 0, "RV32GC"},
    {"rv64i", CDISASM_CPU_GROUP_RISCV | 7u, 0, 0, 0, 0, "RV64I (+Zicsr)"},
    {"rv64imac", CDISASM_CPU_GROUP_RISCV | 8u, 0, 0, 0, 0, "RV64IMAC"},
    {"rv64gc", CDISASM_CPU_GROUP_RISCV | 9u, 0, 0, 0, 0, "RV64GC"},
    {"rv64gcv", CDISASM_CPU_GROUP_RISCV | 10u, 0, 0, 0, 0, "RV64GCV"},
    {"rva20u64", CDISASM_CPU_GROUP_RISCV | 11u, 0, 0, 0, 0, "RVA20U64 profile"},
    {"rva22u64", CDISASM_CPU_GROUP_RISCV | 12u, 0, 0, 0, 0, "RVA22U64 profile"},
    {"rva23u64", CDISASM_CPU_GROUP_RISCV | 13u, 0, 0, 0, 0, "RVA23U64 profile"},
    {"rv32-zinx", CDISASM_CPU_GROUP_RISCV | 14u, 0, 0, 0, 0, "RV32IMAC with Zfinx/Zdinx/Zhinx"},
    {"rv64-zinx", CDISASM_CPU_GROUP_RISCV | 15u, 0, 0, 0, 0, "RV64IMAC with Zfinx/Zdinx/Zhinx"},
#endif
#if XXASM_ENABLE_S390X
    {"s390x", CDISASM_CPU_GROUP_S390X | 0u, 0, 0, 0, 1, "IBM z/Architecture, every facility (z17)"},
    {"zarch", CDISASM_CPU_GROUP_S390X | 0u, 0, 0, 0, 1, NULL},
    {"systemz", CDISASM_CPU_GROUP_S390X | 0u, 0, 0, 0, 1, NULL},
    {"z10", CDISASM_CPU_GROUP_S390X | 1u, 0, 0, 0, 1, "IBM z10 (arch8)"},
    {"z196", CDISASM_CPU_GROUP_S390X | 2u, 0, 0, 0, 1, "IBM z196 (arch9)"},
    {"zec12", CDISASM_CPU_GROUP_S390X | 3u, 0, 0, 0, 1, "IBM zEC12 (arch10)"},
    {"z13", CDISASM_CPU_GROUP_S390X | 4u, 0, 0, 0, 1, "IBM z13 (arch11, vector facility)"},
    {"z14", CDISASM_CPU_GROUP_S390X | 5u, 0, 0, 0, 1, "IBM z14 (arch12)"},
    {"z15", CDISASM_CPU_GROUP_S390X | 6u, 0, 0, 0, 1, "IBM z15 (arch13)"},
    {"z16", CDISASM_CPU_GROUP_S390X | 7u, 0, 0, 0, 1, "IBM z16 (arch14)"},
    {"z17", CDISASM_CPU_GROUP_S390X | 8u, 0, 0, 0, 1, "IBM z17 (arch15)"},
#endif
#if XXASM_ENABLE_LOONGARCH
    {"loongarch64", CDISASM_CPU_GROUP_LOONGARCH | 0u, 0, 0, 0, 0, "LoongArch LA64, every extension"},
    {"la64", CDISASM_CPU_GROUP_LOONGARCH | 0u, 0, 0, 0, 0, NULL},
    {"loongarch32", CDISASM_CPU_GROUP_LOONGARCH | 1u, 0, 0, 0, 0, "LoongArch LA32"},
    {"la32", CDISASM_CPU_GROUP_LOONGARCH | 1u, 0, 0, 0, 0, NULL},
    {"la464", CDISASM_CPU_GROUP_LOONGARCH | 2u, 0, 0, 0, 0, "LA464 (3A5000): FP, LSX, LASX, LBT, LVZ"},
    {"la664", CDISASM_CPU_GROUP_LOONGARCH | 3u, 0, 0, 0, 0, "LA664 (3A6000): LA464 + LoongArch v1.1"},
    {"la64-base", CDISASM_CPU_GROUP_LOONGARCH | 4u, 0, 0, 0, 0, "LA64 base integer only"},
#endif
#if XXASM_ENABLE_ALPHA
    {"alpha", CDISASM_CPU_GROUP_ALPHA | 0u, 0, 0, 0, 0, "DEC Alpha: every non-PALcode instruction (base, BWX, MAX, FIX, CIX), as objdump -m alpha"},
    {"ev4", CDISASM_CPU_GROUP_ALPHA | 1u, 0, 0, 0, 0, "Alpha 21064 (EV4): + EV4 PALcode-mode hw_* instructions (objdump -m alpha:ev4)"},
    {"ev5", CDISASM_CPU_GROUP_ALPHA | 2u, 0, 0, 0, 0, "Alpha 21164 (EV5): + EV5 PALcode-mode hw_* instructions (objdump -m alpha:ev5)"},
    {"ev56", CDISASM_CPU_GROUP_ALPHA | 2u, 0, 0, 0, 0, NULL},
    {"pca56", CDISASM_CPU_GROUP_ALPHA | 2u, 0, 0, 0, 0, NULL},
    {"ev6", CDISASM_CPU_GROUP_ALPHA | 3u, 0, 0, 0, 0, "Alpha 21264 (EV6): + EV6 PALcode-mode hw_* instructions (objdump -m alpha:ev6)"},
    {"ev67", CDISASM_CPU_GROUP_ALPHA | 3u, 0, 0, 0, 0, NULL},
#endif
#if XXASM_ENABLE_AMDGPU
    {"gfx6", CDISASM_CPU_GROUP_AMDGPU | 0u, 0, 0, 0, 0, "AMD GCN1 Southern Islands (gfx600..gfx602; no tables yet)"},
    {"gfx600", CDISASM_CPU_GROUP_AMDGPU | 0u, 0, 0, 0, 0, NULL},
    {"gfx601", CDISASM_CPU_GROUP_AMDGPU | 0u, 0, 0, 0, 0, NULL},
    {"gfx602", CDISASM_CPU_GROUP_AMDGPU | 0u, 0, 0, 0, 0, NULL},
    {"gfx7", CDISASM_CPU_GROUP_AMDGPU | 1u, 0, 0, 0, 0, "AMD GCN2 Sea Islands (gfx700..gfx705; no tables yet)"},
    {"gfx700", CDISASM_CPU_GROUP_AMDGPU | 1u, 0, 0, 0, 0, NULL},
    {"gfx701", CDISASM_CPU_GROUP_AMDGPU | 1u, 0, 0, 0, 0, NULL},
    {"gfx702", CDISASM_CPU_GROUP_AMDGPU | 1u, 0, 0, 0, 0, NULL},
    {"gfx703", CDISASM_CPU_GROUP_AMDGPU | 1u, 0, 0, 0, 0, NULL},
    {"gfx704", CDISASM_CPU_GROUP_AMDGPU | 1u, 0, 0, 0, 0, NULL},
    {"gfx705", CDISASM_CPU_GROUP_AMDGPU | 1u, 0, 0, 0, 0, NULL},
    {"gfx8", CDISASM_CPU_GROUP_AMDGPU | 2u, 0, 0, 0, 0, "AMD GCN3/4 Volcanic Islands, Polaris (gfx801..gfx810)"},
    {"gfx801", CDISASM_CPU_GROUP_AMDGPU | 2u, 0, 0, 0, 0, NULL},
    {"gfx802", CDISASM_CPU_GROUP_AMDGPU | 2u, 0, 0, 0, 0, NULL},
    {"gfx803", CDISASM_CPU_GROUP_AMDGPU | 2u, 0, 0, 0, 0, NULL},
    {"gfx805", CDISASM_CPU_GROUP_AMDGPU | 2u, 0, 0, 0, 0, NULL},
    {"gfx810", CDISASM_CPU_GROUP_AMDGPU | 2u, 0, 0, 0, 0, NULL},
    {"gfx9", CDISASM_CPU_GROUP_AMDGPU | 3u, 0, 0, 0, 0, "AMD GCN5 Vega (gfx900..gfx90c, not gfx908)"},
    {"gfx900", CDISASM_CPU_GROUP_AMDGPU | 3u, 0, 0, 0, 0, NULL},
    {"gfx902", CDISASM_CPU_GROUP_AMDGPU | 3u, 0, 0, 0, 0, NULL},
    {"gfx904", CDISASM_CPU_GROUP_AMDGPU | 3u, 0, 0, 0, 0, NULL},
    {"gfx906", CDISASM_CPU_GROUP_AMDGPU | 3u, 0, 0, 0, 0, NULL},
    {"gfx909", CDISASM_CPU_GROUP_AMDGPU | 3u, 0, 0, 0, 0, NULL},
    {"gfx90c", CDISASM_CPU_GROUP_AMDGPU | 3u, 0, 0, 0, 0, NULL},
    {"gfx90a", CDISASM_CPU_GROUP_AMDGPU | 4u, 0, 0, 0, 0, "AMD CDNA2 (MI200)"},
    {"gfx942", CDISASM_CPU_GROUP_AMDGPU | 5u, 0, 0, 0, 0, "AMD CDNA3 (MI300: gfx940, gfx942)"},
    {"gfx940", CDISASM_CPU_GROUP_AMDGPU | 5u, 0, 0, 0, 0, NULL},
    {"gfx10.1", CDISASM_CPU_GROUP_AMDGPU | 6u, 0, 0, 0, 0, "AMD RDNA1 (gfx1010..gfx1013)"},
    {"gfx1010", CDISASM_CPU_GROUP_AMDGPU | 6u, 0, 0, 0, 0, NULL},
    {"gfx1011", CDISASM_CPU_GROUP_AMDGPU | 6u, 0, 0, 0, 0, NULL},
    {"gfx1012", CDISASM_CPU_GROUP_AMDGPU | 6u, 0, 0, 0, 0, NULL},
    {"gfx1013", CDISASM_CPU_GROUP_AMDGPU | 6u, 0, 0, 0, 0, NULL},
    {"gfx10.3", CDISASM_CPU_GROUP_AMDGPU | 7u, 0, 0, 0, 0, "AMD RDNA2 (gfx1030..gfx1036)"},
    {"gfx1030", CDISASM_CPU_GROUP_AMDGPU | 7u, 0, 0, 0, 0, NULL},
    {"gfx1031", CDISASM_CPU_GROUP_AMDGPU | 7u, 0, 0, 0, 0, NULL},
    {"gfx1032", CDISASM_CPU_GROUP_AMDGPU | 7u, 0, 0, 0, 0, NULL},
    {"gfx1033", CDISASM_CPU_GROUP_AMDGPU | 7u, 0, 0, 0, 0, NULL},
    {"gfx1034", CDISASM_CPU_GROUP_AMDGPU | 7u, 0, 0, 0, 0, NULL},
    {"gfx1035", CDISASM_CPU_GROUP_AMDGPU | 7u, 0, 0, 0, 0, NULL},
    {"gfx1036", CDISASM_CPU_GROUP_AMDGPU | 7u, 0, 0, 0, 0, NULL},
    {"gfx11", CDISASM_CPU_GROUP_AMDGPU | 8u, 0, 0, 0, 0, "AMD RDNA3 (gfx1100..gfx1153; no tables yet)"},
    {"gfx1100", CDISASM_CPU_GROUP_AMDGPU | 8u, 0, 0, 0, 0, NULL},
    {"gfx1101", CDISASM_CPU_GROUP_AMDGPU | 8u, 0, 0, 0, 0, NULL},
    {"gfx1102", CDISASM_CPU_GROUP_AMDGPU | 8u, 0, 0, 0, 0, NULL},
    {"gfx1103", CDISASM_CPU_GROUP_AMDGPU | 8u, 0, 0, 0, 0, NULL},
    {"gfx1150", CDISASM_CPU_GROUP_AMDGPU | 8u, 0, 0, 0, 0, NULL},
    {"gfx1151", CDISASM_CPU_GROUP_AMDGPU | 8u, 0, 0, 0, 0, NULL},
    {"gfx1152", CDISASM_CPU_GROUP_AMDGPU | 8u, 0, 0, 0, 0, NULL},
    {"gfx1153", CDISASM_CPU_GROUP_AMDGPU | 8u, 0, 0, 0, 0, NULL},
    {"gfx12", CDISASM_CPU_GROUP_AMDGPU | 9u, 0, 0, 0, 0, "AMD RDNA4 (gfx1200, gfx1201; no tables yet)"},
    {"gfx1200", CDISASM_CPU_GROUP_AMDGPU | 9u, 0, 0, 0, 0, NULL},
    {"gfx1201", CDISASM_CPU_GROUP_AMDGPU | 9u, 0, 0, 0, 0, NULL},
#endif
#if XXASM_ENABLE_AVR
    {"avr6", CDISASM_CPU_GROUP_AVR | 0u, 0, 0, 0, 0, "AVR avr6 (ATmega2560): avr51 + EIJMP/EICALL"},
    {"avr", CDISASM_CPU_GROUP_AVR | 0u, 0, 0, 0, 0, NULL},
    {"avr1", CDISASM_CPU_GROUP_AVR | 1u, 0, 0, 0, 0, "AVR avr1: no SRAM, no ADIW/IJMP, bare LPM"},
    {"avr2", CDISASM_CPU_GROUP_AVR | 2u, 0, 0, 0, 0, "AVR avr2: classic core without MUL, MOVW, JMP/CALL"},
    {"avr25", CDISASM_CPU_GROUP_AVR | 3u, 0, 0, 0, 0, "AVR avr25 (ATtiny85): avr2 + MOVW, LPM Rd, SPM, BREAK"},
    {"avr3", CDISASM_CPU_GROUP_AVR | 4u, 0, 0, 0, 0, "AVR avr3: avr2 + JMP/CALL"},
    {"avr31", CDISASM_CPU_GROUP_AVR | 5u, 0, 0, 0, 0, "AVR avr31: avr3 + ELPM"},
    {"avr35", CDISASM_CPU_GROUP_AVR | 6u, 0, 0, 0, 0, "AVR avr35: avr3 + MOVW, LPM Rd, SPM, BREAK"},
    {"avr4", CDISASM_CPU_GROUP_AVR | 7u, 0, 0, 0, 0, "AVR avr4 (ATmega88): avr25 + MUL"},
    {"avr5", CDISASM_CPU_GROUP_AVR | 8u, 0, 0, 0, 0, "AVR avr5 (ATmega328P): avr4 + JMP/CALL"},
    {"avr51", CDISASM_CPU_GROUP_AVR | 9u, 0, 0, 0, 0, "AVR avr51 (ATmega128): avr5 + ELPM Rd"},
    {"avrxmega1", CDISASM_CPU_GROUP_AVR | 10u, 0, 0, 0, 0, "AVR XMEGA: avr6 + DES, SPM Z+"},
    {"avrxmega2", CDISASM_CPU_GROUP_AVR | 11u, 0, 0, 0, 0, "AVR XMEGA (avrxmega2)"},
    {"avrxmega3", CDISASM_CPU_GROUP_AVR | 12u, 0, 0, 0, 0, "AVR avrxmega3 (tinyAVR 0/1, megaAVR 0): avr5 without SPM"},
    {"avrxmega4", CDISASM_CPU_GROUP_AVR | 13u, 0, 0, 0, 0, "AVR XMEGA (avrxmega4)"},
    {"avrxmega5", CDISASM_CPU_GROUP_AVR | 14u, 0, 0, 0, 0, "AVR XMEGA (avrxmega5)"},
    {"avrxmega6", CDISASM_CPU_GROUP_AVR | 15u, 0, 0, 0, 0, "AVR XMEGA (avrxmega6)"},
    {"avrxmega", CDISASM_CPU_GROUP_AVR | 15u, 0, 0, 0, 0, NULL},
    {"avrxmega7", CDISASM_CPU_GROUP_AVR | 16u, 0, 0, 0, 0, "AVR XMEGA (avrxmega7)"},
    {"avrtiny", CDISASM_CPU_GROUP_AVR | 17u, 0, 0, 0, 0, "AVR avrtiny (ATtiny10): reduced core, 16-bit LDS/STS"},
    {"avrxmegau", CDISASM_CPU_GROUP_AVR | 18u, 0, 0, 0, 0, "AVR XMEGA U (ATxmega128A1U): + XCH, LAS, LAC, LAT"},
    {"at90s1200", CDISASM_CPU_GROUP_AVR | 19u, 0, 0, 0, 0, "AVR AT90S1200: avr1 without LPM"},
    {"at86rf401", CDISASM_CPU_GROUP_AVR | 20u, 0, 0, 0, 0, "AVR AT86RF401: avr2 + MOVW, LPM Rd"},
    {"attiny26", CDISASM_CPU_GROUP_AVR | 21u, 0, 0, 0, 0, "AVR ATtiny26: avr2 + LPM Rd"},
    {"atmega8", CDISASM_CPU_GROUP_AVR | 22u, 0, 0, 0, 0, "AVR ATmega8/8515/8535: avr4 without BREAK"},
    {"atmega161", CDISASM_CPU_GROUP_AVR | 23u, 0, 0, 0, 0, "AVR ATmega161/163: avr5 without BREAK"},
    {"at94k", CDISASM_CPU_GROUP_AVR | 24u, 0, 0, 0, 0, "AVR AT94K: avr5 without BREAK and SPM"},
    {"avr128da28", CDISASM_CPU_GROUP_AVR | 25u, 0, 0, 0, 0, "AVR AVR128Dx: avr51 + SPM Z+"},
    {"avr64da28", CDISASM_CPU_GROUP_AVR | 26u, 0, 0, 0, 0, "AVR AVR64Dx: avr5 + SPM Z+"},
#endif
#if XXASM_ENABLE_CRIS
    {"cris", CDISASM_CPU_GROUP_CRIS | 0u, 0, 0, 0, 0, "Axis CRIS v0..v10 (ETRAX 1..100LX)"},
    {"crisv10", CDISASM_CPU_GROUP_CRIS | 0u, 0, 0, 0, 0, NULL},
    {"criscommon", CDISASM_CPU_GROUP_CRIS | 1u, 0, 0, 0, 0, "Axis CRIS, the common subset of v10 and v32"},
    {"crisv32", CDISASM_CPU_GROUP_CRIS | 2u, 0, 0, 0, 0, "Axis CRISv32 (ETRAX FS, ARTPEC-3)"},
#endif
#if XXASM_ENABLE_H8300
    {"h8300", CDISASM_CPU_GROUP_H8300 | 0u, 0, 0, 0, 1, "Renesas H8/300 (big-endian)"},
    {"h8300h", CDISASM_CPU_GROUP_H8300 | 1u, 0, 0, 0, 1, "Renesas H8/300H, advanced mode (big-endian)"},
    {"h8300hn", CDISASM_CPU_GROUP_H8300 | 2u, 0, 0, 0, 1, "Renesas H8/300H, normal mode (big-endian)"},
    {"h8300s", CDISASM_CPU_GROUP_H8300 | 3u, 0, 0, 0, 1, "Renesas H8S, advanced mode (big-endian)"},
    {"h8300sn", CDISASM_CPU_GROUP_H8300 | 4u, 0, 0, 0, 1, "Renesas H8S, normal mode (big-endian)"},
    {"h8300sx", CDISASM_CPU_GROUP_H8300 | 5u, 0, 0, 0, 1, "Renesas H8SX, advanced mode (big-endian)"},
    {"h8300sxn", CDISASM_CPU_GROUP_H8300 | 6u, 0, 0, 0, 1, "Renesas H8SX, normal mode (big-endian)"},
#endif
#if XXASM_ENABLE_HEXAGON
    {"hexagon", CDISASM_CPU_GROUP_HEXAGON | 0u, 0, 0, 0, 0, "Hexagon V79 with HVX (128-byte), audio, IEEE/qfloat HVX, zreg, cabac: everything LLVM 21 decodes"},
    {"hexagonv5", CDISASM_CPU_GROUP_HEXAGON | 1u, 0, 0, 0, 0, "Hexagon V5 scalar ISA (LLVM's default features)"},
    {"hexagonv55", CDISASM_CPU_GROUP_HEXAGON | 2u, 0, 0, 0, 0, "Hexagon V55 scalar ISA (LLVM's default features)"},
    {"hexagonv60", CDISASM_CPU_GROUP_HEXAGON | 3u, 0, 0, 0, 0, "Hexagon V60 scalar ISA (LLVM's default features)"},
    {"hexagonv62", CDISASM_CPU_GROUP_HEXAGON | 4u, 0, 0, 0, 0, "Hexagon V62 scalar ISA (LLVM's default features)"},
    {"hexagonv65", CDISASM_CPU_GROUP_HEXAGON | 5u, 0, 0, 0, 0, "Hexagon V65 scalar ISA (LLVM's default features)"},
    {"hexagonv66", CDISASM_CPU_GROUP_HEXAGON | 6u, 0, 0, 0, 0, "Hexagon V66 scalar ISA (LLVM's default features)"},
    {"hexagonv67", CDISASM_CPU_GROUP_HEXAGON | 7u, 0, 0, 0, 0, "Hexagon V67 scalar ISA (LLVM's default features)"},
    {"hexagonv67t", CDISASM_CPU_GROUP_HEXAGON | 8u, 0, 0, 0, 0, "Hexagon V67T scalar ISA (LLVM's default features)"},
    {"hexagonv68", CDISASM_CPU_GROUP_HEXAGON | 9u, 0, 0, 0, 0, "Hexagon V68 scalar ISA (LLVM's default features)"},
    {"hexagonv69", CDISASM_CPU_GROUP_HEXAGON | 10u, 0, 0, 0, 0, "Hexagon V69 scalar ISA (LLVM's default features)"},
    {"hexagonv71", CDISASM_CPU_GROUP_HEXAGON | 11u, 0, 0, 0, 0, "Hexagon V71 scalar ISA (LLVM's default features)"},
    {"hexagonv71t", CDISASM_CPU_GROUP_HEXAGON | 12u, 0, 0, 0, 0, "Hexagon V71T scalar ISA (LLVM's default features)"},
    {"hexagonv73", CDISASM_CPU_GROUP_HEXAGON | 13u, 0, 0, 0, 0, "Hexagon V73 scalar ISA (LLVM's default features)"},
    {"hexagonv75", CDISASM_CPU_GROUP_HEXAGON | 14u, 0, 0, 0, 0, "Hexagon V75 scalar ISA (LLVM's default features)"},
    {"hexagonv79", CDISASM_CPU_GROUP_HEXAGON | 15u, 0, 0, 0, 0, "Hexagon V79 scalar ISA (LLVM's default features)"},
    {"hexagonv60-hvx", CDISASM_CPU_GROUP_HEXAGON | 16u, 0, 0, 0, 0, "Hexagon V60 with HVX V60 (128-byte)"},
    {"hexagonv62-hvx", CDISASM_CPU_GROUP_HEXAGON | 17u, 0, 0, 0, 0, "Hexagon V62 with HVX V62 (128-byte)"},
    {"hexagonv65-hvx", CDISASM_CPU_GROUP_HEXAGON | 18u, 0, 0, 0, 0, "Hexagon V65 with HVX V65 (128-byte)"},
    {"hexagonv66-hvx", CDISASM_CPU_GROUP_HEXAGON | 19u, 0, 0, 0, 0, "Hexagon V66 with HVX V66 (128-byte)"},
    {"hexagonv67-hvx", CDISASM_CPU_GROUP_HEXAGON | 20u, 0, 0, 0, 0, "Hexagon V67 with HVX V67 (128-byte)"},
    {"hexagonv67t-hvx", CDISASM_CPU_GROUP_HEXAGON | 21u, 0, 0, 0, 0, "Hexagon V67T with HVX V67 (128-byte)"},
    {"hexagonv68-hvx", CDISASM_CPU_GROUP_HEXAGON | 22u, 0, 0, 0, 0, "Hexagon V68 with HVX V68 (128-byte)"},
    {"hexagonv69-hvx", CDISASM_CPU_GROUP_HEXAGON | 23u, 0, 0, 0, 0, "Hexagon V69 with HVX V69 (128-byte)"},
    {"hexagonv71-hvx", CDISASM_CPU_GROUP_HEXAGON | 24u, 0, 0, 0, 0, "Hexagon V71 with HVX V71 (128-byte)"},
    {"hexagonv71t-hvx", CDISASM_CPU_GROUP_HEXAGON | 25u, 0, 0, 0, 0, "Hexagon V71T with HVX V71 (128-byte)"},
    {"hexagonv73-hvx", CDISASM_CPU_GROUP_HEXAGON | 26u, 0, 0, 0, 0, "Hexagon V73 with HVX V73 (128-byte)"},
    {"hexagonv75-hvx", CDISASM_CPU_GROUP_HEXAGON | 27u, 0, 0, 0, 0, "Hexagon V75 with HVX V75 (128-byte)"},
    {"hexagonv79-hvx", CDISASM_CPU_GROUP_HEXAGON | 28u, 0, 0, 0, 0, "Hexagon V79 with HVX V79 (128-byte)"},
    {"qdsp6", CDISASM_CPU_GROUP_HEXAGON | 0u, 0, 0, 0, 0, NULL},
#endif
#if XXASM_ENABLE_HPPA
    {"hppa1.0", CDISASM_CPU_GROUP_HPPA | 0u, 0, 0, 0, 1, "HP PA-RISC 1.0 (big-endian)"},
    {"hppa", CDISASM_CPU_GROUP_HPPA | 0u, 0, 0, 0, 1, NULL},
    {"hppa1.1", CDISASM_CPU_GROUP_HPPA | 1u, 0, 0, 0, 1, "HP PA-RISC 1.1"},
    {"hppa2.0", CDISASM_CPU_GROUP_HPPA | 2u, 0, 0, 0, 1, "HP PA-RISC 2.0 (narrow, 32-bit addresses)"},
    {"parisc", CDISASM_CPU_GROUP_HPPA | 2u, 0, 0, 0, 1, NULL},
    {"hppa2.0w", CDISASM_CPU_GROUP_HPPA | 3u, 0, 0, 0, 1, "HP PA-RISC 2.0W (wide, 64-bit addresses)"},
    {"hppa64", CDISASM_CPU_GROUP_HPPA | 3u, 0, 0, 0, 1, NULL},
#endif
#if XXASM_ENABLE_LANAI
    {"lanai", CDISASM_CPU_GROUP_LANAI | 0u, 0, 0, 0, 1, "Google Lanai (32-bit, big-endian)"},
#endif
#if XXASM_ENABLE_M32R
    {"m32r", CDISASM_CPU_GROUP_M32R | 0u, 0, 0, 0, 1, "Renesas M32R (big-endian)"},
    {"m32rx", CDISASM_CPU_GROUP_M32R | 1u, 0, 0, 0, 1, "Renesas M32RX (big-endian)"},
    {"m32r2", CDISASM_CPU_GROUP_M32R | 2u, 0, 0, 0, 1, "Renesas M32R2 (big-endian)"},
    {"m32rle", CDISASM_CPU_GROUP_M32R | 0u, 1, 0, 0, 0, "Renesas M32R (little-endian)"},
    {"m32rxle", CDISASM_CPU_GROUP_M32R | 1u, 1, 0, 0, 0, "Renesas M32RX (little-endian)"},
    {"m32r2le", CDISASM_CPU_GROUP_M32R | 2u, 1, 0, 0, 0, "Renesas M32R2 (little-endian)"},
#endif
#if XXASM_ENABLE_MCS51
    {"8051", CDISASM_CPU_GROUP_MCS51 | 0u, 0, 0, 0, 1, "Intel 8051 (MCS-51)"},
    {"mcs51", CDISASM_CPU_GROUP_MCS51 | 0u, 0, 0, 0, 1, NULL},
    {"i8051", CDISASM_CPU_GROUP_MCS51 | 0u, 0, 0, 0, 1, NULL},
    {"8052", CDISASM_CPU_GROUP_MCS51 | 1u, 0, 0, 0, 1, "Intel 8052 (MCS-51 with timer 2 SFRs)"},
    {"i8052", CDISASM_CPU_GROUP_MCS51 | 1u, 0, 0, 0, 1, NULL},
#endif
#if XXASM_ENABLE_MSP430
    {"msp430", CDISASM_CPU_GROUP_MSP430 | 0u, 0, 0, 0, 0, "TI MSP430 (16-bit CPU)"},
    {"generic", CDISASM_CPU_GROUP_MSP430 | 0u, 0, 0, 0, 0, NULL},
    {"msp430x", CDISASM_CPU_GROUP_MSP430 | 1u, 0, 0, 0, 0, "TI MSP430X: the MSP430 instructions (no 430X extension words)"},
#endif
#if XXASM_ENABLE_NS32K
    {"ns32032", CDISASM_CPU_GROUP_NS32K | 0u, 0, 0, 0, 0, "National Semiconductor NS32032 (+ NS32081 FPU, NS32082 MMU)"},
    {"ns32332", CDISASM_CPU_GROUP_NS32K | 1u, 0, 0, 0, 0, "National Semiconductor NS32332"},
    {"ns32532", CDISASM_CPU_GROUP_NS32K | 2u, 0, 0, 0, 0, "National Semiconductor NS32532 (+ NS32381 FPU)"},
    {"ns32k", CDISASM_CPU_GROUP_NS32K | 0u, 0, 0, 0, 0, NULL},
    {"ns32000", CDISASM_CPU_GROUP_NS32K | 0u, 0, 0, 0, 0, NULL},
#endif
#if XXASM_ENABLE_PDP11
    {"pdp11", CDISASM_CPU_GROUP_PDP11 | 0u, 0, 0, 0, 0, "DEC PDP-11, every extension (EIS, FIS, FP11, CIS, ...)"},
    {"pdp-11", CDISASM_CPU_GROUP_PDP11 | 0u, 0, 0, 0, 0, NULL},
    {"ka11", CDISASM_CPU_GROUP_PDP11 | 1u, 0, 0, 0, 0, "PDP-11 KA11 (11/15, 11/20): base set"},
    {"kb11", CDISASM_CPU_GROUP_PDP11 | 2u, 0, 0, 0, 0, "PDP-11 KB11 (11/45, 11/50, 11/55, 11/70): EIS, SPL"},
    {"kd11a", CDISASM_CPU_GROUP_PDP11 | 3u, 0, 0, 0, 0, "PDP-11 KD11-A (11/35, 11/40): limited EIS"},
    {"kd11b", CDISASM_CPU_GROUP_PDP11 | 4u, 0, 0, 0, 0, "PDP-11 KD11-B (11/05, 11/10): base set"},
    {"kd11d", CDISASM_CPU_GROUP_PDP11 | 5u, 0, 0, 0, 0, "PDP-11 KD11-D (11/04): base set"},
    {"kd11e", CDISASM_CPU_GROUP_PDP11 | 6u, 0, 0, 0, 0, "PDP-11 KD11-E (11/34): EIS, MTPS/MFPS"},
    {"kd11f", CDISASM_CPU_GROUP_PDP11 | 7u, 0, 0, 0, 0, "PDP-11 KD11-F (11/03): limited EIS, MTPS/MFPS"},
    {"kd11h", CDISASM_CPU_GROUP_PDP11 | 8u, 0, 0, 0, 0, "PDP-11 KD11-H: limited EIS, MTPS/MFPS"},
    {"kd11q", CDISASM_CPU_GROUP_PDP11 | 9u, 0, 0, 0, 0, "PDP-11 KD11-Q: limited EIS, MTPS/MFPS"},
    {"kd11k", CDISASM_CPU_GROUP_PDP11 | 10u, 0, 0, 0, 0, "PDP-11 KD11-K (11/60): EIS, MTPS/MFPS, LDUB/MED/XFC, MFPT"},
    {"kd11z", CDISASM_CPU_GROUP_PDP11 | 11u, 0, 0, 0, 0, "PDP-11 KD11-Z (11/44): EIS, MTPS/MFPS, MFPT, SPL, CSM"},
    {"f11", CDISASM_CPU_GROUP_PDP11 | 12u, 0, 0, 0, 0, "PDP-11 F11 (11/23, 11/24): EIS, MTPS/MFPS, MFPT"},
    {"j11", CDISASM_CPU_GROUP_PDP11 | 13u, 0, 0, 0, 0, "PDP-11 J11 (11/53 ... 11/94): EIS, MTPS/MFPS, MFPT, SPL, CSM, TSTSET/WRTLCK"},
    {"t11", CDISASM_CPU_GROUP_PDP11 | 14u, 0, 0, 0, 0, "PDP-11 T11 (11/21): limited EIS, MTPS/MFPS"},
    {"11/34a", CDISASM_CPU_GROUP_PDP11 | 15u, 0, 0, 0, 0, "PDP-11 11/34A: KD11-E with the FP11"},
#endif
#if XXASM_ENABLE_RL78
    {"rl78", CDISASM_CPU_GROUP_RL78 | 0u, 0, 0, 0, 0, "Renesas RL78 (no core flags: G13 instruction set)"},
    {"rl78-g10", CDISASM_CPU_GROUP_RL78 | 1u, 0, 0, 0, 0, "Renesas RL78-G10 (RL78-S1 core)"},
    {"rl78-g13", CDISASM_CPU_GROUP_RL78 | 2u, 0, 0, 0, 0, "Renesas RL78-G13 (RL78-S2 core)"},
    {"rl78-g14", CDISASM_CPU_GROUP_RL78 | 3u, 0, 0, 0, 0, "Renesas RL78-G14 (RL78-S3 core: mulh/div/mac)"},
#endif
#if XXASM_ENABLE_RX
    {"rx", CDISASM_CPU_GROUP_RX | 0u, 0, 0, 0, 0, "Renesas RXv1 with FPU (rxv1)"},
    {"rxv1", CDISASM_CPU_GROUP_RX | 0u, 0, 0, 0, 0, "Renesas RXv1 with FPU"},
    {"rxv2", CDISASM_CPU_GROUP_RX | 1u, 0, 0, 0, 0, "Renesas RXv2"},
    {"rxv3", CDISASM_CPU_GROUP_RX | 2u, 0, 0, 0, 0, "Renesas RXv3"},
    {"rxv3-dfpu", CDISASM_CPU_GROUP_RX | 3u, 0, 0, 0, 0, "Renesas RXv3 with double-precision FPU"},
    {"rx100", CDISASM_CPU_GROUP_RX | 4u, 0, 0, 0, 0, "Renesas RX100 (RXv1, no FPU)"},
    {"rx200", CDISASM_CPU_GROUP_RX | 5u, 0, 0, 0, 0, "Renesas RX200 (RXv1, no FPU)"},
    {"rx600", CDISASM_CPU_GROUP_RX | 6u, 0, 0, 0, 0, "Renesas RX600 (RXv1 with FPU)"},
    {"rx610", CDISASM_CPU_GROUP_RX | 7u, 0, 0, 0, 0, "Renesas RX610 (RXv1 with FPU, no MVTIPL)"},
    {"rx-be", CDISASM_CPU_GROUP_RX | 0u, 1, 0, 0, 0, "Renesas RXv1, big-endian data"},
    {"rxv2-be", CDISASM_CPU_GROUP_RX | 1u, 1, 0, 0, 0, "Renesas RXv2, big-endian data"},
    {"rxv3-be", CDISASM_CPU_GROUP_RX | 2u, 1, 0, 0, 0, "Renesas RXv3, big-endian data"},
    {"rxv3-dfpu-be", CDISASM_CPU_GROUP_RX | 3u, 1, 0, 0, 0, "Renesas RXv3 with DFPU, big-endian data"},
    {"rx100-be", CDISASM_CPU_GROUP_RX | 4u, 1, 0, 0, 0, "Renesas RX100, big-endian data"},
    {"rx200-be", CDISASM_CPU_GROUP_RX | 5u, 1, 0, 0, 0, "Renesas RX200, big-endian data"},
    {"rx600-be", CDISASM_CPU_GROUP_RX | 6u, 1, 0, 0, 0, "Renesas RX600, big-endian data"},
    {"rx610-be", CDISASM_CPU_GROUP_RX | 7u, 1, 0, 0, 0, "Renesas RX610, big-endian data"},
#endif
#if XXASM_ENABLE_SH
    {"sh", CDISASM_CPU_GROUP_SH | 0u, 0, 0, 0, 0, "SH-1, little-endian"},
    {"sheb", CDISASM_CPU_GROUP_SH | 0u, 0, 0, 0, 1, "SH-1, big-endian"},
    {"shel", CDISASM_CPU_GROUP_SH | 0u, 0, 0, 0, 0, NULL},
    {"sh2", CDISASM_CPU_GROUP_SH | 1u, 0, 0, 0, 0, "SH-2, little-endian"},
    {"sh2eb", CDISASM_CPU_GROUP_SH | 1u, 0, 0, 0, 1, "SH-2, big-endian"},
    {"sh2el", CDISASM_CPU_GROUP_SH | 1u, 0, 0, 0, 0, NULL},
    {"sh2e", CDISASM_CPU_GROUP_SH | 2u, 0, 0, 0, 0, "SH-2E (SH-2 + single-precision FPU), little-endian"},
    {"sh2eeb", CDISASM_CPU_GROUP_SH | 2u, 0, 0, 0, 1, "SH-2E (SH-2 + single-precision FPU), big-endian"},
    {"sh2eel", CDISASM_CPU_GROUP_SH | 2u, 0, 0, 0, 0, NULL},
    {"sh-dsp", CDISASM_CPU_GROUP_SH | 3u, 0, 0, 0, 0, "SH-DSP (SH-2 + DSP), little-endian"},
    {"sh-dspeb", CDISASM_CPU_GROUP_SH | 3u, 0, 0, 0, 1, "SH-DSP (SH-2 + DSP), big-endian"},
    {"sh-dspel", CDISASM_CPU_GROUP_SH | 3u, 0, 0, 0, 0, NULL},
    {"sh3", CDISASM_CPU_GROUP_SH | 4u, 0, 0, 0, 0, "SH-3, little-endian"},
    {"sh3eb", CDISASM_CPU_GROUP_SH | 4u, 0, 0, 0, 1, "SH-3, big-endian"},
    {"sh3el", CDISASM_CPU_GROUP_SH | 4u, 0, 0, 0, 0, NULL},
    {"sh3-nommu", CDISASM_CPU_GROUP_SH | 5u, 0, 0, 0, 0, "SH-3 without MMU, little-endian"},
    {"sh3-nommueb", CDISASM_CPU_GROUP_SH | 5u, 0, 0, 0, 1, "SH-3 without MMU, big-endian"},
    {"sh3-nommuel", CDISASM_CPU_GROUP_SH | 5u, 0, 0, 0, 0, NULL},
    {"sh3-dsp", CDISASM_CPU_GROUP_SH | 6u, 0, 0, 0, 0, "SH3-DSP, little-endian"},
    {"sh3-dspeb", CDISASM_CPU_GROUP_SH | 6u, 0, 0, 0, 1, "SH3-DSP, big-endian"},
    {"sh3-dspel", CDISASM_CPU_GROUP_SH | 6u, 0, 0, 0, 0, NULL},
    {"sh3e", CDISASM_CPU_GROUP_SH | 7u, 0, 0, 0, 0, "SH-3E (SH-3 + FPU), little-endian"},
    {"sh3eeb", CDISASM_CPU_GROUP_SH | 7u, 0, 0, 0, 1, "SH-3E (SH-3 + FPU), big-endian"},
    {"sh3eel", CDISASM_CPU_GROUP_SH | 7u, 0, 0, 0, 0, NULL},
    {"sh4", CDISASM_CPU_GROUP_SH | 8u, 0, 0, 0, 0, "SH-4, little-endian"},
    {"sh4eb", CDISASM_CPU_GROUP_SH | 8u, 0, 0, 0, 1, "SH-4, big-endian"},
    {"sh4el", CDISASM_CPU_GROUP_SH | 8u, 0, 0, 0, 0, NULL},
    {"sh4a", CDISASM_CPU_GROUP_SH | 9u, 0, 0, 0, 0, "SH-4A, little-endian"},
    {"sh4aeb", CDISASM_CPU_GROUP_SH | 9u, 0, 0, 0, 1, "SH-4A, big-endian"},
    {"sh4ael", CDISASM_CPU_GROUP_SH | 9u, 0, 0, 0, 0, NULL},
    {"sh4al-dsp", CDISASM_CPU_GROUP_SH | 10u, 0, 0, 0, 0, "SH4AL-DSP, little-endian"},
    {"sh4al-dspeb", CDISASM_CPU_GROUP_SH | 10u, 0, 0, 0, 1, "SH4AL-DSP, big-endian"},
    {"sh4al-dspel", CDISASM_CPU_GROUP_SH | 10u, 0, 0, 0, 0, NULL},
    {"sh4-nofpu", CDISASM_CPU_GROUP_SH | 11u, 0, 0, 0, 0, "SH-4 without FPU, little-endian"},
    {"sh4-nofpueb", CDISASM_CPU_GROUP_SH | 11u, 0, 0, 0, 1, "SH-4 without FPU, big-endian"},
    {"sh4-nofpuel", CDISASM_CPU_GROUP_SH | 11u, 0, 0, 0, 0, NULL},
    {"sh4-nommu-nofpu", CDISASM_CPU_GROUP_SH | 12u, 0, 0, 0, 0, "SH-4 without MMU or FPU, little-endian"},
    {"sh4-nommu-nofpueb", CDISASM_CPU_GROUP_SH | 12u, 0, 0, 0, 1, "SH-4 without MMU or FPU, big-endian"},
    {"sh4-nommu-nofpuel", CDISASM_CPU_GROUP_SH | 12u, 0, 0, 0, 0, NULL},
    {"sh4a-nofpu", CDISASM_CPU_GROUP_SH | 13u, 0, 0, 0, 0, "SH-4A without FPU, little-endian"},
    {"sh4a-nofpueb", CDISASM_CPU_GROUP_SH | 13u, 0, 0, 0, 1, "SH-4A without FPU, big-endian"},
    {"sh4a-nofpuel", CDISASM_CPU_GROUP_SH | 13u, 0, 0, 0, 0, NULL},
    {"sh2a", CDISASM_CPU_GROUP_SH | 14u, 0, 0, 0, 0, "SH-2A (with FPU), little-endian"},
    {"sh2aeb", CDISASM_CPU_GROUP_SH | 14u, 0, 0, 0, 1, "SH-2A (with FPU), big-endian"},
    {"sh2ael", CDISASM_CPU_GROUP_SH | 14u, 0, 0, 0, 0, NULL},
    {"sh2a-nofpu", CDISASM_CPU_GROUP_SH | 15u, 0, 0, 0, 0, "SH-2A without FPU, little-endian"},
    {"sh2a-nofpueb", CDISASM_CPU_GROUP_SH | 15u, 0, 0, 0, 1, "SH-2A without FPU, big-endian"},
    {"sh2a-nofpuel", CDISASM_CPU_GROUP_SH | 15u, 0, 0, 0, 0, NULL},
    {"sh2a-nofpu-or-sh4-nommu-nofpu", CDISASM_CPU_GROUP_SH | 16u, 0, 0, 0, 0, "common subset of SH-2A-nofpu and SH-4-nommu-nofpu, little-endian"},
    {"sh2a-nofpu-or-sh4-nommu-nofpueb", CDISASM_CPU_GROUP_SH | 16u, 0, 0, 0, 1, "common subset of SH-2A-nofpu and SH-4-nommu-nofpu, big-endian"},
    {"sh2a-nofpu-or-sh4-nommu-nofpuel", CDISASM_CPU_GROUP_SH | 16u, 0, 0, 0, 0, NULL},
    {"sh2a-nofpu-or-sh3-nommu", CDISASM_CPU_GROUP_SH | 17u, 0, 0, 0, 0, "common subset of SH-2A-nofpu and SH-3-nommu, little-endian"},
    {"sh2a-nofpu-or-sh3-nommueb", CDISASM_CPU_GROUP_SH | 17u, 0, 0, 0, 1, "common subset of SH-2A-nofpu and SH-3-nommu, big-endian"},
    {"sh2a-nofpu-or-sh3-nommuel", CDISASM_CPU_GROUP_SH | 17u, 0, 0, 0, 0, NULL},
    {"sh2a-or-sh4", CDISASM_CPU_GROUP_SH | 18u, 0, 0, 0, 0, "common subset of SH-2A and SH-4, little-endian"},
    {"sh2a-or-sh4eb", CDISASM_CPU_GROUP_SH | 18u, 0, 0, 0, 1, "common subset of SH-2A and SH-4, big-endian"},
    {"sh2a-or-sh4el", CDISASM_CPU_GROUP_SH | 18u, 0, 0, 0, 0, NULL},
    {"sh2a-or-sh3e", CDISASM_CPU_GROUP_SH | 19u, 0, 0, 0, 0, "common subset of SH-2A and SH-3E, little-endian"},
    {"sh2a-or-sh3eeb", CDISASM_CPU_GROUP_SH | 19u, 0, 0, 0, 1, "common subset of SH-2A and SH-3E, big-endian"},
    {"sh2a-or-sh3eel", CDISASM_CPU_GROUP_SH | 19u, 0, 0, 0, 0, NULL},
    {"sh1", CDISASM_CPU_GROUP_SH | 0u, 0, 0, 0, 0, NULL},
    {"sh1eb", CDISASM_CPU_GROUP_SH | 0u, 0, 0, 0, 1, NULL},
#endif
#if XXASM_ENABLE_SPARC
    {"sparc", CDISASM_CPU_GROUP_SPARC | 0u, 32, 0, 0, 1, "SPARC V8 (32-bit, big-endian)"},
    {"sparcv8", CDISASM_CPU_GROUP_SPARC | 0u, 32, 0, 0, 1, "SPARC V8 (32-bit, big-endian)"},
    {"sparcel", CDISASM_CPU_GROUP_SPARC | 8u, 32, 0, 0, 0, "SPARC V8 (32-bit, little-endian)"},
    {"leon2", CDISASM_CPU_GROUP_SPARC | 0u, 32, 0, 0, 1, "LEON2 (SPARC V8)"},
    {"leon3", CDISASM_CPU_GROUP_SPARC | 0u, 32, 0, 0, 1, "LEON3 (SPARC V8)"},
    {"leon4", CDISASM_CPU_GROUP_SPARC | 1u, 32, 0, 0, 1, "LEON4 (SPARC V8 + casa)"},
    {"gr712rc", CDISASM_CPU_GROUP_SPARC | 1u, 32, 0, 0, 1, "GR712RC (LEON3FT, V8 + casa)"},
    {"gr740", CDISASM_CPU_GROUP_SPARC | 1u, 32, 0, 0, 1, "GR740 (LEON4, V8 + casa)"},
    {"sparcv9", CDISASM_CPU_GROUP_SPARC | 2u, 64, 0, 0, 1, "SPARC V9 (64-bit)"},
    {"sparc64", CDISASM_CPU_GROUP_SPARC | 2u, 64, 0, 0, 1, "SPARC V9 (64-bit)"},
    {"ultrasparc", CDISASM_CPU_GROUP_SPARC | 3u, 64, 0, 0, 1, "UltraSPARC (V9 + VIS)"},
    {"ultrasparc3", CDISASM_CPU_GROUP_SPARC | 4u, 64, 0, 0, 1, "UltraSPARC III (V9 + VIS2)"},
    {"niagara", CDISASM_CPU_GROUP_SPARC | 5u, 64, 0, 0, 1, "UltraSPARC T1 (UA2005)"},
    {"niagara2", CDISASM_CPU_GROUP_SPARC | 5u, 64, 0, 0, 1, "UltraSPARC T2 (UA2005)"},
    {"niagara3", CDISASM_CPU_GROUP_SPARC | 6u, 64, 0, 0, 1, "SPARC T3 (VIS3, UA2007)"},
    {"niagara4", CDISASM_CPU_GROUP_SPARC | 7u, 64, 0, 0, 1, "SPARC T4 (OSA2011, crypto)"},
#endif
#if XXASM_ENABLE_TRICORE
    {"tricore", CDISASM_CPU_GROUP_TRICORE | 0u, 0, 0, 0, 0, "Infineon TriCore 1.6.2 (AURIX TC3xx)"},
    {"tc1.6.2", CDISASM_CPU_GROUP_TRICORE | 0u, 0, 0, 0, 0, NULL},
    {"tc162", CDISASM_CPU_GROUP_TRICORE | 0u, 0, 0, 0, 0, NULL},
    {"aurix", CDISASM_CPU_GROUP_TRICORE | 0u, 0, 0, 0, 0, NULL},
    {"tc1.6.1", CDISASM_CPU_GROUP_TRICORE | 6u, 0, 0, 0, 0, "TriCore 1.6.1 (AURIX TC2xx)"},
    {"tc161", CDISASM_CPU_GROUP_TRICORE | 6u, 0, 0, 0, 0, NULL},
    {"tc1.6", CDISASM_CPU_GROUP_TRICORE | 5u, 0, 0, 0, 0, "TriCore 1.6"},
    {"tc16", CDISASM_CPU_GROUP_TRICORE | 5u, 0, 0, 0, 0, NULL},
    {"tc1.3.1", CDISASM_CPU_GROUP_TRICORE | 4u, 0, 0, 0, 0, "TriCore 1.3.1"},
    {"tc131", CDISASM_CPU_GROUP_TRICORE | 4u, 0, 0, 0, 0, NULL},
    {"tc1.3", CDISASM_CPU_GROUP_TRICORE | 3u, 0, 0, 0, 0, "TriCore 1.3"},
    {"tc13", CDISASM_CPU_GROUP_TRICORE | 3u, 0, 0, 0, 0, NULL},
    {"tc1.2", CDISASM_CPU_GROUP_TRICORE | 2u, 0, 0, 0, 0, "TriCore 1.2"},
    {"tc12", CDISASM_CPU_GROUP_TRICORE | 2u, 0, 0, 0, 0, NULL},
    {"tc1.1", CDISASM_CPU_GROUP_TRICORE | 1u, 0, 0, 0, 0, "TriCore 1.1 (its own 16-bit opcode map)"},
    {"tc11", CDISASM_CPU_GROUP_TRICORE | 1u, 0, 0, 0, 0, NULL},
#endif
#if XXASM_ENABLE_V850
    {"v850", CDISASM_CPU_GROUP_V850 | 0u, 0, 0, 0, 0, "NEC/Renesas V850"},
    {"v850-rh850", CDISASM_CPU_GROUP_V850 | 0u, 0, 0, 0, 0, NULL},
    {"v850e", CDISASM_CPU_GROUP_V850 | 1u, 0, 0, 0, 0, "NEC/Renesas V850E / V850E1"},
    {"v850e1", CDISASM_CPU_GROUP_V850 | 1u, 0, 0, 0, 0, NULL},
    {"v850e2", CDISASM_CPU_GROUP_V850 | 2u, 0, 0, 0, 0, "Renesas V850E2"},
    {"v850e2v3", CDISASM_CPU_GROUP_V850 | 3u, 0, 0, 0, 0, "Renesas V850E2V3 (FPU)"},
    {"v850e3v5", CDISASM_CPU_GROUP_V850 | 4u, 0, 0, 0, 0, "Renesas V850E3V5 / RH850 (= V850E2V4)"},
    {"v850e2v4", CDISASM_CPU_GROUP_V850 | 4u, 0, 0, 0, 0, NULL},
#endif
#if XXASM_ENABLE_VAX
    {"vax", CDISASM_CPU_GROUP_VAX | 0u, 0, 0, 0, 0, "DEC VAX (F, D, G and H floating point)"},
#endif
#if XXASM_ENABLE_VE
    {"ve", CDISASM_CPU_GROUP_VE | 0u, 0, 0, 0, 0, "NEC SX-Aurora Vector Engine (64-bit, little-endian)"},
    {"sx-aurora", CDISASM_CPU_GROUP_VE | 0u, 0, 0, 0, 0, "NEC SX-Aurora Vector Engine"},
#endif
#if XXASM_ENABLE_XCORE
    {"xcore", CDISASM_CPU_GROUP_XCORE | 0u, 0, 0, 0, 0, "XMOS XCore XS1 (16/32-bit, little-endian)"},
    {"xs1b-generic", CDISASM_CPU_GROUP_XCORE | 0u, 0, 0, 0, 0, "XMOS XCore XS1 (LLVM's CPU name)"},
#endif
#if XXASM_ENABLE_XTENSA
    {"xtensa", CDISASM_CPU_GROUP_XTENSA | 0u, 0, 0, 0, 0, "Xtensa, every option LLVM 21 knows"},
    {"xtensa-generic", CDISASM_CPU_GROUP_XTENSA | 1u, 0, 0, 0, 0, "Xtensa core ISA (LLVM's generic CPU)"},
    {"esp32", CDISASM_CPU_GROUP_XTENSA | 2u, 0, 0, 0, 0, "Xtensa LX6 as in the ESP32"},
    {"esp32s2", CDISASM_CPU_GROUP_XTENSA | 3u, 0, 0, 0, 0, "Xtensa LX7 as in the ESP32-S2 (no FP, MAC16, loops)"},
    {"esp32-s2", CDISASM_CPU_GROUP_XTENSA | 3u, 0, 0, 0, 0, NULL},
    {"esp8266", CDISASM_CPU_GROUP_XTENSA | 4u, 0, 0, 0, 0, "Xtensa LX106 as in the ESP8266"},
#endif
#if XXASM_ENABLE_Z8000
    {"z8001", CDISASM_CPU_GROUP_Z8000 | 0u, 0, 0, 0, 1, "Zilog Z8001 (segmented)"},
    {"z8002", CDISASM_CPU_GROUP_Z8000 | 1u, 0, 0, 0, 1, "Zilog Z8002 (non-segmented)"},
    {"z8000", CDISASM_CPU_GROUP_Z8000 | 1u, 0, 0, 0, 1, NULL},
    {"z8k", CDISASM_CPU_GROUP_Z8000 | 1u, 0, 0, 0, 1, NULL},
#endif
#if XXASM_ENABLE_ARC
    {"arc600", CDISASM_CPU_GROUP_ARC | 0u, 0, 0, 0, 0, "Synopsys ARC600 (ARCompact)"},
    {"arc600eb", CDISASM_CPU_GROUP_ARC | 0u, 1, 0, 0, 1, "Synopsys ARC600 (ARCompact), big-endian"},
    {"arc601", CDISASM_CPU_GROUP_ARC | 1u, 0, 0, 0, 0, "Synopsys ARC601 (ARCompact)"},
    {"arc601eb", CDISASM_CPU_GROUP_ARC | 1u, 1, 0, 0, 1, "Synopsys ARC601 (ARCompact), big-endian"},
    {"arc700", CDISASM_CPU_GROUP_ARC | 2u, 0, 0, 0, 0, "Synopsys ARC700 (ARCompact)"},
    {"arc700-spfp", CDISASM_CPU_GROUP_ARC | 0x22u, 0, 0, 0, 0, "Synopsys ARC700 (ARCompact) + spfp"},
    {"arc700-dpfp", CDISASM_CPU_GROUP_ARC | 0x42u, 0, 0, 0, 0, "Synopsys ARC700 (ARCompact) + dpfp"},
    {"arc700-quarkse", CDISASM_CPU_GROUP_ARC | 0x82u, 0, 0, 0, 0, "Synopsys ARC700 (ARCompact) + quarkse"},
    {"arc700-nps400", CDISASM_CPU_GROUP_ARC | 0x802u, 0, 0, 0, 0, "Synopsys ARC700 (ARCompact) + nps400"},
    {"arc700eb", CDISASM_CPU_GROUP_ARC | 2u, 1, 0, 0, 1, "Synopsys ARC700 (ARCompact), big-endian"},
    {"arc700eb-spfp", CDISASM_CPU_GROUP_ARC | 0x22u, 1, 0, 0, 1, "Synopsys ARC700 (ARCompact) + spfp, big-endian"},
    {"arc700eb-dpfp", CDISASM_CPU_GROUP_ARC | 0x42u, 1, 0, 0, 1, "Synopsys ARC700 (ARCompact) + dpfp, big-endian"},
    {"arc700eb-quarkse", CDISASM_CPU_GROUP_ARC | 0x82u, 1, 0, 0, 1, "Synopsys ARC700 (ARCompact) + quarkse, big-endian"},
    {"arc700eb-nps400", CDISASM_CPU_GROUP_ARC | 0x802u, 1, 0, 0, 1, "Synopsys ARC700 (ARCompact) + nps400, big-endian"},
    {"arcem", CDISASM_CPU_GROUP_ARC | 3u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2)"},
    {"arcem-dsp", CDISASM_CPU_GROUP_ARC | 0x13u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2) + dsp"},
    {"arcem-spfp", CDISASM_CPU_GROUP_ARC | 0x23u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2) + spfp"},
    {"arcem-dpfp", CDISASM_CPU_GROUP_ARC | 0x43u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2) + dpfp"},
    {"arcem-quarkse", CDISASM_CPU_GROUP_ARC | 0x83u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2) + quarkse"},
    {"arcem-fpuda", CDISASM_CPU_GROUP_ARC | 0x103u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2) + fpuda"},
    {"arcem-fpus", CDISASM_CPU_GROUP_ARC | 0x203u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2) + fpus"},
    {"arcem-fpud", CDISASM_CPU_GROUP_ARC | 0x403u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2) + fpud"},
    {"arcemeb", CDISASM_CPU_GROUP_ARC | 3u, 1, 0, 0, 1, "Synopsys ARC EM (ARCv2), big-endian"},
    {"arcemeb-dsp", CDISASM_CPU_GROUP_ARC | 0x13u, 1, 0, 0, 1, "Synopsys ARC EM (ARCv2) + dsp, big-endian"},
    {"arcemeb-spfp", CDISASM_CPU_GROUP_ARC | 0x23u, 1, 0, 0, 1, "Synopsys ARC EM (ARCv2) + spfp, big-endian"},
    {"arcemeb-dpfp", CDISASM_CPU_GROUP_ARC | 0x43u, 1, 0, 0, 1, "Synopsys ARC EM (ARCv2) + dpfp, big-endian"},
    {"arcemeb-quarkse", CDISASM_CPU_GROUP_ARC | 0x83u, 1, 0, 0, 1, "Synopsys ARC EM (ARCv2) + quarkse, big-endian"},
    {"arcemeb-fpuda", CDISASM_CPU_GROUP_ARC | 0x103u, 1, 0, 0, 1, "Synopsys ARC EM (ARCv2) + fpuda, big-endian"},
    {"arcemeb-fpus", CDISASM_CPU_GROUP_ARC | 0x203u, 1, 0, 0, 1, "Synopsys ARC EM (ARCv2) + fpus, big-endian"},
    {"arcemeb-fpud", CDISASM_CPU_GROUP_ARC | 0x403u, 1, 0, 0, 1, "Synopsys ARC EM (ARCv2) + fpud, big-endian"},
    {"archs", CDISASM_CPU_GROUP_ARC | 4u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2)"},
    {"archs-dsp", CDISASM_CPU_GROUP_ARC | 0x14u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2) + dsp"},
    {"archs-spfp", CDISASM_CPU_GROUP_ARC | 0x24u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2) + spfp"},
    {"archs-dpfp", CDISASM_CPU_GROUP_ARC | 0x44u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2) + dpfp"},
    {"archs-quarkse", CDISASM_CPU_GROUP_ARC | 0x84u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2) + quarkse"},
    {"archs-fpuda", CDISASM_CPU_GROUP_ARC | 0x104u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2) + fpuda"},
    {"archs-fpus", CDISASM_CPU_GROUP_ARC | 0x204u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2) + fpus"},
    {"archs-fpud", CDISASM_CPU_GROUP_ARC | 0x404u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2) + fpud"},
    {"archseb", CDISASM_CPU_GROUP_ARC | 4u, 1, 0, 0, 1, "Synopsys ARC HS (ARCv2), big-endian"},
    {"archseb-dsp", CDISASM_CPU_GROUP_ARC | 0x14u, 1, 0, 0, 1, "Synopsys ARC HS (ARCv2) + dsp, big-endian"},
    {"archseb-spfp", CDISASM_CPU_GROUP_ARC | 0x24u, 1, 0, 0, 1, "Synopsys ARC HS (ARCv2) + spfp, big-endian"},
    {"archseb-dpfp", CDISASM_CPU_GROUP_ARC | 0x44u, 1, 0, 0, 1, "Synopsys ARC HS (ARCv2) + dpfp, big-endian"},
    {"archseb-quarkse", CDISASM_CPU_GROUP_ARC | 0x84u, 1, 0, 0, 1, "Synopsys ARC HS (ARCv2) + quarkse, big-endian"},
    {"archseb-fpuda", CDISASM_CPU_GROUP_ARC | 0x104u, 1, 0, 0, 1, "Synopsys ARC HS (ARCv2) + fpuda, big-endian"},
    {"archseb-fpus", CDISASM_CPU_GROUP_ARC | 0x204u, 1, 0, 0, 1, "Synopsys ARC HS (ARCv2) + fpus, big-endian"},
    {"archseb-fpud", CDISASM_CPU_GROUP_ARC | 0x404u, 1, 0, 0, 1, "Synopsys ARC HS (ARCv2) + fpud, big-endian"},
    {"nps400", CDISASM_CPU_GROUP_ARC | 0x802u, 0, 0, 0, 0, NULL},
    {"arcem-dsp-fpus", CDISASM_CPU_GROUP_ARC | 0x213u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2) + dsp + fpus"},
    {"arcem-fpus-fpuda", CDISASM_CPU_GROUP_ARC | 0x303u, 0, 0, 0, 0, "Synopsys ARC EM (ARCv2) + fpus + fpuda"},
    {"archs-dsp-fpud", CDISASM_CPU_GROUP_ARC | 0x614u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2) + dsp + fpus + fpud"},
    {"archs-fpus-fpud", CDISASM_CPU_GROUP_ARC | 0x604u, 0, 0, 0, 0, "Synopsys ARC HS (ARCv2) + fpus + fpud"},
#endif
#if XXASM_ENABLE_CSKY
    {"ck510", CDISASM_CPU_GROUP_CSKY | 0u, 0, 0, 0, 0, "C-SKY CK510 (V1), little-endian"},
    {"ck610", CDISASM_CPU_GROUP_CSKY | 1u, 0, 0, 0, 0, "C-SKY CK610 (V1), little-endian"},
    {"ck801", CDISASM_CPU_GROUP_CSKY | 2u, 0, 0, 0, 0, "C-SKY CK801, little-endian"},
    {"ck802", CDISASM_CPU_GROUP_CSKY | 3u, 0, 0, 0, 0, "C-SKY CK802, little-endian"},
    {"ck803", CDISASM_CPU_GROUP_CSKY | 4u, 0, 0, 0, 0, "C-SKY CK803, little-endian"},
    {"ck807", CDISASM_CPU_GROUP_CSKY | 5u, 0, 0, 0, 0, "C-SKY CK807, little-endian"},
    {"ck810", CDISASM_CPU_GROUP_CSKY | 6u, 0, 0, 0, 0, "C-SKY CK810, little-endian"},
    {"ck860", CDISASM_CPU_GROUP_CSKY | 7u, 0, 0, 0, 0, "C-SKY CK860, little-endian"},
    {"ck510be", CDISASM_CPU_GROUP_CSKY | 0u, 1, 0, 0, 1, "C-SKY CK510 (V1), big-endian"},
    {"ck610be", CDISASM_CPU_GROUP_CSKY | 1u, 1, 0, 0, 1, "C-SKY CK610 (V1), big-endian"},
    {"ck801be", CDISASM_CPU_GROUP_CSKY | 2u, 1, 0, 0, 1, "C-SKY CK801, big-endian"},
    {"ck802be", CDISASM_CPU_GROUP_CSKY | 3u, 1, 0, 0, 1, "C-SKY CK802, big-endian"},
    {"ck803be", CDISASM_CPU_GROUP_CSKY | 4u, 1, 0, 0, 1, "C-SKY CK803, big-endian"},
    {"ck807be", CDISASM_CPU_GROUP_CSKY | 5u, 1, 0, 0, 1, "C-SKY CK807, big-endian"},
    {"ck810be", CDISASM_CPU_GROUP_CSKY | 6u, 1, 0, 0, 1, "C-SKY CK810, big-endian"},
    {"ck860be", CDISASM_CPU_GROUP_CSKY | 7u, 1, 0, 0, 1, "C-SKY CK860, big-endian"},
#endif
#if XXASM_ENABLE_M32C
    {"m16c", CDISASM_CPU_GROUP_M32C | 0u, 0, 0, 0, 0, "Renesas M16C (M16C/60 series; R8C)"},
    {"m32c", CDISASM_CPU_GROUP_M32C | 1u, 0, 0, 0, 0, "Renesas M32C (M32C/80 series)"},
#endif
#if XXASM_ENABLE_MICROBLAZE
    {"microblaze", CDISASM_CPU_GROUP_MICROBLAZE | 0u, 0, 0, 0, 1, "Xilinx MicroBlaze (big-endian)"},
    {"microblazeel", CDISASM_CPU_GROUP_MICROBLAZE | 0u, 1, 0, 0, 0, "Xilinx MicroBlaze (little-endian)"},
#endif
#if XXASM_ENABLE_OR1K
    {"or1k", CDISASM_CPU_GROUP_OR1K | 0u, 0, 0, 0, 1, "OpenRISC 1000 (ORBIS32, ORFPX32/64; delay slot)"},
    {"or1knd", CDISASM_CPU_GROUP_OR1K | 1u, 0, 0, 0, 1, "OpenRISC 1000 without delay slot"},
#endif
#if XXASM_ENABLE_S12Z
    {"s12z", CDISASM_CPU_GROUP_S12Z | 0u, 0, 0, 0, 1, "NXP S12Z (CPU12Z)"},
    {"cpu12z", CDISASM_CPU_GROUP_S12Z | 0u, 0, 0, 0, 1, NULL},
#endif
#if XXASM_ENABLE_TIC4X
    {"tms320c3x", CDISASM_CPU_GROUP_TIC4X | 0u, 0, 0, 0, 0, "TI TMS320C3x (little-endian words, as objdump -b binary)"},
    {"c3x", CDISASM_CPU_GROUP_TIC4X | 0u, 0, 0, 0, 0, NULL},
    {"tms320c3xbe", CDISASM_CPU_GROUP_TIC4X | 0u, 1, 0, 0, 1, "TI TMS320C3x (big-endian words)"},
    {"tms320c4x", CDISASM_CPU_GROUP_TIC4X | 1u, 0, 0, 0, 0, "TI TMS320C4x (little-endian words, as objdump -b binary)"},
    {"c4x", CDISASM_CPU_GROUP_TIC4X | 1u, 0, 0, 0, 0, NULL},
    {"tic4x", CDISASM_CPU_GROUP_TIC4X | 1u, 0, 0, 0, 0, NULL},
    {"tms320c4xbe", CDISASM_CPU_GROUP_TIC4X | 1u, 1, 0, 0, 1, "TI TMS320C4x (big-endian words)"},
    {"tms320c30", CDISASM_CPU_GROUP_TIC4X | 2u, 0, 0, 0, 1, "TI TMS320C30, objdump -m tms320c30 syntax (big-endian words)"},
    {"c30", CDISASM_CPU_GROUP_TIC4X | 2u, 0, 0, 0, 1, NULL},
    {"tic30", CDISASM_CPU_GROUP_TIC4X | 2u, 0, 0, 0, 1, NULL},
    {"tms320c30le", CDISASM_CPU_GROUP_TIC4X | 2u, 1, 0, 0, 0, "TI TMS320C30, objdump -m tms320c30 syntax (little-endian words)"},
#endif
#if XXASM_ENABLE_TIC54X
    {"tms320c54x", CDISASM_CPU_GROUP_TIC54X | 0u, 0, 0, 0, 0, "TI TMS320C54x (little-endian words, as objdump -b binary)"},
    {"c54x", CDISASM_CPU_GROUP_TIC54X | 0u, 0, 0, 0, 0, NULL},
    {"tic54x", CDISASM_CPU_GROUP_TIC54X | 0u, 0, 0, 0, 0, NULL},
    {"tms320c54xbe", CDISASM_CPU_GROUP_TIC54X | 0u, 1, 0, 0, 1, "TI TMS320C54x (big-endian words)"},
#endif
#if XXASM_ENABLE_TIC6X
    {"tic6x", CDISASM_CPU_GROUP_TIC6X | 5u, 0, 0, 0, 0, "TI TMS320C674x (little-endian)"},
    {"c62x", CDISASM_CPU_GROUP_TIC6X | 0u, 0, 0, 0, 0, "TI TMS320C62x (little-endian)"},
    {"c64x", CDISASM_CPU_GROUP_TIC6X | 1u, 0, 0, 0, 0, "TI TMS320C64x (little-endian)"},
    {"c64x+", CDISASM_CPU_GROUP_TIC6X | 2u, 0, 0, 0, 0, "TI TMS320C64x+ (little-endian)"},
    {"c64xp", CDISASM_CPU_GROUP_TIC6X | 2u, 0, 0, 0, 0, "TI TMS320C64x+ (little-endian)"},
    {"c67x", CDISASM_CPU_GROUP_TIC6X | 3u, 0, 0, 0, 0, "TI TMS320C67x (little-endian)"},
    {"c67xp", CDISASM_CPU_GROUP_TIC6X | 4u, 0, 0, 0, 0, "TI TMS320C67x+ (little-endian)"},
    {"c67x+", CDISASM_CPU_GROUP_TIC6X | 4u, 0, 0, 0, 0, "TI TMS320C67x+ (little-endian)"},
    {"c674x", CDISASM_CPU_GROUP_TIC6X | 5u, 0, 0, 0, 0, "TI TMS320C674x (little-endian)"},
    {"tic6xbe", CDISASM_CPU_GROUP_TIC6X | 5u, 1, 0, 0, 1, "TI TMS320C674x (big-endian)"},
    {"c62xbe", CDISASM_CPU_GROUP_TIC6X | 0u, 1, 0, 0, 1, "TI TMS320C62x (big-endian)"},
    {"c64xbe", CDISASM_CPU_GROUP_TIC6X | 1u, 1, 0, 0, 1, "TI TMS320C64x (big-endian)"},
    {"c64x+be", CDISASM_CPU_GROUP_TIC6X | 2u, 1, 0, 0, 1, "TI TMS320C64x+ (big-endian)"},
    {"c64xpbe", CDISASM_CPU_GROUP_TIC6X | 2u, 1, 0, 0, 1, "TI TMS320C64x+ (big-endian)"},
    {"c67xbe", CDISASM_CPU_GROUP_TIC6X | 3u, 1, 0, 0, 1, "TI TMS320C67x (big-endian)"},
    {"c67xpbe", CDISASM_CPU_GROUP_TIC6X | 4u, 1, 0, 0, 1, "TI TMS320C67x+ (big-endian)"},
    {"c67x+be", CDISASM_CPU_GROUP_TIC6X | 4u, 1, 0, 0, 1, "TI TMS320C67x+ (big-endian)"},
    {"c674xbe", CDISASM_CPU_GROUP_TIC6X | 5u, 1, 0, 0, 1, "TI TMS320C674x (big-endian)"},
#endif
#if XXASM_ENABLE_XGATE
    {"xgate", CDISASM_CPU_GROUP_XGATE | 0u, 0, 0, 0, 1, "NXP XGATE"},
    {"m9s12xg", CDISASM_CPU_GROUP_XGATE | 0u, 0, 0, 0, 1, NULL},
#endif
#if XXASM_ENABLE_IA64
    {"ia64", CDISASM_CPU_GROUP_IA64, 64, 0, 0, 0, "Intel IA-64 SDM 2.3 architecture"},
    {"ia64-sdm23", CDISASM_CPU_GROUP_IA64, 64, 0, 0, 0, "Intel IA-64 SDM 2.3 architecture"},
    {"itanium", CDISASM_CPU_GROUP_IA64 | 1u, 64, 0, 0, 0, "Intel Itanium"},
    {"itanium2", CDISASM_CPU_GROUP_IA64 | 2u, 64, 0, 0, 0, "Intel Itanium 2"},
    {"itanium9300", CDISASM_CPU_GROUP_IA64 | 3u, 64, 0, 0, 0, "Intel Itanium 9300"},
    {"itanium9500", CDISASM_CPU_GROUP_IA64 | 4u, 64, 0, 0, 0, "Intel Itanium 9500"},
#endif
#if XXASM_ENABLE_M680X
    {"6800", CDISASM_CPU_GROUP_M680X | 0u, 16, 0, 0, 1, "Motorola MC6800"},
    {"6801", CDISASM_CPU_GROUP_M680X | 1u, 16, 0, 0, 1, "Motorola MC6801"},
    {"6803", CDISASM_CPU_GROUP_M680X | 2u, 16, 0, 0, 1, "Motorola MC6803"},
    {"hd6301", CDISASM_CPU_GROUP_M680X | 3u, 16, 0, 0, 1, "Hitachi HD6301"},
    {"hd6303", CDISASM_CPU_GROUP_M680X | 4u, 16, 0, 0, 1, "Hitachi HD6303"},
    {"6805", CDISASM_CPU_GROUP_M680X | 5u, 16, 0, 0, 1, "Motorola MC6805"},
    {"68hc05", CDISASM_CPU_GROUP_M680X | 6u, 16, 0, 0, 1, "Motorola 68HC05"},
    {"68hc08", CDISASM_CPU_GROUP_M680X | 7u, 16, 0, 0, 1, "Motorola 68HC08"},
    {"68hcs08", CDISASM_CPU_GROUP_M680X | 8u, 16, 0, 0, 1, "Freescale HCS08"},
    {"6809", CDISASM_CPU_GROUP_M680X | 9u, 16, 0, 0, 1, "Motorola MC6809"},
    {"hd6309", CDISASM_CPU_GROUP_M680X | 10u, 16, 0, 0, 1, "Hitachi HD6309 enhanced (community-documented extensions)"},
    {"68hc11", CDISASM_CPU_GROUP_M680X | 11u, 16, 0, 0, 1, "Motorola 68HC11"},
    {"68hc12", CDISASM_CPU_GROUP_M680X | 12u, 16, 0, 0, 1, "Motorola CPU12"},
#endif
#if XXASM_ENABLE_Z80
    {"z80", CDISASM_CPU_GROUP_Z80 | 0u, 16, 0, 0, 0, "Zilog Z80 documented instructions"},
    {"8080", CDISASM_CPU_GROUP_Z80 | 2u, 16, 0, 0, 0, "Intel 8080 (Zilog or explicit Intel syntax)"},
    {"8085", CDISASM_CPU_GROUP_Z80 | 3u, 16, 0, 0, 0, "Intel 8085 with RIM/SIM"},
    {"z180", CDISASM_CPU_GROUP_Z80 | 4u, 16, 0, 0, 0, "Zilog Z180 documented instructions"},
    {"hd64180", CDISASM_CPU_GROUP_Z80 | 5u, 16, 0, 0, 0, "Hitachi HD64180 documented instructions"},
    {"sm83", CDISASM_CPU_GROUP_Z80 | 6u, 16, 0, 0, 0, "Sharp SM83 (Game Boy)"},
    {"gbz80", CDISASM_CPU_GROUP_Z80 | 6u, 16, 0, 0, 0, NULL},
    {"lr35902", CDISASM_CPU_GROUP_Z80 | 6u, 16, 0, 0, 0, NULL},
    {"ez80", CDISASM_CPU_GROUP_Z80 | 7u, 16, 0, 0, 0, "Zilog eZ80 (Z80 mode, explicit ADL declarations)"},
    {"ez80-adl", CDISASM_CPU_GROUP_Z80 | 8u, 24, 0, 0, 0, "Zilog eZ80 (ADL mode, 24-bit addresses)"},
#endif
#if XXASM_ENABLE_MOS65XX
    {"6502", CDISASM_CPU_GROUP_MOS65XX | 0u, 16, 0, 0, 0, "MOS 6502 documented instructions"},
    {"65c02", CDISASM_CPU_GROUP_MOS65XX | 2u, 16, 0, 0, 0, "Common CMOS 65C02 instructions"},
    {"r65c02", CDISASM_CPU_GROUP_MOS65XX | 3u, 16, 0, 0, 0, "Rockwell R65C02 with bit instructions"},
    {"w65c02s", CDISASM_CPU_GROUP_MOS65XX | 4u, 16, 0, 0, 0, "WDC W65C02S"},
    {"65c02-wdc", CDISASM_CPU_GROUP_MOS65XX | 4u, 16, 0, 0, 0, NULL},
    {"65816", CDISASM_CPU_GROUP_MOS65XX | 5u, 24, 0, 0, 0, "WDC 65C816 (explicit E/M/X state)"},
    {"65c802", CDISASM_CPU_GROUP_MOS65XX | 6u, 24, 0, 0, 0, NULL},
    {"65802", CDISASM_CPU_GROUP_MOS65XX | 6u, 24, 0, 0, 0, "WDC 65C802 (24-bit logical addresses, 16-bit external bus)"},
    {"65c816", CDISASM_CPU_GROUP_MOS65XX | 5u, 24, 0, 0, 0, NULL},
    {"w65c816s", CDISASM_CPU_GROUP_MOS65XX | 5u, 24, 0, 0, 0, NULL},
    {"65ce02", CDISASM_CPU_GROUP_MOS65XX | 7u, 16, 0, 0, 0, "CSG 65CE02"},
    {"huc6280", CDISASM_CPU_GROUP_MOS65XX | 8u, 16, 0, 0, 0, "Hudson HuC6280"},
#endif
#if XXASM_ENABLE_X86
    {"x86", CDISASM_CPU_X86, CDISASM_MODE_32, 0, 0, 0, "x86 32-bit"},
    {"x86-32", CDISASM_CPU_X86, CDISASM_MODE_32, 0, 0, 0, NULL},
    {"x64", CDISASM_CPU_X86, CDISASM_MODE_64, 0, 0, 0, "x86-64"},
    {"x86-64", CDISASM_CPU_X86, CDISASM_MODE_64, 0, 0, 0, NULL},
    {"amd64", CDISASM_CPU_X86, CDISASM_MODE_64, 0, 0, 0, NULL},
    {"x86-16", CDISASM_CPU_X86, CDISASM_MODE_16, 0, 0, 0, "x86 16-bit"},
#endif
#if XXASM_ENABLE_SPU
    {"spu", CDISASM_CPU_GROUP_SPU | 0u, 32, 0, 0, 1, "SPU required ISA 1.0 (BE instructions)"},
    {"cell-spu", CDISASM_CPU_GROUP_SPU | 1u, 32, 0, 0, 1, "SPU ISA 1.0 with Cell/MFC channel names"},
    {"spu12-dp", CDISASM_CPU_GROUP_SPU | 2u, 32, 0, 0, 1, "SPU ISA 1.2 with optional DP compare/test"},
#endif
#if XXASM_ENABLE_PPC
    {"ppc32", CDISASM_CPU_GROUP_PPC | 0u, 32, 0, 0, 1, "Classic 32-bit PowerPC baseline (big endian)"},
    {"ppc32le", CDISASM_CPU_GROUP_PPC | 0u, 32, 0, 0, 0, "Classic 32-bit PowerPC baseline (little endian)"},
    {"ppc", CDISASM_CPU_GROUP_PPC | 0u, 32, 0, 0, 1, NULL},
    {"601", CDISASM_CPU_GROUP_PPC | 1u, 32, 0, 0, 1, "PowerPC 601"},
    {"603", CDISASM_CPU_GROUP_PPC | 2u, 32, 0, 0, 1, "PowerPC 603"},
    {"604", CDISASM_CPU_GROUP_PPC | 3u, 32, 0, 0, 1, "PowerPC 604"},
    {"750", CDISASM_CPU_GROUP_PPC | 4u, 32, 0, 0, 1, "PowerPC 750"},
    {"7400", CDISASM_CPU_GROUP_PPC | 5u, 32, 0, 0, 1, "PowerPC 7400 (AltiVec)"},
    {"7410", CDISASM_CPU_GROUP_PPC | 6u, 32, 0, 0, 1, "PowerPC 7410 (AltiVec)"},
    {"7450", CDISASM_CPU_GROUP_PPC | 7u, 32, 0, 0, 1, "PowerPC 7450 (AltiVec)"},
    {"7455", CDISASM_CPU_GROUP_PPC | 8u, 32, 0, 0, 1, "PowerPC 7455 (AltiVec)"},
    {"750cl", CDISASM_CPU_GROUP_PPC | 9u, 32, 0, 0, 1, "PowerPC 750CL (paired singles)"},
    {"gekko", CDISASM_CPU_GROUP_PPC | 10u, 32, 0, 0, 1, "Gekko (paired singles)"},
    {"broadway", CDISASM_CPU_GROUP_PPC | 11u, 32, 0, 0, 1, "Broadway (paired singles)"},
    {"ppc64", CDISASM_CPU_GROUP_PPC | 12u, 64, 0, 0, 1, "ppc64 PowerPC profile"},
    {"970", CDISASM_CPU_GROUP_PPC | 13u, 64, 0, 0, 1, "970 PowerPC profile"},
    {"power4", CDISASM_CPU_GROUP_PPC | 14u, 64, 0, 0, 1, "power4 PowerPC profile"},
    {"power5", CDISASM_CPU_GROUP_PPC | 15u, 64, 0, 0, 1, "power5 PowerPC profile"},
    {"power6", CDISASM_CPU_GROUP_PPC | 16u, 64, 0, 0, 1, "power6 PowerPC profile"},
    {"power7", CDISASM_CPU_GROUP_PPC | 17u, 64, 0, 0, 1, "power7 PowerPC profile"},
    {"power8", CDISASM_CPU_GROUP_PPC | 18u, 64, 0, 0, 1, "power8 PowerPC profile"},
    {"power9", CDISASM_CPU_GROUP_PPC | 19u, 64, 0, 0, 1, "power9 PowerPC profile"},
    {"power10", CDISASM_CPU_GROUP_PPC | 20u, 64, 0, 0, 1, "power10 PowerPC profile"},
    {"vle", CDISASM_CPU_GROUP_PPC | 27u, 32, 0, 0, 1, "VLE baseline (explicit 16/32-bit BE instruction mode)"},
    {"403", CDISASM_CPU_GROUP_PPC | 21u, 32, 0, 0, 1, "PowerPC403 embedded profile"},
    {"405", CDISASM_CPU_GROUP_PPC | 22u, 32, 0, 0, 1, "PowerPC405 embedded profile"},
    {"440", CDISASM_CPU_GROUP_PPC | 23u, 32, 0, 0, 1, "PowerPC440 Book-E profile"},
    {"460", CDISASM_CPU_GROUP_PPC | 24u, 32, 0, 0, 1, "PowerPC460 implemented440-compatible profile"},
    {"e500v1", CDISASM_CPU_GROUP_PPC | 25u, 32, 0, 0, 1, "e500v1 Book-E and SPE profile"},
    {"e500v2", CDISASM_CPU_GROUP_PPC | 26u, 32, 0, 0, 1, "e500v2 Book-E and SPE profile"},
    {"e500", CDISASM_CPU_GROUP_PPC | 26u, 32, 0, 0, 1, "e500v2 Book-E and SPE profile"},
    {"a2", CDISASM_CPU_GROUP_PPC | 28u, 64, 0, 0, 1, "A2 Book-E64 core subset"},
    {"a2qpx", CDISASM_CPU_GROUP_PPC | 29u, 64, 0, 0, 1, "A2 with QPX and scalar FPU subset"},
    {"qpx", CDISASM_CPU_GROUP_PPC | 29u, 64, 0, 0, 1, "A2 QPX dialect"},
    {"e500mc", CDISASM_CPU_GROUP_PPC | 30u, 32, 0, 0, 1, "e500mc PowerPC profile"},
    {"e5500", CDISASM_CPU_GROUP_PPC | 31u, 64, 0, 0, 1, "e5500 PowerPC profile"},
    {"e6500", CDISASM_CPU_GROUP_PPC | 32u, 64, 0, 0, 1, "e6500 PowerPC profile"},
    {"476", CDISASM_CPU_GROUP_PPC | 33u, 32, 0, 0, 1, "476 PowerPC profile"},
    {"460ex", CDISASM_CPU_GROUP_PPC | 40u, 32, 0, 0, 1, "460EX/EXr/GT audited core and scalar FPU"},
    {"403gcx", CDISASM_CPU_GROUP_PPC | 41u, 32, 0, 0, 1, "403GCX May1997 integer and MMU profile"},
    {"power", CDISASM_CPU_GROUP_PPC | 42u, 32, 0, 0, 1, "Original RS/6000 POWER"},
    {"power2", CDISASM_CPU_GROUP_PPC | 43u, 32, 0, 0, 1, "Original RS/6000 POWER2"},
    {"e200z425bn3", CDISASM_CPU_GROUP_PPC | 44u, 32, 0, 0, 1, "MPC5777M e200z425Bn3 VLE, EFPU2, LSP and MPU"},
    {"e200z710n3", CDISASM_CPU_GROUP_PPC | 45u, 32, 0, 0, 1, "MPC5777M e200z710n3 VLE, EFPU2 and MPU"},
    {"e200z0", CDISASM_CPU_GROUP_PPC | 34u, 32, 0, 0, 1, "e200z0 PowerPC profile"},
    {"e200z0h", CDISASM_CPU_GROUP_PPC | 35u, 32, 0, 0, 1, "e200z0h PowerPC profile"},
    {"e200z3", CDISASM_CPU_GROUP_PPC | 36u, 32, 0, 0, 1, "e200z3 PowerPC profile"},
    {"e200z4", CDISASM_CPU_GROUP_PPC | 37u, 32, 0, 0, 1, "e200z4 PowerPC profile"},
    {"e200z6", CDISASM_CPU_GROUP_PPC | 38u, 32, 0, 0, 1, "e200z6 PowerPC profile"},
    {"e200z7", CDISASM_CPU_GROUP_PPC | 39u, 32, 0, 0, 1, "e200z7 PowerPC profile"},
    {"g4", CDISASM_CPU_GROUP_PPC | 7u, 32, 0, 0, 1, NULL},
    {"ppc601", CDISASM_CPU_GROUP_PPC | 1u, 32, 0, 0, 1, NULL},
    {"ppc603", CDISASM_CPU_GROUP_PPC | 2u, 32, 0, 0, 1, NULL},
    {"ppc604", CDISASM_CPU_GROUP_PPC | 3u, 32, 0, 0, 1, NULL},
    {"ppc750", CDISASM_CPU_GROUP_PPC | 4u, 32, 0, 0, 1, NULL},
    {"ppc7400", CDISASM_CPU_GROUP_PPC | 5u, 32, 0, 0, 1, NULL},
    {"ppc7410", CDISASM_CPU_GROUP_PPC | 6u, 32, 0, 0, 1, NULL},
    {"ppc7450", CDISASM_CPU_GROUP_PPC | 7u, 32, 0, 0, 1, NULL},
    {"ppc7455", CDISASM_CPU_GROUP_PPC | 8u, 32, 0, 0, 1, NULL},
    {"ppc750cl", CDISASM_CPU_GROUP_PPC | 9u, 32, 0, 0, 1, NULL},
#endif
#if XXASM_ENABLE_M68K
    {"m68000", CDISASM_M68K_CPU_68000, 0, 0, 0, 1, "Motorola 68000"},
    {"m68k", CDISASM_M68K_CPU_68000, 0, 0, 0, 1, NULL},
    {"m68008", CDISASM_M68K_CPU_68008, 0, 0, 0, 1, "Motorola 68008"},
    {"m68010", CDISASM_M68K_CPU_68010, 0, 0, 0, 1, "Motorola 68010"},
    {"m68020", CDISASM_M68K_CPU_68020, 0, 0, 0, 1, "Motorola 68020 (fpu/pmmu directives add a 68881/68851)"},
    {"m68020+fpu", CDISASM_M68K_CPU_68020, CDISASM_M68K_FEATURE_FPU, 0, 0, 1, "68020 with a 68881/68882"},
    {"m68ec020", CDISASM_M68K_CPU_68EC020, 0, 0, 0, 1, NULL},
    {"m68030", CDISASM_M68K_CPU_68030, 0, 0, 0, 1, "Motorola 68030 (PMMU subset)"},
    {"m68030+fpu", CDISASM_M68K_CPU_68030, CDISASM_M68K_FEATURE_FPU, 0, 0, 1, "68030 with a 68881/68882"},
    {"m68ec030", CDISASM_M68K_CPU_68EC030, 0, 0, 0, 1, NULL},
    {"m68040", CDISASM_M68K_CPU_68040, 0, 0, 0, 1, "Motorola 68040 (FPU, MMU)"},
    {"m68lc040", CDISASM_M68K_CPU_68LC040, 0, 0, 0, 1, NULL},
    {"m68ec040", CDISASM_M68K_CPU_68EC040, 0, 0, 0, 1, NULL},
    {"m68060", CDISASM_M68K_CPU_68060, 0, 0, 0, 1, "Motorola 68060 (FPU, MMU)"},
    {"m68lc060", CDISASM_M68K_CPU_68LC060, 0, 0, 0, 1, NULL},
    {"m68ec060", CDISASM_M68K_CPU_68EC060, 0, 0, 0, 1, NULL},
    {"cpu32", CDISASM_M68K_CPU_CPU32, 0, 0, 0, 1, "Motorola CPU32 (68330/68332/68340...)"},
    {"m68k-any", CDISASM_M68K_CPU_ANY, 0, 0, 0, 1, "every 68000-family instruction"},
    /* ColdFire: ISA profiles; `mac on`, `emac on` and `fpu on` add the units. */
    {"cf-isa-a", CDISASM_M68K_CPU_CF_ISA_A, 0, 0, 0, 1, "ColdFire ISA_A (mac/emac/fpu directives add units)"},
    {"cf-isa-a-nodiv", CDISASM_M68K_CPU_CF_ISA_A_NODIV, 0, 0, 0, 1, "ColdFire ISA_A without hardware divide"},
    {"cf-isa-aplus", CDISASM_M68K_CPU_CF_ISA_APLUS, 0, 0, 0, 1, "ColdFire ISA_A+"},
    {"cf-isa-b", CDISASM_M68K_CPU_CF_ISA_B, 0, 0, 0, 1, "ColdFire ISA_B"},
    {"cf-isa-b-nousp", CDISASM_M68K_CPU_CF_ISA_B_NOUSP, 0, 0, 0, 1, "ColdFire ISA_B without a user stack pointer"},
    {"cf-isa-c", CDISASM_M68K_CPU_CF_ISA_C, 0, 0, 0, 1, "ColdFire ISA_C"},
    {"cf-isa-c-nodiv", CDISASM_M68K_CPU_CF_ISA_C_NODIV, 0, 0, 0, 1, "ColdFire ISA_C without hardware divide"},
    {"cfv4e", CDISASM_M68K_CPU_CFV4E, 0, 0, 0, 1, "ColdFire V4e (ISA_B, EMAC, FPU)"},
    {"coldfire", CDISASM_M68K_CPU_COLDFIRE, 0, 0, 0, 1, "every ColdFire instruction"},
    {"mcf5206e", CDISASM_M68K_CPU_CF_ISA_A, CDISASM_M68K_FEATURE_MAC, 0, 0, 1, "ColdFire MCF5206e (ISA_A, MAC)"},
    {"mcf5307", CDISASM_M68K_CPU_CF_ISA_A, CDISASM_M68K_FEATURE_MAC, 0, 0, 1, "ColdFire MCF5307 (ISA_A, MAC)"},
    {"mcf5407", CDISASM_M68K_CPU_CF_ISA_B, CDISASM_M68K_FEATURE_MAC, 0, 0, 1, "ColdFire MCF5407 (ISA_B, MAC)"},
    {"mcf5249", CDISASM_M68K_CPU_CF_ISA_A, CDISASM_M68K_FEATURE_MAC | CDISASM_M68K_FEATURE_EMAC, 0, 0, 1, "ColdFire MCF5249 (ISA_A, EMAC)"},
    {"mcf5282", CDISASM_M68K_CPU_CF_ISA_APLUS, CDISASM_M68K_FEATURE_MAC | CDISASM_M68K_FEATURE_EMAC, 0, 0, 1, "ColdFire MCF5282 (ISA_A+, EMAC)"},
    {"mcf5475", CDISASM_M68K_CPU_CFV4E, 0, 0, 0, 1, "ColdFire MCF5475 (V4e)"},
    {"mcf5485", CDISASM_M68K_CPU_CFV4E, 0, 0, 0, 1, NULL},
#endif
#if XXASM_ENABLE_ARM
    {"arm", CDISASM_ARM_CPU_ANY, CDISASM_ARM_MODE_A32, 0, 0, 0, "Arm A32"},
    {"arm32", CDISASM_ARM_CPU_ANY, CDISASM_ARM_MODE_A32, 0, 0, 0, NULL},
    {"a32", CDISASM_ARM_CPU_ANY, CDISASM_ARM_MODE_A32, 0, 0, 0, NULL},
    {"thumb", CDISASM_ARM_CPU_ANY, CDISASM_ARM_MODE_T32, 0, 0, 0, "Arm T32 (Thumb)"},
    {"t32", CDISASM_ARM_CPU_ANY, CDISASM_ARM_MODE_T32, 0, 0, 0, NULL},
    {"arm64", CDISASM_ARM_CPU_ANY, CDISASM_ARM_MODE_A64, 0, 0, 0, "Arm A64 (AArch64)"},
    {"aarch64", CDISASM_ARM_CPU_ANY, CDISASM_ARM_MODE_A64, 0, 0, 0, NULL},
    {"a64", CDISASM_ARM_CPU_ANY, CDISASM_ARM_MODE_A64, 0, 0, 0, NULL},
#endif
#if XXASM_ENABLE_MIPS
    /* Generic MIPS: ISA revision with every optional unit available. Names
     * take an optional "el" (little-endian) or "eb" (big-endian) suffix. */
    {"mips", XC_MIPS_ANY, 32, 33, 0, 1, "MIPS32 Release 2 (alias of mips32r2)"},
    {"mips1", XC_MIPS_ANY, 32, 1, 0, 1, "MIPS I"},
    {"mips2", XC_MIPS_ANY, 32, 2, 0, 1, "MIPS II"},
    {"mips3", XC_MIPS_ANY, 64, 3, 0, 1, "MIPS III"},
    {"mips4", XC_MIPS_ANY, 64, 4, 0, 1, "MIPS IV"},
    {"mips5", XC_MIPS_ANY, 64, 5, 0, 1, "MIPS V"},
    {"mips32", XC_MIPS_ANY, 32, 33, 0, 1, "MIPS32 Release 2"},
    {"mips32r1", XC_MIPS_ANY, 32, 32, 0, 1, "MIPS32 Release 1"},
    {"mips32r2", XC_MIPS_ANY, 32, 33, 0, 1, "MIPS32 Release 2"},
    {"mips32r3", XC_MIPS_ANY, 32, 34, 0, 1, "MIPS32 Release 3"},
    {"mips32r5", XC_MIPS_ANY, 32, 36, 0, 1, "MIPS32 Release 5"},
    {"mips32r6", XC_MIPS_ANY, 32, 37, 0, 1, "MIPS32 Release 6"},
    {"mips64", XC_MIPS_ANY, 64, 65, 0, 1, "MIPS64 Release 2"},
    {"mips64r1", XC_MIPS_ANY, 64, 64, 0, 1, "MIPS64 Release 1"},
    {"mips64r2", XC_MIPS_ANY, 64, 65, 0, 1, "MIPS64 Release 2"},
    {"mips64r3", XC_MIPS_ANY, 64, 66, 0, 1, "MIPS64 Release 3"},
    {"mips64r5", XC_MIPS_ANY, 64, 68, 0, 1, "MIPS64 Release 5"},
    {"mips64r6", XC_MIPS_ANY, 64, 69, 0, 1, "MIPS64 Release 6"},
    {"micromips", XC_MIPS_ANY, 32, 34, 2, 1, "microMIPS32 Release 3"},
    {"micromips32r3", XC_MIPS_ANY, 32, 34, 2, 1, NULL},
    {"micromips32r5", XC_MIPS_ANY, 32, 36, 2, 1, "microMIPS32 Release 5"},
    {"micromips32r6", XC_MIPS_ANY, 32, 37, 2, 1, "microMIPS32 Release 6"},
    {"micromips64", XC_MIPS_ANY, 64, 66, 2, 1, "microMIPS64 Release 3"},
    {"micromips64r6", XC_MIPS_ANY, 64, 69, 2, 1, "microMIPS64 Release 6"},
    {"mips16", XC_MIPS_ANY, 32, 33, 1, 1, "MIPS16e (MIPS32 Release 2)"},
    {"mips16e", XC_MIPS_ANY, 32, 33, 1, 1, NULL},
    {"nanomips", XC_MIPS_ANY, 32, 37, 3, 0, "nanoMIPS32 (little-endian by default)"},
    {"nanomips64", XC_MIPS_ANY, 64, 69, 3, 0, "nanoMIPS64"},
    /* Named cdisasm CPU profiles: exact revision and optional units. */
    {"r2000", XC_MIPS_ID(36), 32, 0, 0, 1, "MIPS R2000"},
    {"r3000", XC_MIPS_ID(1), 32, 0, 0, 1, "MIPS R3000"},
    {"r4000", XC_MIPS_ID(2), 64, 0, 0, 1, "MIPS R4000"},
    {"r4300", XC_MIPS_ID(37), 64, 0, 0, 1, "NEC VR4300"},
    {"r4400", XC_MIPS_ID(38), 64, 0, 0, 1, "MIPS R4400"},
    {"r4600", XC_MIPS_ID(39), 64, 0, 0, 1, "MIPS R4600"},
    {"r5000", XC_MIPS_ID(40), 64, 0, 0, 1, "MIPS R5000"},
    {"r8000", XC_MIPS_ID(41), 64, 0, 0, 1, "MIPS R8000"},
    {"r10000", XC_MIPS_ID(42), 64, 0, 0, 1, "MIPS R10000"},
    {"4kc", XC_MIPS_ID(3), 32, 0, 0, 1, "MIPS 4Kc"},
    {"24kc", XC_MIPS_ID(4), 32, 0, 0, 1, "MIPS 24Kc"},
    {"24kf", XC_MIPS_ID(5), 32, 0, 0, 1, "MIPS 24Kf"},
    {"24kec", XC_MIPS_ID(8), 32, 0, 0, 1, "MIPS 24KEc (DSP)"},
    {"34kc", XC_MIPS_ID(9), 32, 0, 0, 1, "MIPS 34Kc (DSP, MT)"},
    {"34kn", XC_MIPS_ID(10), 32, 0, 0, 1, "MIPS 34Kn (MT)"},
    {"74kc", XC_MIPS_ID(11), 32, 0, 0, 1, "MIPS 74Kc (DSPr2)"},
    {"1004kc", XC_MIPS_ID(12), 32, 0, 0, 1, "MIPS 1004Kc"},
    {"5kc", XC_MIPS_ID(6), 64, 0, 0, 1, "MIPS 5Kc"},
    {"5kf", XC_MIPS_ID(7), 64, 0, 0, 1, "MIPS 5Kf"},
    {"m14k", XC_MIPS_ID(48), 32, 0, 0, 1, "MIPS M14K"},
    {"m5100", XC_MIPS_ID(49), 32, 0, 0, 1, "MIPS M5100"},
    {"m5100-fpu", XC_MIPS_ID(50), 32, 0, 0, 1, NULL},
    {"m5100-dsp", XC_MIPS_ID(51), 32, 0, 0, 1, NULL},
    {"m5100-fpu-dsp", XC_MIPS_ID(52), 32, 0, 0, 1, NULL},
    {"microaptiv", XC_MIPS_ID(43), 32, 0, 0, 1, "MIPS microAptiv"},
    {"interaptiv", XC_MIPS_ID(44), 32, 0, 0, 1, "MIPS interAptiv"},
    {"interaptiv-fpu", XC_MIPS_ID(45), 32, 0, 0, 1, NULL},
    {"interaptiv-mr2", XC_MIPS_ID(63), 32, 0, 0, 1, "MIPS interAptiv MR2 (MIPS16e2)"},
    {"interaptiv-mr2-fpu", XC_MIPS_ID(64), 32, 0, 0, 1, NULL},
    {"proaptiv", XC_MIPS_ID(46), 32, 0, 0, 1, "MIPS proAptiv"},
    {"proaptiv-fpu", XC_MIPS_ID(47), 32, 0, 0, 1, NULL},
    {"p5600", XC_MIPS_ID(13), 32, 0, 0, 1, "MIPS P5600"},
    {"p5600-fpu", XC_MIPS_ID(17), 32, 0, 0, 1, NULL},
    {"p5600-fpu-msa", XC_MIPS_ID(18), 32, 0, 0, 1, NULL},
    {"i6400", XC_MIPS_ID(14), 64, 0, 0, 1, "MIPS I6400"},
    {"i6400-fpu", XC_MIPS_ID(19), 64, 0, 0, 1, NULL},
    {"i6400-fpu-msa", XC_MIPS_ID(20), 64, 0, 0, 1, NULL},
    {"i6500", XC_MIPS_ID(15), 64, 0, 0, 1, "MIPS I6500"},
    {"i6500-fpu", XC_MIPS_ID(21), 64, 0, 0, 1, NULL},
    {"i6500-fpu-msa", XC_MIPS_ID(22), 64, 0, 0, 1, NULL},
    {"p6600", XC_MIPS_ID(16), 64, 0, 0, 1, "MIPS P6600"},
    {"p6600-fpu", XC_MIPS_ID(23), 64, 0, 0, 1, NULL},
    {"p6600-fpu-msa", XC_MIPS_ID(24), 64, 0, 0, 1, NULL},
    {"i7200", XC_MIPS_ID(53), 32, 0, 3, 0, "MIPS I7200 (nanoMIPS)"},
    {"i7200-dsp", XC_MIPS_ID(65), 32, 0, 3, 0, NULL},
    {"allegrex", XC_MIPS_ID(25), 32, 0, 0, 0, "Sony Allegrex (PSP)"},
    {"r5900", XC_MIPS_ID(26), 64, 0, 0, 0, "Toshiba R5900 (PS2 EE)"},
    {"octeon", XC_MIPS_ID(27), 64, 0, 0, 1, "Cavium Octeon"},
    {"octeon+", XC_MIPS_ID(28), 64, 0, 0, 1, "Cavium Octeon+"},
    {"octeonp", XC_MIPS_ID(28), 64, 0, 0, 1, NULL},
    {"octeon2", XC_MIPS_ID(54), 64, 0, 0, 1, "Cavium Octeon II"},
    {"octeon3", XC_MIPS_ID(55), 64, 0, 0, 1, "Cavium Octeon III"},
    {"loongson2e", XC_MIPS_ID(29), 64, 0, 0, 0, "Loongson 2E"},
    {"loongson2f", XC_MIPS_ID(30), 64, 0, 0, 0, "Loongson 2F"},
    {"loongson3a", XC_MIPS_ID(31), 64, 0, 0, 0, "Loongson 3A3000"},
    {"loongson3a3000", XC_MIPS_ID(31), 64, 0, 0, 0, NULL},
    {"loongson3a4000", XC_MIPS_ID(32), 64, 0, 0, 0, "Loongson 3A4000"},
    {"xlr", XC_MIPS_ID(33), 64, 0, 0, 1, "RMI XLR"},
    {"xls", XC_MIPS_ID(34), 64, 0, 0, 1, "RMI XLS"},
    {"xlp", XC_MIPS_ID(35), 64, 0, 0, 1, "Netlogic XLP"},
    {"jz4750", XC_MIPS_ID(56), 32, 0, 0, 0, "Ingenic JZ4750 (MXU)"},
    {"jz4760", XC_MIPS_ID(57), 32, 0, 0, 0, NULL},
    {"jz4770", XC_MIPS_ID(58), 32, 0, 0, 0, NULL},
    {"jz4775", XC_MIPS_ID(59), 32, 0, 0, 0, NULL},
    {"jz4780", XC_MIPS_ID(60), 32, 0, 0, 0, "Ingenic JZ4780 (MXU)"},
    {"x1000", XC_MIPS_ID(61), 32, 0, 0, 0, "Ingenic X1000"},
    {"m200", XC_MIPS_ID(62), 32, 0, 0, 0, "Ingenic M200"},
#endif
#if XXASM_USE_VBPCODE
    {"vb5pcode", XXASM_PROCESSOR_VB5PCODE, 5, 0, 0, 0, "Visual Basic 5 P-code (raw procedure)"},
    {"vb6pcode", XXASM_PROCESSOR_VB6PCODE, 6, 0, 0, 0, "Visual Basic 6 P-code (raw procedure)"},
#endif
#if XXASM_USE_VBAPCODE
    {"vba3pcode", XXASM_PROCESSOR_VBAPCODE(3), 3, 0, 0, 0, "VBA 3 p-code (Excel 5, Office 95)"},
    {"vba5pcode", XXASM_PROCESSOR_VBAPCODE(5), 5, 0, 0, 0, "VBA 5 p-code (Office 97)"},
    {"vba6pcode", XXASM_PROCESSOR_VBAPCODE(6), 6, 0, 0, 0, "VBA 6 p-code (Office 2000-2007)"},
    {"vba7pcode", XXASM_PROCESSOR_VBAPCODE(7), 7, 0, 0, 0, "VBA 7 p-code (32-bit Office 2010 and later)"},
    {"vba7-64pcode", XXASM_PROCESSOR_VBAPCODE(0x107), 0x107, 0, 0, 0, "VBA 7 p-code (64-bit Office 2010 and later)"},
    {"vba5pcode-be", XXASM_PROCESSOR_VBAPCODE(0x205), 0x205, 0, 0, 0, "VBA 5 p-code, big-endian (Office 98 Mac)"},
    {"vba6pcode-be", XXASM_PROCESSOR_VBAPCODE(0x206), 0x206, 0, 0, 0, "VBA 6 p-code, big-endian (Office 2001/2004 Mac)"},
#endif
#if XXASM_USE_XLM
    {"xlm", XXASM_PROCESSOR_XLM, 8, 0, 0, 0, "Excel 4.0 macro formula tokens (BIFF8)"},
#endif
#if XXASM_USE_IFR
    {"ifr", XXASM_PROCESSOR_IFR(0), 0, 0, 0, 0, "UEFI HII IFR opcodes (forms package)"},
#endif
#if XXASM_USE_FCODE
    {"fcode", XXASM_PROCESSOR_FCODE(0), 0, 0, 0, 0, "Open Firmware FCode (IEEE 1275), 16-bit branch offsets"},
    {"fcode16", XXASM_PROCESSOR_FCODE(0), 0, 0, 0, 0, NULL},
    {"fcode8", XXASM_PROCESSOR_FCODE(1), 1, 0, 0, 0, "Open Firmware FCode, 8-bit branch offsets (after version1)"},
#endif
#if XXASM_USE_AML
    {"aml", XXASM_PROCESSOR_AML(0), 0, 0, 0, 0, "ACPI Machine Language (ACPI 6.5 definition blocks)"},
    {"acpi", XXASM_PROCESSOR_AML(0), 0, 0, 0, 0, NULL},
#endif
#if XXASM_USE_ZMACHINE
    {"zmachine", XXASM_PROCESSOR_ZMACHINE(5), 5, 0, 0, 0, "Z-machine code, story file version 5 (Inform default)"},
    {"zmachine1", XXASM_PROCESSOR_ZMACHINE(1), 1, 0, 0, 0, "Z-machine code, story file version 1"},
    {"zmachine2", XXASM_PROCESSOR_ZMACHINE(2), 2, 0, 0, 0, "Z-machine code, story file version 2"},
    {"zmachine3", XXASM_PROCESSOR_ZMACHINE(3), 3, 0, 0, 0, "Z-machine code, story file version 3"},
    {"zmachine4", XXASM_PROCESSOR_ZMACHINE(4), 4, 0, 0, 0, "Z-machine code, story file version 4"},
    {"zmachine5", XXASM_PROCESSOR_ZMACHINE(5), 5, 0, 0, 0, NULL},
    {"zmachine6", XXASM_PROCESSOR_ZMACHINE(6), 6, 0, 0, 0, "Z-machine code, story file version 6"},
    {"zmachine7", XXASM_PROCESSOR_ZMACHINE(7), 7, 0, 0, 0, "Z-machine code, story file version 7"},
    {"zmachine8", XXASM_PROCESSOR_ZMACHINE(8), 8, 0, 0, 0, "Z-machine code, story file version 8"},
#endif
#if XXASM_USE_TRUETYPE
    {"truetype", XXASM_PROCESSOR_TRUETYPE(1), 1, 0, 0, 0, "TrueType hinting instructions (fpgm, prep, glyf)"},
#endif
#if XXASM_USE_TCL
    {"tcl86", XXASM_PROCESSOR_TCL(0x0806), 0x0806, 0, 0, 0, "Tcl 8.6 bytecode"},
    {"tcl90", XXASM_PROCESSOR_TCL(0x0900), 0x0900, 0, 0, 0, "Tcl 9.0 bytecode"},
    {"tcl", XXASM_PROCESSOR_TCL(0x0900), 0x0900, 0, 0, 0, "Tcl bytecode (9.0)"},
#endif
#if XXASM_USE_SPIRV
    {"spirv", XXASM_PROCESSOR_SPIRV(1), 1, 0, 0, 0, "SPIR-V instructions (spirv-dis/spirv-as text, little-endian words)"},
    {"spirv-be", XXASM_PROCESSOR_SPIRV(2), 2, 0, 0, 0, "SPIR-V instructions, big-endian words"},
#endif
#if XXASM_USE_SPIDERMONKEY
    {"spidermonkey", XXASM_PROCESSOR_SPIDERMONKEY(162), 162, 0, 0, 0, "SpiderMonkey 162 bytecode (JSOp)"},
    {"spidermonkey162", XXASM_PROCESSOR_SPIDERMONKEY(162), 162, 0, 0, 0, NULL},
#endif
#if XXASM_USE_SBPF
    {"sbpf", XXASM_PROCESSOR_SBPF(0x03), 0x03, 0, 0, 0, "Solana sBPF, SBPFv3 (static syscalls, JMP32)"},
    {"sbpfv0", XXASM_PROCESSOR_SBPF(0x00), 0x00, 0, 0, 0, "Solana sBPF, SBPFv0 (legacy)"},
    {"sbpfv1", XXASM_PROCESSOR_SBPF(0x01), 0x01, 0, 0, 0, "Solana sBPF, SBPFv1 (dynamic stack frames)"},
    {"sbpfv2", XXASM_PROCESSOR_SBPF(0x02), 0x02, 0, 0, 0, "Solana sBPF, SBPFv2 (PQR, moved memory classes, hor64)"},
    {"sbpfv3", XXASM_PROCESSOR_SBPF(0x03), 0x03, 0, 0, 0, "Solana sBPF, SBPFv3"},
    {"sbpfv4", XXASM_PROCESSOR_SBPF(0x04), 0x04, 0, 0, 0, "Solana sBPF, SBPFv4 (SBPFv3 instructions)"},
#endif
#if XXASM_USE_PICKLE
    {"pickle", XXASM_PROCESSOR_PICKLE(5), 5, 0, 0, 0, "Python pickle opcodes, protocols 0-5"},
    {"pickle0", XXASM_PROCESSOR_PICKLE(0), 0, 0, 0, 0, "Python pickle, protocol 0 opcodes only"},
    {"pickle1", XXASM_PROCESSOR_PICKLE(1), 1, 0, 0, 0, "Python pickle, protocols 0-1"},
    {"pickle2", XXASM_PROCESSOR_PICKLE(2), 2, 0, 0, 0, "Python pickle, protocols 0-2"},
    {"pickle3", XXASM_PROCESSOR_PICKLE(3), 3, 0, 0, 0, "Python pickle, protocols 0-3"},
    {"pickle4", XXASM_PROCESSOR_PICKLE(4), 4, 0, 0, 0, "Python pickle, protocols 0-4"},
    {"pickle5", XXASM_PROCESSOR_PICKLE(5), 5, 0, 0, 0, NULL},
#endif
#if XXASM_USE_NEKO
    {"neko", XXASM_PROCESSOR_NEKO(2), 2, 0, 0, 0, "Neko VM bytecode"},
#endif
#if XXASM_USE_MOVE
    {"move", XXASM_PROCESSOR_MOVE(0x05), 0x05, 0, 0, 0, "Move bytecode, binary version 5 (Aptos, Sui, Diem)"},
    {"movev1", XXASM_PROCESSOR_MOVE(0x01), 0x01, 0, 0, 0, "Move bytecode, binary version 1"},
    {"movev2", XXASM_PROCESSOR_MOVE(0x02), 0x02, 0, 0, 0, "Move bytecode, binary version 2"},
    {"movev3", XXASM_PROCESSOR_MOVE(0x03), 0x03, 0, 0, 0, "Move bytecode, binary version 3"},
    {"movev4", XXASM_PROCESSOR_MOVE(0x04), 0x04, 0, 0, 0, "Move bytecode, binary version 4 (vector instructions)"},
    {"movev5", XXASM_PROCESSOR_MOVE(0x05), 0x05, 0, 0, 0, "Move bytecode, binary version 5"},
#endif
#if XXASM_USE_LUAU
    {"luau", XXASM_PROCESSOR_LUAU(14), 14, 0, 0, 0, "Luau bytecode version 14 (Luau 0.751)"},
    {"luau3", XXASM_PROCESSOR_LUAU(3), 3, 0, 0, 0, "Luau bytecode version 3"},
    {"luau4", XXASM_PROCESSOR_LUAU(4), 4, 0, 0, 0, "Luau bytecode version 4 (IDIV)"},
    {"luau5", XXASM_PROCESSOR_LUAU(5), 5, 0, 0, 0, "Luau bytecode version 5 (SUBRK, DIVRK)"},
    {"luau6", XXASM_PROCESSOR_LUAU(6), 6, 0, 0, 0, "Luau bytecode version 6 (FASTCALL3)"},
    {"luau7", XXASM_PROCESSOR_LUAU(7), 7, 0, 0, 0, "Luau bytecode version 7"},
    {"luau8", XXASM_PROCESSOR_LUAU(8), 8, 0, 0, 0, "Luau bytecode version 8"},
    {"luau9", XXASM_PROCESSOR_LUAU(9), 9, 0, 0, 0, "Luau bytecode version 9 (userdata field access)"},
    {"luau10", XXASM_PROCESSOR_LUAU(10), 10, 0, 0, 0, "Luau bytecode version 10 (NEWCLASSMEMBER)"},
    {"luau11", XXASM_PROCESSOR_LUAU(11), 11, 0, 0, 0, "Luau bytecode version 11 (CALLFB, CMPPROTO)"},
    {"luau12", XXASM_PROCESSOR_LUAU(12), 12, 0, 0, 0, "Luau bytecode version 12"},
    {"luau13", XXASM_PROCESSOR_LUAU(13), 13, 0, 0, 0, "Luau bytecode version 13"},
    {"luau14", XXASM_PROCESSOR_LUAU(14), 14, 0, 0, 0, "Luau bytecode version 14 (FASTPCALL)"},
    {"luau100", XXASM_PROCESSOR_LUAU(100), 100, 0, 0, 0, "Luau class bytecode (version 100, experimental)"},
    {"luau-classes", XXASM_PROCESSOR_LUAU(100), 100, 0, 0, 0, NULL},
#endif
#if XXASM_USE_LLVMBC
    {"llvmbc", XXASM_PROCESSOR_LLVMBC(1), 1, 0, 0, 0, "LLVM bitcode (bitstream, LLVM IR names)"},
    {"llvmbc-generic", XXASM_PROCESSOR_LLVMBC(2), 2, 0, 0, 0, "LLVM bitstream (any magic, BLOCKINFO names only)"},
    {"bitstream", XXASM_PROCESSOR_LLVMBC(2), 2, 0, 0, 0, NULL},
#endif
#if XXASM_USE_LINGO
    {"lingo", XXASM_PROCESSOR_LINGO(1200), 1200, 0, 0, 0, "Director Lingo bytecode (Director 4-12)"},
#endif
#if XXASM_USE_JSC
    {"jsc", XXASM_PROCESSOR_JSC(248), 248, 0, 0, 0, "JavaScriptCore bytecode (WebKitGTK 2.48 BytecodeList.rb)"},
#endif
#if XXASM_USE_JAVACARD
    {"javacard", XXASM_PROCESSOR_JAVACARD(0), 0, 0, 0, 0, "Java Card bytecode (JCVM 3.x CAP Method component)"},
#endif
#if XXASM_USE_HASHLINK
    {"hashlink", XXASM_PROCESSOR_HASHLINK(5), 5, 0, 0, 0, "HashLink bytecode (versions 5-7)"},
    {"hashlink4", XXASM_PROCESSOR_HASHLINK(4), 4, 0, 0, 0, "HashLink bytecode (versions 2-4)"},
#endif
#if XXASM_USE_HARBOUR
    {"harbour", XXASM_PROCESSOR_HARBOUR(3), 3, 0, 0, 0, "Harbour 3.x p-code (HRB 2)"},
#endif
#if XXASM_USE_GLULX
    {"glulx", XXASM_PROCESSOR_GLULX(0), 0, 0, 0, 0, "Glulx code (Glulx VM specification 3.1.3)"},
#endif
#if XXASM_USE_GAMEMAKER
    {"gamemaker13", XXASM_PROCESSOR_GAMEMAKER(13), 13, 0, 0, 0, "GameMaker VM bytecode 13 (GM:Studio 1.x)"},
    {"gamemaker14", XXASM_PROCESSOR_GAMEMAKER(14), 14, 0, 0, 0, "GameMaker VM bytecode 14 (GM:Studio 1.x)"},
    {"gamemaker15", XXASM_PROCESSOR_GAMEMAKER(15), 15, 0, 0, 0, "GameMaker VM bytecode 15 (GM:Studio 1.4)"},
    {"gamemaker16", XXASM_PROCESSOR_GAMEMAKER(16), 16, 0, 0, 0, "GameMaker VM bytecode 16 (GM:Studio 1.4, GMS2)"},
    {"gamemaker17", XXASM_PROCESSOR_GAMEMAKER(17), 17, 0, 0, 0, "GameMaker VM bytecode 17 (GameMaker 2.3+)"},
    {"gamemaker", XXASM_PROCESSOR_GAMEMAKER(17), 17, 0, 0, 0, "GameMaker VM bytecode (17)"},
#endif
#if XXASM_USE_FAS
    {"fas", XXASM_PROCESSOR_FAS(1), 1, 0, 0, 0, "AutoLISP FAS bytecode"},
#endif
#if XXASM_USE_ELC
    {"elc", XXASM_PROCESSOR_ELC(30), 30, 0, 0, 0, "Emacs Lisp byte-code (Emacs 26-30 opcode set)"},
    {"elc30", XXASM_PROCESSOR_ELC(30), 30, 0, 0, 0, NULL},
    {"elc26", XXASM_PROCESSOR_ELC(26), 26, 0, 0, 0, "Emacs Lisp byte-code, Emacs 26 (switch)"},
    {"elc25", XXASM_PROCESSOR_ELC(25), 25, 0, 0, 0, "Emacs Lisp byte-code, Emacs 24.4-25 (handlers, relative jumps)"},
    {"elc24", XXASM_PROCESSOR_ELC(24), 24, 0, 0, 0, "Emacs Lisp byte-code, Emacs 24.1-24.3 (lexical binding)"},
    {"elc19", XXASM_PROCESSOR_ELC(19), 19, 0, 0, 0, "Emacs Lisp byte-code, Emacs 19-23 (dynamic binding only)"},
#endif
#if XXASM_USE_DART
    {"dart", XXASM_PROCESSOR_DART(3), 3, 0, 0, 0, "Dart bytecode format 3 (dart2bytecode, Dart SDK 3.14)"},
    {"dbc3", XXASM_PROCESSOR_DART(3), 3, 0, 0, 0, NULL},
#endif
#if XXASM_USE_CFF
    {"cff", XXASM_PROCESSOR_CFF(1), 1, 0, 0, 0, "CFF Type 2 charstrings"},
    {"cff2", XXASM_PROCESSOR_CFF(2), 2, 0, 0, 0, "CFF2 charstrings"},
#endif
#if XXASM_USE_CBPF
    {"cbpf", XXASM_PROCESSOR_CBPF(0), 0, 0, 0, 0, "classic BPF, little-endian, Linux names (sock_filter, seccomp)"},
    {"cbpf-be", XXASM_PROCESSOR_CBPF(1), 1, 0, 0, 0, "classic BPF, big-endian, Linux names"},
    {"cbpf-bsd", XXASM_PROCESSOR_CBPF(2), 2, 0, 0, 0, "classic BPF, little-endian, BSD bpf"},
    {"cbpf-bsd-be", XXASM_PROCESSOR_CBPF(3), 3, 0, 0, 0, "classic BPF, big-endian, BSD bpf"},
#endif
#if XXASM_USE_BTCSCRIPT
    {"btcscript", XXASM_PROCESSOR_BTCSCRIPT(0), 0, 0, 0, 0, "Bitcoin Script (legacy, P2SH, witness v0)"},
    {"tapscript", XXASM_PROCESSOR_BTCSCRIPT(1), 1, 0, 0, 0, "Bitcoin tapscript (BIP 342)"},
#endif
#if XXASM_USE_ANGELSCRIPT
    {"angelscript", XXASM_PROCESSOR_ANGELSCRIPT(0x027), 0x027, 0, 0, 0, "AngelScript 2.39 saved-bytecode instructions"},
    {"angelscript-stripped", XXASM_PROCESSOR_ANGELSCRIPT(0x427), 0x427, 0, 0, 0, NULL},
    {"angelscript32", XXASM_PROCESSOR_ANGELSCRIPT(0x127), 0x127, 0, 0, 0, "AngelScript 2.39 in-memory bytecode, 32-bit pointers"},
    {"angelscript64", XXASM_PROCESSOR_ANGELSCRIPT(0x227), 0x227, 0, 0, 0, "AngelScript 2.39 in-memory bytecode, 64-bit pointers"},
#endif
#if XXASM_USE_AMX
    {"amx", XXASM_PROCESSOR_AMX(0x40B), 0x40B, 0, 0, 0, "Pawn AMX P-code, file version 11 (Pawn 4), 32-bit cells"},
    {"amx11", XXASM_PROCESSOR_AMX(0x40B), 0x40B, 0, 0, 0, NULL},
    {"amx11-16", XXASM_PROCESSOR_AMX(0x20B), 0x20B, 0, 0, 0, "Pawn AMX P-code, file version 11, 16-bit cells"},
    {"amx11-64", XXASM_PROCESSOR_AMX(0x80B), 0x80B, 0, 0, 0, "Pawn AMX P-code, file version 11, 64-bit cells"},
    {"amx10", XXASM_PROCESSOR_AMX(0x40A), 0x40A, 0, 0, 0, "Pawn AMX P-code, file version 10 (Pawn 3.3), 32-bit cells"},
    {"amx10-16", XXASM_PROCESSOR_AMX(0x20A), 0x20A, 0, 0, 0, NULL},
    {"amx10-64", XXASM_PROCESSOR_AMX(0x80A), 0x80A, 0, 0, 0, NULL},
    {"amx9", XXASM_PROCESSOR_AMX(0x409), 0x409, 0, 0, 0, "Pawn AMX P-code, file version 9 (Pawn 3.2 macro opcodes), 32-bit cells"},
    {"amx9-16", XXASM_PROCESSOR_AMX(0x209), 0x209, 0, 0, 0, NULL},
    {"amx9-64", XXASM_PROCESSOR_AMX(0x809), 0x809, 0, 0, 0, NULL},
    {"amx8", XXASM_PROCESSOR_AMX(0x408), 0x408, 0, 0, 0, "Pawn AMX P-code, file version 8 (Pawn 3.x, SA-MP), 32-bit cells"},
    {"amx8-16", XXASM_PROCESSOR_AMX(0x208), 0x208, 0, 0, 0, NULL},
    {"amx8-64", XXASM_PROCESSOR_AMX(0x808), 0x808, 0, 0, 0, NULL},
    {"amx7", XXASM_PROCESSOR_AMX(0x407), 0x407, 0, 0, 0, "Pawn AMX P-code, file version 7, 32-bit cells"},
    {"amx7-16", XXASM_PROCESSOR_AMX(0x207), 0x207, 0, 0, 0, NULL},
    {"amx7-64", XXASM_PROCESSOR_AMX(0x807), 0x807, 0, 0, 0, NULL},
#endif
    {NULL, 0, 0, 0, 0, 0, NULL}
};

static const xc_named_processor *xc_find_processor(const char *name, int *endian)
{
    char lowered[48];
    size_t index, length = strlen(name);
    *endian = -1;
    if (length >= sizeof(lowered)) return NULL;
    for (index = 0; index <= length; ++index) lowered[index] = (char)tolower((unsigned char)name[index]);
    for (index = 0; xc_processors[index].name; ++index)
        if (!strcmp(lowered, xc_processors[index].name)) return &xc_processors[index];
    /* Explicit PPC byte-order suffix, including named CPU profiles. */
    if (length > 2 && (!strcmp(lowered + length - 2, "le") || !strcmp(lowered + length - 2, "be"))) {
        *endian = lowered[length - 2] == 'b';
        lowered[length - 2] = 0;
        for (index = 0; xc_processors[index].name; ++index)
            if (!strcmp(lowered, xc_processors[index].name) && CDISASM_CPU_GROUP_OF(xc_processors[index].processor) == CDISASM_CPU_GROUP_PPC)
                return &xc_processors[index];
        lowered[length - 2] = (char)tolower((unsigned char)name[length - 2]);
    }
    /* Optional MIPS byte-order suffix. */
    if (length > 2 && (!strcmp(lowered + length - 2, "el") || !strcmp(lowered + length - 2, "eb"))) {
        *endian = lowered[length - 1] == 'b';
        lowered[length - 2] = 0;
        for (index = 0; xc_processors[index].name; ++index)
            if (!strcmp(lowered, xc_processors[index].name) && CDISASM_CPU_GROUP_OF(xc_processors[index].processor) == CDISASM_CPU_GROUP_MIPS)
                return &xc_processors[index];
    }
    return NULL;
}

static bool xc_mips_default_big_endian(cdisasm_cpu_id processor, uint32_t variant)
{
    /* Generic MIPS shares a CPU ID across encodings; named CPUs may have
     * their own little-endian default. Reuse both from the profile table. */
    const xc_named_processor *fallback = NULL;
    size_t index;
    for (index = 0; xc_processors[index].name; ++index) {
        const xc_named_processor *named = &xc_processors[index];
        if (named->processor != processor) continue;
        if (named->variant == variant) return named->big != 0;
        if (!fallback) fallback = named;
    }
    return !fallback || fallback->big != 0;
}

static void xc_select_processor(xc_context *ctx, const xc_named_processor *named, int endian)
{
    ctx->processor = named->processor;
    ctx->mode = named->mode;
    ctx->revision = named->revision;
    ctx->variant = named->variant;
    ctx->big_endian = (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_SPARC && (endian < 0 ? named->big != 0 : endian != 0)) ||
                      ((CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_MIPS || CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_PPC) &&
                       (endian < 0 ? named->big != 0 : endian != 0)) ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_M68K || CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_SPU ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_M680X ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_XGATE ||
                      (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_TIC6X && (named->mode & 1u)) ||
                      (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_TIC54X && (named->mode & 1u)) ||
                      (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_TIC4X && (((named->processor & 0xFFFFu) == 2u) != ((named->mode & 1u) != 0u))) ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_S12Z ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_OR1K ||
                      (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_MICROBLAZE && !(named->mode & 1u)) ||
                      (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_CSKY && (named->mode & 1u)) ||
                      (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_ARC && (named->mode & 1u)) ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_Z8000 ||
                      (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_RX && (named->mode & 1u)) ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_MCS51 ||
                      (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_M32R && !(named->mode & 1u)) ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_LANAI ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_HPPA ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_H8300 ||
                      CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_S390X;
    if (CDISASM_CPU_GROUP_OF(named->processor) == CDISASM_CPU_GROUP_SH) ctx->big_endian = endian < 0 ? named->big != 0 : endian != 0;
    ctx->ia64_previous_stop = true;
    xc_ia64_reset(ctx);
    ctx->mips_last_flags = 0;
    ctx->mips_family_add = ctx->mips_family_remove = 0;
    ctx->m68k_features_remove = 0;
    ctx->s390x_machine = 0;
    xc_riscv_reset(ctx);
    ctx->ppc_features_remove = 0;
    ctx->spu_features_remove = 0;
    ctx->m680x_dp = 0;
    ctx->m680x_dp_known = false;
    ctx->m680x_dp_pending = false;
    ctx->mos65xx_state = 0;
    ctx->undocumented = ctx->default_undocumented;
    ctx->z80_intel_syntax = false;
    ctx->ppc_vle = ctx->processor == (CDISASM_CPU_GROUP_PPC | 27u) || ctx->processor == (CDISASM_CPU_GROUP_PPC | 34u) || ctx->processor == (CDISASM_CPU_GROUP_PPC | 35u) ||
                       ctx->processor == (CDISASM_CPU_GROUP_PPC | 44u) || ctx->processor == (CDISASM_CPU_GROUP_PPC | 45u);
}

/* Track the selected architecture while collecting lines so PPC/SPU # comments
 * and numeric SPU labels are recognized before statement evaluation. */
static void xc_parse_processor_context(xc_context *ctx, const char *text)
{
    char directive[16], name[64];
    const char *start = text, *end, *comma;
    const xc_named_processor *named;
    size_t length;
    int endian, consumed = 0;
    while (isspace((unsigned char)*start)) ++start;
    end = start;
    if (xc_name_first(*end))
        while (xc_name_char(*end)) ++end;
    else
        while (isdigit((unsigned char)*end)) ++end;
    if (*end == ':') start = end + 1;
    if (sscanf(start, "%15s %n", directive, &consumed) != 1 || (!xc_equal(directive, "processor") && !xc_equal(directive, "cpu"))) return;
    start += consumed;
    length = strcspn(start, " \t\r\n;#/");
    if (!length) return;
    if (length >= sizeof(name)) length = sizeof(name) - 1;
    memcpy(name, start, length);
    name[length] = 0;
    named = xc_find_processor(name, &endian);
    if (named) {
        ctx->processor = named->processor;
        return;
    }
    comma = strchr(start, ',');
    if (comma && (size_t)(comma - start) < 256) {
        char expression[256];
        uint64_t processor;
        xc_context trial = *ctx;
        xxasm_error error = {0};
        memcpy(expression, start, (size_t)(comma - start));
        expression[comma - start] = 0;
        trial.error = &error;
        trial.unresolved = false;
        if (xc_eval(&trial, expression, &processor) && !trial.unresolved && processor <= UINT32_MAX) ctx->processor = (cdisasm_cpu_id)processor;
    }
}

static int xc_processor(xc_context *ctx, char *text)
{
    int endian;
    const xc_named_processor *named = xc_find_processor(text, &endian);
    if (named) {
        xc_select_processor(ctx, named, endian);
    } else {
        char *parts[4];
        uint64_t cpu, mode, revision = 0, variant = 0;
        int count = xc_split(text, parts, 4);
        if (count < 2 || !xc_eval(ctx, parts[0], &cpu) || !xc_eval(ctx, parts[1], &mode) || (count > 2 && !xc_eval(ctx, parts[2], &revision)) ||
            (count > 3 && !xc_eval(ctx, parts[3], &variant)))
            return xc_error(ctx, "processor requires a known name or CPU_ID, MODE[, REVISION[, ENCODING]]");
        if (cpu > UINT32_MAX || mode > UINT32_MAX || revision > UINT32_MAX || variant > UINT32_MAX || ctx->unresolved)
            return xc_error(ctx, "processor ID, mode, revision and encoding must be known 32-bit constants");
        ctx->processor = (cdisasm_cpu_id)cpu;
        ctx->mode = (uint32_t)mode;
        ctx->revision = (uint32_t)revision;
        ctx->variant = (uint32_t)variant;
        if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MIPS)
            ctx->big_endian = xc_mips_default_big_endian(ctx->processor, ctx->variant);
        else
            ctx->big_endian = (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPARC && (ctx->processor & 0xFFFFu) != 8u && !(ctx->mode & 0x100u)) ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M68K || CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_PPC ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPU || CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M680X ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_XGATE ||
                              (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TIC6X && (ctx->mode & 1u)) ||
                              (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TIC54X && (ctx->mode & 1u)) ||
                              (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TIC4X && (((ctx->processor & 0xFFFFu) == 2u) != ((ctx->mode & 1u) != 0u))) ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_S12Z ||
                              CDISASM_CPU_GROUP_OR1K == CDISASM_CPU_GROUP_OF(ctx->processor) ||
                              (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MICROBLAZE && !(ctx->mode & 1u)) ||
                              (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_CSKY && (ctx->mode & 1u)) ||
                              (CDISASM_CPU_GROUP_ARC == CDISASM_CPU_GROUP_OF(ctx->processor) && (ctx->mode & 1u)) ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_Z8000 ||
                              (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_RX && (ctx->mode & 1u)) ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MCS51 ||
                              (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M32R && !(ctx->mode & 1u)) ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_LANAI ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_HPPA ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_H8300 ||
                              CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_S390X;
        if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SH) ctx->big_endian = (ctx->mode & 0x100u) != 0;
        ctx->m68k_features_remove = 0;
        ctx->s390x_machine = 0;
        xc_riscv_reset(ctx);
        ctx->ppc_features_remove = 0;
        ctx->spu_features_remove = 0;
        ctx->m680x_dp = 0;
        ctx->m680x_dp_known = false;
        ctx->m680x_dp_pending = false;
        ctx->mos65xx_state = 0;
        ctx->undocumented = ctx->default_undocumented;
        ctx->z80_intel_syntax = false;
        ctx->ppc_vle =
            ctx->processor == (CDISASM_CPU_GROUP_PPC | 27u) || ctx->processor == (CDISASM_CPU_GROUP_PPC | 34u) || ctx->processor == (CDISASM_CPU_GROUP_PPC | 35u) ||
                       ctx->processor == (CDISASM_CPU_GROUP_PPC | 44u) || ctx->processor == (CDISASM_CPU_GROUP_PPC | 45u);
        ctx->ia64_previous_stop = true;
        xc_ia64_reset(ctx);
        ctx->mips_last_flags = 0;
        ctx->mips_family_add = ctx->mips_family_remove = 0;
    }
    return xc_processor_valid(ctx);
}

#if XXASM_ENABLE_X86
int xc_x86_decode_flags(const xc_context *ctx, cdisasm_decode_flags *flags)
{
    if (cdisasm_cpu_decode_flag_mask(ctx->processor, ctx->mode, flags) != CDISASM_STATUS_OK) return 0;
    if (!ctx->undocumented) cdisasm_decode_flags_clear_bit(flags, CDISASM_X86_DECODE_BIT_UNDOCUMENTED);
    return 1;
}

static int xc_verify_x86(xc_context *ctx)
{
    cdisasm_decode_flags flags;
    cdisasm_x86_instruction decoded;
    if (!xc_x86_decode_flags(ctx, &flags)) return xc_error(ctx, "invalid processor/mode combination");
    if (cdisasm_decode(ctx->processor, ctx->mode, ctx->bytes, ctx->size, ctx->pc, &flags, &decoded) != ctx->size)
        return xc_error(ctx, "instruction is unavailable for this processor or encoding (%s)", cdisasm_status_string(decoded.last_error_id));
    return 1;
}

/* The small scalar encoder must not mistake a catalog register for a forward
 * symbol during layout (for example, mov rax,cr3 as mov rax,immediate). */
static bool xc_x86_catalog_operand(const xc_instruction *instruction)
{
    size_t i;
    for (i = 0; i < instruction->count; ++i) {
        const char *p = instruction->operands[i];
        while (*p) {
            char token[32];
            size_t length = 0;
            if (!isalpha((unsigned char)*p)) {
                ++p;
                continue;
            }
            do {
                if (length + 1 < sizeof(token)) token[length++] = (char)tolower((unsigned char)*p);
                ++p;
            } while (isalnum((unsigned char)*p) || *p == '_');
            token[length] = 0;
            if ((!strncmp(token, "xmm", 3) || !strncmp(token, "ymm", 3) || !strncmp(token, "zmm", 3) || !strncmp(token, "bnd", 3) || !strncmp(token, "tmm", 3)) &&
                isdigit((unsigned char)token[3]))
                return true;
            if ((!strncmp(token, "mm", 2) || !strncmp(token, "cr", 2) || !strncmp(token, "dr", 2)) && isdigit((unsigned char)token[2])) return true;
            if (!strncmp(token, "st", 2) && (isdigit((unsigned char)token[2]) || !token[2])) return true;
            if (token[0] == 'k' && isdigit((unsigned char)token[1])) return true;
            if (token[0] == 'r' && isdigit((unsigned char)token[1]) && strtoul(token + 1, NULL, 10) >= 16) return true;
            if (xc_equal(token, "es") || xc_equal(token, "cs") || xc_equal(token, "ss") || xc_equal(token, "ds") || xc_equal(token, "fs") || xc_equal(token, "gs"))
                return true;
        }
    }
    return false;
}

#endif

#if XXASM_ENABLE_ARM
static int xc_verify_arm(xc_context *ctx)
{
    cdisasm_decode_flags flags;
    cdisasm_arm_instruction decoded;
    cdisasm_decode_flags_reset(&flags);
    if (cdisasm_decode(ctx->processor, ctx->mode, ctx->bytes, ctx->size, ctx->pc, &flags, &decoded) != ctx->size)
        return xc_error(ctx, "instruction is unavailable for this processor or encoding (%s)", cdisasm_status_string(decoded.last_error_id));
    if (decoded.instruction_flags & CDISASM_ARM_INSTRUCTION_FLAG_ILLEGAL)
        return xc_error(ctx, "instruction operands are illegal or unpredictable for this processor");
    return 1;
}
#endif

static int xc_statement(xc_context *ctx, char *text, const char *original_text);

/* GNU assembler directives. Returns 1/0 when handled, -1 when not a directive. */
static int xc_gnu_directive(xc_context *ctx, const char *word, char *text, const char *original_text)
{
    static const char *const ignored[] = {".text",      ".data",    ".bss",       ".rdata",    ".rodata", ".section",       ".previous", ".globl", ".global", ".local",
                                          ".weak",      ".hidden",  ".protected", ".extern",   ".ent",    ".end",           ".aent",     ".type",  ".size",   ".file",
                                          ".ident",     ".option",  ".module",    ".abicalls", ".nan",    ".gnu_attribute", ".frame",    ".mask",  ".fmask",  ".cpload",
                                          ".cprestore", ".cpsetup", ".loc",       ".insn",     ".nop"};
    char buffer[1200];
    size_t i;
    bool mips = CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MIPS;
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_RISCV && xc_equal(word, ".option")) return xc_riscv_option(ctx, text);
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_S390X && xc_equal(word, ".machine")) return xc_s390x_machine(ctx, text);
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPARC) {
        int sparc_size = xc_sparc_data_size(ctx, word);
        if (xc_equal(word, ".register")) return xc_sparc_register_directive(ctx, text);
        if (sparc_size < 0) return 0;
        if (sparc_size) return xc_data(ctx, text, (unsigned)sparc_size, 0);
    }
    for (i = 0; i < sizeof(ignored) / sizeof(ignored[0]); ++i)
        if (xc_equal(word, ignored[i])) return 1;
    if (!strncmp(word, ".cfi_", 5)) return 1;
    if (xc_equal(word, ".db")) return xc_data(ctx, text, 1, 0);
    if (xc_equal(word, ".dw")) return xc_data(ctx, text, 2, 0);
    if (xc_equal(word, ".byte")) return xc_data(ctx, text, 1, 0);
    if (xc_equal(word, ".half") || xc_equal(word, ".hword") || xc_equal(word, ".short") || xc_equal(word, ".2byte")) return xc_data(ctx, text, 2, 0);
    if (xc_equal(word, ".word"))
        return xc_data(ctx, text,
                       mips || CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_ARM ||
                               (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_PPC || CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPU)
                           ? 4
                           : 2,
                       0);
    if (xc_equal(word, ".long") || xc_equal(word, ".int") || xc_equal(word, ".4byte")) return xc_data(ctx, text, 4, 0);
    if (xc_equal(word, ".dword") || xc_equal(word, ".quad") || xc_equal(word, ".8byte")) return xc_data(ctx, text, 8, 0);
    if (xc_equal(word, ".ascii")) return xc_data(ctx, text, 1, 0);
    if (xc_equal(word, ".asciiz") || xc_equal(word, ".asciz") || xc_equal(word, ".string")) {
        char *parts[256];
        const uint8_t zero = 0;
        int count = xc_split(text, parts, 256);
        if (count <= 0) return xc_error(ctx, "invalid data list (maximum 256 items per list)");
        for (i = 0; i < (size_t)count; ++i)
            if (!xc_data(ctx, parts[i], 1, 0) || !xc_append(ctx, &zero, 1)) return 0;
        return 1;
    }
    if (xc_equal(word, ".space") || xc_equal(word, ".skip") || xc_equal(word, ".zero")) {
        char *parts[2];
        char copy[1024];
        int count;
        snprintf(copy, sizeof(copy), "%s", text);
        count = xc_split(copy, parts, 2);
        if (count < 1) return xc_error(ctx, "%s requires a size", word);
        snprintf(buffer, sizeof(buffer), "db (%s) dup (%s)", parts[0], count == 2 ? parts[1] : "0");
        return xc_statement(ctx, buffer, original_text);
    }
    if (xc_equal(word, ".align") || xc_equal(word, ".p2align") || xc_equal(word, ".balign")) {
        char *parts[2];
        char copy[1024];
        int count;
        /* Bytes on x86 and M68K (GNU), a power of two on MIPS and Arm. */
        bool exponent = xc_equal(word, ".p2align") || (xc_equal(word, ".align") && CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_X86 && CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_SPARC &&
                                                       CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_M68K);
        snprintf(copy, sizeof(copy), "%s", text);
        count = xc_split(copy, parts, 2);
        if (count < 1) return xc_error(ctx, "%s requires an alignment", word);
        if (exponent) snprintf(buffer, sizeof(buffer), "align 1 << (%s)%s%s", parts[0], count == 2 ? ", " : "", count == 2 ? parts[1] : "");
        else snprintf(buffer, sizeof(buffer), "align %s%s%s", parts[0], count == 2 ? ", " : "", count == 2 ? parts[1] : "");
        return xc_statement(ctx, buffer, original_text);
    }
    if (xc_equal(word, ".even")) return xc_statement(ctx, (char[]){"align 2"}, original_text);
    if (xc_equal(word, ".org")) {
        snprintf(buffer, sizeof(buffer), "org %s", text);
        return xc_statement(ctx, buffer, original_text);
    }
    if (xc_equal(word, ".set")) {
        char option[64];
        int endian;
        if (!mips) return xc_error(ctx, ".set options apply to MIPS processors");
        snprintf(option, sizeof(option), "%s", text);
        for (i = 0; option[i]; ++i) option[i] = (char)tolower((unsigned char)option[i]);
        if (!strcmp(option, "noat")) ctx->mips_noat = true;
        else if (!strcmp(option, "at")) ctx->mips_noat = false;
        else if (!strcmp(option, "noreorder")) ctx->mips_reorder = false;
        else if (!strcmp(option, "reorder")) ctx->mips_reorder = true;
        else if (!strcmp(option, "micromips") || !strcmp(option, "mips16") || !strcmp(option, "nomicromips") || !strcmp(option, "nomips16")) {
            snprintf(buffer, sizeof(buffer), "isa %s", option[0] == 'n' && option[1] == 'o' ? "standard" : option);
            return xc_statement(ctx, buffer, original_text);
        } else if (!strcmp(option, "push") || !strcmp(option, "pop") || !strcmp(option, "nomacro") || !strcmp(option, "macro") || !strcmp(option, "volatile") ||
                   !strcmp(option, "novolatile") || !strcmp(option, "move") || !strcmp(option, "nomove") || !strcmp(option, "hardfloat") ||
                   !strcmp(option, "softfloat") || !strncmp(option, "fp=", 3) || !strcmp(option, "oddspreg") || !strcmp(option, "nooddspreg") ||
                   !strcmp(option, "insn32") || !strcmp(option, "noinsn32")) {
            /* Accepted for compatibility; no effect on xxasm's encodings. */
        } else if (!strncmp(option, "arch=", 5) || !strncmp(option, "mips", 4)) {
            const xc_named_processor *named = xc_find_processor(option[0] == 'a' ? option + 5 : option, &endian);
            bool big = ctx->big_endian;
            uint32_t variant = ctx->variant;
            if (!named || CDISASM_CPU_GROUP_OF(named->processor) != CDISASM_CPU_GROUP_MIPS) return xc_error(ctx, "unknown MIPS ISA in .set %s", option);
            xc_select_processor(ctx, named, endian);
            if (endian < 0) ctx->big_endian = big;
            if (named->variant == 0) ctx->variant = variant;
            return xc_processor_valid(ctx);
        } else return xc_error(ctx, "unsupported .set option '%s'", option);
        return 1;
    }
    return -1;
}

static int xc_statement(xc_context *ctx, char *text, const char *original_text)
{
    xc_program *program = (xc_program *)ctx->user;
    char *word = xc_word(&text);
    xc_instruction instruction;
    memset(&instruction, 0, sizeof(instruction));
    instruction.nd = -1;
    instruction.original_text = original_text;
    if (!*word) return 1;
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MIPS) {
        /* GNU MIPS: '#' starts a comment (outside strings). */
        char *p = text, quote = 0;
        for (; *p; ++p) {
            if (quote) {
                if (*p == '\\' && p[1]) ++p;
                else if (*p == quote) quote = 0;
            } else if (*p == '"' || *p == '\'') quote = *p;
            else if (*p == '#') {
                *p = 0;
                break;
            }
        }
        text = xc_trim(text);
        if (word[0] == '#') return 1;
    }
    if (xc_equal(word, ".dp")) {
        if (CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_M680X)
            return xc_error(ctx, ".dp applies to M680X processors");
        return xc_m680x_directive(ctx, word, text);
    }
    if (xc_equal(word, ".adl")) {
        if (CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_Z80)
            return xc_error(ctx, ".adl applies to eZ80 processors");
        return xc_z80_directive(ctx, word, text);
    }
    if (xc_equal(word, ".syntax")) {
        if (CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_Z80)
            return xc_error(ctx, ".syntax applies to Z80-family processors");
        return xc_z80_directive(ctx, word, text);
    }
    if (xc_equal(word, ".undocumented")) {
        if (xc_equal(text, "on")) ctx->undocumented = true;
        else if (xc_equal(text, "off")) ctx->undocumented = false;
        else return xc_error(ctx, ".undocumented requires on or off");
        return 1;
    }
    if (word[0] == '.' && CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MOS65XX) {
        int handled = xc_mos65xx_directive(ctx, word, text);
        if (handled >= 0) return handled;
    }
    if (word[0] == '.' && CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_IA64) {
        int handled = xc_ia64_directive(ctx, word, text);
        if (handled >= 0) return handled;
    }
    if (word[0] == '.') {
        int handled = xc_gnu_directive(ctx, word, text, original_text);
        if (handled >= 0) return handled;
    }
    if (xc_equal(word, "org")) {
        uint64_t origin;
        if (program->org_seen || program->offset) return xc_error(ctx, "org must appear once before output");
        if (!xc_eval(ctx, text, &origin)) return 0;
        if (ctx->unresolved) return xc_error(ctx, "org requires a known expression");
        if (XC_IS_VB(ctx) && origin != 0) return xc_error(ctx, "VB P-code requires origin zero");
        program->origin = origin;
        program->org_seen = true;
        ctx->pc = origin;
        return 1;
    }
    if (xc_equal(word, "processor") || xc_equal(word, "cpu")) return xc_processor(ctx, text);
    if (xc_equal(word, "bits")) {
        uint64_t bits;
        if (CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_X86 && CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_PPC &&
            CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_SPU)
            return xc_error(ctx, "bits applies to x86, PPC or SPU processors");
        if (!xc_eval(ctx, text, &bits)) return 0;
        if (bits != 16 && bits != 32 && bits != 64) return xc_error(ctx, "bits must be 16, 32 or 64");
        ctx->mode = (uint32_t)bits;
        return xc_processor_valid(ctx);
    }
    if (xc_equal(word, "encoding")) {
        if (xc_equal(text, "shortest") || xc_equal(text, "short")) ctx->encoding = XXASM_ENCODING_SHORTEST;
        else if (xc_equal(text, "longest") || xc_equal(text, "long")) ctx->encoding = XXASM_ENCODING_LONGEST;
        else return xc_error(ctx, "encoding requires shortest or longest");
        return 1;
    }
    if (xc_equal(word, "endian") && CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SH) {
        if (xc_equal(text, "big") || xc_equal(text, "be")) ctx->big_endian = true;
        else if (xc_equal(text, "little") || xc_equal(text, "le")) ctx->big_endian = false;
        else return xc_error(ctx, "endian requires big or little");
        return 1;
    }
    if (xc_equal(word, "endian")) {
        if (CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_MIPS && CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_PPC &&
            CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_SPU &&
            CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_SPARC)
            return xc_error(ctx, "endian applies to MIPS, PPC, SPU or SPARC data");
        if (xc_equal(text, "big") || xc_equal(text, "be")) ctx->big_endian = true;
        else if (xc_equal(text, "little") || xc_equal(text, "le")) ctx->big_endian = false;
        else return xc_error(ctx, "endian requires big or little");
        return 1;
    }
    if (xc_equal(word, "family")) return xc_mips_family_directive(ctx, text, true);
    if (xc_equal(word, "nofamily")) return xc_mips_family_directive(ctx, text, false);
    if (xc_equal(word, "isa")) {
        uint32_t saved = ctx->variant;
        if (CDISASM_CPU_GROUP_OF(ctx->processor) != CDISASM_CPU_GROUP_MIPS) return xc_error(ctx, "isa applies to MIPS processors");
        if (xc_equal(text, "standard") || xc_equal(text, "mips")) ctx->variant = 0;
        else if (xc_equal(text, "mips16")) ctx->variant = 1;
        else if (xc_equal(text, "micromips")) ctx->variant = 2;
        else if (xc_equal(text, "nanomips")) ctx->variant = 3;
        else return xc_error(ctx, "isa requires standard, mips16, micromips or nanomips");
        if (saved != ctx->variant) ctx->mips_last_flags = 0;
        return xc_processor_valid(ctx);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_S390X && xc_equal(word, "dd")) return xc_s390x_statement(ctx, word, text);
    if (xc_equal(word, "db") || xc_equal(word, "dw") || xc_equal(word, "dd") || xc_equal(word, "dq") || xc_equal(word, "align")) ctx->mips_last_flags = 0;
    if (xc_equal(word, "db")) return xc_data(ctx, text, 1, 0);
    if (xc_equal(word, "dw")) return xc_data(ctx, text, 2, 0);
    if (xc_equal(word, "dd")) return xc_data(ctx, text, 4, 0);
    if (xc_equal(word, "dq")) return xc_data(ctx, text, 8, 0);
#if XXASM_USE_VBPCODE
    if (XC_IS_VB(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (program->origin != 0) return xc_error(ctx, "VB P-code requires origin zero");
        if (!xc_encode_vbpcode(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_VBAPCODE
    if (XC_IS_VBA(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_vbapcode(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_AMX
    if (XC_IS_AMX(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_amx(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_ANGELSCRIPT
    if (XC_IS_ANGELSCRIPT(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_angelscript(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_BTCSCRIPT
    if (XC_IS_BTCSCRIPT(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_btcscript(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_CBPF
    if (XC_IS_CBPF(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_cbpf(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_CFF
    if (XC_IS_CFF(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_cff(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_DART
    if (XC_IS_DART(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_dart(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_ELC
    if (XC_IS_ELC(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_elc(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_FAS
    if (XC_IS_FAS(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_fas(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_GAMEMAKER
    if (XC_IS_GAMEMAKER(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_gamemaker(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_GLULX
    if (XC_IS_GLULX(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_glulx(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_HARBOUR
    if (XC_IS_HARBOUR(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_harbour(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_HASHLINK
    if (XC_IS_HASHLINK(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_hashlink(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_JAVACARD
    if (XC_IS_JAVACARD(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_javacard(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_JSC
    if (XC_IS_JSC(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_jsc(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_LINGO
    if (XC_IS_LINGO(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_lingo(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_LLVMBC
    if (XC_IS_LLVMBC(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_llvmbc(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_LUAU
    if (XC_IS_LUAU(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_luau(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_MOVE
    if (XC_IS_MOVE(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_move(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_NEKO
    if (XC_IS_NEKO(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_neko(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_PICKLE
    if (XC_IS_PICKLE(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_pickle(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_SBPF
    if (XC_IS_SBPF(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_sbpf(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_SPIDERMONKEY
    if (XC_IS_SPIDERMONKEY(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_spidermonkey(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_SPIRV
    if (XC_IS_SPIRV(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_spirv(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_TCL
    if (XC_IS_TCL(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_tcl(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_TRUETYPE
    if (XC_IS_TRUETYPE(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_truetype(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_ZMACHINE
    if (XC_IS_ZMACHINE(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_zmachine(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_AML
    if (XC_IS_AML(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_aml(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_FCODE
    if (XC_IS_FCODE(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_fcode(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_IFR
    if (XC_IS_IFR(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_ifr(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
#if XXASM_USE_XLM
    if (XC_IS_XLM(ctx)) {
        uint8_t *bytes = NULL;
        size_t size = 0;
        int ok;
        if (!xc_encode_xlm(ctx, word, text, &bytes, &size)) return 0;
        ok = xc_append(ctx, bytes, size);
        xx_mem_free(bytes);
        return ok;
    }
#endif
    /* MIPS Release 6 ALIGN rd, rs, rt, bp is an instruction, not the directive. */
    if (xc_equal(word, "align") && CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MIPS && xc_trim(text)[0] == '$') {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid operands");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_encode_mips(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (xc_equal(word, "align")) {
        char *parts[2];
        int count = xc_split(text, parts, 2);
        uint64_t alignment, fill = 0;
        size_t padding;
        uint8_t byte;
        if (count < 1 || !xc_eval(ctx, parts[0], &alignment)) return xc_error(ctx, "invalid align directive");
        if (count == 2 && !xc_eval(ctx, parts[1], &fill)) return 0;
        if (!alignment || (alignment & (alignment - 1)) || alignment > program->options.max_output_size || fill > 255 || ctx->unresolved)
            return xc_error(ctx, "align requires known power-of-two boundary and byte fill");
        padding = (size_t)((UINT64_C(0) - ctx->pc) & (alignment - 1));
        byte = (uint8_t)fill;
        if (program->output) {
            while (padding--)
                if (!xc_append(ctx, &byte, 1)) return 0;
            return 1;
        }
        return xc_grow(ctx, padding);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_RISCV) {
        int count;
        if (xc_equal(word, ".option")) return xc_riscv_option(ctx, text);
        count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid RISC-V operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_riscv_processor_valid(ctx) || !xc_encode_riscv(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_S390X) {
        if (xc_equal(word, ".machine")) return xc_s390x_machine(ctx, text);
        return xc_s390x_statement(ctx, word, text);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_LOONGARCH) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid LoongArch operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_loongarch_processor_valid(ctx) || !xc_encode_loongarch(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_ALPHA) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid Alpha operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_alpha_processor_valid(ctx) || !xc_encode_alpha(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_AMDGPU) {
        if (!xc_amdgpu_processor_valid(ctx) || !xc_encode_amdgpu(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_AVR) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid AVR operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_avr_processor_valid(ctx) || !xc_encode_avr(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_CRIS) {
        if (!xc_cris_processor_valid(ctx) || !xc_encode_cris(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_H8300) {
        if (!xc_h8300_processor_valid(ctx) || !xc_encode_h8300(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_HEXAGON) {
        if (!xc_hexagon_processor_valid(ctx)) return 0;
        return xc_hexagon_statement(ctx, word, text);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_HPPA) {
        if (!xc_hppa_processor_valid(ctx) || !xc_encode_hppa(ctx, word, text)) return 0;
        return ctx->size ? xc_append(ctx, ctx->bytes, ctx->size) : 1;
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_LANAI) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid Lanai operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_lanai_processor_valid(ctx) || !xc_encode_lanai(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M32R) {
        if (!xc_m32r_processor_valid(ctx) || !xc_encode_m32r(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MCS51) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid MCS-51 operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_mcs51_processor_valid(ctx) || !xc_encode_mcs51(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MSP430) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid MSP430 operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_msp430_processor_valid(ctx) || !xc_encode_msp430(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_NS32K) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid NS32000 operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_ns32k_processor_valid(ctx) || !xc_encode_ns32k(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_PDP11) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid PDP-11 operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_pdp11_processor_valid(ctx)) return 0;
        return xc_encode_pdp11(ctx, &instruction);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_RL78) {
        if (!xc_rl78_processor_valid(ctx) || !xc_encode_rl78(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_RX) {
        if (!xc_rx_processor_valid(ctx) || !xc_encode_rx(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SH) {
        if (!xc_sh_processor_valid(ctx) || !xc_encode_sh(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPARC) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid SPARC operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_sparc_processor_valid(ctx) || !xc_encode_sparc(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TRICORE) {
        if (!xc_tricore_processor_valid(ctx) || !xc_encode_tricore(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_V850) {
        if (!xc_v850_processor_valid(ctx) || !xc_encode_v850(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_VAX) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid VAX operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_vax_processor_valid(ctx)) return 0;
        return xc_encode_vax(ctx, &instruction);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_VE) {
        if (!xc_ve_processor_valid(ctx) || !xc_encode_ve(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_XCORE) {
        if (!xc_xcore_processor_valid(ctx) || !xc_encode_xcore(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_XTENSA) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid Xtensa operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_xtensa_processor_valid(ctx) || !xc_encode_xtensa(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_Z8000) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid Z8000 operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_z8000_processor_valid(ctx) || !xc_encode_z8000(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_ARC) {
        if (!xc_arc_processor_valid(ctx) || !xc_encode_arc(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_CSKY) {
        if (!xc_csky_processor_valid(ctx) || !xc_encode_csky(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M32C) {
        if (!xc_m32c_processor_valid(ctx) || !xc_encode_m32c(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MICROBLAZE) {
        if (!xc_microblaze_processor_valid(ctx) || !xc_encode_microblaze(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_OR1K) {
        if (!xc_or1k_processor_valid(ctx) || !xc_encode_or1k(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_S12Z) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid S12Z operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_s12z_processor_valid(ctx) || !xc_encode_s12z(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TIC4X) {
        if (!xc_tic4x_processor_valid(ctx) || !xc_encode_tic4x(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TIC54X) {
        if (!xc_tic54x_processor_valid(ctx) || !xc_encode_tic54x(ctx, word, text)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_TIC6X) {
        if (!xc_tic6x_processor_valid(ctx) || !xc_encode_tic6x(ctx, word, text)) return 0;
        return ctx->size ? xc_append(ctx, ctx->bytes, ctx->size) : 1;
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_XGATE) {
        int count = xc_split(text, instruction.operands, 4);
        if (count < 0) return xc_error(ctx, "invalid XGATE operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_xgate_processor_valid(ctx) || !xc_encode_xgate(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M680X) {
        instruction.mnemonic = word;
        instruction.operands[0] = text;
        instruction.count = *text ? 1u : 0u;
        if (!xc_m680x_processor_valid(ctx) || !xc_encode_m680x(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_Z80) {
        int count = xc_split_impl(text, instruction.operands, 8, 1);
        if (count < 0) return xc_error(ctx, "invalid Z80 operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_z80_processor_valid(ctx) || !xc_encode_z80(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MOS65XX) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_mos65xx_processor_valid(ctx) || !xc_encode_mos65xx(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_MIPS) {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_encode_mips(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_SPU) {
        int count;
        if (xc_equal(word, "dpcompare") || xc_equal(word, "mfc")) return xc_spu_option(ctx, word, text);
        count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid SPU operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_spu_processor_valid(ctx) || !xc_encode_spu(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_PPC) {
#if XXASM_ENABLE_PPC
        if (xc_equal(word, ".vle") || xc_equal(word, "vle")) {
            if (!(cdisasm_ppc_cpu_features(ctx->processor) & CDISASM_PPC_FEATURE_VLE)) return xc_error(ctx, "selected PPC profile has no VLE facility");
            if (!*text || xc_equal(text, "on")) ctx->ppc_vle = true;
            else if (xc_equal(text, "off")) ctx->ppc_vle = false;
            else return xc_error(ctx, "VLE directive requires on or off");
            return 1;
        }
        if (xc_equal(word, "fpu") || xc_equal(word, "vmx") || xc_equal(word, "vsx") || xc_equal(word, "ps") || xc_equal(word, "spe") || xc_equal(word, "qpx") ||
            xc_equal(word, "efp") || xc_equal(word, "lsp")) {
            uint64_t feature = xc_equal(word, "fpu")   ? CDISASM_PPC_FEATURE_FPU
                               : xc_equal(word, "vmx") ? CDISASM_PPC_FEATURE_VMX
                               : xc_equal(word, "vsx") ? CDISASM_PPC_FEATURE_VSX
                               : xc_equal(word, "ps")  ? CDISASM_PPC_FEATURE_PS
                               : xc_equal(word, "spe") ? CDISASM_PPC_FEATURE_SPE
                               : xc_equal(word, "efp") ? CDISASM_PPC_FEATURE_EFP
                               : xc_equal(word, "lsp") ? CDISASM_PPC_FEATURE_LSP
                                                       : CDISASM_PPC_FEATURE_QPX;
            if (!(cdisasm_ppc_cpu_features(ctx->processor) & feature)) return xc_error(ctx, "PPC %s facility is unavailable on this profile", word);
            if (xc_equal(text, "on")) ctx->ppc_features_remove &= ~feature;
            else if (xc_equal(text, "off")) ctx->ppc_features_remove |= feature;
            else return xc_error(ctx, "PPC %s requires on or off", word);
            return 1;
        }
#endif
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid PPC operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_ppc_processor_valid(ctx) || !xc_encode_ppc(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_M68K) {
        int count;
        /* Motorola data directives: dc.b/w/l, ds.b/w/l, even. */
        if ((word[0] == 'd' || word[0] == 'D') && (word[1] == 'c' || word[1] == 'C' || word[1] == 's' || word[1] == 'S') && word[2] == '.' && word[3] && !word[4]) {
            char unit = (char)tolower((unsigned char)word[3]);
            unsigned bytes = unit == 'b' ? 1u : unit == 'w' ? 2u : unit == 'l' ? 4u : 0u;
            if (!bytes) return xc_error(ctx, "%s: size must be .b, .w or .l", word);
            if (word[1] == 'c' || word[1] == 'C') return xc_data(ctx, text, bytes, 0);
            {
                char buffer[1100];
                snprintf(buffer, sizeof(buffer), "db (%s) * %u dup (0)", text, bytes);
                return xc_statement(ctx, buffer, original_text);
            }
        }
        if (xc_equal(word, "even")) return xc_statement(ctx, (char[]){"align 2"}, original_text);
        if (xc_equal(word, "fpu") || xc_equal(word, "pmmu")) {
            if (xc_equal(text, "on") || !*text) return xc_m68k_option(ctx, word, true);
            if (xc_equal(text, "off")) return xc_m68k_option(ctx, word, false);
            return xc_error(ctx, "%s requires on or off", word);
        }
        /* ColdFire units; `mac` without on/off is the instruction. */
        if ((xc_equal(word, "mac") || xc_equal(word, "emac")) && (xc_equal(text, "on") || xc_equal(text, "off")))
            return xc_m68k_option(ctx, word, xc_equal(text, "on") != 0);
        count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid operands (unbalanced syntax or too many operands)");
        instruction.mnemonic = word;
        instruction.count = (size_t)count;
        if (!xc_encode_m68k(ctx, &instruction)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
#if XXASM_ENABLE_X86 || XXASM_ENABLE_ARM
    for (;;) {
        if (xc_equal(word, "{load}")) instruction.direction = 1;
        else if (xc_equal(word, "{store}")) instruction.direction = 2;
        else if (xc_equal(word, "{rex}") || xc_equal(word, "rex")) instruction.rex = true;
        else if (xc_equal(word, "a16")) instruction.address_size = 16;
        else if (xc_equal(word, "a32")) instruction.address_size = 32;
        else if (xc_equal(word, "a64")) instruction.address_size = 64;
        else if (xc_equal(word, "o16")) instruction.operand_size = 16;
        else if (xc_equal(word, "o32")) instruction.operand_size = 32;
        else if (xc_equal(word, "o64")) instruction.operand_size = 64;
        else if (xc_equal(word, "{legacy}")) instruction.encoding_space = 1;
        else if (xc_equal(word, "{vex}")) instruction.encoding_space = 2;
        else if (xc_equal(word, "{evex}")) instruction.encoding_space = 3;
        else if (xc_equal(word, "{xop}")) instruction.encoding_space = 4;
        else if (xc_equal(word, "{rex2}")) instruction.encoding_space = 5;
        else if (xc_equal(word, "{nd}")) instruction.nd = 1;
        else if (xc_equal(word, "{no-nd}")) instruction.nd = 0;
        else if (xc_equal(word, "{nf}")) instruction.nf = true;
        else if (xc_equal(word, "{zu}")) instruction.zu = true;
        else if (xc_equal(word, "lock")) instruction.lock = 1;
        else if (xc_equal(word, "bnd")) {
            instruction.repeat = 2;
            instruction.width = 2;
        } else if (xc_equal(word, "notrack")) instruction.segment = 0x3e;
        else if (xc_equal(word, "rep") || xc_equal(word, "repe") || xc_equal(word, "repz")) instruction.repeat = 3;
        else if (xc_equal(word, "repne") || xc_equal(word, "repnz")) instruction.repeat = 2;
        else if (xc_equal(word, "es")) instruction.segment = 0x26;
        else if (xc_equal(word, "cs")) instruction.segment = 0x2e;
        else if (xc_equal(word, "ss")) instruction.segment = 0x36;
        else if (xc_equal(word, "ds")) instruction.segment = 0x3e;
        else if (xc_equal(word, "fs")) instruction.segment = 0x64;
        else if (xc_equal(word, "gs")) instruction.segment = 0x65;
        else if (xc_equal(word, "short")) instruction.width = 1;
        else if (xc_equal(word, "long") || xc_equal(word, "near")) instruction.width = 2;
        else break;
        word = xc_word(&text);
        if (!*word) return xc_error(ctx, "missing instruction after encoding prefix");
    }
    {
        char *suffix = strrchr(word, '.');
        if (suffix) {
            if (xc_equal(suffix, ".short") || xc_equal(suffix, ".n")) {
                instruction.width = 1;
                *suffix = 0;
            } else if (xc_equal(suffix, ".long") || xc_equal(suffix, ".w")) {
                instruction.width = 2;
                *suffix = 0;
            }
        }
    }
    /* NASM-style branch operands: jmp short label / jmp near label. */
    {
        char *end = text;
        char saved;
        while (*end && !isspace((unsigned char)*end)) ++end;
        saved = *end;
        *end = 0;
        if (xc_equal(text, "short")) instruction.width = 1;
        else if (xc_equal(text, "near")) instruction.width = 2;
        else {
            *end = saved;
            end = NULL;
        }
        if (end) {
            *end = saved;
            text = xc_trim(end);
        }
    }
    instruction.mnemonic = word;
    {
        int count = xc_split(text, instruction.operands, 8);
        if (count < 0) return xc_error(ctx, "invalid operands (unbalanced syntax or too many operands)");
        instruction.count = (size_t)count;
    }
    if (!xc_processor_valid(ctx)) return 0;
    ctx->size = 0;
    ctx->catalog_verified = false;
#if XXASM_ENABLE_X86
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_X86) {
        xc_context trial = *ctx;
        xxasm_error trial_error = {0};
        bool extra_prefix = instruction.lock || instruction.repeat || instruction.segment || instruction.operand_size || instruction.encoding_space ||
                            instruction.nd != -1 || instruction.nf || instruction.zu;
        bool extra_operand = xc_x86_catalog_operand(&instruction);
        int encoded = 0;
        trial.error = &trial_error;
        if (instruction.rex && ctx->mode != 64) return xc_error(ctx, "REX prefix requires x86-64 mode");
        if (!extra_prefix && !extra_operand) encoded = xc_encode_x86(&trial, &instruction);
        if (encoded) {
            memcpy(ctx->bytes, trial.bytes, trial.size);
            ctx->size = trial.size;
            ctx->unresolved = trial.unresolved;
        } else {
#if XXASM_USE_EXTRA_OPCODES
            int extra = xc_encode_x86_extra(ctx, &instruction);
            if (extra == 0) return 0;
            if (extra < 0) {
                if (extra_prefix || extra_operand) return xc_error(ctx, "no matching x86 form for requested prefixes and operands: %s", word);
                if (ctx->error) *ctx->error = trial_error;
                return 0;
            }
#else
            if (extra_prefix || extra_operand) return xc_error(ctx, "instruction requires XXASM_USE_EXTRA_OPCODES");
            if (ctx->error) *ctx->error = trial_error;
            return 0;
#endif
        }
        if (ctx->size > 15) return xc_error(ctx, "x86 instruction exceeds 15 bytes");
        if (ctx->final && !ctx->catalog_verified && !xc_verify_x86(ctx)) return 0;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
#endif
#if XXASM_ENABLE_ARM
    if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_ARM) {
        xc_context trial = *ctx;
        xxasm_error trial_error = {0};
        if (instruction.direction || instruction.rex || instruction.address_size || instruction.lock || instruction.repeat || instruction.segment ||
            instruction.operand_size || instruction.encoding_space || instruction.nd != -1 || instruction.nf || instruction.zu)
            return xc_error(ctx, "x86 encoding prefix used with ARM");
        if (ctx->final && (ctx->pc & (ctx->mode == CDISASM_ARM_MODE_T32 ? 1u : 3u))) return xc_error(ctx, "ARM instruction address is misaligned");
        if (ctx->mode == CDISASM_ARM_MODE_T32) {
            const int it = xc_thumb_predicate(ctx, &instruction);
            if (it >= 0) {
                if (!it || (ctx->final && !xc_verify_arm(ctx))) return 0;
                return xc_append(ctx, ctx->bytes, ctx->size);
            }
        }
        trial.error = &trial_error;
        if (xc_encode_arm(&trial, &instruction)) {
            memcpy(ctx->bytes, trial.bytes, trial.size);
            ctx->size = trial.size;
            ctx->unresolved = trial.unresolved;
        } else {
#if XXASM_USE_EXTRA_OPCODES
            int extra = xc_encode_arm_extra(ctx, &instruction);
            if (extra == 0) return 0;
            if (extra < 0) {
                if (ctx->error) *ctx->error = trial_error;
                return 0;
            }
#else
            if (ctx->error) *ctx->error = trial_error;
            return 0;
#endif
        }
        if (ctx->final && !ctx->catalog_verified && !xc_verify_arm(ctx)) return 0;
        if (ctx->thumb_it)
            ctx->thumb_it = (ctx->thumb_it & 7u) ? (ctx->thumb_it & 0xe0u) | ((ctx->thumb_it << 1) & 31u) : 0u;
        return xc_append(ctx, ctx->bytes, ctx->size);
    }
#endif
#endif
    return xc_error(ctx, "processor backend is disabled");
}

/* TMS320C6000 `||`: sets the p-bit (bit 0) of the byte `back` bytes before the output position. */
int xc_tic6x_set_parallel(xc_context *ctx, size_t back)
{
    xc_program *program = (xc_program *)ctx->user;
    if (!back || program->offset < back) return xc_error(ctx, "'||' needs an instruction right before it");
    if (ctx->final) program->output[program->offset - back] |= 1u;
    return 1;
}

/* TMS320C6000 big-endian compact pair: the second instruction of a word is its high half, the two
   bytes that the first instruction reserved right before the output position. */
int xc_tic6x_set_high_half(xc_context *ctx, uint16_t bits)
{
    xc_program *program = (xc_program *)ctx->user;
    if (program->offset < 2) return xc_error(ctx, "the second compact instruction of the word is missing");
    if (ctx->final) {
        program->output[program->offset - 2] = (uint8_t)(bits >> 8);
        program->output[program->offset - 1] = (uint8_t)bits;
    }
    return 1;
}

int xc_ia64_patch_stop(xc_context *ctx)
{
    xc_program *program = (xc_program *)ctx->user;
    if (program->offset < 16) return xc_error(ctx, "missing preceding IA-64 bundle");
    if (ctx->final) program->output[program->offset - 16] |= 1u;
    return 1;
}

/* Is name a label (a symbol bound to the location counter, not an `equ` constant)?
 * Used by the TI DSP backends, whose addresses count words while labels count bytes. */
int xc_symbol_is_label(xc_context *ctx, const char *name);
int xc_symbol_is_label(xc_context *ctx, const char *name)
{
    xc_program *program = (xc_program *)ctx->user;
    size_t index;
    for (index = xc_symbol_find(program, name, strlen(name)); index != SIZE_MAX; index = program->symbols[index].next)
        if (program->symbols[index].bound) return !program->symbols[index].equ;
    return 0;
}

int xc_symbol_declared(xc_context *ctx, const char *name)
{
    xc_program *program = (xc_program *)ctx->user;
    return xc_symbol_find(program, name, strlen(name)) != SIZE_MAX;
}

void xc_bind_symbol(xc_context *ctx, size_t index, uint64_t value)
{
    xc_program *program = (xc_program *)ctx->user;
    xc_symbol *symbol;
    if (index == SIZE_MAX) return;
    symbol = &program->symbols[index];
    if (!symbol->known || symbol->value != value) program->changed = true;
    symbol->value = value;
    symbol->known = true;
}

/* Keep labels on source operations when the automatic scheduler must insert a
 * boundary-only bundle after immutable explicit code. Remember the prefix on
 * source lines so the next layout pass does not bind/rebind different values. */
void xc_ia64_bind_prefix(xc_context *ctx, xc_line *first, uint64_t start)
{
    xc_program *program = (xc_program *)ctx->user;
    xc_line *line = first;
    size_t prefix = (size_t)(ctx->pc - start);
    for (;;) {
        if (!line->equ && line->symbol != SIZE_MAX &&
            program->symbols[line->symbol].value == start + line->ia64_prefix) {
            line->ia64_prefix = prefix;
            xc_bind_symbol(ctx, line->symbol, ctx->pc);
        }
        if (line == program->lines || line[-1].size) break;
        --line;
    }
    first->ia64_prefix = prefix;
}

/* Does a label name the code that starts at first? The same lines and test
 * as xc_ia64_bind_prefix; call it before any prefix padding is emitted. */
int xc_ia64_entry_label(xc_context *ctx, xc_line *first, uint64_t start)
{
    xc_program *program = (xc_program *)ctx->user;
    xc_line *line = first;
    for (;;) {
        if (!line->equ && line->symbol != SIZE_MAX &&
            program->symbols[line->symbol].value == start + line->ia64_prefix) return 1;
        if (line == program->lines || line[-1].size) break;
        --line;
    }
    return 0;
}

static int xc_pass(xc_context *ctx, xc_program *program)
{
    size_t index;
    program->offset = 0;
    program->origin = program->options.origin;
    program->org_seen = false;
    program->changed = false;
    xc_tic6x_reset(ctx);
    ctx->thumb_it = 0;
    ctx->pc = program->origin;
    ctx->processor = program->options.processor;
    ctx->mode = program->options.mode;
    ctx->encoding = program->options.encoding;
    ctx->revision = program->options.revision;
    ctx->variant = program->options.variant;
    ctx->big_endian = (program->options.flags & XXASM_FLAG_BIG_ENDIAN) != 0;
    ctx->ppc_vle = (program->options.flags & XXASM_FLAG_PPC_VLE) != 0;
    ctx->ia64_previous_stop = true;
#if XXASM_USE_LLVMBC
    xc_llvmbc_reset(ctx);
#endif
    xc_ia64_reset(ctx);
    ctx->mips_last_flags = 0;
    ctx->mips_family_add = ctx->mips_family_remove = 0;
    ctx->mips_noat = false;
    ctx->mips_reorder = false;
    ctx->m68k_features_remove = 0;
    ctx->s390x_machine = 0;
    xc_riscv_reset(ctx);
    ctx->ppc_features_remove = 0;
    ctx->spu_features_remove = 0;
    ctx->m680x_dp = 0;
    ctx->m680x_dp_known = false;
    ctx->m680x_dp_pending = false;
    ctx->mos65xx_state = (program->options.flags & XXASM_FLAG_MOS65XX_STATE_MASK) >> 2;
    ctx->undocumented = ctx->default_undocumented;
    ctx->z80_intel_syntax = (program->options.flags & XXASM_FLAG_Z80_INTEL_SYNTAX) != 0;
    xc_hexagon_reset(ctx);
#if XXASM_USE_SPIRV
    xc_spirv_reset(ctx);
#endif
    if (!xc_processor_valid(ctx)) return 0;
    for (index = 0; index < program->count; ++index) {
        xc_line *line = &program->lines[index];
        size_t begin = program->offset;
        uint64_t value = ctx->pc + (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_IA64 ? line->ia64_prefix : 0);
        char *copy;
        ctx->line = line->number;
        ctx->unresolved = false;
        ctx->previous_size = line->size;
        if (line->equ && !xc_eval(ctx, line->body, &value)) return 0;
        if (line->symbol != SIZE_MAX) {
            xc_symbol *symbol = &program->symbols[line->symbol];
            bool known = !ctx->unresolved;
            if (known != symbol->known || (known && value != symbol->value)) program->changed = true;
            symbol->value = value;
            symbol->known = known;
        }
        if (CDISASM_CPU_GROUP_OF(ctx->processor) == CDISASM_CPU_GROUP_IA64 && !line->equ && xc_ia64_is_code(line->body)) {
            size_t used = 0, j;
            if (!xc_ia64_run(ctx, line, program->count - index, &used)) return 0;
            for (j = 0; j < used; ++j) {
                size_t emitted = j ? 0 : program->offset - begin;
                if (line[j].size != emitted) program->changed = true;
                line[j].size = emitted;
            }
            index += used - 1;
            continue;
        }
        if (!line->equ && *line->body) {
            const unsigned it = ctx->thumb_it;
            const uint32_t previous_mode = ctx->mode;
            const cdisasm_cpu_id previous_cpu = ctx->processor;
            copy = xc_copy_n(line->body, strlen(line->body));
            if (!copy) return xc_error(ctx, "out of memory");
            if (!xc_statement(ctx, copy, line->body)) {
                xx_mem_free(copy);
                return 0;
            }
            if (it && it == ctx->thumb_it && (begin != program->offset || ctx->mode != previous_mode || ctx->processor != previous_cpu)) {
                xx_mem_free(copy);
                return xc_error(ctx, "data or processor change inside Thumb IT block");
            }
            xx_mem_free(copy);
        }
        if (program->offset - begin != line->size) program->changed = true;
        line->size = program->offset - begin;
    }
    /* Preserve assembly of an isolated IT instruction for single-opcode users. */
    if (ctx->thumb_it && program->offset != 2u) return xc_error(ctx, "incomplete Thumb IT block");
    if (ctx->hexagon_open && !xc_hexagon_finish(ctx)) return 0;
#if XXASM_USE_LLVMBC
    if (!xc_llvmbc_finish(ctx)) return 0;
#endif
    if (!xc_tic6x_finish(ctx)) return 0;
    return 1;
}

static void xc_program_free(xc_program *program)
{
    size_t index;
    for (index = 0; index < program->count; ++index) xx_mem_free(program->lines[index].body);
    for (index = 0; index < program->symbol_count; ++index) xx_mem_free(program->symbols[index].name);
    xx_mem_free(program->lines);
    xx_mem_free(program->symbols);
    xx_mem_free(program->symbol_index);
    xx_mem_free(program->output);
}

void xxasm_options_init(xxasm_options *options)
{
    if (!options) return;
    memset(options, 0, sizeof(*options));
#if XXASM_ENABLE_X86
    xxasm_options_set_processor(options, "x86");
#elif XXASM_ENABLE_ARM
    xxasm_options_set_processor(options, "arm");
#else
    xxasm_options_set_processor(options, xc_processors[0].name);
#endif
    options->encoding = XXASM_ENCODING_SHORTEST;
    options->max_output_size = XC_DEFAULT_LIMIT;
}

int xxasm_assemble_with_diagnostics(const char *source, const xxasm_options *options, xxasm_result *result,
                                   xxasm_error *error, xxasm_diagnostic_callback callback, void *user)
{
    xc_program program;
    xc_context ctx;
    unsigned pass;
    int ok = 0;
    size_t size;
    memset(&program, 0, sizeof(program));
    memset(&ctx, 0, sizeof(ctx));
    if (error) memset(error, 0, sizeof(*error));
    if (result) memset(result, 0, sizeof(*result));
    ctx.error = error;
    ctx.diagnostic = callback;
    ctx.diagnostic_user = user;
    ctx.evaluate = xc_evaluate;
    ctx.user = &program;
    xxasm_options_init(&program.options);
    if (options) program.options = *options;
    if (!program.options.max_output_size) program.options.max_output_size = XC_DEFAULT_LIMIT;
    ctx.processor = program.options.processor;
    ctx.mode = program.options.mode;
    ctx.revision = program.options.revision;
    ctx.variant = program.options.variant;
    ctx.big_endian = (program.options.flags & XXASM_FLAG_BIG_ENDIAN) != 0;
    ctx.ppc_vle = (program.options.flags & XXASM_FLAG_PPC_VLE) != 0;
    ctx.mos65xx_state = (program.options.flags & XXASM_FLAG_MOS65XX_STATE_MASK) >> 2;
    ctx.ia64_default_frame_check = (program.options.flags & XXASM_FLAG_IA64_STRICT_FRAME) ? 1u :
                                   (program.options.flags & XXASM_FLAG_IA64_NO_FRAME_CHECK) ? 2u : 0u;
    ctx.ia64_frame_check = ctx.ia64_default_frame_check;
    ctx.ia64_dependency_error = (program.options.flags & XXASM_FLAG_IA64_DEPENDENCY_ERROR) != 0;
    ctx.default_undocumented = (program.options.flags & XXASM_FLAG_NO_UNDOCUMENTED) == 0;
    ctx.undocumented = ctx.default_undocumented;
    ctx.z80_intel_syntax = (program.options.flags & XXASM_FLAG_Z80_INTEL_SYNTAX) != 0;
    if (program.options.flags & ~(XXASM_FLAG_BIG_ENDIAN | XXASM_FLAG_PPC_VLE | XXASM_FLAG_MOS65XX_STATE_MASK | XXASM_FLAG_Z80_INTEL_SYNTAX |
                                  XXASM_FLAG_UNDOCUMENTED | XXASM_FLAG_NO_UNDOCUMENTED | XXASM_FLAG_IA64_STRICT_FRAME | XXASM_FLAG_IA64_NO_FRAME_CHECK | XXASM_FLAG_IA64_DEPENDENCY_ERROR))
        return xc_error(&ctx, "unknown or unavailable architecture option flags");
    if ((program.options.flags & XXASM_FLAG_UNDOCUMENTED) && (program.options.flags & XXASM_FLAG_NO_UNDOCUMENTED))
        return xc_error(&ctx, "conflicting undocumented opcode options");
    if ((program.options.flags & XXASM_FLAG_IA64_STRICT_FRAME) && (program.options.flags & XXASM_FLAG_IA64_NO_FRAME_CHECK))
        return xc_error(&ctx, "conflicting IA-64 frame-check options");
    if ((program.options.flags & (XXASM_FLAG_IA64_STRICT_FRAME | XXASM_FLAG_IA64_NO_FRAME_CHECK)) &&
        CDISASM_CPU_GROUP_OF(program.options.processor) != CDISASM_CPU_GROUP_IA64)
        return xc_error(&ctx, "IA-64 frame-check flags require an IA-64 processor");
    if ((program.options.flags & XXASM_FLAG_IA64_DEPENDENCY_ERROR) &&
        CDISASM_CPU_GROUP_OF(program.options.processor) != CDISASM_CPU_GROUP_IA64)
        return xc_error(&ctx, "IA-64 dependency flag requires an IA-64 processor");
    if (!source || !result) return xc_error(&ctx, "source and result are required");
    if (strlen(source) > XC_SOURCE_LIMIT) return xc_error(&ctx, "source exceeds 16 MiB limit");
    if (program.options.encoding != XXASM_ENCODING_SHORTEST && program.options.encoding != XXASM_ENCODING_LONGEST) return xc_error(&ctx, "invalid encoding policy");
    if (XC_IS_VB(&ctx) && program.options.origin != 0) return xc_error(&ctx, "VB P-code requires origin zero");
    if (!xc_processor_valid(&ctx) || !xc_parse(&ctx, &program, source)) goto done;
    for (pass = 0; pass < XC_PASS_LIMIT; ++pass) {
        if (!xc_pass(&ctx, &program)) goto done;
        if (!program.changed) break;
    }
    if (pass == XC_PASS_LIMIT) {
        xc_error(&ctx, "layout did not converge after 128 passes");
        goto done;
    }
    size = program.offset;
    if (size) {
        program.output = (uint8_t *)xx_mem_alloc(size);
        if (!program.output) {
            xc_error(&ctx, "out of memory");
            goto done;
        }
    }
    /* Re-emission may never exceed the measured capacity. */
    program.capacity = size;
    ctx.final = true;
    if (!xc_pass(&ctx, &program)) goto done;
    if (program.changed || program.offset != size) {
        xc_error(&ctx, "layout changed during final emission");
        goto done;
    }
    result->data = program.output;
    result->size = size;
    result->origin = program.origin;
    program.output = NULL;
    ok = 1;
done:
    xc_ia64_reset(&ctx);
    xc_mips_release(&ctx);
#if XXASM_USE_SPIRV
    xc_spirv_release(&ctx);
#endif
#if XXASM_USE_LLVMBC
    xc_llvmbc_release(&ctx);
#endif
    xc_program_free(&program);
    return ok;
}

int xxasm_assemble(const char *source, const xxasm_options *options, xxasm_result *result, xxasm_error *error)
{
    return xxasm_assemble_with_diagnostics(source, options, result, error, NULL, NULL);
}

int xxasm_assemble_io_with_diagnostics(xx_io_device *source, const xxasm_options *options, xxasm_result *result,
                                      xxasm_error *error, xxasm_diagnostic_callback callback, void *user)
{
    size_t size = 0, capacity = 4096;
    char *text;
    xc_context ctx;
    int ok;
    memset(&ctx, 0, sizeof(ctx));
    ctx.error = error;
    if (error) memset(error, 0, sizeof(*error));
    if (result) memset(result, 0, sizeof(*result));
    if (!source || !result) return xc_error(&ctx, "source device and result are required");
    text = (char *)xx_mem_alloc(capacity + 1);
    if (!text) return xc_error(&ctx, "out of memory");
    for (;;) {
        ssize_t received;
        if (size == capacity) {
            char *grown;
            if (capacity == XC_SOURCE_LIMIT) {
                char extra;
                received = xx_io_read(source, &extra, 1);
                if (!received) break;
                xc_error(&ctx, received < 0 ? "source read failed" : "source exceeds 16 MiB limit");
                xx_mem_free(text);
                return 0;
            }
            capacity = capacity < XC_SOURCE_LIMIT / 2 ? capacity * 2 : XC_SOURCE_LIMIT;
            grown = (char *)xx_mem_realloc(text, capacity + 1);
            if (!grown) {
                xc_error(&ctx, "out of memory");
                xx_mem_free(text);
                return 0;
            }
            text = grown;
        }
        received = xx_io_read(source, text + size, capacity - size);
        if (received < 0 || (size_t)received > capacity - size) {
            xc_error(&ctx, "source read failed");
            xx_mem_free(text);
            return 0;
        }
        if (!received) break;
        if (memchr(text + size, 0, (size_t)received)) {
            xc_error(&ctx, "NUL byte in assembly source");
            xx_mem_free(text);
            return 0;
        }
        size += (size_t)received;
    }
    text[size] = 0;
    ok = xxasm_assemble_with_diagnostics(text, options, result, error, callback, user);
    xx_mem_free(text);
    return ok;
}

int xxasm_assemble_io(xx_io_device *source, const xxasm_options *options, xxasm_result *result, xxasm_error *error)
{
    return xxasm_assemble_io_with_diagnostics(source, options, result, error, NULL, NULL);
}

int xxasm_result_write(const xxasm_result *result, xx_io_device *output, xxasm_error *error)
{
    size_t offset = 0;
    xc_context ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.error = error;
    if (error) memset(error, 0, sizeof(*error));
    if (!result || !output || (result->size && !result->data)) return xc_error(&ctx, "valid result and output device are required");
    while (offset < result->size) {
        ssize_t written = xx_io_write(output, result->data + offset, result->size - offset);
        if (written <= 0 || (size_t)written > result->size - offset) return xc_error(&ctx, "output write failed");
        offset += (size_t)written;
    }
    return 1;
}

void xxasm_result_free(xxasm_result *result)
{
    if (result) {
        xx_mem_free(result->data);
        memset(result, 0, sizeof(*result));
    }
}

const char *xxasm_version_string(void)
{
    return XXASM_VERSION_STRING;
}

int xxasm_has_extra_opcodes(void)
{
    return XXASM_USE_EXTRA_OPCODES;
}

int xxasm_has_x86(void)
{
    return XXASM_ENABLE_X86;
}

int xxasm_has_arm(void)
{
    return XXASM_ENABLE_ARM;
}

int xxasm_has_mips(void)
{
    return XXASM_ENABLE_MIPS;
}

int xxasm_has_m68k(void)
{
    return XXASM_ENABLE_M68K;
}

int xxasm_has_ppc(void)
{
    return XXASM_ENABLE_PPC;
}

int xxasm_has_m680x(void)
{
    return XXASM_ENABLE_M680X;
}

int xxasm_has_z80(void)
{
    return XXASM_ENABLE_Z80;
}

int xxasm_has_mos65xx(void)
{
    return XXASM_ENABLE_MOS65XX;
}

int xxasm_has_spu(void)
{
    return XXASM_ENABLE_SPU;
}

int xxasm_options_set_processor(xxasm_options *options, const char *name)
{
    int endian;
    const xc_named_processor *named;
    xc_context ctx;
    if (!options || !name) return 0;
    named = xc_find_processor(name, &endian);
    if (!named) return 0;
    memset(&ctx, 0, sizeof(ctx));
    xc_select_processor(&ctx, named, endian);
    options->processor = ctx.processor;
    options->mode = ctx.mode;
    options->revision = ctx.revision;
    options->variant = ctx.variant;
    options->flags &= ~(XXASM_FLAG_BIG_ENDIAN | XXASM_FLAG_PPC_VLE | XXASM_FLAG_MOS65XX_STATE_MASK |
                        XXASM_FLAG_Z80_INTEL_SYNTAX | XXASM_FLAG_IA64_STRICT_FRAME | XXASM_FLAG_IA64_NO_FRAME_CHECK);
    if (ctx.big_endian) options->flags |= XXASM_FLAG_BIG_ENDIAN;
    if (ctx.ppc_vle) options->flags |= XXASM_FLAG_PPC_VLE;
    return 1;
}

const char *xxasm_processor_name(size_t index, const char **description)
{
    if (index >= sizeof(xc_processors) / sizeof(xc_processors[0]) || !xc_processors[index].name) return NULL;
    if (description) *description = xc_processors[index].description;
    return xc_processors[index].name;
}

int xxasm_has_vbpcode(void) { return XXASM_USE_VBPCODE; }
int xxasm_has_vbapcode(void) { return XXASM_USE_VBAPCODE; }
int xxasm_has_xlm(void) { return XXASM_USE_XLM; }
int xxasm_has_ifr(void) { return XXASM_USE_IFR; }
int xxasm_has_fcode(void) { return XXASM_USE_FCODE; }
int xxasm_has_aml(void) { return XXASM_USE_AML; }
int xxasm_has_zmachine(void) { return XXASM_USE_ZMACHINE; }
int xxasm_has_truetype(void) { return XXASM_USE_TRUETYPE; }
int xxasm_has_tcl(void) { return XXASM_USE_TCL; }
int xxasm_has_spirv(void) { return XXASM_USE_SPIRV; }
int xxasm_has_spidermonkey(void) { return XXASM_USE_SPIDERMONKEY; }
int xxasm_has_sbpf(void) { return XXASM_USE_SBPF; }
int xxasm_has_pickle(void) { return XXASM_USE_PICKLE; }
int xxasm_has_neko(void) { return XXASM_USE_NEKO; }
int xxasm_has_move(void) { return XXASM_USE_MOVE; }
int xxasm_has_luau(void) { return XXASM_USE_LUAU; }
int xxasm_has_llvmbc(void) { return XXASM_USE_LLVMBC; }
int xxasm_has_lingo(void) { return XXASM_USE_LINGO; }
int xxasm_has_jsc(void) { return XXASM_USE_JSC; }
int xxasm_has_javacard(void) { return XXASM_USE_JAVACARD; }
int xxasm_has_hashlink(void) { return XXASM_USE_HASHLINK; }
int xxasm_has_harbour(void) { return XXASM_USE_HARBOUR; }
int xxasm_has_glulx(void) { return XXASM_USE_GLULX; }
int xxasm_has_gamemaker(void) { return XXASM_USE_GAMEMAKER; }
int xxasm_has_fas(void) { return XXASM_USE_FAS; }
int xxasm_has_elc(void) { return XXASM_USE_ELC; }
int xxasm_has_dart(void) { return XXASM_USE_DART; }
int xxasm_has_cff(void) { return XXASM_USE_CFF; }
int xxasm_has_cbpf(void) { return XXASM_USE_CBPF; }
int xxasm_has_btcscript(void) { return XXASM_USE_BTCSCRIPT; }
int xxasm_has_angelscript(void) { return XXASM_USE_ANGELSCRIPT; }
int xxasm_has_amx(void) { return XXASM_USE_AMX; }
int xc_vb_target(xc_context *ctx, const char *text, uint64_t *value)
{
    xc_program *program = (xc_program *)ctx->user;
    if (xc_symbol_find(program, text, strlen(text)) != SIZE_MAX) return xc_eval(ctx, text, value);
    if (strlen(text) > 4 && tolower((unsigned char)text[0]) == 'l' &&
        tolower((unsigned char)text[1]) == 'o' && tolower((unsigned char)text[2]) == 'c' && text[3] == '_') {
        const char *p = text + 4;
        uint64_t n = 0;
        for (; *p; ++p) {
            unsigned digit = isdigit((unsigned char)*p) ? (unsigned)(*p - '0') : (unsigned)(tolower((unsigned char)*p) - 'a' + 10);
            if (digit > 15 || n > (UINT16_MAX - digit) / 16u) return xc_error(ctx, "invalid VB numeric target");
            n = n * 16u + digit;
        }
        *value = n; return 1;
    }
    return xc_eval(ctx, text, value);
}

int xxasm_has_ia64(void) { return XXASM_ENABLE_IA64; }
int xxasm_has_xgate(void) { return XXASM_ENABLE_XGATE; }
int xxasm_has_tic6x(void) { return XXASM_ENABLE_TIC6X; }
int xxasm_has_tic54x(void) { return XXASM_ENABLE_TIC54X; }
int xxasm_has_tic4x(void) { return XXASM_ENABLE_TIC4X; }
int xxasm_has_s12z(void) { return XXASM_ENABLE_S12Z; }
int xxasm_has_or1k(void) { return XXASM_ENABLE_OR1K; }
int xxasm_has_microblaze(void) { return XXASM_ENABLE_MICROBLAZE; }
int xxasm_has_m32c(void) { return XXASM_ENABLE_M32C; }
int xxasm_has_csky(void) { return XXASM_ENABLE_CSKY; }
int xxasm_has_arc(void) { return XXASM_ENABLE_ARC; }
int xxasm_has_z8000(void) { return XXASM_ENABLE_Z8000; }
int xxasm_has_xtensa(void) { return XXASM_ENABLE_XTENSA; }
int xxasm_has_xcore(void) { return XXASM_ENABLE_XCORE; }
int xxasm_has_ve(void) { return XXASM_ENABLE_VE; }
int xxasm_has_vax(void) { return XXASM_ENABLE_VAX; }
int xxasm_has_v850(void) { return XXASM_ENABLE_V850; }
int xxasm_has_tricore(void) { return XXASM_ENABLE_TRICORE; }
int xxasm_has_sparc(void) { return XXASM_ENABLE_SPARC; }
int xxasm_has_sh(void) { return XXASM_ENABLE_SH; }
int xxasm_has_rx(void) { return XXASM_ENABLE_RX; }
int xxasm_has_rl78(void) { return XXASM_ENABLE_RL78; }
int xxasm_has_pdp11(void) { return XXASM_ENABLE_PDP11; }
int xxasm_has_ns32k(void) { return XXASM_ENABLE_NS32K; }
int xxasm_has_msp430(void) { return XXASM_ENABLE_MSP430; }
int xxasm_has_mcs51(void) { return XXASM_ENABLE_MCS51; }
int xxasm_has_m32r(void) { return XXASM_ENABLE_M32R; }
int xxasm_has_lanai(void) { return XXASM_ENABLE_LANAI; }
int xxasm_has_hppa(void) { return XXASM_ENABLE_HPPA; }
int xxasm_has_hexagon(void) { return XXASM_ENABLE_HEXAGON; }
int xxasm_has_h8300(void) { return XXASM_ENABLE_H8300; }
int xxasm_has_cris(void) { return XXASM_ENABLE_CRIS; }
int xxasm_has_avr(void) { return XXASM_ENABLE_AVR; }
int xxasm_has_amdgpu(void) { return XXASM_ENABLE_AMDGPU; }
int xxasm_has_alpha(void) { return XXASM_ENABLE_ALPHA; }
int xxasm_has_loongarch(void) { return XXASM_ENABLE_LOONGARCH; }
int xxasm_has_s390x(void) { return XXASM_ENABLE_S390X; }
int xxasm_has_riscv(void) { return XXASM_ENABLE_RISCV; }
