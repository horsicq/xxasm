# GameMaker VM bytecode

Processors `gamemaker13` .. `gamemaker17` (`XXASM_PROCESSOR_GAMEMAKER(mode)`,
base `0x8001C000`, the mode is the bytecode version; `gamemaker` is
`gamemaker17`) assemble the GML bytecode of the CODE chunk of a GameMaker
data file (`data.win`, `game.unx`, `game.ios`, `game.droid`): bytecode
versions 13 and 14 (GameMaker: Studio 1.x, the old opcode numbers),
15 and 16 (GameMaker: Studio 1.4, GameMaker Studio 2) and 17 (GameMaker
2.3 and later). They need an xxbyte built with the GAMEMAKER family; CMake
option `XXASM_USE_GAMEMAKER` (default ON, automatically off when no
GameMaker-enabled xxbyte is available), `xxasm_has_gamemaker()` at run time.

The output is the little-endian words of every line, back to back. The
opcode numbers come from xxbyte (`xxbyte_gamemaker_opcode`), and every
instruction is decoded and printed again with xxbyte before it is emitted.

## Syntax

One instruction per line, as xxbyte prints it without a data file
(`xxbyte_decode` + `xxbyte_format`, the lossless text described in
`xxbyte/include/xxbyte/xxbyte_gamemaker.h`). Mnemonics, types and names are
case-insensitive; `;` starts a comment outside a string.

| Line | Words |
|---|---|
| `conv.i.v`, `add.v.v`, `xor.l.e` | two types: type1 type2 (`d f i l b v s`, `e` for Int16, `instance delete undefined unsignedint`, `11`..`14`) |
| `neg.i`, `not.b`, `ret.v`, `exit.i`, `popz.v` | one type |
| `cmp.v.v LT` | `LT LTE EQ NEQ GTE GT`; in 15+ also a number 0..255 (the high byte of the field); in 13/14 the comparison is the opcode (0x11..0x16) |
| `push.d 1.5`, `push.d NaN`, `push.d -Infinity`, `push.d #0x7FF8000000000001` | a double (or its bits) in two words |
| `push.i -7`, `push.l 123`, `push.e -1`, `pushi.e 5` | Int32 / Int64 operand words; Int16 in the instruction word |
| `push.s @3`, `push.s "text"@3` | the string index (the quoted text is ignored) |
| `push.v self.#16`, `pushglb.v global.[array]#0`, `pushloc.v local.#4`, `pushbltn.v builtin.[stacktop]#2` | a variable reference word |
| `push.f`, `push.b`, `push.instance` ... | no operand word |
| `pop.v.v other.#8`, `pop.i.v self.#8` | type1 type2 and a variable reference |
| `pop.e.v 5` | the swap form: the 16-bit field (0..65535) |
| `dup.v 1`, `dup.i 0 5` | the count (0..255) and the optional extra (0..127) |
| `callv.v 2` | the argument count (0..255) |
| `call.i #12(argc=2)` | the whole function reference word, the argument count (0..65535) |
| `b +3`, `bt -12`, `bf +0`, `pushenv +5`, `popenv -4` | the signed offset in words |
| `popenv <drop>`, `pushenv <drop>`, `b <drop>` | the offset -0x100000 |
| `chkindex.e`, `pushaf.v` ... `pushref.e` | the break codes -1 .. -11 |
| `pushref.i 5`, `chkindex.i 0` | in version 17 an Int32 break form has an operand word |
| `break.e -12` | any other break code (-32768..32767) |

A variable is `[instance "."] ["[" vartype "]"] "#" chain`:

- the instance is `self other all noone global builtin local stacktop arg
  static` (-1 .. -16) or a signed 16-bit number; no instance (and no `.`)
  means 0;
- the vartype is `array` (0x00), `arraypushaf` (0x10), `stacktop` (0x80),
  `arraypopaf` (0x90), `instance` (0xE0) or a multiple of 8; none means a
  normal variable (0xA0); it is the top five bits of the reference word;
- the chain is the low 27 bits of the reference word: the byte offset to
  the next use of the variable, or the name's string index in the last use.

Names (`push.v self.x`, `call.i show_message(argc=1)`) are rejected: they
are only defined by a whole data file (VARI, FUNC and the reference chains).

Branch offsets: versions 13/14 read the low 24 bits as a signed number
(-8388608 .. 8388607); 15+ sign-extend from bit 22 and keep bit 23 as a
value bit of a positive offset (-4194304 .. 4194303 and 8388608 ..
12582911). -1048576 is `<drop>`.

A trailing `{0xWWWWWWWW}` gives the whole first word, for words with bits
the text does not show (a nonzero field of `conv`, a type2 of `push`, the
newer opcode numbers in versions 13/14, bit 23 of a negative offset in 15+,
`0x700000` for `<drop>` ...). The word must decode to the same text:

    exit.i {0x9D02FFFF}
    b +3 {0xB6000003}        ; version 13: the newer number of b

## Tests

`tests/test_gamemaker.c` (`xxasm_gamemaker_tests`):

- every opcode byte with every type1, four type2 values, 19 16-bit fields,
  14 branch fields and, for instructions with operand words, 11 operand
  patterns, in every version: every one xxbyte decodes must assemble from
  its text to the same bytes;
- 60,000 random word sequences per version, the same check (half of them
  with a known opcode byte); with the forms, 1,051,288 round trips;
- all 220 (version, instruction) pairs must be among them;
- fixed lines with their bytes, a small program, and rejected input.

The listing xxbyte prints for whole data files is checked against
UndertaleModTool (see `xxbyte/tools/gamemaker/README.md`).
