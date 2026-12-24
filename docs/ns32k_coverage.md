# NS32000 backend coverage

`src/xxasm_ns32k.c` assembles the National Semiconductor Series 32000
(NS32032, NS32332, NS32532, with the NS32081/NS32381 FPU and the
NS32082/NS32382 MMU instructions that GNU objdump decodes) from the forms of
cdisasm's NS32000 table (`cdisasm/tools/data/ns32k/ns32k_opcodes.txt`, 318
forms). It has no table of its own: the operands are written into the
form's mode fields, index bytes, displacements and immediates, and an
encoding is kept only when cdisasm decodes it again as the same form with
the same length and operands. Of the forms that fit, the shortest wins.

## Processors

| Name | cdisasm CPU | objdump |
|---|---|---|
| `ns32032`, `ns32k`, `ns32000` | `CDISASM_NS32K_CPU_NS32032` | `-m ns32k:32032` (= `-m ns32k`) |
| `ns32332` | `CDISASM_NS32K_CPU_NS32332` | none (objdump's `ns32k:32332` is "UNKNOWN") |
| `ns32532` | `CDISASM_NS32K_CPU_NS32532` | `-m ns32k:32532` |

objdump decodes the same instruction set for 32032 and 32532, so all three
CPUs accept every form.

## Syntax

What GNU objdump prints (`movd 4(r1), r0`, `addqd -1, tos`,
`movf $1.5, f0`, `save [r0,r6]`), little-endian opcodes:

- General operands: `rN`/`fN` (the operand's type picks r or f), `disp(rN)`,
  `disp2(disp1(fp|sp|sb))`, `disp(fp|sp|sb)`, `disp(pc)` (a displacement),
  `@addr` (absolute), `EXT(disp1) + disp2`, `tos`, `$imm`, and a bare
  expression, which is a PC-relative target address (`movd 0x1010, r0`).
  Scaled index: `base[rN:b|w|d|q]`.
- Immediates: integers (`$-1`, `$0x100`); for float operands also
  `$1.5`, `$-0.125`, `$1e+10`.
- Branch, `bsr`, `acb` and `cxp` operands are target addresses (objdump
  prints `cxp` PC-relative too); `ret`/`rett`/`rxp`/`enter` take numbers.
  `br` is accepted for objdump's `but`.
- Lists as objdump prints them: `save [r0,r1]` / `restore [r0,r1]`,
  string options `[b]`, `[w]`, `[u]`, `[b,w]`, `[b,u]`, `setcfg [c,m,f,i]`,
  `cinv [a,i,d], r0`; `lpr`/`spr` names `us dcr bpc dsr car fp sp sb usp cfg
  psr intbase mod`, `lmr`/`smr` names `mcr msr tear ptb0 ptb1 ivar0 ivar1`;
  `movm`/`cmpm` lengths in elements; `ins`/`ext`/`inss`/`exts` offset and
  length as objdump prints them (`inssb r0, r1, 3, 5`).
- Displacements take the shortest encoding (1, 2 or 4 bytes) when the
  expression is a number and 4 bytes when it names a symbol, so label
  references need no relaxation.
- objdump's own texts assemble back, so every decoded instruction does:
  `$<undefined>` (an immediate-mode operand that is not read: no bytes),
  `reserved` (mode 10011), `<<invalid float 0x...>>` /
  `<<invalid double 0x...>>`, `undefined` register and option names, and
  `r0[r0:s][rN:t]` (a scaled index whose base is a scaled index; objdump
  prints it without the inner byte).
- Absolute operands: xxasm reads `@expr` as the address. objdump prints the
  displacement's decimal digits as if they were hexadecimal (`@1286` is
  printed `@0x1286`, `@0x1234` is printed `@0x4660`), so its absolute
  operands do not assemble back literally; the audits below write them as
  `@<displacement>`.
- `sfsr` with a scaled index: objdump takes the base mode from the index
  register field and the top opcode bits, so only bases whose mode >> 2 is
  the index register are accepted (anything else would not decode back).
- Errors: an immediate in a written or address operand, quick values
  outside -8..7, displacements outside 30 bits, f registers in integer
  operands and r registers in float ones, unknown names, `[w,u]`.

## Checks

- `cdisasm/tests/test_ns32k.c`: decoder texts (77 inputs x 3 CPUs, from
  objdump), operands, flags, displacement encodings, truncation, CPU names
  and form-table sanity.
- `cdisasm/tools/validation/ns32k_objdump_diff.py`: cdisasm vs objdump on
  every form x every pair of addressing modes, every 2-byte opcode, every
  3-byte opcode of the 0xE formats, and random inputs, for `ns32k:32032` and
  `ns32k:32532`.
- `tests/test_ns32k.c`: 111 syntax, processor, label and error checks.
  There is no NS32000 GNU assembler in the oracle build (the ns32k gas
  build failed), so each encoding was checked by disassembling it with
  objdump.
- `tests/test_ns32k_catalog.c` (decode, print, assemble, compare): every
  form with every addressing mode in each general operand, plus random
  inputs, on all three CPUs.
- `cdisasm/tools/ns32k/objdump_xcheck.py`: the xxasm cross-check without
  an assembler: objdump disassembles patterned and random inputs, xxasm
  assembles objdump's text at the same address, and objdump must print the
  same text for xxasm's bytes. cdisasm is not involved.

The counts of the last runs are in the work report.
