# Bitcoin Script (btcscript, tapscript)

xxasm assembles Bitcoin Script through the xxbyte `btcscript` family.
This covers output scripts, input scripts, P2SH redeem scripts, P2WSH
witness scripts and BIP 342 tapscript leaves.

The processor is `XXASM_USE_BTCSCRIPT`, which needs an xxbyte built with
`XXBYTE_USE_BTCSCRIPT`. The opcode names come from xxbyte. Every
assembled opcode is decoded again with xxbyte.

| Processor | Id | Rules |
|---|---|---|
| `btcscript` | `XXASM_PROCESSOR_BTCSCRIPT(0)` = 0x80017000 | legacy, P2SH and witness v0 |
| `tapscript` | `XXASM_PROCESSOR_BTCSCRIPT(1)` = 0x80017001 | BIP 342 tapscript |

The two modes differ only in names:
- In `tapscript`, 0xBA is `OP_CHECKSIGADD`, and the bytes 80, 98, 126-129,
  131-134, 137-138, 141-142, 149-153 and 187-254 are `OP_SUCCESS80` ...
  `OP_SUCCESS254`. That set includes the disabled opcodes `OP_CAT` ...
  `OP_RSHIFT`.
- In `btcscript`, 0xBA is also printed `OP_CHECKSIGADD`, and the other
  unnamed bytes are `OP_UNKNOWN<n>`.

## Syntax

There is one opcode per line, as xxbyte prints it:

```
OP_DUP
OP_HASH160
OP_PUSHBYTES_20 89abcdefabbaabbaabbaabbaabbaabbaabbaabba
OP_EQUALVERIFY
OP_CHECKSIG
```

- **Names.** Every opcode can be written by its Bitcoin Core name:
  - `OP_0`, `OP_1NEGATE`, `OP_1` ... `OP_16`;
  - `OP_NOP`, `OP_IF` ... `OP_CHECKMULTISIGVERIFY`;
  - `OP_CHECKLOCKTIMEVERIFY` and `OP_CHECKSEQUENCEVERIFY`;
  - `OP_NOP1`, `OP_NOP4` ... `OP_NOP10`;
  - the disabled `OP_CAT` ... `OP_RSHIFT`;
  - `OP_RESERVED`, `OP_VER`, `OP_VERIF`, `OP_VERNOTIF`, `OP_RESERVED1`
    and `OP_RESERVED2`;
  - `OP_INVALIDOPCODE`;
  - the template pseudo-opcodes `OP_SMALLINTEGER`, `OP_PUBKEYS`,
    `OP_PUBKEYHASH` and `OP_PUBKEY`.
- **Aliases.** These are also accepted:
  - `OP_FALSE`, `OP_TRUE`, `OP_NOP2`, `OP_NOP3`, `OP_CLTV` and `OP_CSV`;
  - `OP_UNKNOWN<n>` (decimal) for any byte;
  - in `tapscript`, the base-mode names of the OP_SUCCESSx bytes (for
    example `OP_CAT` is 0x7E).

  `OP_SUCCESSx` is a `tapscript` name only.
- Mnemonics are case-insensitive.
- **Pushes:**
  - `OP_PUSHBYTES_n HEX` is a direct push. HEX must hold exactly n bytes.
  - `OP_PUSHDATA1 [HEX]`, `OP_PUSHDATA2 [HEX]` and `OP_PUSHDATA4 [HEX]`
    write a 1-, 2- or 4-byte little-endian length, then the data. With no
    HEX they push nothing. The data must fit the length field.
  - Non-minimal pushes are written as given, so any script that decodes
    reads back exactly.
- **Pseudo-ops:**
  - `push [HEX]` is the minimal push of HEX, by Core's CheckMinimalPush
    rules. These pick `OP_0`, `OP_1`..`OP_16`, `OP_1NEGATE`, a direct
    push, `OP_PUSHDATA1`, `OP_PUSHDATA2` or `OP_PUSHDATA4`.
  - `num N` is the minimal push of the script number N, for -2^63+1 ..
    2^63-1. It gives `OP_0`, `OP_1NEGATE`, `OP_1`..`OP_16`, or a push of
    N's minimal little-endian sign-magnitude bytes.
- HEX is hexadecimal digits, optionally after `0x`.
- `;` starts a comment. Labels and xxasm's common directives work as in
  the other processors.
- Rejected input:
  - an unknown name;
  - an operand on a non-push opcode;
  - data of the wrong size, or an odd or non-hex digit count;
  - a number that is not an integer or is out of range;
  - `OP_SUCCESSx` in `btcscript`.

## Checks

`tests/test_btcscript.c` (`xxasm_btcscript_tests`) runs these checks:

- **opcodes:** every opcode byte in both modes. The push opcodes are tried
  with push sizes 0, 1, 75, 76, 255, 256, 520, 65535 and 65536 wherever the
  size fits. Each one is decoded, printed and assembled again to the same
  bytes.
- **random:** random scripts. The whole listing, one line per opcode as
  `xxbyte_disasm_file -A -B` prints it, must assemble back to the bytes
  that decode.
- **vectors:**
  - P2PKH;
  - lowercase names, `0x` data and empty PUSHDATA;
  - the `push` and `num` choices, including 0x81 -> `OP_1NEGATE` and
    0x00 -> a 1-byte push;
  - the aliases and the tapscript names;
  - the rejected input listed above.

The last run printed `btcscript: 556 opcode round trips, 18800 random
scripts`, with 0 failures under ASAN/UBSAN.

xxbyte's own decoder is checked by `tools/btcscript/btcscript_diff.py` in
xxbyte. It compares xxbyte with python-bitcoinlib 0.12.2, run as a black
box, and finds 0 unexplained differences. See `tools/btcscript/README.md`
in xxbyte.
