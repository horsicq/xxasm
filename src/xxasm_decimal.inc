/* Exact decimal comparison for the finite floating immediates printed by the
 * Arm recipes. Keep assembly syntax independent of the process C locale and
 * avoid accepting a different value through floating-point rounding. */
typedef struct xc_decimal_number {
    uint64_t coefficient;
    int power;
    bool negative;
} xc_decimal_number;

static bool xc_decimal_parse(const char *text, size_t start,
                             xc_decimal_number *number, size_t *end)
{
    size_t at = start;
    int fractional = 0, pending = 0, exponent = 0;
    bool point = false, digits = false, negative_exponent = false;
    number->coefficient = 0;
    number->negative = text[at] == '-';
    if (text[at] == '-' || text[at] == '+') ++at;
    for (;;) {
        unsigned char c = (unsigned char)text[at];
        if (c == '.' && !point) { point = true; ++at; continue; }
        if (!isdigit(c)) break;
        digits = true;
        if (point && ++fractional > 4096) return false;
        if (c == '0') {
            if (++pending > 4096) return false;
        } else {
            /* Leading zeroes have no coefficient significance. Trailing
             * zeroes are folded into power unless another digit follows. */
            if (number->coefficient) {
                while (pending > 0) {
                    if (number->coefficient > UINT64_MAX / 10) return false;
                    number->coefficient *= 10;
                    --pending;
                }
            }
            pending = 0;
            if (number->coefficient > (UINT64_MAX - (uint64_t)(c - '0')) / 10) return false;
            number->coefficient = number->coefficient * 10 + (uint64_t)(c - '0');
        }
        ++at;
    }
    if (!digits) return false;
    if (text[at] == 'e' || text[at] == 'E') {
        ++at;
        negative_exponent = text[at] == '-';
        if (text[at] == '-' || text[at] == '+') ++at;
        if (!isdigit((unsigned char)text[at])) return false;
        while (isdigit((unsigned char)text[at])) {
            if (exponent > 4096 / 10) return false;
            exponent = exponent * 10 + text[at++] - '0';
            if (exponent > 4096) return false;
        }
        if (negative_exponent) exponent = -exponent;
    }
    number->power = exponent - fractional + pending;
    if (!number->coefficient) { number->power = 0; number->negative = false; }
    *end = at;
    return true;
}

static bool xc_decimal_equal(const char *first, size_t first_at,
                             const char *second, size_t second_at,
                             size_t *first_end, size_t *second_end)
{
    xc_decimal_number a, b;
    return xc_decimal_parse(first, first_at, &a, first_end) &&
        xc_decimal_parse(second, second_at, &b, second_end) &&
        a.coefficient == b.coefficient && a.power == b.power && a.negative == b.negative;
}
