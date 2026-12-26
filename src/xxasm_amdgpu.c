/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* AMDGPU (GCN, CDNA, RDNA) encoder.
 *
 * No catalog of its own: the encoder takes cdisasm's AMDGPU form table and
 * runs each candidate form's print template backwards. For every template
 * item it searches the field values whose text (cdisasm_amdgpu_item_text())
 * is the next piece of the input; modifiers are found first, anywhere among
 * the trailing tokens, because register widths depend on them (dmask, tfe,
 * d16, glc, lds). A source operand that no register or inline constant
 * matches becomes the 32-bit literal. The result is accepted only when
 * cdisasm decodes it again, on the selected processor, to exactly the input
 * text (decode-verified).
 *
 * Syntax is what llvm-objdump-21 prints (one form per text): "v_add_f32_e32
 * v1, v2, v3", "s_load_dwordx2 s[0:1], s[4:5], 0x0", "s_waitcnt vmcnt(0)
 * lgkmcnt(0)", "buffer_load_dword v1, off, s[8:11], 0 offset:16 glc".
 * Spacing is normalised (", " between operands, single spaces); branch
 * operands are the signed word offset LLVM prints (no symbols). */
#include "xxasm_internal.h"
#include "xxasm_float.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XXASM_ENABLE_AMDGPU
#include <cdisasm/cdisasm_common.h>
#endif

/* The encoder prints candidate encodings with the cdisasm format layer. */
#if XXASM_ENABLE_AMDGPU && CDISASM_CONFIG_USE_ARCH_AMDGPU && CDISASM_CONFIG_USE_DISASM_FORMAT

#include <cdisasm/cdisasm_amdgpu.h>

#define XG_TEXT 512
#define XG_BRUTE_BITS 16u

typedef struct xg_state {
    cdisasm_amdgpu_instruction in;
    uint32_t ndw;
    int literal;
    const char *input; /* normalised "mnemonic operands" */
    const char *notes; /* the input's LLVM notes (xg_notes), "" when it has none */
    size_t pos;
} xg_state;

/* Drop LLVM's annotation comments (C block comments such as "DP ALU dpp only supports
 * row_newbcast" or "Invalid immediate") with the spaces before them, in place. LLVM's spacing around
 * them varies, and they carry nothing the encoding needs. */
static void xg_uncomment(char *s)
{
    char *w = s, *r = s;
    while (*r) {
        if (r[0] == '/' && r[1] == '*') {
            char *e = strstr(r + 2, "*/");
            if (!e) break;
            while (w > s && w[-1] == ' ') --w;
            r = e + 2;
            if (*r && *r != ' ' && *r != ',' && w > s) *w++ = ' ';
            continue;
        }
        if (*r == ' ' && w > s && w[-1] == ' ') {
            ++r;
            continue;
        }
        *w++ = *r++;
    }
    *w = 0;
}

/* The bodies of the C block comments in s, trimmed, each followed by '\n'. */
static void xg_notes(const char *s, char *out, size_t capacity)
{
    size_t n = 0;
    out[0] = 0;
    while (s && (s = strstr(s, "/*")) != NULL) {
        const char *e = strstr(s + 2, "*/"), *b = s + 2;
        if (!e) break;
        while (b < e && *b == ' ') ++b;
        while (e > b && e[-1] == ' ') --e;
        if (n + (size_t)(e - b) + 2u > capacity) break;
        memcpy(out + n, b, (size_t)(e - b));
        n += (size_t)(e - b);
        out[n++] = '\n';
        out[n] = 0;
        s = strstr(s + 2, "*/") + 2;
    }
}

/* Every note of text is one of the input's notes (only checked when the input has notes). */
static int xg_notes_ok(const char *notes, const char *text)
{
    char got[XG_TEXT], *g = got, *e;
    if (!notes || !notes[0]) return 1;
    xg_notes(text, got, sizeof(got));
    while ((e = strchr(g, '\n')) != NULL) {
        const char *f = notes;
        size_t len = (size_t)(e - g) + 1u;
        int found = 0;
        for (; *f; f = strchr(f, '\n') + 1)
            if (!strncmp(f, g, len)) found = 1;
        if (!found) return 0;
        g = e + 1;
    }
    return 1;
}

/* Lower-case mnemonic; operands with single spaces and ", " between operands
 * (commas inside (), [] and quotes kept as written, spaces trimmed there). */
