# TrueType hinting instructions

Processor `truetype` (`XXASM_PROCESSOR_TRUETYPE(1)`, `-p truetype`)
assembles TrueType instructions: the bytecode of the `fpgm` and `prep`
tables and of a glyph's instructions in `glyf` (Apple TrueType Reference
Manual, chapter 5; OpenType 1.9, "Instruction set"). It needs an xxbyte
built with the TRUETYPE family; CMake option `XXASM_USE_TRUETYPE`
(default ON, automatically off when no TRUETYPE-enabled xxbyte is
available), `xxasm_has_truetype()` at run time.

The output is the instruction bytes of every line, back to back. The
instruction table is xxbyte's (`xxbyte_truetype_opcode_info_get`,
`xxbyte_truetype_opcode_from_name`), and every assembled line is decoded
again with xxbyte before it is emitted.

## Syntax

What xxbyte prints (`xxbyte_format`, the `-F` listing without addresses
and bytes), which is also fontTools' text (`ttProgram`, `getAssembly`):

| Line | Bytes |
|---|---|
| `SVTCA[0]`, `MIRP[11101]`, `ROUND[01]` | the opcode plus its argument bits, written in binary with exactly as many digits as the instruction has |
| `CALL[ ]`, `CALL[]`, `CALL` | an instruction without argument bits |
| `PUSHB[ ] 1 2 3` | PUSHB (0xB0-0xB7), 1..8 bytes 0..255 |
| `PUSHW[ ] -1 300` | PUSHW (0xB8-0xBF), 1..8 words -32768..32767 |
| `NPUSHB[ ] ...`, `NPUSHW[ ] ...` | 0x40 / 0x41, a count byte (computed) and 0..255 values; `NPUSHB[ ]` alone pushes nothing |
| `PUSH[ ] 1 300 2` | the shortest pushes, chosen as fontTools' assembler (`ttProgram._assemble`) chooses them |
| `INSTR40[ ]` | the raw opcode 40 (decimal): xxbyte's name for an opcode no instruction uses (an IDEF may define it) |
| `db 0x41, 0x05` | raw bytes (xxbyte's lines where a push is cut off) |

Several instructions may share a line (`SVTCA[0] RTG[ ]`); the values of
a push follow it on the same line. Mnemonics are case-insensitive.
fontTools' C-style comments are skipped, so its own lines (the mnemonic,
a tab and the instruction's long name as `/* comment */`) assemble.
`;` and `//` start a comment. Values are decimal or `0x` hexadecimal,
with an optional sign.

## Tests

`xxasm_truetype_tests` (`tests/test_truetype.c`):

- every opcode, the pushes with every count and edge and random values:
  decoded by xxbyte, printed (plain and uppercase) and assembled; the
  bytes come back;
- 3000 random byte strings: xxbyte's whole listing (instructions and
  `db` lines) assembles as one source to the same bytes;
- `PUSH[ ]`: vectors recorded from fontTools 4.63 `ttProgram`;
- fontTools' own lines with comments, several instructions per line, case;
- errors: wrong argument bits, values out of range, counts, names.

In xxbyte, `tools/truetype/truetype_diff.py` also has fontTools reassemble
every line xxbyte prints (`Program.fromAssembly`) to the original bytes
(see `xxbyte/tools/truetype/README.md`).

## Limits

- One program per source: there are no labels; jump offsets and function
  numbers are stack values in TrueType, so they are written as numbers.
- The 0xB0..0xBF / 0x40 / 0x41 choice is the one written; only `PUSH[ ]`
  chooses.

fontTools (MIT) runs only as an external oracle; none of its code is used.
