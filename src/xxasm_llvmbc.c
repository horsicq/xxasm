/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * MIT. LLVM bitstream assembler: processors llvmbc (LLVM IR block and
 * record names) and llvmbc-generic (any bitstream; BLOCKINFO names only),
 * XXASM_PROCESSOR_LLVMBC(mode) with the xxbyte LLVMBC modes 1 and 2.
 *
 * It reads what xxbyte prints for the family (one bitstream entry per line,
 * xxbyte_disasm_file's listing included) and writes the same bits back, so
 * decode -> print -> assemble is bit-identical, abbreviations, BLOCKINFO,
 * non-canonical VBRs and nonzero alignment padding included. Entries are
 * bit-granular: the assembler keeps the partial last byte, the block stack,
 * the abbreviations and the BLOCKINFO contents between lines (the HOOK of
 * the llvmbc plugin resets them at each layout pass and writes the partial
 * byte at its end). Every entry is decoded again by xxbyte with the same
 * state, and its fields must come back as written.
 *
 * Lines (docs/llvmbc.md has the details):
 *   magic "BC\xC0\xDE"               the stream's magic (any bytes); the
 *                                    32-bit alignment of entries counts
 *                                    from here; resets blocks and BLOCKINFO
 *   wrapper VERSION, OFFSET, SIZE, CPUTYPE   a Darwin wrapper header
 *   raw_bits N, VALUE                N bits (1..64), low bit first
 *   raw_bytes "..."[, "..."]         bytes, 8 bits each
 *   enter_subblock BLOCK, WIDTH[, WORDS][, pad=0xN]
 *                                    WORDS omitted: the length of the
 *                                    block up to its end_block
 *   end_block [pad=0xN]
 *   define_abbrev [count@K,] OP, ...   lit(V) fixed(W) vbr(W) array char6 blob
 *   record CODE[, count@K], V, ...   UNABBREV_RECORD
 *   record.N CODE, V, ...            abbreviated record with id N; arrays
 *                                    take [alen@K,] the elements (a char6
 *                                    array one "string"), blobs
 *                                    [blen@K,] [bpad=0xN,] "bytes"[, apad=0xN]
 * Numbers are decimal or 0x hex; NUMBER@K (and NAME@K) asks for a VBR of K
 * chunks. BLOCK and CODE are numbers or names: the built-in names of the
 * mode and the names the stream's BLOCKINFO block gives (BLOCKNAME,
 * SETRECORDNAME), looked up as xxbyte's listing prints them.
 */
#include "xxasm_internal.h"
#if XXASM_USE_LLVMBC
#include <xxbyte/xxbyte.h>
#include <xxbyte/xxbyte_llvmbc.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ bit buffer */

typedef struct lb_bits {
    uint8_t *p;
    size_t cap; /* bytes */
    uint64_t n; /* bits */
    int oom;
} lb_bits;

static int bits_room(lb_bits *b, uint64_t more)
{
    uint64_t need = (b->n + more + 7u) / 8u + 1u;
    if (b->oom) return 0;
    if (need > (uint64_t)SIZE_MAX / 2u) {
        b->oom = 1;
        return 0;
    }
    if (need > b->cap) {
        size_t cap = b->cap ? b->cap : 64u;
        uint8_t *p;
        while (cap < need) cap *= 2u;
        p = (uint8_t *)xx_mem_realloc(b->p, cap);
        if (!p) {
            b->oom = 1;
            return 0;
        }
        memset(p + b->cap, 0, cap - b->cap);
        b->p = p;
        b->cap = cap;
    }
    return 1;
}

static void bits_put(lb_bits *b, uint64_t v, unsigned w)
{
    if (!w || !bits_room(b, w)) return;
    if (w < 64) v &= (UINT64_C(1) << w) - 1u;
    while (w) {
        unsigned at = (unsigned)(b->n & 7u), take = 8u - at;
        if (take > w) take = w;
        b->p[b->n >> 3] |= (uint8_t)((v & ((1u << take) - 1u)) << at);
        v >>= take;
        b->n += take;
        w -= take;
    }
}

static unsigned vbr_canonical(uint64_t value, unsigned width)
{
    unsigned chunks = 1, data = width - 1u;
    if (width <= 1u) return 1;
    while (data * chunks < 64u && (value >> (data * chunks)) != 0) ++chunks;
    return chunks;
}

static void bits_vbr(lb_bits *b, uint64_t value, unsigned width, unsigned chunks)
{
    unsigned data = width - 1u, i;
    for (i = 0; i < chunks; ++i) {
        uint64_t piece = 0;
        if (data && (uint64_t)i * data < 64u) piece = (value >> (i * data)) & ((UINT64_C(1) << data) - 1u);
        if (i + 1u < chunks) piece |= UINT64_C(1) << data;
        bits_put(b, piece, width);
    }
}

/* ----------------------------------------------------------------- state */

typedef struct lb_rname {
    uint32_t code; /* LLVM keeps SETRECORDNAME codes as 32-bit values */
    char *name;
} lb_rname;

typedef struct lb_info {
    uint32_t id;
    char *name;
    xxbyte_llvmbc_abbrev **ab;
    uint32_t nab, cab;
    lb_rname *rn;
    uint32_t nrn, crn;
} lb_info;

typedef struct lb_frame {
    uint32_t width, block;
    const xxbyte_llvmbc_abbrev **ab;
    uint32_t nab, cab, inherited;
    int64_t target;     /* BLOCKINFO: the SETBID block */
    uint64_t body;      /* stream bit after the length word */
    size_t enter_index; /* this block's slot in the length tables */
    int auto_words;
} lb_frame;

/* Open blocks copy the BLOCKINFO abbreviations they inherit, so nesting
 * multiplies them; a cap on the pointers all open blocks hold (the one
 * xxbyte's walker applies) keeps a short source from needing gigabytes. */
#define LB_HELD_ABBREV_LIMIT (UINT64_C(1) << 22)

typedef struct lb_state {
    /* output position: ctx->pc bytes plus `pending` bits held back */
    uint8_t pending;
    unsigned npending;
    uint64_t pending_pc;
    uint64_t origin; /* ctx->pc at the start of the pass */
    uint64_t base;   /* absolute bit of the stream's first bit */
    lb_frame *frames;
    uint32_t depth, cframes;
    lb_info *infos; /* the BLOCKINFO set in effect */
    uint32_t ninfo, cinfo;
    lb_info *next; /* the set the open BLOCKINFO block builds; it replaces */
    uint32_t nnext, cnext; /* `infos` at that block's end_block (as LLVM) */
    int building;
    struct lb_retired {
        lb_info *infos;
        uint32_t n;
    } *retired; /* replaced sets: open blocks still use their abbreviations */
    uint32_t nretired, cretired;
    /* block lengths for enter_subblock without WORDS: this pass's and the
     * previous pass's (the layout of bits never depends on them) */
    uint32_t *words, *words_prev;
    size_t nwords, cwords, nwords_prev, cwords_prev;
    size_t enters;
    uint64_t held; /* abbreviation pointers of all open frames */
} lb_state;

static int grow(void **items, uint32_t *cap, uint32_t count, size_t size)
{
    void *p;
    uint32_t c;
    if (count < *cap) return 1;
    c = *cap ? *cap * 2u : 8u;
    if (c <= *cap) return 0;
    p = xx_mem_realloc(*items, (size_t)c * size);
    if (!p) return 0;
    *items = p;
    *cap = c;
    return 1;
}

