/* A64 scalar encodings whose architectural aliases or optional operands
 * are not expressible by the reference's literal assembly recipes.
 * Bit fields follow Arm A64 instruction definitions; no byte witnesses are
 * consulted. Included by xxasm_arm_extra.c after xxasm_internal.h. */
typedef struct xc_as_register {
    unsigned code, width;
    char kind; /* g: general, v: scalar SIMD/FP */
    unsigned special; /* 1: SP, 2: ZR */
} xc_as_register;

static int xc_as_register_parse(const char *text, xc_as_register *result)
{
    char name[24], *end;
    size_t length = strlen(text);
    unsigned long code;
    while (length && isspace((unsigned char)*text)) { ++text; --length; }
    while (length && isspace((unsigned char)text[length - 1])) --length;
    if (!length || length >= sizeof(name)) return 0;
    memcpy(name, text, length); name[length] = 0;
    memset(result, 0, sizeof(*result));
    if (xc_equal(name, "sp") || xc_equal(name, "wsp")) {
        result->code = 31; result->width = xc_equal(name, "sp") ? 64u : 32u;
        result->kind = 'g'; result->special = 1; return 1;
    }
    if (xc_equal(name, "xzr") || xc_equal(name, "wzr")) {
        result->code = 31; result->width = tolower((unsigned char)name[0]) == 'x' ? 64u : 32u;
        result->kind = 'g'; result->special = 2; return 1;
    }
    if (!isdigit((unsigned char)name[1])) return 0;
    code = strtoul(name + 1, &end, 10);
    if (*end || code > 31) return 0;
    switch (tolower((unsigned char)name[0])) {
    case 'w': result->width = 32; result->kind = 'g'; break;
    case 'x': result->width = 64; result->kind = 'g'; break;
    case 'b': result->width = 8; result->kind = 'v'; break;
    case 'h': result->width = 16; result->kind = 'v'; break;
    case 's': result->width = 32; result->kind = 'v'; break;
    case 'd': result->width = 64; result->kind = 'v'; break;
    case 'q': result->width = 128; result->kind = 'v'; break;
    default: return 0;
    }
    if (result->kind == 'g' && code == 31) return 0;
    result->code = (unsigned)code; return 1;
}

static int xc_as_eval(xc_context *ctx, const char *text, uint64_t *value)
{
    while (isspace((unsigned char)*text)) ++text;
    if (*text == '#') ++text;
    return xc_eval(ctx, text, value);
}

static int xc_as_emit(xc_context *ctx, uint32_t word)
{
    uint8_t bytes[4];
    cdisasm_arm_instruction decoded;
    cdisasm_arm_decode_flags flags = CDISASM_ARM_DECODE_FLAGS_NONE_INITIALIZER;
    unsigned index;
    for (index = 0; index < 4; ++index) bytes[index] = (uint8_t)(word >> (index * 8));
    if (cdisasm_arm_decode(ctx->processor, ctx->mode, bytes, 4, ctx->pc, &flags, &decoded) != 4 ||
        (decoded.instruction_flags & CDISASM_ARM_INSTRUCTION_FLAG_ILLEGAL))
        return xc_error(ctx, "scalar instruction is reserved or unavailable for the processor");
    return xc_emit(ctx, word, 4);
}

static int xc_as_emit_form(xc_context *ctx, uint32_t word, unsigned form)
{
    if (cdisasm_arm_validate_form(ctx->processor, ctx->mode, word, 4,
                                 (cdisasm_arm_form_id)form) != CDISASM_STATUS_OK)
        return xc_error(ctx, "scalar instruction form is reserved or unavailable for the processor");
    ctx->catalog_verified = true;
    return xc_emit(ctx, word, 4);
}

/* Parse an extension and its optional amount. LSL is option 8 until its
 * operand size/addressing context selects UXTW or UXTX. */