static int xg_normalise(const char *mnemonic, const char *operands, char *out, size_t capacity)
{
    size_t n = 0, i;
    int depth = 0, quote = 0, space = 0;
    for (i = 0; mnemonic[i]; ++i) {
        if (n + 1 >= capacity) return 0;
        out[n++] = (char)tolower((unsigned char)mnemonic[i]);
    }
    while (operands && isspace((unsigned char)*operands)) ++operands;
    if (operands && *operands) {
        if (n + 1 >= capacity) return 0;
        out[n++] = ' ';
        for (i = 0; operands[i]; ++i) {
            char c = operands[i];
            if (quote) {
                if (n + 1 >= capacity) return 0;
                out[n++] = c;
                if (c == '"') quote = 0;
                continue;
            }
            if (isspace((unsigned char)c)) {
                space = 1;
                continue;
            }
            if (c == ',') {
                size_t k = i + 1;
                if (n + 2 >= capacity) return 0;
                out[n++] = ',';
                while (isspace((unsigned char)operands[k])) ++k;
                /* ", " between operands; inside (...) keep the space when typed (hwreg(X, 0, 32)) */
                if (!depth || k != i + 1) out[n++] = ' ';
                i = k - 1;
                space = 0;
                continue;
            }
            if (space && n && out[n - 1] != ' ' && out[n - 1] != '(' && out[n - 1] != '[' && c != ')' && c != ']') {
                if (n + 1 >= capacity) return 0;
                out[n++] = ' ';
            }
            space = 0;
            if (c == '(' || c == '[') ++depth;
            else if ((c == ')' || c == ']') && depth) --depth;
            else if (c == '"') quote = 1;
            if (n + 1 >= capacity) return 0;
            out[n++] = c;
        }
    }
    while (n && out[n - 1] == ' ') --n;
    out[n] = 0;
    xg_uncomment(out);
    n = strlen(out);
    while (n && out[n - 1] == ' ') out[--n] = 0;
    return 1;
}

static int xg_boundary(char c)
{
    return c == 0 || c == ' ' || c == ',';
}

/* The text t matches the input at pos, ending at a token boundary. */
static size_t xg_match(const xg_state *st, const char *t)
{
    size_t n = strlen(t);
    if (!n) return 0;
    if (strncmp(st->input + st->pos, t, n)) return (size_t)-1;
    if (!xg_boundary(st->input[st->pos + n]) && !xg_boundary(t[n - 1]) && t[n - 1] != ' ') return (size_t)-1;
    return n;
}

static size_t xg_item(const xg_state *st, const uint16_t *item, char *text, size_t capacity)
{
    size_t n = cdisasm_amdgpu_item_text(&st->in, item, text, capacity);
    if (n && strstr(text, "/*")) {
        /* a note the input does not carry rules the value out: no match */
        if (!xg_notes_ok(st->notes, text)) {
            if (capacity > 1u) text[0] = '\x01', text[1] = 0;
            return capacity > 1u ? 1u : 0u;
        }
        xg_uncomment(text);
        n = strlen(text);
        if (n == 1 && text[0] == ' ') text[0] = 0, n = 0;
    }
    return n;
}

static void xg_set(xg_state *st, uint32_t field, uint32_t value)
{
    cdisasm_amdgpu_field_set(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, field, value);
}

/* The token at pos names AGPRs ("a5", "a[0:3]", also after "-" or "|"). */
static int xg_agpr_token(const xg_state *st)
{
    const char *s = st->input + st->pos;
    while (*s == '-' || *s == '|') ++s;
    return s[0] == 'a' && (isdigit((unsigned char)s[1]) || s[1] == '[');
}

/* Select VGPRs or AGPRs for an operand item from the register the input names:
 * the class's acc bit (T_OPND), or the CDNA memory acc bit (special data operands). */
static void xg_acc(xg_state *st, const uint16_t *t)
{
    const char *s = st->input + st->pos;
    uint32_t field = 0, bit = 0, is_a = (uint32_t)xg_agpr_token(st);
    while (*s == '-' || *s == '|') ++s;
    if (!is_a && !(s[0] == 'v' && (isdigit((unsigned char)s[1]) || s[1] == '['))) return; /* not a vector register */
    if (*t == CDISASM_AMDGPU_T_OPND && cdisasm_amdgpu_class_acc(t[2], &field, &bit) == 1) {
        uint32_t v = cdisasm_amdgpu_field_get(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, field);
        xg_set(st, field, (v & ~(1u << bit)) | (is_a << bit));
        return;
    }
    if (*t == CDISASM_AMDGPU_T_SPECIAL) {
        uint32_t b = cdisasm_amdgpu_memory_acc_bit(st->in.cpu, st->in.encoding);
        if (b && is_a) st->in.dword[(b - 1u) / 32u] |= 1u << ((b - 1u) % 32u);
    }
}

/* Literal candidates for the token at pos: integers, hexadecimal and floats
 * (as f32, f16 and the high half of an f64). */
