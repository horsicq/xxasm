# Luau (Roblox) bytecode

Processor `luau` (`XXASM_PROCESSOR_LUAU(14)`, `-p luau`) assembles Luau
bytecode instructions, the code of a function in a chunk that
`luau-compile --binary` writes. It needs an xxbyte built with the LUAU
family; CMake option `XXASM_USE_LUAU` (default ON, off automatically when
no LUAU-enabled xxbyte is available), `xxasm_has_luau()` at run time.

The output is the instruction words of every line, back to back, little
endian: 4 bytes, or 8 with the AUX word. The operand layout of every
opcode comes from xxbyte's table (`xxbyte_luau_opcode_info_get`), and
every instruction is decoded again with xxbyte before it is emitted. The
output is code only: no chunk, constant table or function header.

## Processors

| Name | Bytecode version | Adds |
|---|---|---|
| `luau`, `luau14` | 14 (Luau 0.751 emits it) | FASTPCALL |
| `luau3` | 3 | the base set |
| `luau4` | 4 | IDIV, IDIVK |
| `luau5` | 5 | SUBRK, DIVRK |
| `luau6` | 6 | FASTCALL3 |
| `luau7`, `luau8` | 7, 8 | (container changes only) |
| `luau9` | 9 | GETUDATAKS, SETUDATAKS, NAMECALLUDATA |
| `luau10` | 10 | NEWCLASSMEMBER |
| `luau11` | 11 | CALLFB, CMPPROTO |
| `luau12`, `luau13` | 12, 13 | (container changes only) |
| `luau100`, `luau-classes` | 100, the experimental class bytecode | NEWCLASS, CONSTRUCT, FINCONSTRUCT, GETPRIVATEFIELD, SETPRIVATEFIELD |

`XXASM_PROCESSOR_LUAU(version)` is `0x80003000 | version`. An opcode the
version lacks is an error that names the version it needs.

## Syntax

One instruction per line, in the form xxbyte prints it (see
`xxbyte_luau.h`), which is `luau-compile --text`'s form:

    LOADN R1 -1
    GETTABLEKS R4 R0 K0 ['x']
    GETIMPORT R2 1 [K0]
    L0: MUL R7 R6 R0
    FORGLOOP R2 L0 2 [inext]
    JUMPXEQKN R0 K3 L1 NOT
    FASTCALL2K 18 R0 K7 L1 [3]
    CAPTURE VAL R0
    NEWCLASSMEMBER R0 R1 [public] [K5]
    L1: RETURN R0 0

- Mnemonics are case-insensitive; `R<n>`, `U<n>`, `K<n>`, `P<n>` name
  registers, upvalues, constants and child protos. Counts are what luau
  prints (`CALL R0 1 -1` is B = 2, C = 0; `GETTABLEN R0 R1 3` is C = 2;
  `NEWTABLE R0 4 0` is B = 3, the hash size must be 0 or a power of 2).
- Branch operands are expressions for the absolute byte target: labels
  (`L1`), numbers (`0x14`, as xxbyte prints without a listing) or
  arithmetic. The address is the byte offset in the function's code, so
  start each function at origin 0. The field is computed as luau does: D =
  target / 4 - pc - 1 (JUMPX: E), C = target / 4 - pc - 2 for the FASTCALL
  family and FINCONSTRUCT; a target that is not a multiple of 4 away or out
  of the field's range is an error.
- A "[...]" constant annotation at the end of the line (after the K
  operand for SUBRK and DIVRK) is accepted and otherwise ignored, except
  for the slot field below. Bracketed items that are operands keep their
  meaning: `[inext]`, `[public]`, `[private]`, `[instance]`, `[static]`,
  `[namecall]`, SETLIST and CALLFB `[n]`.
- GETIMPORT needs its import path as constant indices, `[K1]`, `[K1.K2]`
  or `[K1.K2.K3]` (`[]` for a count of 0); a public NEWCLASSMEMBER needs
  `[K<n>]`. The listing's names (`[math.max]`, `['live']`) do not carry
  the indices and are an error.
- `slot=N` sets the predicted hash slot C of GETGLOBAL, SETGLOBAL,
  GETTABLEKS, SETTABLEKS, NAMECALL, GETUDATAKS, SETUDATAKS and
  NAMECALLUDATA. Without it the slot is the low byte of the Luau string
  hash of a complete quoted string annotation (`['x']`, what the compiler
  writes), else 0. `args=N` is the B of FASTPCALL, `hits=N` the E of
  COVERAGE.
- Fields an opcode does not use are written as zero.
- Comments start with `;` or `//`. A string annotation (`['...` ) runs to
  the last `'` of the line, because luau prints strings without escaping
  quotes; a comment after one must not contain `'`.
- `name = value` and `name equ value` define symbols, `db`/`dd` emit data,
  as for every processor.

## Listings

`xxbyte_cli -f luau -F chunk.luauc` lists a chunk; its code lines (after
the address and bytes columns, or all of a `-A -B` listing that are not
`; ` comments, `Function`, local, type, constant or feedback-slot lines)
assemble back to the function's code, with two exceptions: GETIMPORT and
public NEWCLASSMEMBER lines print names instead of constant indices, and
a slot opcode whose string constant is 32 characters or longer prints a
cut annotation (`['abc...'...]`) that no longer gives the slot. Use the
instruction text without a listing (`xxbyte_format`, `xxbyte_cli -f luau
-x`) for those lines.

## Tests

`tests/test_luau.c` (`xxasm_luau_roundtrip`): every opcode of every
version with edge and random field values, printed plain and with
annotations, assembles to the canonical words and prints the same text;
every function of the luau-compile chunks in `tests/test_luau_data.inc`
(from xxbyte's `tools/luau/make_test_data.py`) assembles from its listing;
fixed vectors and rejected input.