static void free_abbrev(xxbyte_llvmbc_abbrev *a)
{
    if (!a) return;
    xx_mem_free((void *)a->ops);
    xx_mem_free(a);
}

static void free_frame(lb_frame *f)
{
    uint32_t i;
    for (i = f->inherited; i < f->nab; ++i) free_abbrev((xxbyte_llvmbc_abbrev *)f->ab[i]);
    xx_mem_free((void *)f->ab);
    f->ab = NULL;
    f->nab = f->cab = f->inherited = 0;
}

static void free_infos(lb_info *infos, uint32_t n)
{
    uint32_t i, j;
    for (i = 0; i < n; ++i) {
        lb_info *info = &infos[i];
        for (j = 0; j < info->nab; ++j) free_abbrev(info->ab[j]);
        for (j = 0; j < info->nrn; ++j) xx_mem_free(info->rn[j].name);
        xx_mem_free(info->ab);
        xx_mem_free(info->rn);
        xx_mem_free(info->name);
    }
}

static void clear_stream(lb_state *s)
{
    uint32_t i;
    if (s->frames)
        for (i = 0; i <= s->depth; ++i) free_frame(&s->frames[i]);
    free_infos(s->infos, s->ninfo);
    free_infos(s->next, s->nnext);
    for (i = 0; i < s->nretired; ++i) {
        free_infos(s->retired[i].infos, s->retired[i].n);
        xx_mem_free(s->retired[i].infos);
    }
    s->nretired = 0;
    s->ninfo = 0;
    s->nnext = 0;
    s->building = 0;
    s->depth = 0;
    s->held = 0;
    if (s->frames) {
        memset(&s->frames[0], 0, sizeof(lb_frame));
        s->frames[0].width = 2;
        s->frames[0].block = XXBYTE_LLVMBC_NO_BLOCK;
        s->frames[0].target = -1;
    }
}

static lb_state *get_state(xc_context *ctx)
{
    lb_state *s = (lb_state *)ctx->llvmbc_state;
    if (s && s->frames) return s;
    if (!s) {
        s = (lb_state *)xx_mem_alloc(sizeof(*s));
        if (!s) return NULL;
        memset(s, 0, sizeof(*s));
        s->origin = ctx->pc;
        s->base = ctx->pc * 8u;
        ctx->llvmbc_state = s;
    }
    s->cframes = 16;
    s->frames = (lb_frame *)xx_mem_alloc(sizeof(lb_frame) * s->cframes);
    if (!s->frames) return NULL;
    memset(&s->frames[0], 0, sizeof(lb_frame));
    s->depth = 0;
    s->ninfo = 0;
    clear_stream(s);
    return s;
}

void xc_llvmbc_reset(xc_context *ctx)
{
    lb_state *s = (lb_state *)ctx->llvmbc_state;
    uint32_t *t;
    size_t c;
    if (!s) return;
    if (s->frames) clear_stream(s);
    s->pending = 0;
    s->npending = 0;
    s->pending_pc = 0;
    s->origin = ctx->pc;
    s->base = ctx->pc * 8u;
    /* this pass's block lengths become the previous pass's */
    t = s->words_prev;
    c = s->cwords_prev;
    s->words_prev = s->words;
    s->cwords_prev = s->cwords;
    s->nwords_prev = s->nwords;
    s->words = t;
    s->cwords = c;
    s->nwords = 0;
    s->enters = 0;
}

int xc_llvmbc_finish(xc_context *ctx)
{
    lb_state *s = (lb_state *)ctx->llvmbc_state;
    uint32_t i;
    if (!s) return 1;
    if (s->frames && ctx->final)
        for (i = 1; i <= s->depth; ++i)
            if (s->frames[i].auto_words) return xc_error(ctx, "enter_subblock without a length needs its end_block");
    if (s->npending) {
        uint8_t byte = s->pending;
        if (ctx->pc != s->pending_pc) return xc_error(ctx, "data was written inside a partial LLVM bitstream byte");
        s->npending = 0;
        s->pending = 0;
        return xc_append(ctx, &byte, 1);
    }
    return 1;
}

void xc_llvmbc_release(xc_context *ctx)
{
    lb_state *s = (lb_state *)ctx->llvmbc_state;
    if (!s) return;
    if (s->frames) clear_stream(s);
    xx_mem_free(s->frames);
    xx_mem_free(s->infos);
    xx_mem_free(s->next);
    xx_mem_free(s->retired);
    xx_mem_free(s->words);
    xx_mem_free(s->words_prev);
    xx_mem_free(s);
    ctx->llvmbc_state = NULL;
}

static lb_info *find_info(const lb_state *s, uint32_t id)
{
    uint32_t i;
    for (i = 0; i < s->ninfo; ++i)
        if (s->infos[i].id == id) return &s->infos[i];
    return NULL;
}

/* The entry for id in the set the open BLOCKINFO block builds. */
static lb_info *get_info(lb_state *s, uint32_t id)
{
    lb_info *info;
    uint32_t i;
    for (i = 0; i < s->nnext; ++i)
        if (s->next[i].id == id) return &s->next[i];
    if (!grow((void **)&s->next, &s->cnext, s->nnext, sizeof(lb_info))) return NULL;
    info = &s->next[s->nnext++];
    memset(info, 0, sizeof(*info));
    info->id = id;
    return info;
}

/* ----------------------------------------------------------------- names */

static const char *block_name(const lb_state *s, uint32_t mode, uint32_t id)
{
    const lb_info *info = find_info(s, id);
    if (info && info->name && info->name[0]) return info->name;
    return xxbyte_llvmbc_block_name(mode, id);
}

static const char *record_name(const lb_state *s, uint32_t mode, uint32_t block, uint64_t code)
{
    const lb_info *info = find_info(s, block);
    uint32_t i;
    if (info)
        for (i = 0; i < info->nrn; ++i)
            if (info->rn[i].code == code) return info->rn[i].name;
    return xxbyte_llvmbc_record_name(mode, block, code);
}

/* The lowest id whose name (BLOCKINFO first, then built-in) is name: the
 * lookup xxbyte's listing checks before it prints a name. */
static int lookup_block(const lb_state *s, uint32_t mode, const char *name, uint32_t *id)
{
    uint32_t i, best = UINT32_MAX, b;
    int found = 0;
    for (i = 0; i < s->ninfo; ++i) {
        const char *n = block_name(s, mode, s->infos[i].id);
        if (n && !strcmp(n, name) && (!found || s->infos[i].id < best)) {
            best = s->infos[i].id;
            found = 1;
        }
    }
    if (xxbyte_llvmbc_block_from_name(mode, name, &b)) {
        const char *n = block_name(s, mode, b);
        if (n && !strcmp(n, name) && (!found || b < best)) {
            best = b;
            found = 1;
        }
    }
    *id = best;
    return found;
}

static int lookup_record(const lb_state *s, uint32_t mode, uint32_t block, const char *name, uint64_t *code)
{
    const lb_info *info = find_info(s, block);
    uint64_t best = UINT64_MAX, c;
    uint32_t i;
    int found = 0;
    if (info)
        for (i = 0; i < info->nrn; ++i) {
            const char *n = record_name(s, mode, block, info->rn[i].code);
            if (n && !strcmp(n, name) && (!found || info->rn[i].code < best)) {
                best = info->rn[i].code;
                found = 1;
            }
        }
    if (xxbyte_llvmbc_record_from_name(mode, block, name, &c)) {
        const char *n = record_name(s, mode, block, c);
        if (n && !strcmp(n, name) && (!found || c < best)) {
            best = c;
            found = 1;
        }
    }
    *code = best;
    return found;
}