static uint32_t xg_literals(const char *s, uint32_t *out)
{
    char tok[64];
    size_t n = 0;
    uint32_t k = 0;
    char *end;
    while (*s == '-' && s[1] == '|') ++s;
    if (!strncmp(s, "neg(", 4)) s += 4;
    if (*s == '|') ++s;
    while (s[n] && s[n] != ',' && s[n] != ' ' && s[n] != ')' && s[n] != '|' && s[n] != '/' && n + 1 < sizeof(tok)) tok[n] = s[n], ++n;
    tok[n] = 0;
    if (!n) return 0;
    if (tok[0] == '0' && (tok[1] == 'x' || tok[1] == 'X')) {
        unsigned long long v = strtoull(tok, &end, 16);
        if (!*end) out[k++] = (uint32_t)v;
        /* 16-bit operands print a literal with high bits set as its low half in hex ("0x0" is not the inline 0) */
        if (!*end && v < 0x10000u) out[k++] = (uint32_t)v | 0x10000u;
        return k;
    }
    {
        long long v = strtoll(tok, &end, 10);
        if (!*end) {
            out[k++] = (uint32_t)v;
            return k;
        }
    }
    {
        double d = xc_strtod_c(tok, &end);
        float f = (float)d;
        uint32_t u;
        uint64_t q;
        if (*end) return 0;
        memcpy(&u, &f, 4);
        out[k++] = u;
        memcpy(&q, &d, 8);
        out[k++] = (uint32_t)(q >> 32);
        {
            /* f16: round to nearest from the f32 bits (exact for the values LLVM prints) */
            uint32_t sign = (u >> 16) & 0x8000u, e = (u >> 23) & 0xFFu, m = u & 0x7FFFFFu;
            uint32_t h;
            if (e == 0) h = sign;
            else if (e == 0xFF) h = sign | 0x7C00u | (m ? 0x200u : 0u);
            else if (e < 113) h = sign;
            else if (e > 142) h = sign | 0x7C00u;
            else h = sign | ((e - 112u) << 10) | (m >> 13);
            out[k++] = h;
        }
        return k;
    }
}

/* Modifiers first: every T_MOD whose non-empty text is one of the trailing tokens. */
static void xg_premods(xg_state *st, const uint16_t *t)
{
    char text[200], key[210];
    for (; *t != CDISASM_AMDGPU_T_END; t += cdisasm_amdgpu_item_size(t)) {
        uint32_t w, v, best = 0, bestlen = 0, sample;
        if (*t == CDISASM_AMDGPU_T_ZERO) xg_set(st, t[1], 0);
        if (*t != CDISASM_AMDGPU_T_MOD) continue;
        w = cdisasm_amdgpu_field_width(t[1]);
        if (cdisasm_amdgpu_map_info(t[2], NULL, NULL, NULL, NULL, NULL) == 2) {
            const char *prefix = "";
            uint32_t bits = 0;
            int sgn = 0, hex = 0, omit = 0;
            const char *p;
            cdisasm_amdgpu_map_info(t[2], &prefix, &bits, &sgn, &hex, &omit);
            snprintf(key, sizeof(key), " %s", prefix);
            p = strstr(st->input, key);
            if (p && *prefix) {
                long long val = strtoll(p + strlen(key), NULL, 0);
                xg_set(st, t[1], (uint32_t)val & (bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u)));
            } else {
                xg_set(st, t[1], 0);
            }
            continue;
        }
        if (w > 12) continue;
        sample = cdisasm_amdgpu_field_get(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, t[1]);
        for (v = 0; v < (1u << w); ++v) {
            size_t n;
            const char *p;
            xg_set(st, t[1], v);
            n = xg_item(st, t, text, sizeof(text));
            if (!n) continue;
            /* " glc", " offset:16"; a value such as "off" after ", " */
            snprintf(key, sizeof(key), "%s%s", text[0] == ' ' ? "" : ", ", text);
            n = strlen(key);
            p = strstr(st->input, key);
            while (p && !xg_boundary(p[n])) p = strstr(p + 1, key);
            if (p && n > bestlen) best = v, bestlen = (uint32_t)n;
        }
        if (bestlen) xg_set(st, t[1], best);
        else {
            /* the value that prints nothing (the sample's first), else the sample's */
            xg_set(st, t[1], sample);
            if (!xg_item(st, t, text, sizeof(text))) continue;
            for (v = 0; v < (1u << w); ++v) {
                xg_set(st, t[1], v);
                if (!xg_item(st, t, text, sizeof(text))) break;
            }
            if (v == (1u << w)) xg_set(st, t[1], sample);
        }
    }
}

