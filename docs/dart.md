# Dart bytecode

Processor `dart` (alias `dbc3`; `XXASM_PROCESSOR_DART(3)` = 0x8000E003,
`-p dart`) assembles the instruction stream of one function in Dart
bytecode format 3: the bytecode that `dart2bytecode` of the Dart SDK 3.14
writes for dynamic modules. It needs an xxbyte built with the DART family;
CMake option `XXASM_USE_DART` (default ON, automatically off when no
DART-enabled xxbyte is available), `xxasm_has_dart()` at run time.

**Facts and their source.** The opcode numbers, formats and operand kinds
were recovered black-box from the `dart2bytecode` AOT snapshot of Dart SDK
3.14.5 (its symbols, DWARF and immediates; see
`xxbyte/tools/dart/README.md`) and checked against `dart2bytecode`'s own
size statistics over a corpus. The Dart SDK is BSD-licensed; it was used
for facts only, no source or table was copied. Other bytecode format
versions are not supported (xxbyte reports them as unsupported).

The opcode table, formats and operand kinds come from xxbyte
(`xxbyte_dart_opcode_from_name`); every instruction is decoded again with
xxbyte before it is emitted, and each operand must decode to the value
written.

## Encoding

An opcode byte, then the fields of its format, little-endian:

| Format | Fields (narrow / wide) | Size |
|---|---|---|
| 0 | none | 1 |
| A | A u8 | 2 |
| D | D u8 / u32 | 2 / 5 |
| X | X s8 / s32 | 2 / 5 |
| T | T s8 / s24 (jump offset from the instruction's first byte) | 2 / 4 |
| A_E | A u8, E u8 / u32 | 3 / 6 |
| A_Y | A u8, Y s8 / s32 | 3 / 6 |
| D_F | D u8 / u32, F u8 | 3 / 6 |
| A_B_C | A, B, C u8 | 4 |

An opcode with a wide form has its `_Wide` twin at opcode + 1.

## Syntax

What xxbyte prints (`xxbyte_cli -f dart -A -B`), one instruction per line:

    Entry 2
    CheckStack 0
    Push FP[-5]
    PushConstant CP#1
    DirectCall CP#2, 2
    JumpIfFalse_Wide 0x18
    MoveSpecial 0, r3

- The name is dart2bytecode's opcode name without the `k`. Without
  `_Wide` the narrow form is used when every operand fits it, else the
  wide form (for opcodes that have one); `_Wide` forces the wide form, so
  xxbyte's text always comes back as the same bytes.
- `num`/`spe` operands: unsigned decimal or `0x` hexadecimal; `imm`
  (PushInt): signed; `lit`: `CP#<n>` or a bare number (constant-pool
  index); `reg`: `r<n>` for locals (n >= 0), `FP[<n>]` for parameters
  (n < 0).
- Jump targets (`tgt`): an expression, the absolute address as xxbyte
  prints it or a label; the offset written is the target minus the jump's
  address. The narrow form is used when the offset fits 8 bits (a target
  not known yet counts as wide until the layout passes resolve it); write
  `JumpIf..._Wide` to keep the wide forward jumps dart2bytecode emits.
- Registers in the unsigned E field of `CheckFunctionTypeArgs` are
  `r0`..`r4294967295`; the other register fields are signed (`FP[-n]`).
- `;` starts a comment, so the constant-pool annotations of xxbyte's file
  listing are ignored.

## Scope

A bytecode component (the whole file dart2bytecode writes) has no textual
form here: its object table, constant pools, closure declarations and
metadata are data that xxbyte's file listing renders for reading, and
assembling one needs a component writer, which is out of scope. The
assembler covers the unit the decoder works on, the instruction stream of
one function or closure.

## Tests

`tests/test_dart.c` (`xxasm_dart_roundtrip`): every one of the 154
opcodes with 16 operand patterns, decoded, printed and assembled back to
the same bytes; random byte streams (every decodable instruction); 2,000
random streams of valid instructions listed and assembled as one program
(absolute jump targets); fixed vectors for width selection, registers and
labels, and rejected input.