/* --------------------------------------------------------------- parsing */

typedef struct lb_tokens {
    char **t;
    uint32_t n, cap;
} lb_tokens;

/* Splits at top-level commas (outside "..." strings), trimming each part. */
static int split(xc_context *ctx, char *text, lb_tokens *out)
{
    char *start = text, *p = text;
    int quote = 0;
    out->n = 0;
    if (!*xc_trim(text)) return 1;
    for (;; ++p) {
        if (quote) {
            if (*p == '\\' && p[1]) ++p;
            else if (*p == '"') quote = 0;
            else if (!*p) return xc_error(ctx, "unterminated string");
            continue;
        }
        if (*p == '"') {
            quote = 1;
            continue;
        }
        if (*p == ',' || !*p) {
            int end = !*p;
            *p = 0;
            if (!grow((void **)&out->t, &out->cap, out->n, sizeof(char *))) return xc_error(ctx, "out of memory");
            out->t[out->n++] = xc_trim(start);
            if (!*out->t[out->n - 1]) return xc_error(ctx, "empty operand");
            if (end) return 1;
            start = p + 1;
        }
    }
}

static int is_ident_first(char c) { return isalpha((unsigned char)c) || c == '_'; }
static int is_ident(char c) { return isalnum((unsigned char)c) || c == '_' || c == '.'; }

/* NUMBER[@K]: decimal or 0x hex. chunks = 0 without @K. */
static int parse_number(xc_context *ctx, const char *t, uint64_t *value, unsigned *chunks)
{
    char *end;
    const char *at;
    *chunks = 0;
    if (!isdigit((unsigned char)t[0])) return xc_error(ctx, "number expected: '%s'", t);
    errno = 0;
    *value = strtoull(t, &end, 0);
    if (errno || end == t) return xc_error(ctx, "bad number '%s'", t);
    at = end;
    if (*at == '@') {
        unsigned long k;
        char *e2;
        if (!isdigit((unsigned char)at[1])) return xc_error(ctx, "bad chunk count in '%s'", t);
        k = strtoul(at + 1, &e2, 10);
        if (k == 0 || k > 255) return xc_error(ctx, "chunk count of '%s' must be 1..255", t);
        *chunks = (unsigned)k;
        at = e2;
    }
    if (*at == '!') return xc_error(ctx, "'%s': a lossy VBR cannot be encoded (use raw_bits)", t);
    if (*at) return xc_error(ctx, "bad number '%s'", t);
    return 1;
}

/* NAME[@K] or NUMBER[@K] of a block (is_block) or a record code. */
static int parse_name(xc_context *ctx, const lb_state *s, int is_block, uint32_t block, const char *t, uint64_t *value, unsigned *chunks)
{
    char name[256];
    size_t n = 0;
    const char *at;
    if (!is_ident_first(t[0])) return parse_number(ctx, t, value, chunks);
    while (is_ident(t[n])) ++n;
    if (n >= sizeof(name)) return xc_error(ctx, "name too long");
    memcpy(name, t, n);
    name[n] = 0;
    *chunks = 0;
    at = t + n;
    if (*at == '@') {
        char *e2;
        unsigned long k;
        if (!isdigit((unsigned char)at[1])) return xc_error(ctx, "bad chunk count in '%s'", t);
        k = strtoul(at + 1, &e2, 10);
        if (k == 0 || k > 255) return xc_error(ctx, "chunk count of '%s' must be 1..255", t);
        *chunks = (unsigned)k;
        at = e2;
    }
    if (*at == '!') return xc_error(ctx, "'%s': a lossy VBR cannot be encoded (use raw_bits)", t);
    if (*at) return xc_error(ctx, "bad name '%s'", t);
    if (is_block) {
        uint32_t id;
        if (!lookup_block(s, ctx->mode, name, &id)) return xc_error(ctx, "unknown block name '%s'", name);
        *value = id;
    } else if (!lookup_record(s, ctx->mode, block, name, value)) {
        return xc_error(ctx, "unknown record name '%s' in block %u", name, (unsigned)block);
    }
    return 1;
}

/* "..." with \xNN, \\ and \" (also \n \t \r \0) into out. */
static int parse_string(xc_context *ctx, const char *t, lb_bits *out_bytes)
{
    const char *p = t;
    if (*p != '"') return xc_error(ctx, "string expected: '%s'", t);
    ++p;
    while (*p && *p != '"') {
        unsigned c = (unsigned char)*p++;
        if (c == '\\') {
            char e = *p++;
            if (e == 'x' && isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1])) {
                char hex[3] = {p[0], p[1], 0};
                c = (unsigned)strtoul(hex, NULL, 16);
                p += 2;
            } else if (e == '\\' || e == '"' || e == '\'') c = (unsigned char)e;
            else if (e == 'n') c = '\n';
            else if (e == 't') c = '\t';
            else if (e == 'r') c = '\r';
            else if (e == '0') c = 0;
            else return xc_error(ctx, "bad escape in string");
        }
        bits_put(out_bytes, c, 8);
    }
    if (*p != '"' || p[1]) return xc_error(ctx, "bad string '%s'", t);
    return out_bytes->oom ? xc_error(ctx, "out of memory") : 1;
}

/* KEY@K (count, alen, blen) */
static int annotation_chunks(const char *t, const char *key, unsigned *chunks)
{
    size_t n = strlen(key);
    char *end;
    unsigned long k;
    if (strncmp(t, key, n) || t[n] != '@' || !isdigit((unsigned char)t[n + 1])) return 0;
    k = strtoul(t + n + 1, &end, 10);
    if (*end || k == 0 || k > 255) return -1;
    *chunks = (unsigned)k;
    return 1;
}

/* KEY=VALUE (pad, bpad, apad) */
static int annotation_value(const char *t, const char *key, uint64_t *value)
{
    size_t n = strlen(key);
    char *end;
    if (strncmp(t, key, n) || t[n] != '=' || !isdigit((unsigned char)t[n + 1])) return 0;
    errno = 0;
    *value = strtoull(t + n + 1, &end, 0);
    return *end || errno ? -1 : 1;
}

/* ---------------------------------------------------------------- encode */

typedef struct lb_expect {
    uint8_t role;
    uint64_t value;
    uint64_t bits;
} lb_expect;

typedef struct lb_entry {
    xc_context *ctx;
    lb_state *s;
    lb_bits b;
    uint64_t start;  /* b.n where the entry starts (the pending bits) */
    uint64_t stream; /* stream bit of the entry */
    lb_expect *ex;
    uint32_t nex, cex;
    /* decoded result for the enter / end checks */
    uint64_t block, width, words, pad;
    int auto_words;
} lb_entry;

static uint64_t entry_bit(const lb_entry *e) { return e->stream + (e->b.n - e->start); }

static int expect(lb_entry *e, uint8_t role, uint64_t value, uint64_t from)
{
    lb_expect *x;
    if (!grow((void **)&e->ex, &e->cex, e->nex, sizeof(lb_expect))) return xc_error(e->ctx, "out of memory");
    x = &e->ex[e->nex++];
    x->role = role;
    x->value = value;
    x->bits = e->b.n - from;
    return 1;
}

