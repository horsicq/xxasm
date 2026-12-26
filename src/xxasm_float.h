/* Copyright (c) 2026 hors<horsicq@gmail.com> */
/* Locale-independent strtod / strtof.
 *
 * strtod and strtof follow LC_NUMERIC: under de_DE or ru_RU the decimal
 * point is ',' and "1.5" is read as 1 with the rest left over. The process
 * locale belongs to the application (Qt calls setlocale(LC_ALL, "") on
 * Unix), so the assemblers read float literals with the two functions below.
 *
 *   double xc_strtod_c(const char *s, char **end);
 *   float  xc_strtof_c(const char *s, char **end);
 *
 * Same contract as strtod / strtof in the "C" locale as glibc implements
 * it: leading white space (space, \t \n \v \f \r), optional sign, then
 *   - decimal:  digits with an optional '.', optional e/E exponent;
 *   - hex:      0x/0X, hex digits with an optional '.', optional p/P
 *               exponent ("0x" without a hex digit reads the "0");
 *   - "inf" / "infinity", any case;
 *   - "nan" / "nan(n-char-sequence)", any case; the sequence sets the
 *     payload as glibc does (a C integer constant, else no payload).
 * *end (when end is not NULL) is the first byte that was not read, or s when
 * nothing was. The result is correctly rounded to nearest, ties to even,
 * for input of any length. errno is set to ERANGE on overflow (result
 * +-infinity) and on an inexact result that is zero or subnormal (tininess
 * after rounding, as glibc on x86); otherwise errno is left alone.
 *
 * Nothing is taken from the C library: no strtod, no locale object, no
 * setlocale / uselocale / localeconv. The value is built with integer
 * arithmetic only (a small big-integer division on the stack, about 1.8 KB),
 * so the result does not depend on the locale, on the floating-point
 * rounding mode, on x87 excess precision or on the C runtime (glibc, musl,
 * macOS, MSVC, MinGW give the same bits). No static mutable state: the
 * functions are reentrant and thread-safe. Requires IEEE 754 binary32 /
 * binary64 float / double with the byte order of uint32_t / uint64_t, which
 * every target of this library has.
 *
 * Differences from glibc strtod, on purpose: the current rounding mode is
 * ignored (always to nearest) and the locale is ignored. */

#ifndef XXASM_FLOAT_H
#define XXASM_FLOAT_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define XC_FLOAT_LIMBS 128      /* 4096 bits; the largest operand has 3702 */
#define XC_FLOAT_MAX_DIGITS 768 /* a halfway point of binary64 has at most 767 significant digits */

typedef struct xc_float_big {
    uint32_t w[XC_FLOAT_LIMBS];
    int n; /* limbs in use, no leading zero limb */
} xc_float_big;

static inline void xc_float_big_muladd(xc_float_big *b, uint32_t mul, uint32_t add)
{
    uint64_t carry = add;
    int i;
    for (i = 0; i < b->n; ++i) {
        uint64_t t = (uint64_t)b->w[i] * mul + carry;
        b->w[i] = (uint32_t)t;
        carry = t >> 32;
    }
    if (carry && b->n < XC_FLOAT_LIMBS) b->w[b->n++] = (uint32_t)carry;
}

static inline void xc_float_big_mul_pow10(xc_float_big *b, int64_t power)
{
    static const uint32_t small[9] = {1u, 10u, 100u, 1000u, 10000u, 100000u, 1000000u, 10000000u, 100000000u};
    for (; power >= 9; power -= 9) xc_float_big_muladd(b, 1000000000u, 0);
    if (power > 0) xc_float_big_muladd(b, small[power], 0);
}

static inline int64_t xc_float_big_bits(const xc_float_big *b)
{
    uint32_t top;
    int64_t bits;
    if (!b->n) return 0;
    top = b->w[b->n - 1];
    bits = (int64_t)(b->n - 1) * 32;
    while (top) {
        ++bits;
        top >>= 1;
    }
    return bits;
}