static int xc_as_extension(xc_context *ctx, const char *text, unsigned *option,
                           uint64_t *amount, int *explicit_amount)
{
    static const char *names[] = {"uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx", "lsl"};
    char name[12];
    size_t length = 0;
    unsigned index;
    while (isspace((unsigned char)*text)) ++text;
    while (*text && !isspace((unsigned char)*text) && *text != '#') {
        if (length + 1 >= sizeof(name)) return -1;
        name[length++] = *text++;
    }
    name[length] = 0;
    for (index = 0; index < 9 && !xc_equal(name, names[index]); ++index) {}
    if (index == 9) return -1;
    while (isspace((unsigned char)*text)) ++text;
    *option = index; *amount = 0; *explicit_amount = *text != 0;
    if (*text && !xc_as_eval(ctx, text, amount)) return 0;
    return 1;
}

static int xc_as_add_extended(xc_context *ctx, const xc_instruction *ins)
{
    xc_as_register destination, left, right;
    unsigned option, subtract, flags;
    uint64_t amount;
    int explicit_amount, parsed;
    uint32_t word;
    if (ins->count != 4 ||
        !(xc_equal(ins->mnemonic, "add") || xc_equal(ins->mnemonic, "adds") ||
          xc_equal(ins->mnemonic, "sub") || xc_equal(ins->mnemonic, "subs"))) return -1;
    if (!xc_as_register_parse(ins->operands[0], &destination) || destination.kind != 'g' ||
        !xc_as_register_parse(ins->operands[1], &left) || left.kind != 'g' ||
        !xc_as_register_parse(ins->operands[2], &right) || right.kind != 'g') return -1;
    parsed = xc_as_extension(ctx, ins->operands[3], &option, &amount, &explicit_amount);
    if (parsed <= 0) return parsed;
    subtract = tolower((unsigned char)ins->mnemonic[0]) == 's';
    flags = strlen(ins->mnemonic) == 4;
    if (option == 8) {
        if (destination.special != 1 && left.special != 1) return -1;
        option = destination.width == 64 ? 3u : 2u;
    }
    if (destination.width != left.width || left.special == 2 || right.special == 1 ||
        (flags ? destination.special == 1 : destination.special == 2))
        return xc_error(ctx, "invalid extended arithmetic registers");
    if ((destination.width == 64 && right.width != ((option == 3 || option == 7) ? 64u : 32u)) ||
        (destination.width == 32 && right.width != 32))
        return xc_error(ctx, "extension does not match the source register width");
    if (amount > 4 && !ctx->unresolved) return xc_error(ctx, "extended arithmetic shift must be 0..4");
    word = UINT32_C(0x0b200000) | (destination.width == 64 ? UINT32_C(0x80000000) : 0) |
           (subtract << 30) | (flags << 29) | (right.code << 16) | (option << 13) |
           ((uint32_t)(amount & 7) << 10) | (left.code << 5) | destination.code;
    (void)explicit_amount;
    return xc_as_emit(ctx, word);
}

static int xc_as_condition(const char *text, unsigned *condition)
{
    static const char *names[] = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le"};
    unsigned index;
    if (xc_equal(text, "hs")) { *condition = 2; return 1; }
    if (xc_equal(text, "lo")) { *condition = 3; return 1; }
    for (index = 0; index < 14; ++index) if (xc_equal(text, names[index])) { *condition = index; return 1; }
    return 0;
}