/* A VBR field: value < 2^limit, chunks (0 = shortest) as LLVM reads them. */
static int put_vbr(lb_entry *e, uint64_t value, unsigned width, unsigned chunks, unsigned limit, const char *what)
{
    unsigned need = vbr_canonical(value, width), data = width - 1u;
    if (limit < 64 && (value >> limit) != 0) return xc_error(e->ctx, "%s %llu does not fit in %u bits", what, (unsigned long long)value, limit);
    if (width == 1 && value != 0) return xc_error(e->ctx, "%s: a vbr(1) field holds only 0", what);
    if (!chunks) chunks = need;
    if (chunks < need) return xc_error(e->ctx, "%s %llu needs %u VBR chunks", what, (unsigned long long)value, need);
    if (data && (uint64_t)(chunks - 1u) * data >= limit) return xc_error(e->ctx, "%s: %u chunks of vbr(%u) run past %u bits", what, chunks, width, limit);
    bits_vbr(&e->b, value, width, chunks);
    return 1;
}

static int put_fixed(lb_entry *e, uint64_t value, unsigned width, const char *what)
{
    if (width < 64 && (value >> width) != 0) return xc_error(e->ctx, "%s %llu does not fit in fixed(%u)", what, (unsigned long long)value, width);
    bits_put(&e->b, value, width);
    return 1;
}

/* Alignment to 32 bits of the stream with the given padding bits. */
static int put_pad(lb_entry *e, uint64_t value, uint64_t *pad_bits)
{
    unsigned pad = (unsigned)((32u - (entry_bit(e) & 31u)) & 31u);
    if (pad < 64 && (value >> pad) != 0) return xc_error(e->ctx, "padding 0x%llx does not fit in the %u alignment bits", (unsigned long long)value, pad);
    bits_put(&e->b, value, pad);
    if (pad_bits) *pad_bits = pad;
    return 1;
}

static const char lb_char6[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._";

static int is_literal_op(const xxbyte_llvmbc_abbrev_op *op)
{
    return op->kind == XXBYTE_LLVMBC_OP_LITERAL || ((op->kind == XXBYTE_LLVMBC_OP_FIXED || op->kind == XXBYTE_LLVMBC_OP_VBR) && op->value == 0);
}

/* One scalar abbreviation field (literal, fixed, VBR, char6). */
static int put_scalar(lb_entry *e, const xxbyte_llvmbc_abbrev_op *op, uint64_t value, unsigned chunks, uint8_t role)
{
    uint64_t from = e->b.n;
    if (op->kind == XXBYTE_LLVMBC_OP_LITERAL) {
        if (chunks || value != op->value) return xc_error(e->ctx, "value %llu does not match the literal %llu", (unsigned long long)value, (unsigned long long)op->value);
    } else if (op->kind == XXBYTE_LLVMBC_OP_FIXED) {
        if (chunks) return xc_error(e->ctx, "a fixed field has no VBR chunks");
        if (!put_fixed(e, value, (unsigned)op->value, "value")) return 0;
    } else if (op->kind == XXBYTE_LLVMBC_OP_VBR) {
        if (op->value == 0) {
            if (value || chunks) return xc_error(e->ctx, "a vbr(0) field holds only 0");
        } else if (!put_vbr(e, value, (unsigned)op->value, chunks, 64, "value")) return 0;
    } else if (op->kind == XXBYTE_LLVMBC_OP_CHAR6) {
        const char *c = value && value < 256 ? strchr(lb_char6, (int)value) : NULL;
        if (chunks || !c) return xc_error(e->ctx, "value %llu is not a char6 character", (unsigned long long)value);
        bits_put(&e->b, (uint64_t)(c - lb_char6), 6);
    } else {
        return xc_error(e->ctx, "internal: not a scalar operand");
    }
    return expect(e, role, value, from);
}

static lb_frame *top(lb_state *s) { return &s->frames[s->depth]; }

static int put_id(lb_entry *e, uint64_t id)
{
    lb_frame *f = top(e->s);
    if (f->width < 64 && (id >> f->width) != 0) return xc_error(e->ctx, "abbreviation id %llu does not fit the block's %u-bit ids", (unsigned long long)id, f->width);
    bits_put(&e->b, id, f->width);
    return 1;
}

static int enc_enter(lb_entry *e, lb_tokens *tk)
{
    lb_state *s = e->s;
    uint64_t block, width, words = 0, pad = 0;
    unsigned kb, kw;
    uint32_t i = 2;
    int auto_words = 1;
    if (tk->n < 2) return xc_error(e->ctx, "enter_subblock BLOCK, WIDTH[, WORDS][, pad=0xN]");
    if (!parse_name(e->ctx, s, 1, 0, tk->t[0], &block, &kb) || !parse_number(e->ctx, tk->t[1], &width, &kw)) return 0;
    if (i < tk->n && annotation_value(tk->t[i], "pad", &pad) == 0) {
        unsigned k;
        if (!parse_number(e->ctx, tk->t[i], &words, &k)) return 0;
        if (k || words > UINT32_MAX) return xc_error(e->ctx, "the block length is a 32-bit word count");
        auto_words = 0;
        ++i;
    }
    if (i < tk->n) {
        if (annotation_value(tk->t[i], "pad", &pad) != 1) return xc_error(e->ctx, "bad operand '%s'", tk->t[i]);
        ++i;
    }
    if (i != tk->n) return xc_error(e->ctx, "too many operands");
    if (width == 0 || width > XXBYTE_LLVMBC_MAX_WIDTH) return xc_error(e->ctx, "abbreviation id width must be 1..32");
    e->auto_words = auto_words;
    if (auto_words) {
        size_t k = s->enters;
        words = k < s->nwords_prev ? s->words_prev[k] : 0;
    }
    if (!put_id(e, 1) || !put_vbr(e, block, 8, kb, 32, "block id") || !put_vbr(e, width, 4, kw, 32, "width") || !put_pad(e, pad, NULL)) return 0;
    bits_put(&e->b, words, 32);
    e->block = block;
    e->width = width;
    e->words = words;
    e->pad = pad;
    return 1;
}

static int apply_enter(lb_entry *e, int auto_words)
{
    lb_state *s = e->s;
    lb_info *info = find_info(s, (uint32_t)e->block);
    lb_frame *nf;
    uint32_t i;
    if (s->depth + 1u >= s->cframes) {
        uint32_t cap = s->cframes;
        if (!grow((void **)&s->frames, &cap, s->depth + 1u, sizeof(lb_frame))) return xc_error(e->ctx, "out of memory");
        s->cframes = cap;
    }
    if (info && s->held + info->nab > LB_HELD_ABBREV_LIMIT) return xc_error(e->ctx, "too many inherited abbreviations in open blocks");
    nf = &s->frames[s->depth + 1u];
    memset(nf, 0, sizeof(*nf));
    nf->width = (uint32_t)e->width;
    nf->block = (uint32_t)e->block;
    nf->target = -1;
    nf->body = entry_bit(e);
    nf->enter_index = s->enters++;
    nf->auto_words = auto_words;
    if (info)
        for (i = 0; i < info->nab; ++i) {
            if (!grow((void **)&nf->ab, &nf->cab, nf->nab, sizeof(*nf->ab))) {
                free_frame(nf);
                return xc_error(e->ctx, "out of memory");
            }
            nf->ab[nf->nab++] = info->ab[i];
        }
    nf->inherited = nf->nab;
    s->held += nf->nab;
    ++s->depth;
    if (nf->block == 0) {
        /* a BLOCKINFO block starts a new set */
        free_infos(s->next, s->nnext);
        s->nnext = 0;
        s->building = 1;
    }
    return 1;
}

static int enc_end(lb_entry *e, char *text)
{
    uint64_t pad = 0;
    char *t = xc_trim(text);
    if (*t == ',') t = xc_trim(t + 1);
    if (*t && annotation_value(t, "pad", &pad) != 1) return xc_error(e->ctx, "end_block [pad=0xN]");
    if (e->s->depth == 0) return xc_error(e->ctx, "end_block outside a block");
    if (!put_id(e, 0) || !put_pad(e, pad, NULL)) return 0;
    e->pad = pad;
    return 1;
}

static int apply_end(lb_entry *e)
{
    lb_state *s = e->s;
    lb_frame *f = top(s);
    uint64_t words = (entry_bit(e) - f->body) / 32u;
    size_t k = f->enter_index;
    if (k >= s->cwords) {
        size_t cap = s->cwords ? s->cwords * 2u : 64u;
        uint32_t *p;
        while (cap <= k) cap *= 2u;
        p = (uint32_t *)xx_mem_realloc(s->words, cap * sizeof(uint32_t));
        if (!p) return xc_error(e->ctx, "out of memory");
        memset(p + s->cwords, 0, (cap - s->cwords) * sizeof(uint32_t));
        s->words = p;
        s->cwords = cap;
    }
    s->words[k] = (uint32_t)(words > UINT32_MAX ? UINT32_MAX : words);
    if (k + 1u > s->nwords) s->nwords = k + 1u;
    if (f->block == 0 && s->building) {
        /* the new set replaces the old one, which open blocks may use */
        if (!grow((void **)&s->retired, &s->cretired, s->nretired, sizeof(*s->retired))) return xc_error(e->ctx, "out of memory");
        s->retired[s->nretired].infos = s->infos;
        s->retired[s->nretired].n = s->ninfo;
        ++s->nretired;
        s->infos = s->next;
        s->ninfo = s->nnext;
        s->cinfo = s->cnext;
        s->next = NULL;
        s->nnext = 0;
        s->cnext = 0;
        s->building = 0;
    }
    s->held -= f->nab;
    free_frame(f);
    --s->depth;
    return 1;
}

/* lit(V) fixed(W) vbr(W) with an optional @K inside the parentheses. */
static int parse_op(xc_context *ctx, const char *t, xxbyte_llvmbc_abbrev_op *op, unsigned *chunks)
{
    static const struct {
        const char *name;
        uint8_t kind;
    } kinds[] = {{"lit", XXBYTE_LLVMBC_OP_LITERAL}, {"fixed", XXBYTE_LLVMBC_OP_FIXED}, {"vbr", XXBYTE_LLVMBC_OP_VBR},
                 {"array", XXBYTE_LLVMBC_OP_ARRAY}, {"char6", XXBYTE_LLVMBC_OP_CHAR6}, {"blob", XXBYTE_LLVMBC_OP_BLOB}};
    size_t i;
    memset(op, 0, sizeof(*op));
    *chunks = 0;
    for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        size_t n = strlen(kinds[i].name);
        if (strncmp(t, kinds[i].name, n)) continue;
        op->kind = kinds[i].kind;
        if (kinds[i].kind >= XXBYTE_LLVMBC_OP_ARRAY) {
            if (t[n]) break;
            return 1;
        }
        if (t[n] == '(') {
            char inner[64];
            size_t len = strlen(t + n + 1);
            if (len < 2 || len > sizeof(inner) || t[n + len] != ')') break;
            memcpy(inner, t + n + 1, len - 1);
            inner[len - 1] = 0;
            return parse_number(ctx, xc_trim(inner), &op->value, chunks);
        }
        break;
    }
    return xc_error(ctx, "bad abbreviation operand '%s'", t);
}

