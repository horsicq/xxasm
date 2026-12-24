# HashLink bytecode (xxasm processors `hashlink`, `hashlink4`)

xxasm assembles HashLink opcodes (Haxe's VM, `.hl` modules) one per line,
in the text xxbyte's `hashlink` family prints, so that decode, print and
assemble gives the same bytes. It writes function bodies (opcode streams),
not whole `.hl` modules.

| Processor | Id | Mode | Bytecode |
|---|---|---|---|
| `hashlink` | `XXASM_PROCESSOR_HASHLINK(5)` = 0x80007005 | 5 | versions 5-7 (`bytes` indexes the bytes table) |
| `hashlink4` | `XXASM_PROCESSOR_HASHLINK(4)` = 0x80007004 | 4 | versions 2-4 (`bytes` indexes the string table) |

Build option: `XXASM_USE_HASHLINK` (needs an xxbyte with `XXBYTE_USE_HASHLINK`).

## Syntax

    mnemonic operand, operand, ...      ; comment

Mnemonics are HashLink's opcode names without the `O`, case-insensitive:
`mov`, `int`, `call2`, `jslt`, `jalways`, `switch`, `enumfield`, ... (102,
`mov` = 0 to `catch` = 101).

Operands are written in encoding order with a prefix that names what they
index:

| Prefix | Meaning | Example |
|---|---|---|
| `r` | register | `r3` |
| `f` | function or native (findex) | `f12` |
| `g` | global | `g0` |
| `i`, `d`, `s`, `b`, `t` | int, float, string, bytes, type table entry | `i0`, `s5`, `t7` |
| `fld` | object field or method slot | `fld2` |
| `ctr` | enum constructor | `ctr1` |
| none | constant | `1`, `-5` |
| none | jump, in opcodes from the next opcode | `+3`, `-2` |

Numbers are decimal or `0x` hexadecimal, in the 29-bit signed range of
HashLink's index encoding. A value takes the shortest encoding HashLink's
writer uses (1 byte for 0..127, 2 bytes up to 8191 and for negative values
down to -8191, else 4 bytes) unless a width follows: `r3:2`, `f5:4`. `-0` is
the sign bit with a zero value (2 bytes, or `-0:4`). xxbyte prints these
widths only where the encoding is not the shortest one.

Calls take their arguments in parentheses after the callee:

    call0 r1, f9()
    call2 r0, f5(r1, r2)
    calln r0, f5(r1, r2, r3)           ; count byte + registers, up to 255
    callmethod r1, fld0(r3)
    callthis r1, fld2()
    callclosure r1, r2(r0)
    makeenum r7, ctr0(r2, r3)

`switch` takes its jump table in brackets and then its end offset:

    switch r1, [+2, +5, +0], +7

Its register, count, entries and end are unsigned (HashLink's reader
rejects negative values there).

Jumps are numbers, not labels: HashLink counts them in opcodes, and xxasm
places bytes.

## Checks

Each opcode's operand kinds come from xxbyte's decoder, and every encoding
is decoded again with xxbyte: it must decode as the same opcode and take
exactly the bytes written.

`tests/test_hashlink.c` (ctest `xxasm_hashlink_roundtrip`):

- every opcode in both modes, 120 operand patterns each (small, 2- and
  4-byte values, values wider than needed, `-0`, negative values, call lists
  up to 255 registers, switch tables up to 500 entries): decode, print,
  assemble, same bytes;
- 300000 random byte strings: those that decode must assemble back to the
  same bytes;
- fixed vectors and rejected lines (wrong prefix, wrong argument count,
  values that do not fit a width, negative switch values, unknown opcodes).