static inline void xc_float_big_shl(xc_float_big *b, int64_t shift)
{
    int limbs = (int)(shift / 32), bits = (int)(shift % 32), i;
    if (!b->n || shift <= 0) return;
    if (bits) {
        uint32_t carry = 0;
        for (i = 0; i < b->n; ++i) {
            uint32_t v = b->w[i];
            b->w[i] = (v << bits) | carry;
            carry = v >> (32 - bits);
        }
        if (carry && b->n < XC_FLOAT_LIMBS) b->w[b->n++] = carry;
    }
    if (limbs) {
        if (b->n + limbs > XC_FLOAT_LIMBS) limbs = XC_FLOAT_LIMBS - b->n; /* not reached: see the bounds in xc_float_decimal */
        memmove(b->w + limbs, b->w, (size_t)b->n * sizeof(b->w[0]));
        memset(b->w, 0, (size_t)limbs * sizeof(b->w[0]));
        b->n += limbs;
    }
}

static inline int xc_float_big_cmp(const xc_float_big *a, const xc_float_big *b)
{
    int i;
    if (a->n != b->n) return a->n < b->n ? -1 : 1;
    for (i = a->n - 1; i >= 0; --i)
        if (a->w[i] != b->w[i]) return a->w[i] < b->w[i] ? -1 : 1;
    return 0;
}

/* a -= b, a >= b */
static inline void xc_float_big_sub(xc_float_big *a, const xc_float_big *b)
{
    uint64_t borrow = 0;
    int i;
    for (i = 0; i < a->n; ++i) {
        uint64_t t = (uint64_t)a->w[i] - (i < b->n ? b->w[i] : 0u) - borrow;
        a->w[i] = (uint32_t)t;
        borrow = (t >> 32) & 1u;
    }
    while (a->n && !a->w[a->n - 1]) --a->n;
}

/* The top n bits (1..63) of m, rounded to nearest even; sticky: non-zero bits below m. */
static inline uint64_t xc_float_round(uint64_t m, int sticky, int n)
{
    uint64_t q = m >> (64 - n);
    uint64_t half = (m >> (63 - n)) & 1u;
    int rest = sticky || (m & ((UINT64_C(1) << (63 - n)) - 1u)) != 0;
    if (half && (rest || (q & 1u))) ++q;
    return q;
}

/* Packs m * 2^(b2 - 63) (bit 63 of m set; sticky: a non-zero remainder below
 * m) into a binary format with p mantissa bits and least normal exponent
 * emin. Returns the bits without the sign; *range is set on overflow and on
 * an inexact tiny result. */
static inline uint64_t xc_float_pack(uint64_t m, int sticky, int64_t b2, int p, int emin, int *range)
{
    const uint64_t infinity = (uint64_t)(2 * (1 - emin) + 1) << (p - 1); /* exponent field all ones */
    uint64_t q;
    int64_t n;
    int inexact;
    if (b2 > 1 - emin) {
        *range = 1;
        return infinity;
    }
    if (b2 >= emin) {
        q = (((uint64_t)(b2 - emin + 1)) << (p - 1)) + (xc_float_round(m, sticky, p) - (UINT64_C(1) << (p - 1)));
        if (q >= infinity) {
            *range = 1;
            return infinity;
        }
        return q;
    }
    n = p - (emin - b2); /* the bits a subnormal has left */
    if (n < 0) {
        *range = 1;
        return 0;
    }
    if (n == 0) {
        q = ((m << 1) != 0 || sticky) ? 1u : 0u; /* [half, 1) of the least subnormal */
        inexact = 1;
    } else {
        q = xc_float_round(m, sticky, (int)n);
        inexact = sticky || (m & ((UINT64_C(1) << (64 - n)) - 1u)) != 0;
    }
    /* Rounded up to the least normal number: not tiny when rounding with an
     * unbounded exponent gives it too. */
    if (inexact && !(q == (UINT64_C(1) << (p - 1)) && xc_float_round(m, sticky, p) == (UINT64_C(1) << p))) *range = 1;
    return q;
}