static int enc_define(lb_entry *e, lb_tokens *tk, xxbyte_llvmbc_abbrev **out)
{
    uint32_t first = 0, i;
    unsigned kc = 0;
    uint64_t from;
    xxbyte_llvmbc_abbrev_op *ops;
    xxbyte_llvmbc_abbrev *a;
    if (tk->n && annotation_chunks(tk->t[0], "count", &kc) != 0) {
        if (annotation_chunks(tk->t[0], "count", &kc) < 0) return xc_error(e->ctx, "bad '%s'", tk->t[0]);
        first = 1;
    }
    if (tk->n == first) return xc_error(e->ctx, "define_abbrev needs at least one operand");
    if (!put_id(e, 2)) return 0;
    from = e->b.n;
    if (!put_vbr(e, tk->n - first, 5, kc, 32, "operand count") || !expect(e, XXBYTE_LLVMBC_FIELD_COUNT, tk->n - first, from)) return 0;
    a = (xxbyte_llvmbc_abbrev *)xx_mem_alloc(sizeof(*a));
    ops = (xxbyte_llvmbc_abbrev_op *)xx_mem_alloc(sizeof(*ops) * (tk->n - first));
    if (!a || !ops) {
        xx_mem_free(a);
        xx_mem_free(ops);
        return xc_error(e->ctx, "out of memory");
    }
    a->op_count = tk->n - first;
    a->ops = ops;
    for (i = first; i < tk->n; ++i) {
        xxbyte_llvmbc_abbrev_op *op = &ops[i - first];
        unsigned k;
        if (!parse_op(e->ctx, tk->t[i], op, &k)) goto fail;
        from = e->b.n;
        if (op->kind == XXBYTE_LLVMBC_OP_LITERAL) {
            bits_put(&e->b, 1, 1);
            if (!put_vbr(e, op->value, 8, k, 64, "literal")) goto fail;
        } else {
            bits_put(&e->b, 0, 1);
            bits_put(&e->b, op->kind, 3);
            if (op->kind == XXBYTE_LLVMBC_OP_FIXED || op->kind == XXBYTE_LLVMBC_OP_VBR) {
                if (op->value > XXBYTE_LLVMBC_MAX_WIDTH) {
                    xc_error(e->ctx, "fixed / vbr widths are at most 32");
                    goto fail;
                }
                if (!put_vbr(e, op->value, 5, k, 64, "width")) goto fail;
            }
        }
        if (!expect(e, XXBYTE_LLVMBC_FIELD_ABBREV_OP, op->value, from)) goto fail;
    }
    *out = a;
    return 1;
fail:
    free_abbrev(a);
    return 0;
}

static int apply_define(lb_entry *e, xxbyte_llvmbc_abbrev *a)
{
    lb_state *s = e->s;
    lb_frame *f = top(s);
    if (f->block == 0) {
        lb_info *info;
        if (f->target < 0) {
            free_abbrev(a);
            return xc_error(e->ctx, "define_abbrev in BLOCKINFO needs a SETBID record first");
        }
        info = get_info(s, (uint32_t)f->target);
        if (!info || !grow((void **)&info->ab, &info->cab, info->nab, sizeof(*info->ab))) {
            free_abbrev(a);
            return xc_error(e->ctx, "out of memory");
        }
        info->ab[info->nab++] = a;
        return 1;
    }
    if (s->held >= LB_HELD_ABBREV_LIMIT) {
        free_abbrev(a);
        return xc_error(e->ctx, "too many abbreviations in open blocks");
    }
    if (!grow((void **)&f->ab, &f->cab, f->nab, sizeof(*f->ab))) {
        free_abbrev(a);
        return xc_error(e->ctx, "out of memory");
    }
    f->ab[f->nab++] = a;
    ++s->held;
    return 1;
}