static int xg_opnd(xg_state *st, const uint16_t *t)
{
    char text[200];
    cdisasm_amdgpu_srcmod_info sm;
    uint32_t w = cdisasm_amdgpu_field_width(t[1]), v, m, mods, lits[4], nl, k;
    int has_sm = cdisasm_amdgpu_srcmod(t[3], &sm);
    if (w > XG_BRUTE_BITS) return 0;
    mods = has_sm ? 8u : 1u;
    for (m = 0; m < mods; ++m) {
        if (has_sm) {
            if (((m & 1u) && !sm.neg_field) || ((m & 2u) && !sm.abs_field) || ((m & 4u) && !sm.sext_field)) continue;
            if (sm.neg_field) xg_set(st, sm.neg_field, (cdisasm_amdgpu_field_get(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, sm.neg_field) & ~(1u << sm.neg_bit)) | ((m & 1u) << sm.neg_bit));
            if (sm.abs_field) xg_set(st, sm.abs_field, (cdisasm_amdgpu_field_get(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, sm.abs_field) & ~(1u << sm.abs_bit)) | (((m >> 1) & 1u) << sm.abs_bit));
            if (sm.sext_field)
                xg_set(st, sm.sext_field, (cdisasm_amdgpu_field_get(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, sm.sext_field) & ~(1u << sm.sext_bit)) | (((m >> 2) & 1u) << sm.sext_bit));
        }
        for (v = 0; v < (1u << w); ++v) {
            size_t n;
            if (v == 255 && cdisasm_amdgpu_class_takes_literal(t[2])) continue;
            xg_set(st, t[1], v);
            n = xg_item(st, t, text, sizeof(text));
            if (n && xg_match(st, text) == n) {
                st->pos += n;
                return 1;
            }
        }
        if (!cdisasm_amdgpu_class_takes_literal(t[2]) || (1u << w) <= 255u) continue;
        nl = xg_literals(st->input + st->pos, lits);
        for (k = 0; k < nl; ++k) {
            size_t n;
            xg_set(st, t[1], 255);
            st->in.literal = lits[k];
            n = xg_item(st, t, text, sizeof(text));
            if (n && xg_match(st, text) == n) {
                st->pos += n;
                st->literal = 1;
                return 1;
            }
        }
    }
    return 0;
}

static int xg_brute(xg_state *st, const uint16_t *t, uint32_t field)
{
    char text[200];
    uint32_t w = cdisasm_amdgpu_field_width(field), v, cur;
    size_t n;
    if (!field) {
        n = xg_item(st, t, text, sizeof(text));
        if (!n) return 1;
        if (xg_match(st, text) != n) return 0;
        st->pos += n;
        return 1;
    }
    if (w > XG_BRUTE_BITS) return 0;
    /* the current value first: the sample's, or what an earlier item sharing the field chose */
    cur = cdisasm_amdgpu_field_get(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, field);
    n = xg_item(st, t, text, sizeof(text));
    if (n && xg_match(st, text) == n) {
        st->pos += n;
        return 1;
    }
    if (!n && (!st->input[st->pos] || st->input[st->pos] == ',')) return 1;
    /* then one bit changed (a field two printers share keeps the other's bits) */
    for (v = 0; *t == CDISASM_AMDGPU_T_SPECIAL && v < w; ++v) {
        xg_set(st, field, cur ^ (1u << v));
        n = xg_item(st, t, text, sizeof(text));
        if (n && xg_match(st, text) == n) {
            st->pos += n;
            return 1;
        }
    }
    for (v = 0; v < (1u << w); ++v) {
        xg_set(st, field, v);
        n = xg_item(st, t, text, sizeof(text));
        if (!n) {
            /* prints nothing: right when the input does not continue with this item */
            continue;
        }
        if (xg_match(st, text) == n) {
            st->pos += n;
            return 1;
        }
    }
    /* a value that prints nothing: the current one, one bit changed (keeping what a printer sharing
     * the field chose), then any */
    xg_set(st, field, cur);
    if (!xg_item(st, t, text, sizeof(text))) return 1;
    for (v = 0; *t == CDISASM_AMDGPU_T_SPECIAL && v < w; ++v) {
        xg_set(st, field, cur ^ (1u << v));
        if (!xg_item(st, t, text, sizeof(text))) return 1;
    }
    for (v = 0; v < (1u << w); ++v) {
        xg_set(st, field, v);
        if (!xg_item(st, t, text, sizeof(text))) return 1;
    }
    return 0;
}

/* SMEM offset operand: an offset ("0x10", "-0x8"), a register ("s5"), "s5 offset:0x10" or
 * "null" (gfx10+). Every combination of the imm/soe bits, the soffset register and the offset
 * (the number typed, or a register code for gfx8/gfx9 imm=0) is printed and compared. */