static int xc_as_alias(xc_context *ctx, const xc_instruction *ins)
{
    xc_as_register destination, left, right;
    uint32_t word;
    unsigned condition, negate, wide, is_unsigned;
    if (xc_equal(ins->mnemonic, "cmpp")) {
        if (ins->count != 2 || !xc_as_register_parse(ins->operands[0], &left) ||
            !xc_as_register_parse(ins->operands[1], &right) || left.kind != 'g' || right.kind != 'g' ||
            left.width != 64 || right.width != 64 || left.special == 2 || right.special == 2)
            return xc_error(ctx, "CMPP requires two X registers or SP");
        word = UINT32_C(0xbac0001f) | (right.code << 16) | (left.code << 5);
        return xc_as_emit_form(ctx, word, 5608u); /* SUBPS with XZR destination. */
    }
    if (xc_equal(ins->mnemonic, "cset") || xc_equal(ins->mnemonic, "csetm")) {
        if (ins->count != 2 || !xc_as_register_parse(ins->operands[0], &destination) ||
            destination.kind != 'g' || destination.special == 1 || !xc_as_condition(ins->operands[1], &condition))
            return xc_error(ctx, "CSET/CSETM requires a general register and a condition other than AL/NV");
        word = xc_equal(ins->mnemonic, "cset") ? UINT32_C(0x1a9f07e0) : UINT32_C(0x5a9f03e0);
        word |= (destination.width == 64 ? UINT32_C(0x80000000) : 0) | ((condition ^ 1u) << 12) | destination.code;
        return xc_as_emit(ctx, word);
    }
    if (!(xc_equal(ins->mnemonic, "mul") || xc_equal(ins->mnemonic, "mneg") ||
          xc_equal(ins->mnemonic, "smull") || xc_equal(ins->mnemonic, "smnegl") ||
          xc_equal(ins->mnemonic, "umull") || xc_equal(ins->mnemonic, "umnegl"))) return -1;
    if (ins->count != 3 || !xc_as_register_parse(ins->operands[0], &destination) ||
        !xc_as_register_parse(ins->operands[1], &left) || !xc_as_register_parse(ins->operands[2], &right) ||
        destination.kind != 'g' || left.kind != 'g' || right.kind != 'g') return -1;
    if (destination.special == 1 || left.special == 1 || right.special == 1)
        return xc_error(ctx, "multiply operands cannot use SP");
    wide = strlen(ins->mnemonic) > 4;
    negate = xc_equal(ins->mnemonic, "mneg") || xc_equal(ins->mnemonic, "smnegl") || xc_equal(ins->mnemonic, "umnegl");
    is_unsigned = tolower((unsigned char)ins->mnemonic[0]) == 'u';
    if (wide) {
        if (destination.width != 64 || left.width != 32 || right.width != 32)
            return xc_error(ctx, "long multiply requires X destination and W sources");
        word = is_unsigned ? UINT32_C(0x9ba07c00) : UINT32_C(0x9b207c00);
    } else {
        if (destination.width != left.width || destination.width != right.width)
            return xc_error(ctx, "multiply register sizes must agree");
        word = UINT32_C(0x1b007c00) | (destination.width == 64 ? UINT32_C(0x80000000) : 0);
    }
    word |= (negate << 15) | (right.code << 16) | (left.code << 5) | destination.code;
    /* The public native decoder retains these long-multiply aliases as
     * opaque generated forms. Validate their exact canonical SMADDL/SMSUBL/
     * UMADDL/UMSUBL leaf rather than bypassing processor validation. */
    if (wide) return xc_as_emit_form(ctx, word, is_unsigned ? (negate ? 5725u : 5724u) : (negate ? 5720u : 5719u));
    return xc_as_emit(ctx, word);
}

static int xc_as_prefetch(xc_context *ctx, const char *text, unsigned *operation)
{
    static const char *names[] = {"pldl1keep", "pldl1strm", "pldl2keep", "pldl2strm", "pldl3keep", "pldl3strm",
                                 "plil1keep", "plil1strm", "plil2keep", "plil2strm", "plil3keep", "plil3strm",
                                 "pstl1keep", "pstl1strm", "pstl2keep", "pstl2strm", "pstl3keep", "pstl3strm"};
    unsigned index;
    uint64_t value;
    for (index = 0; index < 18; ++index) if (xc_equal(text, names[index])) {
        *operation = (index / 6) * 8 + index % 6; return 1;
    }
    if (!xc_as_eval(ctx, text, &value)) return 0;
    if (value > 31 && !ctx->unresolved) return xc_error(ctx, "prefetch operation must fit 5 bits");
    *operation = (unsigned)(value & 31); return 1;
}

static int xc_as_byte_vector(const char *text, unsigned *code, unsigned *lanes)
{
    char name[32], *end;
    unsigned long number;
    size_t length = strlen(text);
    while (length && isspace((unsigned char)*text)) { ++text; --length; }
    while (length && isspace((unsigned char)text[length - 1])) --length;
    if (length < 5 || length >= sizeof(name)) return 0;
    memcpy(name, text, length); name[length] = 0;
    if (tolower((unsigned char)name[0]) != 'v' || !isdigit((unsigned char)name[1])) return 0;
    number = strtoul(name + 1, &end, 10);
    if (number > 31 || *end++ != '.') return 0;
    if (xc_equal(end, "8b")) *lanes = 8;
    else if (xc_equal(end, "16b")) *lanes = 16;
    else return 0;
    *code = (unsigned)number; return 1;
}

