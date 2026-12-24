# Neko VM bytecode

The `neko` processor (id `0x80008002`, mode 2) assembles Neko VM opcodes
(the code section of `.n` modules written by `nekoc`) in the syntax that
xxbyte prints for `XXBYTE_FAMILY_NEKO`. It needs xxbyte with the NEKO family
(`XXASM_USE_NEKO`, `XXBYTE_USE_NEKO`).

| processor | mode | xxbyte mode |
|-----------|------|-------------|
| `neko`    | 2    | `XXBYTE_NEKO_MODE_NEKO2` |

## Syntax

One opcode per line: Neko's opcode name (case-insensitive) and the parameter,
if the opcode takes one.

    AccNull
    AccInt 5
    AccStack 2:4
    AccField 120
    Jump +4
    JumpIfNot -10
    JumpTable 2 [+4, +4]

- The parameter is a signed decimal or `0x` hex number (32 bits). Jumps are
  offsets in code words from the jump's own opcode word.
- The encoding is the one `nekoc` writes: a 0 or 1 of an opcode below 32 in
  the opcode byte, 0-255 in a byte, anything else in 4 bytes. `:1` asks for
  the byte form and `:4` for the 4-byte form; xxbyte prints them when the
  bytes use another form than nekoc's, so every decoded opcode assembles to
  its bytes.
- `JumpTable n [o1, ..., on]` writes the JumpTable and its n `Jump`
  opcodes (each entry may carry `:1` or `:4`); `JumpTable n` alone writes
  only the opcode.
- The assembler writes code bytes, not a module: globals, fields and the
  debug information are not written.

Field and builtin parameters are numbers (the field hash); xxbyte's listing
names them in comments.

## Checks

`tests/test_neko.c` (`xxasm_neko_roundtrip`): every opcode with every
parameter form and JumpTables with up to 40 entries is decoded by xxbyte,
printed and assembled back to the same bytes; 300000 random byte strings
that decode do the same; fixed lines with their bytes and rejected lines.

Neko 2's Loop, MakeArray2 and AccInt32 (opcodes 64-66) are not in the
6-bit opcode field and are not supported.
