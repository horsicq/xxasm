/* Explicit operands on string instructions describe fixed implicit locations.
 * Validate them before using the catalog's operand-free encoding recipes. */
static bool xe_string_normalize(xc_context *ctx, xc_instruction *ins, xe_operand *ops)
{
    enum { XE_STRING_SI, XE_STRING_DI, XE_STRING_ACC, XE_STRING_DX };
    static const struct {
        const char *prefix;
        size_t length;
        unsigned first, second;
    } families[] = {
        {"movs",4,XE_STRING_DI,XE_STRING_SI},
        {"cmps",4,XE_STRING_SI,XE_STRING_DI},
        {"lods",4,XE_STRING_ACC,XE_STRING_SI},
        {"stos",4,XE_STRING_DI,XE_STRING_ACC},
        {"scas",4,XE_STRING_ACC,XE_STRING_DI},
        {"ins",3,XE_STRING_DI,XE_STRING_DX},
        {"outs",4,XE_STRING_DX,XE_STRING_SI}
    };
    size_t family, length = strlen(ins->mnemonic);
    unsigned operand;
    int bits, address = ins->address_size, segment = ins->segment;
    for (family = 0; family < sizeof(families) / sizeof(families[0]); ++family)
        if (length == families[family].length + 1 &&
            !strncmp(ins->mnemonic, families[family].prefix, families[family].length)) break;
    if (family == sizeof(families) / sizeof(families[0])) return false;
    switch (ins->mnemonic[length - 1]) {
    case 'b': bits = 8; break;
    case 'w': bits = 16; break;
    case 'd': bits = 32; break;
    case 'q': bits = 64; break;
    default: return false;
    }
    if (!ins->count) return true;
    if (ins->count != 2 || (bits == 64 && ctx->mode != 64)) return false;
    for (operand = 0; operand < 2; ++operand) {
        const xe_operand *op = &ops[operand];
        unsigned role = operand ? families[family].second : families[family].first;
        if (op->far || op->mask || op->zero || op->broadcast || op->round >= 0 || op->sae || op->dfv >= 0) return false;
        if (role == XE_STRING_ACC || role == XE_STRING_DX) {
            int expected_bits = role == XE_STRING_ACC ? bits : 16;
            unsigned expected_number = role == XE_STRING_ACC ? 0u : 2u;
            if (op->kind != 1 || !op->reg || op->reg->cls < 1 || op->reg->cls > 4 ||
                op->reg->bits != expected_bits || op->reg->number != expected_number || op->reg->high) return false;
        } else {
            unsigned expected_number = role == XE_STRING_SI ? 6u : 7u;
            if (op->kind != 2 || !op->base || op->index || op->rip || op->target ||
                op->unknown || op->value || (op->bits && op->bits != bits) ||
                op->base->cls < 2 || op->base->cls > 4 || op->base->number != expected_number ||
                (op->address != 16 && op->address != 32 && op->address != 64) ||
                (ctx->mode == 64 ? op->address == 16 : op->address == 64) ||
                (address && address != op->address)) return false;
            address = op->address;
            if (role == XE_STRING_DI) {
                /* The destination string segment is fixed to ES. */
                if (op->segment && op->segment != 0x26) return false;
            } else if (op->segment) {
                if (segment && segment != op->segment) return false;
                segment = op->segment;
            }
        }
    }
    ins->address_size = address;
    ins->segment = segment;
    ins->count = 0;
    return true;
}
