/* Native spellings absent from the generated format recipes. VFP fields,
 * barrier options, and SVE copy fields were checked with LLVM's assembler;
 * the core still validates the selected CPU on emission. */
static int xc_arm_native_zregister(const char *text, unsigned *number, unsigned *size)
{
    unsigned value = 0;
    if (tolower((unsigned char)*text++) != 'z' || !isdigit((unsigned char)*text)) return 0;
    do {
        value = value * 10 + (unsigned)(*text++ - '0');
        if (value > 31) return 0;
    } while (isdigit((unsigned char)*text));
    if (*text++ != '.' || !*text || text[1]) return 0;
    switch (tolower((unsigned char)*text)) {
    case 'b': *size = 0; break;
    case 'h': *size = 1; break;
    case 's': *size = 2; break;
    case 'd': *size = 3; break;
    default: return 0;
    }
    *number = value;
    return 1;
}

static int xc_arm_native_sve_copy(xc_context *ctx, const xc_instruction *ins)
{
    unsigned destination, size, predicate = 0, merging = 0, shift = 0, bits;
    const char *source, *cursor;
    uint64_t value, mask, lane, signed_lane;
    uint32_t word;
    int predicated;
    if (ctx->mode != CDISASM_ARM_MODE_A64 ||
        (!xc_equal(ins->mnemonic,"cpy") && !xc_equal(ins->mnemonic,"mov") && !xc_equal(ins->mnemonic,"dup")) ||
        ins->count < 2 || ins->count > 4 ||
        !xc_arm_native_zregister(ins->operands[0],&destination,&size)) return -1;
    predicated = ins->count >= 3 && tolower((unsigned char)ins->operands[1][0]) == 'p';
    if (predicated) {
        if (xc_equal(ins->mnemonic,"dup")) return -1;
        cursor = ins->operands[1] + 1;
        if (!isdigit((unsigned char)*cursor)) return -1;
        do {
            predicate = predicate * 10 + (unsigned)(*cursor++ - '0');
            if (predicate > 15) return -1;
        } while (isdigit((unsigned char)*cursor));
        if (*cursor++ != '/' || !*cursor || cursor[1]) return -1;
        if (tolower((unsigned char)*cursor) == 'm') merging = 1;
        else if (tolower((unsigned char)*cursor) != 'z') return -1;
    } else if (ins->count != 2 || xc_equal(ins->mnemonic,"cpy")) return -1;
    source = ins->operands[predicated ? 2 : 1];
    if (xc_equal(source,"sp") || xc_equal(source,"wsp")) {
        if (ins->count != (predicated ? 3u : 2u) ||
            (size == 3 ? !xc_equal(source,"sp") : !xc_equal(source,"wsp")) ||
            (predicated && (!merging || predicate > 7))) return -1;
        if (ins->width == 1) return xc_error(ctx,"SVE copy has no 16-bit encoding");
        word = (predicated ? UINT32_C(0x0528a000) : UINT32_C(0x05203800)) |
               (size << 22) | (predicate << 10) | UINT32_C(0x3e0) | destination;
        ctx->catalog_verified = false;
        return xc_emit(ctx,word,4);
    }
    /* Unpredicated immediate DUP/MOV and all register forms retain their
     * existing encoders. The missing CPY immediate spelling is predicated. */
    if (!predicated || *source != '#') return -1;
    if (ins->width == 1) return xc_error(ctx,"SVE copy has no 16-bit encoding");
    if (ins->count == 4) {
        char control[96], *amount;
        uint64_t shift_value;
        size_t length = strlen(ins->operands[3]);
        if (length >= sizeof(control)) return -1;
        memcpy(control,ins->operands[3],length + 1);
        amount = control;
        while (*amount && !isspace((unsigned char)*amount)) ++amount;
        if (!*amount) return -1;
        *amount++ = 0;
        if (!xc_equal(control,"lsl")) return -1;
        amount = xc_trim(amount);
        if (*amount == '#') ++amount;
        if (!xc_eval(ctx,amount,&shift_value)) return 0;
        if (shift_value != 0 && shift_value != 8) return xc_error(ctx,"SVE copy shift must be 0 or 8");
        shift = (unsigned)shift_value;
        if (shift && size == 0) return xc_error(ctx,"byte SVE copy cannot shift its immediate");
    }
    if (!xc_eval(ctx,source + 1,&value)) return 0;
    if (shift && value > 255 && value < UINT64_C(0xffffffffffffff80)) {
        if (ctx->final) return xc_error(ctx,"shifted SVE copy immediate must fit 8 bits");
        value = 0;
    }
    bits = 8u << size;
    mask = bits == 64 ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
    if (bits != 64 && value > mask && value < ~(mask >> 1)) {
        if (ctx->final) return xc_error(ctx,"SVE copy immediate exceeds the lane width");
        value = 0;
    }
    lane = (value << shift) & mask;
    signed_lane = lane;
    if (bits != 64 && (lane & (UINT64_C(1) << (bits - 1)))) signed_lane |= ~mask;
    if (!shift) {
        if (signed_lane <= 127 || signed_lane >= UINT64_C(0xffffffffffffff80)) shift = 0;
        else if (bits > 8 && !(signed_lane & 255)) shift = 8;
        else {
            if (ctx->final) return xc_error(ctx,"SVE copy immediate must fit signed imm8, optionally shifted by 8");
            signed_lane = 0;
        }
    }
    value = shift ? signed_lane >> 8 : signed_lane;
    if (shift && (signed_lane >> 63)) value |= UINT64_C(0xff00000000000000);
    if (value > 127 && value < UINT64_C(0xffffffffffffff80)) {
        if (ctx->final) return xc_error(ctx,"SVE copy immediate must fit signed imm8, optionally shifted by 8");
        value = 0;
    }
    word = UINT32_C(0x05100000) | (size << 22) | (predicate << 16) | (merging << 14) |
           (shift ? UINT32_C(0x2000) : 0) | ((uint32_t)(value & 255) << 5) | destination;
    ctx->catalog_verified = false;
    return xc_emit(ctx,word,4);
}

