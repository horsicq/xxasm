# CFF Type 2 and CFF2 charstrings

Processors `cff` (`XXASM_PROCESSOR_CFF(1)`, `-p cff`: CFF 1.0 Type 2
charstrings, Adobe TN #5176 / #5177) and `cff2` (`XXASM_PROCESSOR_CFF(2)`,
`-p cff2`: OpenType 1.9 CFF2) assemble charstrings and subroutines. They
need an xxbyte built with the CFF family; CMake option `XXASM_USE_CFF`
(default ON, automatically off when no CFF-enabled xxbyte is available),
`xxasm_has_cff()` at run time.

The output is the bytes of every line, back to back. The operator table
and the 16.16 number text are xxbyte's (`xxbyte_cff_opcode_from_name`,
`xxbyte_cff_parse_fixed`), and every token is decoded again with xxbyte
before it is emitted.

## Syntax

What xxbyte prints for one token (`xxbyte_format`, the `-F` listing
without addresses and bytes), and the lines fontTools' ttx writes:

| Token | Bytes |
|---|---|
| `int 100`, `int -1131` | a 1-byte (-107..107) or 2-byte (108..1131, -1131..-108) integer; the form follows from the value |
| `shortint 5` | 28 and a big-endian 16-bit integer |
| `fixed 0.5`, `fixed -12.0`, `fixed 1e-3` | 255 and a 16.16 number, rounded as fontTools rounds it (`floor(x * 65536 + 0.5)`); -32768.0 .. 32767.99998 |
| `100`, `-20`, `0.5` | a bare number: an integer is `int` when it fits, else `shortint`; a number with `.` or an exponent is `fixed` |
| `rmoveto`, `callgsubr`, `hflex1`, `dotsection` | an operator by name; `12 N` operators are two bytes |
| `hintmask 1011000011110000`, `cntrmask ...` | the operator and its mask bytes: 8 bits per byte, most significant first; `hintmask` alone has no mask bytes |
| `db 0x0C, 0x03` | raw bytes (xxbyte's lines for an operator the mode lacks or an undefined one) |

Several tokens may share a line (`100 -20 rmoveto`, as in ttx). Operator
names are case-insensitive. A mask is the token after `hintmask` or
`cntrmask` when it has only `0` and `1` and a multiple of 8 of them
(`hintmask 1010` is a mask of no bytes and the number 1010). `;` and `//`
start a comment.

The modes differ as the formats do: `cff` has no `vsindex` (15) and
`blend` (16); `cff2` has no `return` (11), `endchar` (14), `dotsection`
(12 0) and none of the arithmetic, storage and stack operators (12 3 ..
12 30: `and` ... `roll`, `store`, `load`). Those are errors in the other
mode.

The length of a hint mask is not in the charstring (it follows from the
stems declared so far, possibly in subroutines), so the assembler takes
the mask as written; xxbyte's listing (`xxbyte_cff_list_charstring`, the
file listing) prints every mask with the length the charstring's run
gives it, so its text assembles back to the same bytes.

## Tests

`xxasm_cff_tests` (`tests/test_cff.c`), in both modes:

- every 1- and 2-byte integer, every shortint (CFF; every 97th in CFF2),
  40000 16.16 numbers (edges and random), every operator of the mode,
  hint masks of 0..8 bytes: decoded by xxbyte, printed (plain and
  uppercase) and assembled; the bytes come back;
- 6000 random charstrings: xxbyte_cff_list_charstring's whole listing
  (tokens, masks sized by the run, `db` lines) assembles as one source to
  the same bytes;
- ttx-style lines, bare numbers, masks, comments, case;
- errors: operators the mode lacks, ranges, bad numbers.

158053 assemblies in all. The differential test of the decoder against
fontTools is in `xxbyte/tools/cff/README.md`.

## Limits

- One charstring per source; subroutine numbers are written as the
  (biased) numbers the charstring pushes.
- Type 1 charstrings (CharstringType 1) are not assembled.

fontTools (MIT) runs only as an external oracle; none of its code is used.
