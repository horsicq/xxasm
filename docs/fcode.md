# Open Firmware FCode (fcode, fcode8)

xxasm assembles Open Firmware FCode, the tokenized Forth of IEEE Std
1275-1994, through the xxbyte `fcode` family. The source is the text xxbyte
prints: one token per line.

The processor is `XXASM_USE_FCODE`, which needs an xxbyte built with
`XXBYTE_USE_FCODE`. The token names come from xxbyte
(`xxbyte_fcode_token_from_name`). Every assembled token is decoded again
with xxbyte.

| Processor | Id | Branch offsets |
|---|---|---|
| `fcode`, `fcode16` | `XXASM_PROCESSOR_FCODE(0)` = 0x8001E000 | 16 bits |
| `fcode8` | `XXASM_PROCESSOR_FCODE(1)` = 0x8001E001 | 8 bits |

The width of a branch offset is a state of the FCode evaluator, not part of
a token. The assembler follows it as the evaluator does:
- `start0`, `start1`, `start2`, `start4` and `offset16` switch the lines
  after them to 16-bit offsets;
- `version1` switches them to 8-bit offsets.

So the processor only gives the width before the first of those tokens. A
whole program assembles the same under `fcode` and `fcode8`. A `processor`
line in the source also switches.

## Syntax

```
start1 0x08, 0x286c, 0x0000008f
named-token "foo", 0x800
b(:)
dup
1
+
b(;)
again: token 0x800 ; foo
b(lit) 0x0000000a
>
b?branch again
b(") "hello"
b(') 0x800
end0
```

- **Tokens without operands** are written by their standard name: `dup`,
  `my-space`, `b(:)`, `b(;)`, `b(<mark)`, `0`, `-1`, `.`, `*`. Names are
  case-insensitive. `memory-test-issue` is also taken for
  `memory-test-suite` (0x122).
- **`token N`** (or `fcode N`) is the token with FCode number N: one byte
  below 0x100, two bytes from 0x100 to 0xFFF. This is how xxbyte prints the
  numbers without a standard name: reserved, vendor-unique and
  program-defined ones. The numbers 0x001 to 0x00F have no encoding. A
  token that has operands must be written by its name.
- **`b(lit) N`**: a 32-bit literal, big-endian. N may be negative.
- **`b(') T`, `b(to) T`**: T is an FCode number, or a standard token name
  (`b(') dup`). A plain number is always a number: `b(') 0` is FCode 0x000,
  not the token named `0`.
- **`b(") "text"`**: a string of up to 255 bytes. `\"`, `\\` and `\xNN` are
  the escapes; xxbyte prints every byte outside 0x20 to 0x7E as `\xNN`.
- **Branches**: `bbranch`, `b?branch`, `b(loop)`, `b(+loop)`, `b(do)`,
  `b(?do)`, `b(of)` and `b(endof)` take the target address, as a number or
  a label. The offset stored is the target minus the address of the offset
  field. A target out of reach of the offset width is an error.
- **`new-token N`**, **`named-token "name", N`**, **`external-token "name",
  N`**: N is the new FCode number, stored in token encoding.
- **Headers**: `start0`, `start1`, `start2`, `start4` and `version1` take
  the format byte, the 16-bit checksum and the 32-bit length. Operands left
  out are 0x08, 0 and 0. The length may be an expression with labels, for
  example `s: start1 8, 0, e - s`.
- **Comments** start at a `;` that begins a word. A `;` inside a name
  (`b(;)`) or inside a string does not start one. A string starts at a `"`
  that begins a word, so `b(")` is a name.
- **Labels** are `name:` at the start of a line. `db`, `dw`, `dd`, `org`
  and `processor` work as in every xxasm source.

Numbers are xxasm expressions: decimal, `0x` hexadecimal, and labels.

## What the assembler does not do

- It does not compute the checksum or the length of a header. Write the
  values, or leave them 0 and fix the file afterwards: the checksum is the
  16-bit sum of the bytes after the 8-byte header.
- It does not know the names a program gives its own tokens. Write
  `token 0x800`, not `foo`. xxbyte's listing puts the name in a comment.
- It does not build a PCI expansion ROM around the program. Use `db` lines
  for the ROM header and the PCI Data Structure.
- It does not compile Forth. `if`, `begin`, `:` and the other source words
  of a tokenizer are not accepted; their tokens are (`b?branch`,
  `b(<mark)`, `b(:)`).

## Listings of ROM images

`xxbyte_cli -f fcode -F -A -B` prints a listing that assembles back to the
same bytes. Addresses in a listing are file offsets. A program inside a PCI
ROM image starts at the offset its `; FCode program at 0x...` line gives,
so assemble it with that origin (`--org 0x34`): the branch targets are
absolute.

## Checks

- `tests/test_fcode.c` (`xxasm_fcode_roundtrip`):
  - every FCode number 0x000 to 0xFFF in both offset widths, with several
    operand values, is decoded, printed and assembled to the same bytes;
  - random programs and random bytes: the whole listing assembles to the
    same bytes;
  - programs listed from PCI ROM images assemble at their file offset;
  - labels, operand forms, defaults, comments and rejected input.
- `xxbyte/tools/fcode/fcode_xxasm_check.py` runs fcode-utils' `toke`,
  `detok` and `romheaders` as black boxes: programs that `toke` wrote are
  listed, assembled and compared byte for byte, and `detok` must print the
  same text for both files. See `xxbyte/tools/fcode/README.md`.
