# Pawn AMX P-code

Processors `amx7` .. `amx11` (`XXASM_PROCESSOR_AMX(mode)`, `-p amx11`)
assemble the P-code of compiled Pawn scripts (`.amx` files of SA-MP /
open.mp, older SourceMod, embedded Pawn) in the text xxbyte prints for its
AMX family. It needs an xxbyte built with the AMX family; CMake option
`XXASM_USE_AMX`, `xxasm_has_amx()` at run time.

| Processor | Mode | File version, cells |
|---|---|---|
| `amx`, `amx11` | 0x40B | 11 (Pawn 4), 32-bit |
| `amx11-16`, `amx11-64` | 0x20B, 0x80B | 11, 16/64-bit |
| `amx10`, `amx10-16`, `amx10-64` | 0x40A, 0x20A, 0x80A | 10 (Pawn 3.3) |
| `amx9`, `amx9-16`, `amx9-64` | 0x409, 0x209, 0x809 | 9 (Pawn 3.2 with macro instructions) |
| `amx8`, `amx8-16`, `amx8-64` | 0x408, 0x208, 0x808 | 8 (Pawn 3.x, SA-MP) |
| `amx7`, `amx7-16`, `amx7-64` | 0x407, 0x207, 0x807 | 7 |

The mode is `XXBYTE_AMX_MODE(version, cell_bytes)`, the low 12 bits of
the processor id (base 0x80006000). The output is the code segment (the
cells from `cod` to `dat` of an `.amx` file), little-endian, without a
header; `org` sets the code address of the first line (0 by default).
Every instruction is decoded again with xxbyte before it is emitted.

## Syntax

One instruction per line, mnemonics as in pawndisasm (case-insensitive),
operands separated by commas; `;` starts a comment, `name:` is a label.
Operands are xxasm expressions (labels, `+ - * /`, `0x` hex).

| Instruction | Operands | Cells |
|---|---|---|
| `load.pri 0x10`, `inc 0x24` | data address | opcode, value |
| `load.s.pri -12`, `addr.alt 16` | frame offset | opcode, value |
| `const.pri -5`, `push.c 7`, `stack -8` | constant | opcode, value |
| `jump 0x44`, `jzer label`, `call func` | code address | opcode, target |
| `sysreq.n 3, 8` | native index, argument bytes | opcode, values |
| `sysreq.d 0x401000` | native address | opcode, value |
| `push.p.c 5`, `load.p.s.pri -4` | the value, packed (versions 10, 11) | opcode with the value in its upper half |
| `pushm.c 1, 2, 3`, `pushm.p.s -4, -8` | values (the count is implied) | opcode, count, values (packed: count in the upper half) |
| `casetbl 0x108, [1, 0xA0], [2, 0xC8]` | default target, `[key, target]` records | opcode, count, default, records |
| `casetbl.ovl 2, [1, 3]`, `icasetbl ...` | default overlay, `[key, overlay]` | as casetbl |
| `call.ovl 4`, `switch.ovl table` | overlay index / code address | |
| `symbol 0x10, 0x0, 0x41`, `file ...` | the cells of a debug record (versions 7-9) | opcode, byte count, cells |
| `line 12, 0`, `srange 1, 4`, `symtag 3` | debug values (versions 7-9) | opcode, values |

Branch targets are code addresses. In file versions 7-9 the cell holds
the address; in versions 10 and 11 it holds the distance from the
instruction (`target - address`; for a case record from the cell before
the record), so the same text assembles at any address. `jrel` (versions
7-10) holds `target - (address + 2 cells)`.

Values must fit a cell, as a signed or an unsigned number; packed values
must fit the upper half of the opcode cell as a signed number (−32768 ..
32767 with 32-bit cells, −128 .. 127 with 16-bit cells). Range errors
wait for the final pass when a label is not known yet.

## Checks

`tests/test_amx.c` (test `xxasm_amx_roundtrip`) assembles, in all fifteen
modes, every opcode with 24 operand patterns (zero, small, negative, the
cell limits, random values, branch targets both ways, empty and filled
lists and case tables) and 6000 random instruction cells per mode: xxbyte
decodes them, prints them, xxasm assembles the text at the same address,
and the bytes and the text must come back. A whole program of every
fixed-form opcode is assembled as one source with labels and comments, and
fixed vectors check encodings and rejected input (values out of range,
unknown or wrong-version opcodes, malformed tables).

The decoder side is checked against the Pawn toolchain (pawncc,
pawndisasm, the release loaders); see `xxbyte/tools/amx/README.md`.
Opcode names and numbers are facts from the Pawn sources
(github.com/compuphase/pawn, Apache-2.0, CompuPhase); no Pawn code or
table is used.
