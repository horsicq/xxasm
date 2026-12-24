<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# VE backend coverage

`src/xxasm_ve.c` assembles NEC SX-Aurora VE (Vector Engine) code from the
forms of cdisasm's VE table (`cdisasm/tools/data/ve/ve_forms.txt`, written by
the inference scripts in `cdisasm/tools/ve/`). It has no table of its own.
Each form lists the operand printers llvm-objdump uses. The operands are
matched to those printers and parsed back into their fields, and the word
must decode again as that form. A word may also decode as an earlier form,
when the bits llvm-objdump does not print are 0, but only if that form
prints the same text. Words are 64-bit and stored little-endian.

## Processors

| Name | Instructions |
|---|---|
| `ve`, `sx-aurora` | every form: scalar, control and vector (LLVM 21 has one VE CPU, `generic`, and one feature, `vpu`; the feature does not change what llvm-objdump or llvm-mc accept) |

## Syntax

What llvm-objdump-21 `--triple=ve` prints:

- Scalar: `ld %s1, 8(%s2, %s3)`, `lea %s0, -8(, %s9)`, `lea %s1, 67108856(, %s2)`,
  `adds.l %s1, %s2, (63)0` (an M immediate: `(m)0` / `(m)1`),
  `cmov.l.eq %s40, %s36, %s39`, `fadd.q %s10, 2, (4)1`, `bswp %s57, %s12, 74`,
  `pfch 1573383053(%s32, %s13)`, `lhm.b %s16, -8264765()`, `smir %s60, %pmc0`.
- Control: `brlt.l 36, 63, -301439136`, `braf.l 37`, `baf.l 4(, %s2)`, `bsic %s0, 16`,
  `nop`, `monc.hdb`, `fencec 3`.
- Vector: `vadds.l %v1, %s2, %v3, %vm4`, `vld.nc %v0, 0, 0`, `vbrdu %v55, -30, %vm4`,
  `vgt %v59, %v1, 5, 45, %vm10`, `vsld %v20, (%v15, %v0), 86, %vm11`,
  `lsv %v29(%s18), %s57`, `lvs %s35, %v43(19)`, `pvfnmsb.up %v0, %v0, 47, %vix, %vm6`.
- Registers: `%s0`-`%s63` (also `%fp` `%lr` `%sp` `%outer` `%tp` `%got` `%plt`
  `%info`, the names llvm-mc accepts), `%v0`-`%v63`, `%vix`, `%vm0`-`%vm15`, and
  `%usrcc` `%psw` `%sar` `%pmmr` `%pmcr0`-`%pmcr3` `%pmc0`-`%pmc14`.
- A mask `%vm0` may be left out where llvm-objdump leaves it out. So may a
  zero first comparand of `b*`/`br*` (`braf.l 37`).
- Branch operands are the printed displacement (BCR) or address
  expression, not a target. Labels can be used in expressions, but the
  value is used as printed.
- Mnemonics and registers are case-insensitive. Numbers may be hexadecimal
  or expressions. An imm32 may be spelled unsigned (`0xfffffff8`).

## Checks

- `tests/test_ve.c`: 46 checks. 28 encodings come from
  `llvm-mc-21 -triple=ve -show-encoding`. 4 texts llvm-mc rejects
  (`bswp` with an immediate, `fidcr`, `brlt.l` with an immediate
  comparand, `vgt` with an immediate) use the words llvm-objdump-21 prints
  them from. The rest are spelling variants, labels and 9
  errors: registers out of range (`%s64`, `%v64`, `%vm16`), an imm32 or M
  immediate out of range, an extra operand, an unknown mnemonic, a
  misaligned instruction and an undefined label.
- `tests/test_ve_catalog.c` (decode, print, assemble, compare): every
  form of the table, 4 samples each. Seed 1: 40,425 forms, 40,401
  sampled, 104,692 texts pass, 56,890 "equivalent", 0 gaps, 0 mismatches.
  Seed 7: 40,402 sampled, 104,640 pass, 56,939 equivalent, 0 gaps, 0
  mismatches. "Equivalent" means a different word that prints the same
  text, from bits llvm-objdump does not print. The forms that are never
  sampled are those whose sampled words all decode as an earlier form.
- `cdisasm/tools/ve/mc_xcheck.py`: cdisasm text assembled by xxasm and by
  llvm-mc 21.
  - Seed 1: 119,832 texts; 102,787 byte-identical and 1,301 where
    llvm-mc's word prints the same text; 0 different.
  - Seed 2: 119,816 texts; 102,757 identical, 1,299 same text, 0 different.
  - Not compared: the texts llvm-mc rejects (15,744 and 15,760). About
    90% of them are branch forms its parser does not take: `bat*`/`brat*`
    mnemonics, the `.d`/`.s` forms of `baf`/`bat`, and immediate or
    omitted comparands.
