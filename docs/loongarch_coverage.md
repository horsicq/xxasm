# LoongArch backend coverage

`src/xxasm_loongarch.c` assembles LoongArch (LA64 and LA32) from the forms of
cdisasm's LoongArch table (`cdisasm/tools/data/loongarch/loongarch_opcodes.txt`,
2,031 forms). It has no table of its own: every encoding is written into the
form's bit fields, must hold each operand exactly, and must decode again on
the selected processor.

## Processors

| Name | Instructions |
|---|---|
| `loongarch64`, `la64` | every form, every extension |
| `loongarch32`, `la32` | the forms LA32 has (no 64-bit integer forms: 189 forms fewer) |
| `la464` | base, F, D, LSX, LASX, LBT, LVZ (Loongson 3A5000) |
| `la664` | la464 + LoongArch v1.1: FRECIPE, LAM-BH, LAMCAS, SC.Q, LLACQ/SCREL (3A6000) |
| `la64-base` | the base integer forms only |

## Syntax

- What llvm-objdump and GNU objdump print: `add.d $a0, $a1, $a2`,
  `ld.d $a0, $sp, 8`, `xvpermi.q $xr1, $xr2, 3`, `fsel $fa0, $fa1, $fa2, $fcc7`.
- Registers: ABI names (`$zero $ra $tp $sp $a0-$a7 $t0-$t8 $r21 $fp/$s9 $s0-$s8`,
  `$fa0-$fa7 $ft0-$ft15 $fs0-$fs7`), numbers (`$r4`, `$f11`), `$vrN`, `$xrN`,
  `$fccN`, `$fcsrN`, `$scrN`. The `$` may be left out.
- Branch operands: a plain number is the byte offset, as disassemblers print
  it (`beq $a0, $a1, 16`). An expression with a label or the location
  counter is the target address (`bl func`, `b $+8`).
- Immediates must be in the field's range, as LLVM checks it: no
  hexadecimal bit patterns for signed fields (`lu52i.d $a0, $a1, 0x800` is
  an error), no negative values for unsigned ones.
- Aliases that the disassembler prints: `nop`, `move`, `ret`, `jr`, `blez`,
  `bgez`, `bltz`, `bgtz`, `rdcntid.w`, `rdcntvl.w`, `rdcntvh.w`. Also GNU's
  swapped-operand branches `bgt`, `ble`, `bgtu`, `bleu`.
- Not supported: relocation operators (`%pc_hi20(sym)`, `%abs_lo12`, ...)
  and the macro instructions `li.w`, `li.d`, `la`, `la.pcrel`, `la.got`,
  `call36`, `tail36`.
- Accepted though LLVM's assembler rejects them, so that every
  disassembled word assembles back: `bstrins`/`bstrpick` with msb < lsb,
  and AM* atomics whose rd equals rj or rk.

## Checks

- `tests/test_loongarch.c`: 49 syntax, alias, branch, processor and error
  checks; encodings from `llvm-mc -triple=loongarch64 -show-encoding`.
- `tests/test_loongarch_catalog.c` (decode, print, assemble, compare): every
  form, in four print styles (ABI or numeric names, with or without
  aliases), on LA64 and LA32. `--samples 30` with seeds 2, 3 and 4 gives
  464,760 passes per seed, 0 gaps, 0 mismatches.
- `cdisasm/tools/loongarch/mc_xcheck.py SEED`: cdisasm text assembled by
  xxasm and by llvm-mc 21. Seeds 1 to 3: 289,944 texts byte-identical.
  It leaves out the texts LLVM's assembler rejects (above).
- No GNU binutils oracle yet: `binutils-loongarch64-linux-gnu` is not
  installed.