static int xc_as_table(xc_context *ctx, const xc_instruction *ins)
{
    unsigned destination, index, destination_lanes, index_lanes, first = 0;
    unsigned count, code, lanes, item;
    char list[256], *inner, *parts[4], *range;
    size_t length;
    int split;
    uint32_t word;
    if (!(xc_equal(ins->mnemonic, "tbl") || xc_equal(ins->mnemonic, "tbx")) || ins->count != 3) return -1;
    if (!xc_as_byte_vector(ins->operands[0], &destination, &destination_lanes)) return -1;
    if (!xc_as_byte_vector(ins->operands[2], &index, &index_lanes) || destination_lanes != index_lanes)
        return xc_error(ctx, "TBL/TBX destination and index must have the same byte-vector size");
    length = strlen(ins->operands[1]);
    if (length >= sizeof(list)) return xc_error(ctx, "TBL/TBX register list is too long");
    memcpy(list, ins->operands[1], length + 1); inner = xc_trim(list); length = strlen(inner);
    if (length < 2 || *inner != '{' || inner[length - 1] != '}')
        return xc_error(ctx, "TBL/TBX requires a vector register list");
    inner[length - 1] = 0; ++inner;
    split = xc_split(inner, parts, 4);
    if (split < 1) return xc_error(ctx, "TBL/TBX requires one to four table vectors");
    count = (unsigned)split;
    range = count == 1 ? strchr(parts[0], '-') : NULL;
    if (range) {
        *range++ = 0;
        if (!xc_as_byte_vector(parts[0], &first, &lanes) || lanes != 16 ||
            !xc_as_byte_vector(range, &code, &lanes) || lanes != 16)
            return xc_error(ctx, "TBL/TBX table vectors must use .16B");
        count = ((code - first) & 31u) + 1u;
        if (count > 4) return xc_error(ctx, "TBL/TBX requires one to four consecutive table vectors");
    } else {
        for (item = 0; item < count; ++item) {
            if (!xc_as_byte_vector(parts[item], &code, &lanes) || lanes != 16)
                return xc_error(ctx, "TBL/TBX table vectors must use .16B");
            if (!item) first = code;
            if (code != ((first + item) & 31u))
                return xc_error(ctx, "TBL/TBX table vectors must be consecutive modulo32");
        }
    }
    word = UINT32_C(0x0e000000) | ((destination_lanes == 16 ? 1u : 0u) << 30) |
           (index << 16) | ((count - 1u) << 13) |
           ((unsigned)(xc_equal(ins->mnemonic, "tbx") != 0) << 12) | (first << 5) | destination;
    return xc_as_emit(ctx, word);
}