static int enc_unabbrev(lb_entry *e, lb_tokens *tk)
{
    lb_frame *f = top(e->s);
    uint64_t code, from;
    unsigned kcode, kcount = 0;
    uint32_t i = 1, n;
    if (tk->n < 1) return xc_error(e->ctx, "record CODE[, VALUE...]");
    if (!parse_name(e->ctx, e->s, 0, f->block, tk->t[0], &code, &kcode)) return 0;
    if (i < tk->n) {
        int r = annotation_chunks(tk->t[i], "count", &kcount);
        if (r < 0) return xc_error(e->ctx, "bad '%s'", tk->t[i]);
        if (r) ++i;
    }
    n = tk->n - i;
    if (!put_id(e, 3)) return 0;
    from = e->b.n;
    if (!put_vbr(e, code, 6, kcode, 32, "record code") || !expect(e, XXBYTE_LLVMBC_FIELD_CODE, code, from)) return 0;
    from = e->b.n;
    if (!put_vbr(e, n, 6, kcount, 32, "operand count") || !expect(e, XXBYTE_LLVMBC_FIELD_COUNT, n, from)) return 0;
    for (; i < tk->n; ++i) {
        uint64_t v;
        unsigned k;
        if (!parse_number(e->ctx, tk->t[i], &v, &k)) return 0;
        from = e->b.n;
        if (!put_vbr(e, v, 6, k, 64, "value") || !expect(e, XXBYTE_LLVMBC_FIELD_VALUE, v, from)) return 0;
    }
    return 1;
}

static int enc_abbrev(lb_entry *e, const char *name, lb_tokens *tk)
{
    lb_frame *f = top(e->s);
    const xxbyte_llvmbc_abbrev *a;
    char *end;
    unsigned long id;
    uint32_t i, ti = 0;
    errno = 0;
    id = strtoul(name + 7, &end, 10);
    if (errno || *end || !isdigit((unsigned char)name[7]) || id < 4) return xc_error(e->ctx, "bad abbreviation id in '%s'", name);
    if (id - 4u >= f->nab) return xc_error(e->ctx, "abbreviation %lu is not defined in this block", id);
    a = f->ab[id - 4u];
    for (i = 0; i < a->op_count; ++i) {
        const xxbyte_llvmbc_abbrev_op *op = &a->ops[i];
        if ((op->kind == XXBYTE_LLVMBC_OP_ARRAY || op->kind == XXBYTE_LLVMBC_OP_BLOB) && i == 0)
            return xc_error(e->ctx, "abbreviation %lu starts with an array or a blob", id);
        if (op->kind == XXBYTE_LLVMBC_OP_ARRAY) {
            const xxbyte_llvmbc_abbrev_op *el = i + 1u < a->op_count ? &a->ops[i + 1u] : NULL;
            if (i + 2u != a->op_count) return xc_error(e->ctx, "abbreviation %lu: the array is not second to last", id);
            if (is_literal_op(el) || el->kind == XXBYTE_LLVMBC_OP_ARRAY || el->kind == XXBYTE_LLVMBC_OP_BLOB)
                return xc_error(e->ctx, "abbreviation %lu: bad array element", id);
        }
    }
    if (!put_id(e, id)) return 0;
    for (i = 0; i < a->op_count; ++i) {
        const xxbyte_llvmbc_abbrev_op *op = &a->ops[i];
        uint64_t v, from;
        unsigned k;
        if (op->kind == XXBYTE_LLVMBC_OP_ARRAY) {
            const xxbyte_llvmbc_abbrev_op *el = &a->ops[i + 1u];
            unsigned kl = 0;
            uint64_t count;
            if (ti < tk->n) {
                int r = annotation_chunks(tk->t[ti], "alen", &kl);
                if (r < 0) return xc_error(e->ctx, "bad '%s'", tk->t[ti]);
                if (r) ++ti;
            }
            if (el->kind == XXBYTE_LLVMBC_OP_CHAR6) {
                lb_bits str = {0};
                uint64_t j;
                if (ti + 1u != tk->n) {
                    return xc_error(e->ctx, "a char6 array is one \"string\" at the end");
                }
                if (!parse_string(e->ctx, tk->t[ti++], &str)) {
                    xx_mem_free(str.p);
                    return 0;
                }
                count = str.n / 8u;
                from = e->b.n;
                if (!put_vbr(e, count, 6, kl, 32, "array length") || !expect(e, XXBYTE_LLVMBC_FIELD_ARRAY_LENGTH, count, from)) {
                    xx_mem_free(str.p);
                    return 0;
                }
                for (j = 0; j < count; ++j)
                    if (!put_scalar(e, el, str.p[j], 0, XXBYTE_LLVMBC_FIELD_VALUE)) {
                        xx_mem_free(str.p);
                        return 0;
                    }
                xx_mem_free(str.p);
            } else {
                count = tk->n - ti;
                from = e->b.n;
                if (!put_vbr(e, count, 6, kl, 32, "array length") || !expect(e, XXBYTE_LLVMBC_FIELD_ARRAY_LENGTH, count, from)) return 0;
                for (; ti < tk->n; ++ti)
                    if (!parse_number(e->ctx, tk->t[ti], &v, &k) || !put_scalar(e, el, v, k, XXBYTE_LLVMBC_FIELD_VALUE)) return 0;
            }
            break;
        }
        if (op->kind == XXBYTE_LLVMBC_OP_BLOB) {
            unsigned kl = 0;
            uint64_t bpad = 0, apad = 0, pad_bits;
            lb_bits str = {0};
            int ok;
            if (ti < tk->n) {
                int r = annotation_chunks(tk->t[ti], "blen", &kl);
                if (r < 0) return xc_error(e->ctx, "bad '%s'", tk->t[ti]);
                if (r) ++ti;
            }
            if (ti < tk->n) {
                int r = annotation_value(tk->t[ti], "bpad", &bpad);
                if (r < 0) return xc_error(e->ctx, "bad '%s'", tk->t[ti]);
                if (r) ++ti;
            }
            if (ti >= tk->n) return xc_error(e->ctx, "the blob \"bytes\" are missing");
            if (!parse_string(e->ctx, tk->t[ti++], &str)) {
                xx_mem_free(str.p);
                return 0;
            }
            if (ti < tk->n) {
                int r = annotation_value(tk->t[ti], "apad", &apad);
                if (r < 0) {
                    xx_mem_free(str.p);
                    return xc_error(e->ctx, "bad '%s'", tk->t[ti]);
                }
                if (r) ++ti;
            }
            from = e->b.n;
            ok = put_vbr(e, str.n / 8u, 6, kl, 32, "blob length") && expect(e, XXBYTE_LLVMBC_FIELD_BLOB_LENGTH, str.n / 8u, from);
            from = e->b.n;
            ok = ok && put_pad(e, bpad, &pad_bits) && expect(e, XXBYTE_LLVMBC_FIELD_PAD, bpad, from);
            if (ok) {
                uint64_t j;
                from = e->b.n;
                for (j = 0; j < str.n / 8u; ++j) bits_put(&e->b, str.p[j], 8);
                ok = expect(e, XXBYTE_LLVMBC_FIELD_BLOB, str.n / 8u, from);
            }
            from = e->b.n;
            ok = ok && put_pad(e, apad, &pad_bits) && expect(e, XXBYTE_LLVMBC_FIELD_PAD, apad, from);
            xx_mem_free(str.p);
            if (!ok) return 0;
            continue;
        }
        if (ti >= tk->n) return xc_error(e->ctx, "abbreviation %lu needs more values", id);
        if (i == 0) {
            if (!parse_name(e->ctx, e->s, 0, f->block, tk->t[ti++], &v, &k)) return 0;
            if (!put_scalar(e, op, v, k, XXBYTE_LLVMBC_FIELD_CODE)) return 0;
        } else if (!parse_number(e->ctx, tk->t[ti++], &v, &k) || !put_scalar(e, op, v, k, XXBYTE_LLVMBC_FIELD_VALUE)) {
            return 0;
        }
    }
    if (ti != tk->n) return xc_error(e->ctx, "abbreviation %lu: too many values", id);
    return 1;
}