static int xg_smem(xg_state *st, const uint16_t *t)
{
    char text[200];
    uint32_t cpu = st->in.cpu, enc = st->in.encoding;
    uint32_t fo = cdisasm_amdgpu_role_field(cpu, enc, "offset"), fs = cdisasm_amdgpu_role_field(cpu, enc, "soffset");
    uint32_t fi = cdisasm_amdgpu_role_field(cpu, enc, "imm"), fe = cdisasm_amdgpu_role_field(cpu, enc, "soe");
    const char *s = st->input + st->pos, *o = strstr(s, " offset:");
    uint32_t offs[132], no = 0, imm, soe, k, r, b_imm = 0, b_soe = 0, b_off = 0, b_r = 0;
    size_t best_n = 0;
    if (*s == '-' || isdigit((unsigned char)*s)) offs[no++] = (uint32_t)strtoll(s, NULL, 0);
    if (o) offs[no++] = (uint32_t)strtoll(o + 8, NULL, 0);
    offs[no++] = 0;
    if (fi && !(*s == '-' || isdigit((unsigned char)*s)))
        for (r = 0; r < 128; ++r) offs[no++] = r;
    /* the longest match: "s3 offset:0x10" rather than "s3" */
    for (imm = 0; imm <= (fi ? 1u : 0u); ++imm)
        for (soe = 0; soe <= (fe ? 1u : 0u); ++soe)
            for (k = 0; k < no; ++k)
                for (r = 0; r < (fs ? 128u : 1u); ++r) {
                    size_t n;
                    if (fi) xg_set(st, fi, imm);
                    if (fe) xg_set(st, fe, soe);
                    if (fo) xg_set(st, fo, offs[k]);
                    if (fs) xg_set(st, fs, r);
                    n = xg_item(st, t, text, sizeof(text));
                    if (n && xg_match(st, text) == n && n > best_n) best_n = n, b_imm = imm, b_soe = soe, b_off = offs[k], b_r = r;
                }
    if (!best_n) return 0;
    if (fi) xg_set(st, fi, b_imm);
    if (fe) xg_set(st, fe, b_soe);
    if (fo) xg_set(st, fo, b_off);
    if (fs) xg_set(st, fs, b_r);
    st->pos += best_n;
    return 1;
}

static uint32_t xg_bits_get(const xg_state *st, uint32_t pos, uint32_t width)
{
    uint32_t v = 0, b;
    for (b = 0; b < width; ++b) v |= ((st->in.dword[(pos + b) / 32u] >> ((pos + b) % 32u)) & 1u) << b;
    return v;
}

static void xg_bits_set(xg_state *st, uint32_t pos, uint32_t width, uint32_t value)
{
    uint32_t b;
    for (b = 0; b < width; ++b) {
        uint32_t *w = &st->in.dword[(pos + b) / 32u], m = 1u << ((pos + b) % 32u);
        *w = ((value >> b) & 1u) ? (*w | m) : (*w & ~m);
    }
}

/* An item whose printer reads raw bits (pos, width) rather than its field: the current value first. */
static int xg_brute_bits(xg_state *st, const uint16_t *t, uint32_t pos, uint32_t width)
{
    char text[200];
    uint32_t v, cur = xg_bits_get(st, pos, width);
    size_t n;
    for (v = 0; v <= (1u << width); ++v) {
        xg_bits_set(st, pos, width, v ? v - 1u : cur);
        n = xg_item(st, t, text, sizeof(text));
        if (n && xg_match(st, text) == n) {
            st->pos += n;
            return 1;
        }
    }
    xg_bits_set(st, pos, width, cur);
    return 0;
}