static int xc_as_memory(xc_context *ctx, const xc_instruction *ins)
{
    xc_as_register target = {0}, base, index;
    unsigned load, size, opc, vector = 0, option = 3, prefetch, operation = 0;
    uint64_t amount = 0;
    int count, parsed, explicit_amount = 0;
    char memory[256], *parts[4], *inner;
    size_t length;
    uint32_t word;
    prefetch = (unsigned)(xc_equal(ins->mnemonic, "prfm") != 0);
    if (ins->count != 2 ||
        !(prefetch || xc_equal(ins->mnemonic, "ldr") || xc_equal(ins->mnemonic, "str") ||
          xc_equal(ins->mnemonic, "ldrb") || xc_equal(ins->mnemonic, "strb") ||
          xc_equal(ins->mnemonic, "ldrh") || xc_equal(ins->mnemonic, "strh") ||
          xc_equal(ins->mnemonic, "ldrsb") || xc_equal(ins->mnemonic, "ldrsh") || xc_equal(ins->mnemonic, "ldrsw"))) return -1;
    if (prefetch) {
        if (!xc_as_prefetch(ctx, ins->operands[0], &operation)) return 0;
        size = 3; opc = 2;
    } else {
        if (!xc_as_register_parse(ins->operands[0], &target)) return -1;
        if (target.special == 1) return xc_error(ctx, "load/store target cannot use SP");
        load = tolower((unsigned char)ins->mnemonic[0]) == 'l';
        if (xc_equal(ins->mnemonic, "ldrsb") || xc_equal(ins->mnemonic, "ldrsh") || xc_equal(ins->mnemonic, "ldrsw")) {
            if (target.kind != 'g' || (xc_equal(ins->mnemonic, "ldrsw") && target.width != 64)) return xc_error(ctx, "invalid signed-load destination");
            size = xc_equal(ins->mnemonic, "ldrsb") ? 0u : xc_equal(ins->mnemonic, "ldrsh") ? 1u : 2u;
            opc = target.width == 64 ? 2u : 3u;
        } else if (strlen(ins->mnemonic) == 4) {
            if (target.kind != 'g' || target.width != 32) return xc_error(ctx, "byte/halfword load/store requires a W register");
            size = tolower((unsigned char)ins->mnemonic[3]) == 'b' ? 0u : 1u; opc = load;
        } else {
            size = target.width == 8 ? 0u : target.width == 16 ? 1u : target.width == 32 ? 2u : target.width == 64 ? 3u : 4u;
            vector = target.kind == 'v'; opc = load;
            if (size == 4) { size = 0; opc += 2; }
        }
        operation = target.code;
    }
    length = strlen(ins->operands[1]);
    if (length >= sizeof(memory)) return xc_error(ctx, "memory operand is too long");
    memcpy(memory, ins->operands[1], length + 1); inner = xc_trim(memory);
    if (*inner != '[') {
        uint64_t target_address, displacement;
        if (!prefetch) return -1;
        if (!xc_as_eval(ctx, inner, &target_address)) return 0;
        displacement = target_address - ctx->pc;
        if (!ctx->unresolved && ((displacement & 3) || (int64_t)displacement < -INT64_C(1048576) || (int64_t)displacement > INT64_C(1048572)))
            return xc_error(ctx, "literal prefetch target is unaligned or out of range");
        return xc_as_emit(ctx, UINT32_C(0xd8000000) | ((uint32_t)((displacement >> 2) & 0x7ffff) << 5) | operation);
    }
    length = strlen(inner);
    if (length < 2 || inner[length - 1] != ']') return -1;
    inner[length - 1] = 0; ++inner;
    count = xc_split(inner, parts, 4);
    if (count < 0) return xc_error(ctx, "malformed memory operand");
    if (count < 1 || !xc_as_register_parse(parts[0], &base) || base.kind != 'g' || base.width != 64 || base.special == 2)
        return xc_error(ctx, "memory base must be X0..X30 or SP");
    if (count < 2 || !xc_as_register_parse(parts[1], &index)) {
        uint64_t displacement = 0;
        if (!prefetch) return -1;
        if (count > 2) return -1;
        if (count == 2 && !xc_as_eval(ctx, parts[1], &displacement)) return 0;
        if (!ctx->unresolved && ((displacement & 7) || displacement > 32760))
            return xc_error(ctx, "unsigned prefetch offset must be 0..32760 and divisible by 8");
        return xc_as_emit(ctx, UINT32_C(0xf9800000) | ((uint32_t)((displacement >> 3) & 4095) << 10) | (base.code << 5) | operation);
    }
    if (count > 3 || index.kind != 'g' || index.special == 1) return xc_error(ctx, "invalid memory index register");
    if (count == 3) {
        parsed = xc_as_extension(ctx, parts[2], &option, &amount, &explicit_amount);
        if (parsed < 0) return xc_error(ctx, "memory index extension must be LSL, UXTW, SXTW or SXTX");
        if (!parsed) return 0;
        if (option == 8) option = 3;
    }
    if ((option != 2 && option != 3 && option != 6 && option != 7) ||
        index.width != ((option == 2 || option == 6) ? 32u : 64u))
        return xc_error(ctx, "memory index extension does not match its register width");
    { unsigned shift = !prefetch && vector && target.width == 128 ? 4u : size;
      if (!ctx->unresolved && amount != 0 && amount != shift) return xc_error(ctx, "memory index shift must be zero or the access-size shift");
      word = UINT32_C(0x38200800) | (size << 30) | (vector << 26) | (opc << 22) |
             (index.code << 16) | (option << 13) | ((unsigned)(explicit_amount && amount == shift) << 12) |
             (base.code << 5) | operation;
    }
    return xc_as_emit(ctx, word);
}