static int xc_arm_native_vfp_condition(const char *mnemonic, const char *base, unsigned *condition)
{
    static const char *const names[] = {
        "eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
        "hi", "ls", "ge", "lt", "gt", "le", "al"
    };
    size_t length = strlen(base), index;
    for (index = 0; index < length; ++index)
        if (!mnemonic[index] || tolower((unsigned char)mnemonic[index]) != base[index]) return 0;
    mnemonic += length;
    *condition = 14;
    if (!*mnemonic) return 1;
    if (*mnemonic == '.') ++mnemonic;
    if (xc_equal(mnemonic,"hs")) { *condition = 2; return 1; }
    if (xc_equal(mnemonic,"lo")) { *condition = 3; return 1; }
    for (index = 0; index < sizeof(names) / sizeof(names[0]); ++index)
        if (xc_equal(mnemonic,names[index])) { *condition = (unsigned)index; return 1; }
    return 0; /* Precision suffixes belong to the existing typed recipes. */
}

static int xc_arm_native_vfp_register(const char *text, unsigned *number, int *double_precision)
{
    unsigned value = 0;
    while (isspace((unsigned char)*text)) ++text;
    *double_precision = tolower((unsigned char)*text) == 'd';
    if (!*double_precision && tolower((unsigned char)*text) != 's') return 0;
    ++text;
    if (!isdigit((unsigned char)*text)) return 0;
    do {
        value = value * 10 + (unsigned)(*text++ - '0');
        if (value > 31) return 0;
    } while (isdigit((unsigned char)*text));
    while (isspace((unsigned char)*text)) ++text;
    if (*text) return 0;
    *number = value;
    return 1;
}

static int xc_arm_native_vfp_text(const char *text)
{
    while (isspace((unsigned char)*text)) ++text;
    return (tolower((unsigned char)text[0]) == 's' || tolower((unsigned char)text[0]) == 'd') &&
           isdigit((unsigned char)text[1]);
}

static int xc_arm_native_word(xc_context *ctx, uint32_t word)
{
    ctx->catalog_verified = false;
    if (ctx->mode == CDISASM_ARM_MODE_T32)
        return xc_emit(ctx,word >> 16,2) && xc_emit(ctx,word & UINT32_C(65535),2);
    return xc_emit(ctx,word,4);
}