/* Printers that read bits outside their item's field (cdisasm's VINTRP attr, EXP sources, DPP8). */
#define XG_SP_FLAT_VADDR 6u
#define XG_SP_ATTR 10u
#define XG_SP_EXP_SRC 15u
#define XG_SP_DPP8 18u
static int xg_special_raw(xg_state *st, const uint16_t *t, int *handled)
{
    uint32_t printer = t[1] & 0xFFu, param = t[1] >> 8;
    *handled = 1;
    if (printer == XG_SP_FLAT_VADDR) {
        /* gfx942 SCRATCH: sve says whether vaddr is used ("off" otherwise) */
        uint32_t fsve = cdisasm_amdgpu_role_field(st->in.cpu, st->in.encoding, "sve");
        if (fsve && st->in.encoding == CDISASM_AMDGPU_ENC_SCRATCH) {
            const char *s = st->input + st->pos;
            xg_set(st, fsve, !strncmp(s, "off", 3) && xg_boundary(s[3]) ? 0u : 1u);
        } else if (st->in.encoding == CDISASM_AMDGPU_ENC_SCRATCH) {
            /* gfx9/gfx10 SCRATCH: vaddr prints "off" when saddr is used, and saddr comes later: choose a
             * saddr value now that prints the next token and makes vaddr print "off" */
            const char *s = st->input + st->pos, *nx = s + 3;
            uint32_t fsa = cdisasm_amdgpu_role_field(st->in.cpu, st->in.encoding, "saddr");
            const uint16_t *it = cdisasm_amdgpu_template(cdisasm_amdgpu_forms()[st->in.form_id].template_id);
            if (fsa && it && !strncmp(s, "off", 3) && xg_boundary(s[3])) {
                uint32_t keep = cdisasm_amdgpu_field_get(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, fsa), width = cdisasm_amdgpu_field_width(fsa), v;
                size_t tl = 0;
                if (nx[0] == ',' && nx[1] == ' ') nx += 2;
                tl = strcspn(nx, " ,");
                for (; *it != CDISASM_AMDGPU_T_END && !(*it == CDISASM_AMDGPU_T_MOD && it[1] == fsa); it += cdisasm_amdgpu_item_size(it)) {}
                if (*it == CDISASM_AMDGPU_T_MOD && width && width <= 8u) {
                    for (v = 0; v < (1u << width); ++v) {
                        char a[64], b[64];
                        xg_set(st, fsa, v);
                        xg_item(st, t, a, sizeof(a));
                        xg_item(st, it, b, sizeof(b));
                        if (!strcmp(a, "off") && strlen(b) == tl && !strncmp(b, nx, tl)) break;
                    }
                    if (v == (1u << width)) xg_set(st, fsa, keep);
                }
            }
        }
        *handled = 0;
        return 0;
    }
    if (printer == XG_SP_ATTR) return xg_brute_bits(st, t, 8, 8);
    if (printer == XG_SP_EXP_SRC) {
        uint32_t k = param & 3u, fen = cdisasm_amdgpu_role_field(st->in.cpu, st->in.encoding, "en");
        uint32_t fc = cdisasm_amdgpu_role_field(st->in.cpu, st->in.encoding, "compr");
        uint32_t compr = fc ? cdisasm_amdgpu_field_get(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, fc) : 0u;
        uint32_t en = fen ? cdisasm_amdgpu_field_get(st->in.dword, CDISASM_AMDGPU_MAX_DWORDS, fen) : 0u;
        const char *s = st->input + st->pos;
        if (!fen) return 0;
        if (!strncmp(s, "off", 3) && xg_boundary(s[3])) {
            xg_set(st, fen, en & ~(1u << k));
            st->pos += 3;
            return 1;
        }
        xg_set(st, fen, en | (1u << k));
        return xg_brute_bits(st, t, 32u + 8u * (compr ? (k < 2u ? 0u : 1u) : k), 8);
    }
    if (printer == XG_SP_DPP8) {
        const char *s = st->input + st->pos;
        char text[200];
        uint32_t sel = 0, k;
        size_t n;
        if (strncmp(s, " dpp8:[", 7)) return 0;
        s += 7;
        for (k = 0; k < 8; ++k) {
            if (*s < '0' || *s > '7') return 0;
            sel |= (uint32_t)(*s - '0') << (3u * k);
            ++s;
            if (*s != (k == 7 ? ']' : ',')) return 0;
            ++s;
        }
        {
            /* the printer reads 8 x 3 bits from the field's first bit */
            uint32_t probe[CDISASM_AMDGPU_MAX_DWORDS] = {0}, pos = 0;
            cdisasm_amdgpu_field_set(probe, CDISASM_AMDGPU_MAX_DWORDS, t[2], 1u);
            while (pos < 32u * CDISASM_AMDGPU_MAX_DWORDS && !((probe[pos / 32u] >> (pos % 32u)) & 1u)) ++pos;
            if (pos + 24u > 32u * CDISASM_AMDGPU_MAX_DWORDS) return 0;
            xg_bits_set(st, pos, 24, sel);
        }
        if ((st->in.dword[0] & 0x1FFu) == 0xE9u || (st->in.dword[0] & 0x1FFu) == 0xEAu)
            st->in.dword[0] = (st->in.dword[0] & ~0x1FFu) | (!strncmp(s, " fi:1", 5) && xg_boundary(s[5]) ? 0xEAu : 0xE9u);
        n = xg_item(st, t, text, sizeof(text));
        if (!n || xg_match(st, text) != n) return 0;
        st->pos += n;
        return 1;
    }
    *handled = 0;
    return 0;
}

static int xg_litk(xg_state *st, const uint16_t *t)
{
    char text[200];
    uint32_t lits[4], nl = xg_literals(st->input + st->pos, lits), k;
    for (k = 0; k < nl; ++k) {
        size_t n;
        st->in.literal = lits[k];
        n = xg_item(st, t, text, sizeof(text));
        if (n && xg_match(st, text) == n) {
            st->pos += n;
            st->literal = 1;
            return 1;
        }
    }
    return 0;
}

