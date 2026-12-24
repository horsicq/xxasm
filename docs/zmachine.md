# Z-machine (xxbyte family ZMACHINE)

xxasm assembles the Z-machine code that xxbyte prints, so that decode,
print and assemble give the same bytes. The instruction set follows the
Z-Machine Standards Document 1.1, versions 1-8.

| Processor | Id | Mode |
|---|---|---|
| `zmachine` | `XXASM_PROCESSOR_ZMACHINE(5)` | story file version 5 (Inform default) |
| `zmachine1` .. `zmachine8` | `XXASM_PROCESSOR_ZMACHINE(v)` = 0x8001A000 + v | story file version v |

Build switch: `XXASM_USE_ZMACHINE` (needs an xxbyte with `XXBYTE_USE_ZMACHINE`).

## Syntax

| Text | Meaning |
|---|---|
| `add g10, 5 -> sp` | operands, then the store variable after `->` |
| `sp`, `local0`-`local14`, `g00`-`gef` | variables (stack, locals, globals in hex) |
| `je local0, 300 ?0x4A2` | branch on true to an absolute address or label |
| `jz sp ?~rtrue` | branch on false; `rtrue` / `rfalse` are offsets 1 / 0 |
| `inc local3`, `inc [sp]` | variable reference: constant / indirect through a variable |
| `jump label` | absolute target (written as the offset) |
| `call_vs 0x1A2, 3 -> local1` | packed routine address (hex in xxbyte's text) |
| `print "Hello,\n\"x\"\\"` | inline text: `\n` ZSCII 13, `\"`, `\\`, `\{N}` ZSCII N |
| `print [0x11AA, 0x94A5]` | inline text as its words |

Constants 0-255 are small, others (-32768..65535) large; a 2OP uses the long
form when both operands are small constants or variables. The version
decides which opcodes exist and what some numbers mean (pop/catch, not/
call_1n, sread/aread, the save and restore branch/store forms, pull with a
store in version 6, the extended form from version 5).

Markers for encodings a canonical assembler would not choose (xxbyte
prints them):

| Marker | Meaning |
|---|---|
| `5:2`, `local0:2` | a large constant 0-255 (also as a variable reference) |
| `?L:2`, `?rtrue:2` | a two-byte branch whose offset fits one byte |
| `0x40:1` | jump with a one-byte (small constant) offset |
| `je.v` | a 2OP in variable form with two small/variable operands |

The default text encoding writes each character from alphabet A0, a shift
to A1 / A2, or the 10-bit ZSCII escape, in that order, with the version's
standard alphabets, no abbreviations, padded with 5. Text that this would
not reproduce (abbreviations, other padding) is printed and assembled as
words.

Every instruction is decoded back with xxbyte; the bytes must form exactly
the instruction written.

## Tests

`tests/test_zmachine.c` (ctest `xxasm_zmachine_roundtrip`): every
(version, opcode) pair with random operand types, values, stores, branches
and text, decoded, printed and assembled at its address (same bytes, same
text); random byte strings that decode; a program with labels; fixed
vectors and rejected input. Counts of the last run: see the work
directory's REPORT.

The decoder is checked against txd (ztools) as a black box in xxbyte: see
`xxbyte/tools/zmachine/README.md`.

## Limits

- No directives for the story header, routine headers, objects or the
  dictionary: the processor assembles instructions; data goes in with the
  generic data directives.
- Abbreviations and custom alphabet tables are not used by the text encoder
  (write such text as words).