static int xc_arm_list_reg(const char **at, char type, unsigned *index)
{
    const char *p = *at;
    while (isspace((unsigned char)*p)) ++p;
    if (tolower((unsigned char)*p) != type || !isdigit((unsigned char)p[1])) return 0;
    ++p;
    unsigned n = 0;
    while (isdigit((unsigned char)*p)) {
        n = n * 10u + (unsigned)(*p++ - '0');
        if (n > (type == 'q' ? 15u : 31u)) return 0;
    }
    while (isspace((unsigned char)*p)) ++p;
    *at = p;
    *index = n;
    return 1;
}

static int xc_arm_stack_list(xc_context *ctx, const xc_instruction *ins, unsigned cond, int pop)
{
    if (ins->count != 1 || ins->width == 1 || (ctx->mode == CDISASM_ARM_MODE_T32 && cond != 14u))
        return xc_error(ctx, "expected a VFP register list");
    const char *p = ins->operands[0];
    if (*p++ != '{') return xc_error(ctx, "expected '{' before VFP register list");
    while (isspace((unsigned char)*p)) ++p;
    char type = (char)tolower((unsigned char)*p);
    unsigned first, last;
    if ((type != 's' && type != 'd') || !xc_arm_list_reg(&p, type, &first)) return xc_error(ctx, "expected S or D register");
    last = first;
    while (*p == ',' || *p == '-') {
        int range = *p++ == '-';
        unsigned next;
        if (!xc_arm_list_reg(&p, type, &next) || next <= last || (!range && next != last + 1u))
            return xc_error(ctx, "expected consecutive VFP registers");
        last = next;
    }
    if (*p != '}' || p[1] || (type == 'd' && last - first >= 16u)) return xc_error(ctx, "invalid VFP register list");
    unsigned vd = type == 'd' ? first : first >> 1;
    unsigned high = type == 'd' ? first >> 4 : first & 1u;
    unsigned count = (last - first + 1u) * (type == 'd' ? 2u : 1u);
    uint32_t word = pop ? UINT32_C(0x0cbd0a00) : UINT32_C(0x0d2d0a00);
    return xc_arm_native_word(ctx, (cond << 28) | word | (high << 22) | ((vd & 15u) << 12) | (type == 'd' ? 256u : 0u) | count);
}

static int xc_arm_native_vext(xc_context *ctx, const xc_instruction *ins)
{
    if (ins->count != 4 || ins->width == 1) return xc_error(ctx, "VEXT requires three vectors and an immediate");
    char type = (char)tolower((unsigned char)ins->operands[0][0]);
    unsigned regs[3];
    for (unsigned i = 0; i < 3u; ++i) {
        const char *text = ins->operands[i];
        if ((type != 'q' && type != 'd') || !xc_arm_list_reg(&text, type, &regs[i]) || *text)
            return xc_error(ctx, "VEXT requires matching D or Q registers");
        if (type == 'q') regs[i] *= 2u;
    }
    const char *amount = ins->operands[3];
    uint64_t value;
    if (!xc_eval(ctx, amount + (*amount == '#'), &value)) return 0;
    if (ctx->final && value >= (type == 'q' ? 16u : 8u)) return xc_error(ctx, "VEXT offset exceeds vector width");
    uint32_t word = ctx->mode == CDISASM_ARM_MODE_T32 ? UINT32_C(0xefb00000) : UINT32_C(0xf2b00000);
    word |= ((regs[0] & 15u) << 12) | ((regs[0] & 16u) << 18) | ((regs[1] & 15u) << 16) | ((regs[1] & 16u) << 3);
    word |= (regs[2] & 15u) | ((regs[2] & 16u) << 1) | (type == 'q' ? 64u : 0u) | (((unsigned)value & 15u) << 8);
    return xc_arm_native_word(ctx, word);
}


/* Returns -1 for a different spelling/form, 0 on a malformed recognized
 * instruction, and 1 after emitting one instruction. */