/* The bytes decode, on the selected processor, to exactly the text (comments aside). */
static int xg_verify(const xc_context *ctx, const uint8_t *bytes, uint32_t ndw, const char *input, const char *notes)
{
    cdisasm_amdgpu_instruction out;
    char text[XG_TEXT];
    uint32_t len = cdisasm_amdgpu_decode((cdisasm_amdgpu_cpu_id)ctx->processor, 0, bytes, 4u * ndw, ctx->pc, NULL, &out);
    if (len != 4u * ndw) return 0;
    cdisasm_amdgpu_format(&out, 0, text, sizeof(text));
    if (notes && notes[0]) {
        char got[XG_TEXT];
        xg_notes(text, got, sizeof(got));
        if (strcmp(got, notes)) return 0;
    }
    xg_uncomment(text);
    return !strcmp(text, input);
}

static int xg_form(xc_context *ctx, uint32_t form_id, const char *input, const char *notes, size_t name_len, size_t *reached)
{
    const cdisasm_amdgpu_form *form = &cdisasm_amdgpu_forms()[form_id];
    const uint16_t *t0 = cdisasm_amdgpu_template(form->template_id), *t;
    xg_state st;
    uint32_t i;
    memset(&st, 0, sizeof(st));
    st.in.cpu = (uint8_t)form->cpu;
    st.in.encoding = (uint8_t)form->encoding;
    st.in.variant = (uint8_t)(form->flags >> 30);
    st.in.form_id = form_id;
    st.in.name_id = form->name_id;
    st.ndw = cdisasm_amdgpu_form_sample(form_id, st.in.dword, CDISASM_AMDGPU_MAX_DWORDS);
    st.input = input;
    st.notes = notes;
    if (!t0 || !st.ndw) return 0;
    xg_premods(&st, t0);
    st.pos = name_len;
    for (t = t0; *t != CDISASM_AMDGPU_T_END; t += cdisasm_amdgpu_item_size(t)) {
        char text[200];
        size_t n;
        if (st.pos > *reached) *reached = st.pos;
        switch (*t) {
            case CDISASM_AMDGPU_T_TEXT:
                n = xg_item(&st, t, text, sizeof(text));
                if (strncmp(st.input + st.pos, text, n)) return 0;
                st.pos += n;
                break;
            case CDISASM_AMDGPU_T_OPND:
                xg_acc(&st, t);
                if (!xg_opnd(&st, t)) return 0;
                break;
            case CDISASM_AMDGPU_T_MOD:
                n = xg_item(&st, t, text, sizeof(text));
                if (n && xg_match(&st, text) == n) st.pos += n;
                else if (n || (st.input[st.pos] && cdisasm_amdgpu_field_width(t[1]) <= XG_BRUTE_BITS)) {
                    if (!xg_brute(&st, t, t[1])) return 0;
                }
                break;
            case CDISASM_AMDGPU_T_ZERO: xg_set(&st, t[1], 0); break;
            case CDISASM_AMDGPU_T_ZBIT:
                xg_set(&st, t[1], cdisasm_amdgpu_field_get(st.in.dword, CDISASM_AMDGPU_MAX_DWORDS, t[1]) & ~(1u << t[2]));
                break;
            case CDISASM_AMDGPU_T_SPECIAL:
                xg_acc(&st, t);
                if ((t[1] & 0xFFu) == 5u) { /* smem_off */
                    if (!xg_smem(&st, t)) return 0;
                } else {
                    int handled = 0, ok = xg_special_raw(&st, t, &handled);
                    if (handled ? !ok : !xg_brute(&st, t, t[2])) return 0;
                }
                break;
            case CDISASM_AMDGPU_T_LITK:
                if (!xg_litk(&st, t)) return 0;
                break;
            default: return 0;
        }
    }
    if (st.pos > *reached) *reached = st.pos;
    if (st.input[st.pos]) return 0;
    /* decode-verify */
    {
        uint8_t bytes[4 * (CDISASM_AMDGPU_MAX_DWORDS + 1)];
        uint32_t ndw = st.ndw + (st.literal ? 1u : 0u), len;
        if (st.literal) st.in.dword[st.ndw] = st.in.literal;
        for (i = 0; i < ndw; ++i) {
            uint32_t w = st.in.dword[i];
            bytes[4 * i] = (uint8_t)w, bytes[4 * i + 1] = (uint8_t)(w >> 8), bytes[4 * i + 2] = (uint8_t)(w >> 16), bytes[4 * i + 3] = (uint8_t)(w >> 24);
        }
        if (!xg_verify(ctx, bytes, ndw, input, st.notes)) return 0;
        /* canonical form: clear every set bit (outside the literal) that leaves the text unchanged */
        for (i = 0; i < 32u * st.ndw; ++i) {
            uint8_t *b = &bytes[i / 8u], m = (uint8_t)(1u << (i % 8u));
            if (!(*b & m)) continue;
            *b = (uint8_t)(*b & ~m);
            if (!xg_verify(ctx, bytes, ndw, input, st.notes)) *b = (uint8_t)(*b | m);
        }
        /* VOP3P: unused op_sel_hi bits default to 1, as llvm-mc encodes them (bits 14, 59 and 60) */
        /* the probe tables file VOP3P under VOP3: recognise the prefix (gfx9/CDNA 0xD38, gfx10 0xCC) */
        if (st.ndw >= 2u && (st.in.encoding == CDISASM_AMDGPU_ENC_VOP3P || (st.in.cpu >= 3u && st.in.cpu <= 5u && (st.in.dword[0] & 0xFF800000u) == 0xD3800000u)
                                || (st.in.cpu >= 6u && st.in.cpu <= 7u && (st.in.dword[0] & 0xFC000000u) == 0xCC000000u))) {
            static const uint8_t hi[3] = {14u, 59u, 60u};
            for (i = 0; i < 3u; ++i) {
                uint8_t *b = &bytes[hi[i] / 8u], m = (uint8_t)(1u << (hi[i] % 8u));
                if (*b & m) continue;
                *b = (uint8_t)(*b | m);
                if (!xg_verify(ctx, bytes, ndw, input, st.notes)) *b = (uint8_t)(*b & ~m);
            }
        }
        len = 4u * ndw;
        if (len > sizeof(ctx->bytes)) return 0;
        memcpy(ctx->bytes, bytes, len);
        ctx->size = len;
    }
    return 1;
}