/* FMOV expands imm8 to sign * (16 + fraction) * 2^(exponent - 7).
 * Compare normalized decimals exactly without depending on the host locale. */
static int xc_as_float_constant(xc_context *ctx, const xc_instruction *ins)
{
    xc_as_register rd;
    xc_decimal_number value;
    size_t end;
    const char *text;
    unsigned imm, type;
    if (!xc_equal(ins->mnemonic, "fmov") || ins->count != 2 || !xc_as_register_parse(ins->operands[0], &rd) ||
        rd.kind != 'v' || rd.width < 16 || rd.width > 64) return -1;
    text = ins->operands[1];
    if (*text == '#') ++text;
    while (isspace((unsigned char)*text)) ++text;
    if (!xc_decimal_parse(text, 0, &value, &end) || text[end]) return -1;
    type = rd.width == 16 ? 3u : rd.width == 64;
    if (!value.coefficient) {
        /* Decimal comparison normalizes both zeros. The zero register
         * can only produce positive zero, so check the original sign. */
        if (*text == '-') return xc_error(ctx, "FMOV immediate is not representable");
        return xc_as_emit(ctx, (rd.width == 64 ? UINT32_C(0x9e6703e0) : rd.width == 32 ? UINT32_C(0x1e2703e0) : UINT32_C(0x1ee703e0)) | rd.code);
    }
    for (imm = 0; imm < 128; ++imm) {
        uint64_t coefficient = (UINT64_C(78125) * (16u + (imm & 15u))) << ((imm >> 4) ^ 4u);
        int power = -7;
        while (coefficient % 10 == 0) { coefficient /= 10; ++power; }
        if (value.coefficient == coefficient && value.power == power)
            return xc_as_emit(ctx, UINT32_C(0x1e201000) | (type << 22) | ((imm | (value.negative ? 128u : 0u)) << 13) | rd.code);
    }
    return xc_error(ctx, "FMOV immediate is not representable");
}

static int xc_as_compare_float(xc_context *ctx, const xc_instruction *ins)
{
    xc_as_register a, b;
    uint64_t nzcv, number;
    unsigned cond, type;
    const int signal = xc_equal(ins->mnemonic, "fccmpe");
    if (!signal && !xc_equal(ins->mnemonic, "fccmp")) return -1;
    if (ins->count != 4 || !xc_as_register_parse(ins->operands[0], &a) || !xc_as_register_parse(ins->operands[1], &b) ||
        a.kind != 'v' || b.kind != 'v' || a.width != b.width || a.width < 16 || a.width > 64)
        return xc_error(ctx, "FCCMP requires matching H, S or D registers, NZCV and condition");
    if (!xc_as_eval(ctx, ins->operands[2], &nzcv)) return 0;
    if (nzcv > 15 && !ctx->unresolved) return xc_error(ctx, "NZCV must fit four bits");
    if (xc_equal(ins->operands[3], "al")) cond = 14;
    else if (xc_equal(ins->operands[3], "nv")) cond = 15;
    else if (!xc_as_condition(ins->operands[3], &cond)) {
        if (!xc_as_eval(ctx, ins->operands[3], &number)) return 0;
        if (number > 15 && !ctx->unresolved) return xc_error(ctx, "condition must fit four bits");
        cond = (unsigned)(number & 15);
    }
    type = a.width == 16 ? 3u : a.width == 64;
    return xc_as_emit(ctx, UINT32_C(0x1e200400) | (type << 22) | (b.code << 16) | (cond << 12) |
                           (a.code << 5) | ((unsigned)signal << 4) | (unsigned)(nzcv & 15));
}