static int xc_arm_native_vfp_barrier(xc_context *ctx, const xc_instruction *ins)
{
    static const struct { const char *name; unsigned value; } options[] = {
        {"sy",15}, {"st",14}, {"ld",13}, {"ish",11}, {"ishst",10}, {"ishld",9},
        {"nsh",7}, {"nshst",6}, {"nshld",5}, {"osh",3}, {"oshst",2}, {"oshld",1}
    };
    unsigned condition, destination, source;
    int destination_double, source_double, square_root;
    uint32_t word;
    if (ctx->mode == CDISASM_ARM_MODE_A64) return xc_arm_native_sve_copy(ctx,ins);
    if (ctx->mode != CDISASM_ARM_MODE_A32 && ctx->mode != CDISASM_ARM_MODE_T32) return -1;
    if (xc_arm_native_vfp_condition(ins->mnemonic, "vpush", &condition)) return xc_arm_stack_list(ctx, ins, condition, 0);
    if (xc_arm_native_vfp_condition(ins->mnemonic, "vpop", &condition)) return xc_arm_stack_list(ctx, ins, condition, 1);
    if (xc_equal(ins->mnemonic, "vext.8")) return xc_arm_native_vext(ctx, ins);
    if (xc_arm_native_vfp_condition(ins->mnemonic, "vmrs", &condition) && ins->count == 2 &&
        xc_equal(ins->operands[0], "APSR_nzcv") && xc_equal(ins->operands[1], "fpscr")) {
        if (ins->width == 1 || (ctx->mode == CDISASM_ARM_MODE_T32 && condition != 14u)) return xc_error(ctx, "invalid VMRS encoding");
        return xc_arm_native_word(ctx, (condition << 28) | UINT32_C(0x0ef1fa10));
    }
    if (xc_equal(ins->mnemonic,"dsb") || xc_equal(ins->mnemonic,"dmb")) {
        uint64_t option = 15;
        size_t index;
        if (ins->width == 1) return xc_error(ctx,"DSB/DMB have no 16-bit encoding");
        if (ins->count > 1) return xc_error(ctx,"DSB/DMB require zero or one barrier option");
        if (ins->count) {
            for (index = 0; index < sizeof(options) / sizeof(options[0]); ++index)
                if (xc_equal(ins->operands[0],options[index].name)) { option = options[index].value; break; }
            if (index == sizeof(options) / sizeof(options[0]) && !xc_eval(ctx,ins->operands[0],&option)) return 0;
            if (ctx->final && option > 15) return xc_error(ctx,"DSB/DMB option must be within 0..15");
        }
        if (ctx->mode == CDISASM_ARM_MODE_A32)
            word = (xc_equal(ins->mnemonic,"dsb") ? UINT32_C(0xf57ff040) : UINT32_C(0xf57ff050)) | (uint32_t)(option & 15);
        else
            word = (xc_equal(ins->mnemonic,"dsb") ? UINT32_C(0xf3bf8f40) : UINT32_C(0xf3bf8f50)) | (uint32_t)(option & 15);
        return xc_arm_native_word(ctx,word);
    }
    square_root = xc_arm_native_vfp_condition(ins->mnemonic,"vsqrt",&condition);
    if (!square_root && !xc_arm_native_vfp_condition(ins->mnemonic,"vmov",&condition)) return -1;
    if (ins->count != 2) {
        if (!square_root) return -1; /* Core-register and lane VMOV forms use other recipes. */
        return xc_error(ctx,"VSQRT requires two S or D registers");
    }
    if (!square_root && (!xc_arm_native_vfp_text(ins->operands[0]) || !xc_arm_native_vfp_text(ins->operands[1]))) return -1;
    if (!xc_arm_native_vfp_register(ins->operands[0],&destination,&destination_double) ||
        !xc_arm_native_vfp_register(ins->operands[1],&source,&source_double) || destination_double != source_double)
        return xc_error(ctx,"VFP VMOV/VSQRT require equally sized S0..S31 or D0..D31 registers");
    if (ins->width == 1) return xc_error(ctx,"VFP VMOV/VSQRT have no 16-bit encoding");
    if (ctx->mode == CDISASM_ARM_MODE_T32 && condition != 14)
        return xc_error(ctx,"conditional Thumb VFP instructions require an IT block");
    word = (condition << 28) | (square_root ? UINT32_C(0x0eb10ac0) : UINT32_C(0x0eb00a40));
    if (destination_double)
        word |= UINT32_C(0x100) | ((destination & 15) << 12) | ((destination >> 4) << 22) |
                (source & 15) | ((source >> 4) << 5);
    else
        word |= ((destination >> 1) << 12) | ((destination & 1) << 22) |
                (source >> 1) | ((source & 1) << 5);
    return xc_arm_native_word(ctx,word);
}