/* digits[0..count) * 10^exp10 -> *m (bit 63 set), *sticky, *b2 with the
 * value m * 2^(b2 - 63) (+ sticky). count <= XC_FLOAT_MAX_DIGITS + 1, the
 * first digit is not '0', and -345 <= count + exp10 <= 310, so the
 * denominator is at most 10^1114 (3701 bits) and the numerator below
 * 2 * denominator * 2 (3703 bits). */
static inline void xc_float_decimal(const char *digits, int count, int64_t exp10, uint64_t *m, int *sticky, int64_t *b2)
{
    xc_float_big num, den;
    int64_t shift;
    uint64_t q = 0;
    int i = 0;
    num.n = 0;
    while (i < count) {
        uint32_t chunk = 0, scale = 1;
        int k;
        for (k = 0; k < 9 && i < count; ++k, ++i) {
            chunk = chunk * 10u + (uint32_t)(digits[i] - '0');
            scale *= 10u;
        }
        xc_float_big_muladd(&num, scale, chunk);
    }
    den.n = 1;
    den.w[0] = 1;
    if (exp10 >= 0) xc_float_big_mul_pow10(&num, exp10);
    else xc_float_big_mul_pow10(&den, -exp10);
    shift = xc_float_big_bits(&num) - xc_float_big_bits(&den);
    if (shift > 0) xc_float_big_shl(&den, shift);
    else xc_float_big_shl(&num, -shift);
    if (xc_float_big_cmp(&num, &den) < 0) {
        xc_float_big_shl(&num, 1);
        --shift;
    }
    /* den <= num < 2 * den: 64 quotient bits, the first one is 1 */
    for (i = 0; i < 64; ++i) {
        q <<= 1;
        if (xc_float_big_cmp(&num, &den) >= 0) {
            xc_float_big_sub(&num, &den);
            q |= 1u;
        }
        xc_float_big_shl(&num, 1);
    }
    *m = q;
    *sticky = num.n != 0;
    *b2 = shift;
}

static inline int xc_float_hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static inline int xc_float_word(const char *p, const char *lower)
{
    for (; *lower; ++p, ++lower)
        if (*p != *lower && *p != *lower - 32) return 0;
    return 1;
}

/* [+-]digits after e/E/p/P at *p; moves *p past it and returns 1 when present. */
static inline int xc_float_exponent(const char **p, int64_t *value)
{
    const char *q = *p + 1;
    int negative = 0;
    int64_t v = 0;
    if (*q == '+' || *q == '-') negative = *q++ == '-';
    if (*q < '0' || *q > '9') return 0;
    for (; *q >= '0' && *q <= '9'; ++q)
        if (v < INT64_C(1000000000000000)) v = v * 10 + (*q - '0'); /* saturates far outside every range */
    *value = negative ? -v : v;
    *p = q;
    return 1;
}

/* The payload of nan(text) as glibc takes it: text is a whole C integer
 * constant (decimal, 0 octal, 0x hex; saturating at 64 bits). */
static inline int xc_float_nan_payload(const char *text, const char *end, uint64_t *payload)
{
    uint64_t v = 0;
    unsigned base = 10;
    if (text[0] == '0') {
        base = 8;
        if ((text[1] == 'x' || text[1] == 'X') && xc_float_hex_digit(text[2]) >= 0) {
            base = 16;
            text += 2;
        }
    }
    for (; text < end; ++text) {
        int d = xc_float_hex_digit(*text);
        if (d < 0 || (unsigned)d >= base) return 0;
        if (v > (UINT64_MAX - (unsigned)d) / base) v = UINT64_MAX;
        else v = v * base + (unsigned)d;
    }
    *payload = v;
    return 1;
}

/* The bits of the result without rounding problems of the host: p is 53
 * (binary64) or 24 (binary32); the sign is bit 63 or bit 31. */