static char *values_text(const lb_entry *e, uint32_t skip)
{
    uint32_t i, n = 0;
    char *t;
    for (i = 0; i < e->nex; ++i)
        if (e->ex[i].role == XXBYTE_LLVMBC_FIELD_VALUE) ++n;
    t = (char *)xx_mem_alloc((size_t)n + 1u);
    if (!t) return NULL;
    n = 0;
    for (i = 0; i < e->nex; ++i)
        if (e->ex[i].role == XXBYTE_LLVMBC_FIELD_VALUE) {
            if (skip) {
                --skip;
                continue;
            }
            t[n++] = (char)(unsigned char)e->ex[i].value;
        }
    t[n] = 0;
    return t;
}

/* BLOCKINFO records (SETBID, BLOCKNAME, SETRECORDNAME), as LLVM applies them. */
static int apply_record(lb_entry *e)
{
    lb_state *s = e->s;
    lb_frame *f = top(s);
    uint64_t code = 0, first = 0;
    uint32_t i, count = 0;
    if (f->block != 0) return 1;
    for (i = 0; i < e->nex; ++i) {
        if (e->ex[i].role == XXBYTE_LLVMBC_FIELD_CODE) code = e->ex[i].value;
        if (e->ex[i].role == XXBYTE_LLVMBC_FIELD_VALUE && count++ == 0) first = e->ex[i].value;
    }
    if (code == 1) {
        if (count < 1) return xc_error(e->ctx, "SETBID needs a block id");
        f->target = (int64_t)(uint32_t)first;
    } else if (code == 2 || code == 3) {
        lb_info *info;
        char *name;
        if (f->target < 0) return xc_error(e->ctx, "BLOCKINFO names need a SETBID record first");
        if (code == 3 && count < 1) return xc_error(e->ctx, "SETRECORDNAME needs a record code");
        info = get_info(s, (uint32_t)f->target);
        if (!info) return xc_error(e->ctx, "out of memory");
        name = values_text(e, code == 3 ? 1u : 0u);
        if (!name) return xc_error(e->ctx, "out of memory");
        if (code == 2) {
            xx_mem_free(info->name);
            info->name = name;
        } else {
            if (!grow((void **)&info->rn, &info->crn, info->nrn, sizeof(*info->rn))) {
                xx_mem_free(name);
                return xc_error(e->ctx, "out of memory");
            }
            info->rn[info->nrn].code = (uint32_t)first;
            info->rn[info->nrn].name = name;
            ++info->nrn;
        }
    }
    return 1;
}

/* The entry decoded again by xxbyte with the same state: same length, same
 * kind, same fields. */
static int verify(lb_entry *e, uint32_t id)
{
    lb_frame *f = top(e->s);
    xxbyte_llvmbc_state st;
    xxbyte_instruction insn;
    xxbyte_status status;
    uint64_t bits = e->b.n - e->start;
    st.abbrev_width = f->width;
    st.block_id = f->block;
    st.abbrev_count = f->nab;
    st.abbrevs = f->ab;
    status = xxbyte_decode_ex(XXBYTE_FAMILY_LLVMBC, e->ctx->mode, &st, e->b.p, (size_t)((e->b.n + 7u) / 8u), e->stream, &insn);
    if (status != XXBYTE_STATUS_OK) return xc_error(e->ctx, "internal: the entry does not decode (%s)", xxbyte_status_string(status));
    if (insn.id != id || xxbyte_llvmbc_entry_bits(&insn) != bits)
        return xc_error(e->ctx, "internal: the entry decodes as %u bits of kind %u", (unsigned)xxbyte_llvmbc_entry_bits(&insn), (unsigned)insn.id);
    if (id == XXBYTE_LLVMBC_ID_ENTER_SUBBLOCK) {
        if ((uint64_t)insn.operands[1].value != e->block || (uint64_t)insn.operands[2].value != e->width || (uint64_t)insn.operands[3].value != e->words ||
            (uint64_t)insn.operands[4].value != e->pad)
            return xc_error(e->ctx, "internal: enter_subblock decodes differently");
    } else if (id == XXBYTE_LLVMBC_ID_END_BLOCK) {
        if ((uint64_t)insn.operands[1].value != e->pad) return xc_error(e->ctx, "internal: end_block decodes differently");
    } else {
        size_t total = 0, i;
        xxbyte_llvmbc_field *fields;
        if (xxbyte_llvmbc_fields(&insn, 0, NULL, 0, &total) != XXBYTE_STATUS_OK || total != e->nex)
            return xc_error(e->ctx, "internal: the entry decodes with %u fields, %u written", (unsigned)total, (unsigned)e->nex);
        fields = (xxbyte_llvmbc_field *)xx_mem_alloc(sizeof(*fields) * (total ? total : 1u));
        if (!fields) return xc_error(e->ctx, "out of memory");
        if (xxbyte_llvmbc_fields(&insn, 0, fields, total, &total) != XXBYTE_STATUS_OK) {
            xx_mem_free(fields);
            return xc_error(e->ctx, "internal: fields");
        }
        for (i = 0; i < total; ++i) {
            const lb_expect *x = &e->ex[i];
            uint64_t fb = fields[i].bits;
            if (fields[i].role == XXBYTE_LLVMBC_FIELD_BLOB) fb = fields[i].value * 8u;
            if (fields[i].role != x->role || fields[i].value != x->value || fb != x->bits) {
                xx_mem_free(fields);
                return xc_error(e->ctx, "internal: field %u decodes as role %u value %llu (%llu bits), written role %u value %llu (%llu bits)", (unsigned)i,
                                (unsigned)fields[i].role, (unsigned long long)fields[i].value, (unsigned long long)fb, (unsigned)x->role,
                                (unsigned long long)x->value, (unsigned long long)x->bits);
            }
        }
        xx_mem_free(fields);
    }
    return 1;
}

static int is_word(const char *name, const char *word) { return xc_equal(name, word); }

static int xc_equal_prefix(const char *name, const char *prefix)
{
    for (; *prefix; ++name, ++prefix)
        if (tolower((unsigned char)*name) != *prefix) return 0;
    return 1;
}

