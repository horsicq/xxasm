# VAX backend coverage

`src/xxasm_vax.c` (`XXASM_ENABLE_VAX`, needs cdisasm `USE_ARCH_VAX`)
assembles DEC VAX code from the forms of cdisasm's VAX table
(`cdisasm/tools/data/vax/vax_opcodes.txt`, 306 forms: every opcode GNU
objdump 2.47 decodes for `-m vax`, one-byte and 0xFD xx / 0xFF xx, with the
F, D, G and H floating-point formats, the decimal-string, character-string,
queue and CRC instructions). It has no table of its own: each operand text
becomes a branch displacement or an operand specifier for the form's access
and data type, and the bytes must decode again as the same form with the
same operand layout.

## Processor

One processor, `vax` (cdisasm `CDISASM_VAX_CPU_VAX`): objdump has one VAX
machine and decodes every instruction.

## Syntax

What cdisasm prints in its three styles, all accepted:

- objdump's text (cdisasm's default): `movl 0x10(r0)[r4],r1`,
  `movl $0x5,r1` (short literal), `movl $0x00000005,r1` (an immediate: a
  hexadecimal number at the operand's full width), `movf $0x40400000 [f-float],r1`
  (float immediates as their bits; the tag must match the data type),
  `brb 0x3d2` (branch targets), `movl 0x24,r1` (PC-relative: the address).
- explicit sizes (`CDISASM_VAX_FORMAT_EXPLICIT`): `B^`, `W^`, `L^` before
  displacements and PC-relative targets, `S^` before short literals, `I^`
  before immediates (`movl L^0x10(r0),r1`, `*W^0x2b3`).
- GNU as (`CDISASM_VAX_FORMAT_GAS`): `%` registers, `` B` W` L` S` I` `` sizes,
  `B`0x10(%pc)`, `*(%r0)+`, branch targets `.+N` / `.-N`.

Operands: `rN`/`%rN` (`ap fp sp pc`), `(rN)`, `-(rN)`, `(rN)+`, `@(rN)+` /
`*(rN)+`, `$X` / `#X`, `*X` / `*$X` / `@#X` (absolute), `d(rN)`, `*d(rN)` /
`@d(rN)`, `X` (PC-relative), `...[rX]` (index), and objdump's
`[invalid base][rX]` (index mode on a register, literal, index or immediate
base: only the index byte; the next operand is the base). Without a size
prefix a displacement or PC-relative operand takes the shortest of byte,
word and long; an unresolved symbol takes a long one. `$X` is a short
literal when X is a plain number 0-63, else an immediate. Other names
accepted (DEC's and gas'): `bnequ beqlu bgequ bcs clrq clrl movad pushad
movaf pushaf clro movao pushao`.

objdump prints some different encodings alike: it does not show
displacement sizes, prints byte immediates 0x10-0x3f like short literals,
and prints absolute (`@(pc)+`) and PC-relative deferred (`@d(pc)`) operands
both as `*X`. xxasm reads `*X` as absolute (as gas does); the explicit and
gas styles give the exact bytes back.

Not supported: macros, `.float`-style floating literals in operands
(`$0f1.5`), relocations.

## Checks

- `tests/test_vax.c`: 66 syntax and error checks; encodings from GNU as 2.47
  (`vax-netbsdelf-as`) or, for objdump's text, from objdump.
- `tests/test_vax_catalog.c` (decode, print, assemble, compare): every
  opcode (all 768 one- and two-byte values tried, the 306 forms decoded)
  with every specifier byte in every operand position and index mode with
  every base byte: 257,536 inputs in 3 syntaxes, 766,404 passes, 6,204
  equivalent (objdump's syntax only: other bytes, the same text; see
  above), 0 gaps, 0 mismatches.
- `cdisasm/tools/vax/gas_xcheck.py`: cdisasm's gas-syntax text for every
  opcode with every specifier byte in every operand position, the index
  sweep and 50,000 random strings (1,390,416 inputs, 349,542 distinct
  texts), assembled by xxasm (every input's bytes) and by GNU as 2.47.
  150,552 texts with a reserved addressing mode (a literal as a written
  operand, `[invalid base]`, PC as the index register ...) are not sent to
  gas, which stops with a fatal error on them. Of the other 198,990:
  197,885 byte-identical; 354 where gas writes `` I`$n `` (n 0-63) as a short
  literal; 751 where gas writes the address of an absolute operand (`*$X`)
  of a read/modify/write/field operand whose data type is not 4 bytes in
  that data size instead of 4 bytes (exactly the bytes of that rule, checked;
  xxasm keeps the architecture's 4-byte address); 0 rejected, 0 other
  differences.
- cdisasm's decoder (the source of every encoding check) agrees with
  objdump on every opcode with every specifier byte in every operand
  position: `cdisasm/tools/validation/vax_objdump_diff.py`.

GNU binutils is GPL: it ran only as a black-box oracle; none of its source
was read. Opcodes, access and data types are from DEC's VAX Architecture
Reference Manual.
