static int xc_arm_sve_arithmetic_immediate(xc_context *ctx, const xc_instruction *ins)
{
    unsigned operation, number[2], size[2], shift = 0, index;
    uint64_t value;
    uint32_t word;
    const char *expression;
    if (ctx->mode != CDISASM_ARM_MODE_A64 || ins->width == 1 ||
        (ins->count != 3 && ins->count != 4)) return -1;
    if (xc_equal(ins->mnemonic, "add")) operation = 0;
    else if (xc_equal(ins->mnemonic, "sub")) operation = 1;
    else if (xc_equal(ins->mnemonic, "subr")) operation = 3;
    else if (xc_equal(ins->mnemonic, "sqadd")) operation = 4;
    else if (xc_equal(ins->mnemonic, "uqadd")) operation = 5;
    else if (xc_equal(ins->mnemonic, "sqsub")) operation = 6;
    else if (xc_equal(ins->mnemonic, "uqsub")) operation = 7;
    else return -1;
    for (index = 0; index < 2; ++index) {
        const char *reg = ins->operands[index];
        char *end;
        unsigned long parsed;
        if (tolower((unsigned char)*reg++) != 'z' || !isdigit((unsigned char)*reg)) return -1;
        parsed = strtoul(reg, &end, 10);
        if (parsed > 31 || *end++ != '.' || !*end || end[1]) return -1;
        number[index] = (unsigned)parsed;
        switch (tolower((unsigned char)*end)) {
        case 'b': size[index] = 0; break;
        case 'h': size[index] = 1; break;
        case 's': size[index] = 2; break;
        case 'd': size[index] = 3; break;
        default: return -1;
        }
    }
    if (number[0] != number[1] || size[0] != size[1]) return -1;
    expression = ins->operands[2];
    if (*expression != '#' &&
        ((expression[0] && expression[1] && isdigit((unsigned char)expression[1]) &&
          strchr("wxyzpbhdsqWXYZPBHDSQ", expression[0])) ||
         xc_equal(expression, "wzr") || xc_equal(expression, "xzr") || xc_equal(expression, "sp")))
        return -1;
    if (*expression == '#') ++expression;
    if (!xc_eval(ctx, expression, &value)) return 0;
    if (ins->count == 4) {
        char control[96], *amount;
        uint64_t shift_value;
        size_t length = strlen(ins->operands[3]);
        if (length >= sizeof(control)) return -1;
        memcpy(control, ins->operands[3], length + 1);
        amount = control;
        while (*amount && !isspace((unsigned char)*amount)) ++amount;
        if (!*amount) return -1;
        *amount++ = 0;
        if (!xc_equal(control, "lsl")) return -1;
        amount = xc_trim(amount);
        if (*amount == '#') ++amount;
        if (!xc_eval(ctx, amount, &shift_value)) return 0;
        if ((shift_value != 0 && shift_value != 8) || value > 255) return -1;
        shift = (unsigned)shift_value;
    } else if (value > 255) {
        if (value > 65280 || (value & 255)) return -1;
        shift = 8;
        value >>= 8;
    }
    if (shift && !size[0]) return -1;
    word = UINT32_C(0x2520c000) | (operation << 16) | (size[0] << 22) |
        (shift ? UINT32_C(0x2000) : 0) | ((uint32_t)value << 5) | number[0];
    return xc_emit(ctx, word, 4);
}

/* SVE DUP (immediate), also spelled MOV. The architectural operand is a
 * signed imm8, optionally shifted by eight, sign-extended to each lane. */
static int xc_arm_sve_immediate(xc_context *ctx, const xc_instruction *ins)
{
    const char *reg, *expression;
    char *end;
    unsigned long number;
    unsigned size, bits, shift = 0;
    uint64_t value, lane, mask, signed_lane;
    uint32_t word;
    int arithmetic = xc_arm_sve_arithmetic_immediate(ctx, ins);
    if (arithmetic != -1) return arithmetic;
    if (ctx->mode != CDISASM_ARM_MODE_A64 || ins->width == 1 ||
        (!xc_equal(ins->mnemonic, "mov") && !xc_equal(ins->mnemonic, "dup")) ||
        (ins->count != 2 && ins->count != 3)) return -1;
    reg = ins->operands[0];
    if (tolower((unsigned char)*reg++) != 'z' || !isdigit((unsigned char)*reg)) return -1;
    number = strtoul(reg, &end, 10);
    if (number > 31 || *end++ != '.' || !*end || end[1]) return -1;
    switch (tolower((unsigned char)*end)) {
    case 'b': size = 0; break;
    case 'h': size = 1; break;
    case 's': size = 2; break;
    case 'd': size = 3; break;
    default: return -1;
    }
    bits = 8u << size;
    if (ins->count == 3) {
        char control[96], *amount;
        uint64_t shift_value;
        size_t length = strlen(ins->operands[2]);
        if (length >= sizeof(control)) return -1;
        memcpy(control, ins->operands[2], length + 1);
        amount = control;
        while (*amount && !isspace((unsigned char)*amount)) ++amount;
        if (!*amount) return -1;
        *amount++ = 0;
        if (!xc_equal(control, "lsl")) return -1;
        amount = xc_trim(amount);
        if (*amount == '#') ++amount;
        if (!xc_eval(ctx, amount, &shift_value)) return 0;
        if (shift_value != 0 && shift_value != 8) return -1;
        shift = (unsigned)shift_value;
        if (shift && bits == 8) return -1;
    }
    expression = ins->operands[1];
    /* Register-source DUP/MOV forms belong to the catalog encoder. */
    if (*expression != '#' &&
        ((expression[0] && expression[1] && isdigit((unsigned char)expression[1]) &&
          strchr("wxyzpbhdsqWXYZPBHDSQ", expression[0])) ||
         xc_equal(expression, "wzr") || xc_equal(expression, "xzr") || xc_equal(expression, "sp")))
        return -1;
    if (*expression == '#') ++expression;
    if (!xc_eval(ctx, expression, &value)) return 0;
    if (ins->count == 3 && shift &&
        value > 127 && value < UINT64_C(0xffffffffffffff80)) return -1;
    mask = bits == 64 ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
    if (bits != 64 && value > mask && value < ~(mask >> 1)) return -1;
    lane = (value << shift) & mask;
    signed_lane = lane;
    if (bits != 64 && (lane & (UINT64_C(1) << (bits - 1)))) signed_lane |= ~mask;
    if (ins->count == 2) {
        if (signed_lane <= 127 || signed_lane >= UINT64_C(0xffffffffffffff80)) shift = 0;
        else if (bits > 8 && !(lane & 255)) shift = 8;
        else return -1;
    }
    value = shift ? signed_lane >> 8 : signed_lane;
    if (shift && (signed_lane >> 63)) value |= UINT64_C(0xff00000000000000);
    if (value > 127 && value < UINT64_C(0xffffffffffffff80)) return -1;
    word = UINT32_C(0x2538c000) | (size << 22) | (shift ? UINT32_C(0x2000) : 0) |
        ((uint32_t)(value & 255) << 5) | (uint32_t)number;
    return xc_emit(ctx, word, 4);
}