static inline uint64_t xc_float_parse(const char *s, char **end, int p, int emin)
{
    const uint64_t sign_bit = UINT64_C(1) << (p == 53 ? 63 : 31);
    const uint64_t infinity = (uint64_t)(2 * (1 - emin) + 1) << (p - 1);
    const char *q = s, *stop = s;
    uint64_t bits = 0, m = 0;
    int negative = 0, sticky = 0, range = 0;
    int64_t b2 = 0, exponent = 0;
    while (*q == ' ' || (*q >= '\t' && *q <= '\r')) ++q;
    if (*q == '+' || *q == '-') negative = *q++ == '-';
    if (xc_float_word(q, "inf")) {
        stop = q + (xc_float_word(q + 3, "inity") ? 8 : 3);
        bits = infinity;
    } else if (xc_float_word(q, "nan")) {
        stop = q + 3;
        bits = infinity | (UINT64_C(1) << (p - 2)); /* quiet */
        if (*stop == '(') {
            const char *close = stop + 1;
            uint64_t payload;
            while ((*close >= '0' && *close <= '9') || (*close >= 'a' && *close <= 'z') || (*close >= 'A' && *close <= 'Z') || *close == '_') ++close;
            if (*close == ')') {
                if (xc_float_nan_payload(stop + 1, close, &payload)) bits |= payload & ((UINT64_C(1) << (p - 2)) - 1u);
                stop = close + 1;
            }
        }
    } else if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X') && (xc_float_hex_digit(q[2]) >= 0 || (q[2] == '.' && xc_float_hex_digit(q[3]) >= 0))) {
        int digits = 0, d;
        for (q += 2; (d = xc_float_hex_digit(*q)) >= 0; ++q) {
            if (!m && !d) continue;
            if (digits < 16) {
                m = (m << 4) | (unsigned)d;
                ++digits;
            } else {
                sticky |= d != 0;
                b2 += 4;
            }
        }
        if (*q == '.') {
            for (++q; (d = xc_float_hex_digit(*q)) >= 0; ++q) {
                if (digits < 16) {
                    m = (m << 4) | (unsigned)d;
                    digits += m != 0;
                    b2 -= 4;
                } else {
                    sticky |= d != 0;
                }
            }
        }
        if (*q == 'p' || *q == 'P') xc_float_exponent(&q, &exponent);
        stop = q;
        if (m) {
            b2 += exponent + 63;
            while (!(m >> 63)) {
                m <<= 1;
                --b2;
            }
            bits = xc_float_pack(m, sticky, b2, p, emin, &range);
        }
    } else {
        char digits[XC_FLOAT_MAX_DIGITS + 1];
        int count = 0, any = 0;
        int64_t point = 0; /* the value is 0.d1 d2 ... * 10^point */
        for (; *q >= '0' && *q <= '9'; ++q) {
            any = 1;
            if (!count && *q == '0') continue;
            if (count < XC_FLOAT_MAX_DIGITS) digits[count++] = *q;
            else sticky |= *q != '0';
            ++point;
        }
        if (*q == '.' && (any || (q[1] >= '0' && q[1] <= '9'))) {
            for (++q; *q >= '0' && *q <= '9'; ++q) {
                if (!count && *q == '0') {
                    --point;
                    continue;
                }
                if (count < XC_FLOAT_MAX_DIGITS) digits[count++] = *q;
                else sticky |= *q != '0';
            }
            any = 1;
        }
        if (any) {
            if (*q == 'e' || *q == 'E') xc_float_exponent(&q, &exponent);
            stop = q;
            if (count) {
                point += exponent;
                if (point > 310) {
                    range = 1;
                    bits = infinity;
                } else if (point < -345) {
                    range = 1;
                } else {
                    /* Digits beyond the limit only say "more than this": one more non-zero digit does that. */
                    if (sticky) digits[count++] = '1';
                    xc_float_decimal(digits, count, point - count, &m, &sticky, &b2);
                    bits = xc_float_pack(m, sticky, b2, p, emin, &range);
                }
            }
        } else {
            negative = 0; /* nothing read: +0 and *end = s */
        }
    }
    if (end) *end = (char *)stop;
    if (range) errno = ERANGE;
    return negative ? bits | sign_bit : bits;
}

static inline double xc_strtod_c(const char *s, char **end)
{
    uint64_t bits = xc_float_parse(s, end, 53, -1022);
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static inline float xc_strtof_c(const char *s, char **end)
{
    uint32_t bits = (uint32_t)xc_float_parse(s, end, 24, -126);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

#endif