static int xc_as_pair_exchange(xc_context *ctx, const xc_instruction *ins)
{
    const char *name = ins->mnemonic;
    const int acquire = xc_equal(name, "caspa") || xc_equal(name, "caspal");
    const int release = xc_equal(name, "caspl") || xc_equal(name, "caspal");
    xc_as_register r[4], base;
    char address[64], *inside, *comma;
    size_t n;
    uint64_t offset;
    unsigned i;
    if (!acquire && !release && !xc_equal(name, "casp")) return -1;
    if (ins->count != 5) return xc_error(ctx, "CASP requires two pairs and a base address");
    for (i = 0; i < 4; ++i) {
        if (!xc_as_register_parse(ins->operands[i], &r[i]) || r[i].kind != 'g' || r[i].special == 1 ||
            r[i].width != r[0].width || (r[i].code & 1u) != (i & 1u) || ((i & 1u) && r[i].code != r[i - 1].code + 1u))
            return xc_error(ctx, "CASP pairs must be consecutive even/odd registers of the same width");
    }
    n = strlen(ins->operands[4]);
    if (n < 3 || n >= sizeof(address) || ins->operands[4][0] != '[' || ins->operands[4][n - 1] != ']')
        return xc_error(ctx, "CASP requires [Xn] or [SP]");
    memcpy(address, ins->operands[4] + 1, n - 2);
    address[n - 2] = 0;
    inside = xc_trim(address);
    comma = strchr(inside, ',');
    if (comma) {
        *comma++ = 0;
        if (!xc_as_eval(ctx, comma, &offset)) return 0;
        if (offset && !ctx->unresolved) return xc_error(ctx, "CASP does not allow an offset");
    }
    if (!xc_as_register_parse(inside, &base) || base.kind != 'g' || base.width != 64 || base.special == 2)
        return xc_error(ctx, "CASP base must be X0..X30 or SP");
    return xc_as_emit(ctx, UINT32_C(0x08207c00) | ((unsigned)(r[0].width == 64) << 30) | ((unsigned)acquire << 22) |
                           (r[0].code << 16) | ((unsigned)release << 15) | (base.code << 5) | r[2].code);
}

static int xc_as_common_alias(xc_context *ctx, const xc_instruction *ins)
{
    const char *name = ins->mnemonic;
    xc_as_register a, b;
    uint64_t lsb, width;
    if (ins->count == 3 && (xc_equal(name, "cmp") || xc_equal(name, "cmn"))) {
        xc_instruction arithmetic = *ins;
        if (!xc_as_register_parse(ins->operands[0], &a) || a.kind != 'g') return -1;
        arithmetic.mnemonic = xc_equal(name, "cmp") ? "subs" : "adds";
        arithmetic.operands[0] = a.width == 64 ? "xzr" : "wzr";
        memcpy(arithmetic.operands + 1, ins->operands, 3 * sizeof(char *));
        arithmetic.count = 4;
        return xc_as_add_extended(ctx, &arithmetic);
    }
    if (xc_equal(name, "uxtb") || xc_equal(name, "uxth")) {
        if (ins->count != 2 || !xc_as_register_parse(ins->operands[0], &a) || !xc_as_register_parse(ins->operands[1], &b) ||
            a.kind != 'g' || b.kind != 'g' || b.width != 32 || a.special == 1 || b.special == 1)
            return xc_error(ctx, "UXTB/UXTH requires a general destination and a W source");
        return xc_as_emit(ctx, UINT32_C(0x53000000) | ((xc_equal(name, "uxtb") ? 7u : 15u) << 10) | (b.code << 5) | a.code);
    }
    if (xc_equal(name, "bfc")) {
        if (ins->count != 3 || !xc_as_register_parse(ins->operands[0], &a) || a.kind != 'g' || a.special == 1)
            return xc_error(ctx, "BFC requires a general register, start and width");
        if (!xc_as_eval(ctx, ins->operands[1], &lsb) || !xc_as_eval(ctx, ins->operands[2], &width)) return 0;
        if (!ctx->unresolved && (lsb >= a.width || !width || width > a.width - lsb))
            return xc_error(ctx, "bit field must fit the register");
        return xc_as_emit(ctx, (a.width == 64 ? UINT32_C(0xb34003e0) : UINT32_C(0x330003e0)) |
                               (((unsigned)-lsb & (a.width - 1u)) << 16) | (((unsigned)(width - 1) & (a.width - 1u)) << 10) | a.code);
    }
    if ((xc_equal(name, "ic") || xc_equal(name, "dc")) && ins->count) {
        static const struct { const char *operation; uint32_t word; } cache[] = {
            {"ialluis", 0xd508711f}, {"iallu", 0xd508751f}, {"ivau", 0xd50b7520},
            {"ivac", 0xd5087620}, {"isw", 0xd5087640}, {"csw", 0xd5087a40}, {"cisw", 0xd5087e40},
            {"cvau", 0xd50b7b20}, {"cvac", 0xd50b7a20}, {"civac", 0xd50b7e20}, {"zva", 0xd50b7420},
            {"cvap", 0xd50b7c20}, {"cvadp", 0xd50b7d20}
        };
        unsigned i;
        for (i = 0; i < sizeof(cache) / sizeof(cache[0]); ++i) {
            if ((i < 3) != xc_equal(name, "ic") || !xc_equal(cache[i].operation, ins->operands[0])) continue;
            if (i < 2) {
                if (ins->count != 1) return xc_error(ctx, "unexpected IC register");
                return xc_as_emit(ctx, cache[i].word);
            }
            if (ins->count != 2 || !xc_as_register_parse(ins->operands[1], &a) || a.kind != 'g' || a.width != 64 || a.special == 1)
                return xc_error(ctx, "cache maintenance requires an X register");
            return xc_as_emit(ctx, cache[i].word | a.code);
        }
    }
    return -1;
}