int xc_encode_amdgpu(xc_context *ctx, const char *mnemonic, const char *operands)
{
    char input[XG_TEXT], notes[XG_TEXT];
    uint32_t first = 0, count, i;
    size_t name_len, reached = 0;
    int named = 0;
    ctx->size = 0;
    if ((ctx->pc & 3u) && ctx->final) return xc_error(ctx, "AMDGPU instruction at an address that is not a multiple of 4");
    {
        /* an unterminated note would hide the rest of the operands from the encoder */
        const char *c = operands;
        while (c && (c = strstr(c, "/*")) != NULL) {
            const char *e = strstr(c + 2, "*/");
            if (!e) return xc_error(ctx, "AMDGPU %s: unterminated '/*' comment", mnemonic);
            c = e + 2;
        }
    }
    if (!xg_normalise(mnemonic, operands, input, sizeof(input))) return xc_error(ctx, "AMDGPU instruction text too long");
    name_len = strcspn(input, " ");
    xg_notes(operands, notes, sizeof(notes));
    count = cdisasm_amdgpu_cpu_forms((cdisasm_amdgpu_cpu_id)ctx->processor, &first);
    if (!count)
        return xc_error(ctx, "AMDGPU %s: no instruction tables in this version (gfx8 to gfx10.3 have them)", cdisasm_amdgpu_cpu_name((cdisasm_amdgpu_cpu_id)ctx->processor));
    for (i = first; i < first + count; ++i) {
        const char *n = cdisasm_amdgpu_name(cdisasm_amdgpu_forms()[i].name_id);
        if (strlen(n) != name_len || strncmp(n, input, name_len)) continue;
        named = 1;
        if (xg_form(ctx, i, input, notes, name_len, &reached)) {
            ctx->catalog_verified = true;
            return 1;
        }
    }
    if (named) {
        if (reached > name_len && input[reached])
            return xc_error(ctx, "%s: operands do not match any %s form at '%s' (LLVM syntax expected)", input, cdisasm_amdgpu_cpu_name((cdisasm_amdgpu_cpu_id)ctx->processor), input + reached);
        return xc_error(ctx, "%s: operands do not match any %s form (LLVM syntax expected)", input, cdisasm_amdgpu_cpu_name((cdisasm_amdgpu_cpu_id)ctx->processor));
    }
    return xc_error(ctx, "unknown AMDGPU mnemonic '%s' for %s", mnemonic, cdisasm_amdgpu_cpu_name((cdisasm_amdgpu_cpu_id)ctx->processor));
}

int xc_amdgpu_processor_valid(xc_context *ctx)
{
    if (!cdisasm_amdgpu_cpu_name((cdisasm_amdgpu_cpu_id)ctx->processor)) return xc_error(ctx, "unknown AMDGPU processor ID 0x%08x", (unsigned)ctx->processor);
    return 1;
}

#else

int xc_encode_amdgpu(xc_context *ctx, const char *mnemonic, const char *operands)
{
    (void)mnemonic;
    (void)operands;
    return xc_error(ctx, "AMDGPU support is disabled in this xxasm build (it needs cdisasm with USE_ARCH_AMDGPU and USE_DISASM_FORMAT)");
}

int xc_amdgpu_processor_valid(xc_context *ctx)
{
    return xc_error(ctx, "AMDGPU support is disabled in this xxasm build (it needs cdisasm with USE_ARCH_AMDGPU and USE_DISASM_FORMAT)");
}

#endif