int xc_llvmbc_processor_valid(xc_context *ctx)
{
    uint32_t mode = ctx->processor & 0xFFFu;
    if (ctx->mode != mode || ctx->revision || ctx->variant || ctx->big_endian) return xc_error(ctx, "invalid LLVM bitstream mode/options");
    return xxbyte_check_mode(XXBYTE_FAMILY_LLVMBC, mode) == XXBYTE_STATUS_OK ? 1 : xc_error(ctx, "invalid LLVM bitstream mode (1 ir, 2 generic)");
}

int xc_encode_llvmbc(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    lb_state *s = get_state(ctx);
    lb_entry e;
    lb_tokens tk = {0};
    xxbyte_llvmbc_abbrev *defined = NULL;
    uint32_t id = 0;
    int ok = 0, auto_words = 0;
    uint64_t whole;

    *bytes = NULL;
    *size = 0;
    if (!s) return xc_error(ctx, "out of memory");
    if (s->npending && ctx->pc != s->pending_pc) return xc_error(ctx, "data was written inside a partial LLVM bitstream byte");
    memset(&e, 0, sizeof(e));
    e.ctx = ctx;
    e.s = s;
    bits_put(&e.b, s->pending, s->npending);
    if (!bits_room(&e.b, 64)) {
        xc_error(ctx, "out of memory");
        goto done;
    }
    e.start = e.b.n;
    e.stream = (ctx->pc * 8u + s->npending) - s->base;

    if (is_word(name, "magic")) {
        if (s->npending) {
            xc_error(ctx, "magic must start on a byte boundary");
            goto done;
        }
        if (!split(ctx, text, &tk)) goto done;
        if (tk.n != 1) {
            xc_error(ctx, "magic \"BYTES\"");
            goto done;
        }
        clear_stream(s);
        s->base = ctx->pc * 8u;
        if (!parse_string(ctx, tk.t[0], &e.b)) goto done;
        ok = 1;
        goto emit;
    }
    if (is_word(name, "wrapper")) {
        uint64_t v[4];
        unsigned k, i;
        if (!split(ctx, text, &tk)) goto done;
        if (tk.n != 4) {
            xc_error(ctx, "wrapper VERSION, OFFSET, SIZE, CPUTYPE");
            goto done;
        }
        bits_put(&e.b, 0x0B17C0DEu, 32);
        for (i = 0; i < 4; ++i) {
            if (!parse_number(ctx, tk.t[i], &v[i], &k)) goto done;
            if (k || v[i] > UINT32_MAX) {
                xc_error(ctx, "wrapper fields are 32-bit numbers");
                goto done;
            }
            bits_put(&e.b, v[i], 32);
        }
        ok = 1;
        goto emit;
    }
    if (is_word(name, "raw_bits")) {
        uint64_t n, v;
        unsigned k1, k2;
        if (!split(ctx, text, &tk)) goto done;
        if (tk.n != 2) {
            xc_error(ctx, "raw_bits N, VALUE");
            goto done;
        }
        if (!parse_number(ctx, tk.t[0], &n, &k1) || !parse_number(ctx, tk.t[1], &v, &k2)) goto done;
        if (k1 || k2 || n < 1 || n > 64 || (n < 64 && (v >> n) != 0)) {
            xc_error(ctx, "raw_bits N (1..64), VALUE (< 2^N)");
            goto done;
        }
        bits_put(&e.b, v, (unsigned)n);
        ok = 1;
        goto emit;
    }
    if (is_word(name, "raw_bytes")) {
        uint32_t i;
        if (!split(ctx, text, &tk)) goto done;
        if (!tk.n) {
            xc_error(ctx, "raw_bytes \"BYTES\"[, ...]");
            goto done;
        }
        for (i = 0; i < tk.n; ++i)
            if (!parse_string(ctx, tk.t[i], &e.b)) goto done;
        ok = 1;
        goto emit;
    }

    /* bitstream entries */
    if (is_word(name, "enter_subblock")) {
        id = XXBYTE_LLVMBC_ID_ENTER_SUBBLOCK;
        if (!split(ctx, text, &tk) || !enc_enter(&e, &tk)) goto done;
        auto_words = e.auto_words;
    } else if (is_word(name, "end_block")) {
        id = XXBYTE_LLVMBC_ID_END_BLOCK;
        if (!enc_end(&e, text)) goto done;
    } else {
        if (s->depth == 0) {
            xc_error(ctx, "only enter_subblock is allowed at the top level of a bitstream");
            goto done;
        }
        if (is_word(name, "define_abbrev")) {
            id = XXBYTE_LLVMBC_ID_DEFINE_ABBREV;
            if (!split(ctx, text, &tk) || !enc_define(&e, &tk, &defined)) goto done;
        } else if (is_word(name, "record")) {
            id = XXBYTE_LLVMBC_ID_UNABBREV_RECORD;
            if (!split(ctx, text, &tk) || !enc_unabbrev(&e, &tk)) goto done;
        } else if (strlen(name) > 7 && tolower((unsigned char)name[0]) == 'r' && xc_equal_prefix(name, "record.")) {
            id = XXBYTE_LLVMBC_ID_ABBREV_RECORD;
            if (!split(ctx, text, &tk) || !enc_abbrev(&e, name, &tk)) goto done;
        } else {
            xc_error(ctx, "unknown LLVM bitstream statement '%s'", name);
            goto done;
        }
    }
    if (e.b.oom) {
        xc_error(ctx, "out of memory");
        goto done;
    }
    if (!verify(&e, id)) goto done;
    switch (id) {
        case XXBYTE_LLVMBC_ID_ENTER_SUBBLOCK: ok = apply_enter(&e, auto_words); break;
        case XXBYTE_LLVMBC_ID_END_BLOCK: ok = apply_end(&e); break;
        case XXBYTE_LLVMBC_ID_DEFINE_ABBREV:
            ok = apply_define(&e, defined);
            defined = NULL;
            break;
        default: ok = apply_record(&e); break;
    }
    if (!ok) goto done;

emit:
    if (e.b.oom) {
        ok = 0;
        xc_error(ctx, "out of memory");
        goto done;
    }
    whole = e.b.n / 8u;
    s->npending = (unsigned)(e.b.n & 7u);
    s->pending = s->npending ? (uint8_t)(e.b.p[whole] & ((1u << s->npending) - 1u)) : 0u;
    s->pending_pc = ctx->pc + whole;
    *bytes = e.b.p;
    *size = (size_t)whole;
    e.b.p = NULL;
done:
    free_abbrev(defined);
    xx_mem_free(e.b.p);
    xx_mem_free(e.ex);
    xx_mem_free(tk.t);
    return ok;
}

#else
int xc_llvmbc_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "LLVM bitstream support is disabled");
}

int xc_encode_llvmbc(xc_context *ctx, const char *name, char *text, uint8_t **bytes, size_t *size)
{
    (void)name;
    (void)text;
    (void)bytes;
    (void)size;
    return xc_error(ctx, "LLVM bitstream support is disabled");
}

void xc_llvmbc_reset(xc_context *ctx)
{
    (void)ctx;
}

int xc_llvmbc_finish(xc_context *ctx)
{
    (void)ctx;
    return 1;
}

void xc_llvmbc_release(xc_context *ctx)
{
    (void)ctx;
}
#endif