static int xc_arm_scalar_extra(xc_context *ctx, const xc_instruction *ins)
{
    int result;
    uint64_t immediate;
    uint32_t word;
    if (ctx->mode != CDISASM_ARM_MODE_A64 || ins->width == 1) return -1;
    result = xc_as_float_constant(ctx, ins); if (result != -1) return result;
    result = xc_as_compare_float(ctx, ins); if (result != -1) return result;
    result = xc_as_pair_exchange(ctx, ins); if (result != -1) return result;
    result = xc_as_common_alias(ctx, ins); if (result != -1) return result;
    result = xc_as_add_extended(ctx, ins); if (result != -1) return result;
    result = xc_as_alias(ctx, ins); if (result != -1) return result;
    result = xc_as_table(ctx, ins); if (result != -1) return result;
    result = xc_as_memory(ctx, ins); if (result != -1) return result;
    if (xc_equal(ins->mnemonic, "clrex")) {
        if (ins->count > 1) return xc_error(ctx, "CLREX takes at most one option");
        immediate = 15;
        if (ins->count && !xc_as_eval(ctx, ins->operands[0], &immediate)) return 0;
        if (immediate > 15 && !ctx->unresolved) return xc_error(ctx, "CLREX option must fit 4 bits");
        word = UINT32_C(0xd503305f) | ((uint32_t)(immediate & 15) << 8);
    } else if (xc_equal(ins->mnemonic, "dcps1") || xc_equal(ins->mnemonic, "dcps2") || xc_equal(ins->mnemonic, "dcps3")) {
        if (ins->count > 1) return xc_error(ctx, "DCPS takes at most one immediate");
        immediate = 0;
        if (ins->count && !xc_as_eval(ctx, ins->operands[0], &immediate)) return 0;
        if (immediate > 65535 && !ctx->unresolved) return xc_error(ctx, "DCPS immediate must fit 16 bits");
        word = UINT32_C(0xd4a00000) | ((uint32_t)(immediate & 65535) << 5) | (unsigned)(ins->mnemonic[4] - '0');
    } else if (xc_equal(ins->mnemonic, "hint")) {
        if (ins->count != 1) return xc_error(ctx, "HINT requires one immediate");
        if (!xc_as_eval(ctx, ins->operands[0], &immediate)) return 0;
        if (immediate > 127 && !ctx->unresolved) return xc_error(ctx, "HINT immediate must fit 7 bits");
        word = UINT32_C(0xd503201f) | ((uint32_t)(immediate & 127) << 5);
    } else return -1;
    return xc_as_emit(ctx, word);
}
