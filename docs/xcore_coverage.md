<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# XCore backend coverage

`src/xxasm_xcore.c` assembles XMOS XCore (XS1) from the forms of cdisasm's
XCore table (`cdisasm/tools/data/xcore/xcore_forms.txt`, 209 forms, written
by `cdisasm/tools/xcore/make_forms.py`). It has no table of its own: the
operand text is matched against each form's printed template, operands are
parsed by kind, the register fields are packed in the form's encoding and
the word must decode again as that form. Halfwords are little-endian; a
32-bit instruction is its first halfword, then the second.

## Processors

| Name | Instructions |
|---|---|
| `xcore`, `xs1b-generic` | every form (LLVM 21 has one XCore CPU, `xs1b-generic`, and no features) |

## Syntax

What llvm-objdump-21 prints:

- 3R / 2RUS: `add r1, r2, r3`, `add r0, r0, 1`, `ldw r1, r2[r3]`, `stw r1, r2[3]`,
  `shl r9, r2, 7` (a bit position: 1..8, 16, 24, 32), `set t[r11]:r1, r10`.
- 2R / RUS / 1R / 0R: `init t[r2]:pc, r1`, `getst r1, res[r2]`, `outct res[r9], 6`,
  `sext r9, 6`, `edu res[r5]`, `set sp, r5`, `bla r5`, `waiteu`, `ldw spc, sp[1]`.
- RU6 / U6 / U10: `ldw r0, dp[5]`, `stw lr, sp[63]`, `ldc r1, 5`, `bt r5, -5`, `bu 5`,
  `entsp 5`, `getsr r11, 5`, `bl -5`, `ldap r11, 5`, `bla cp[5]`, `ldw r11, cp[5]`.
- An immediate above 63 (above 1023 for U10) takes the PFIX-prefixed 32-bit
  form: `ldc r1, 64`, `bl 1024`, up to 65535 (1048575).
- Long forms: `xor r2, r2, r0`, `ashr r2, r2, 32`, `ldaw r2, r2[-0]`, `lda16 r2, r2[-r0]`,
  `outpw res[r2], r2, 32`, `byterev r9, r5`, `init t[r11]:lr, r0`, `set ps[r11], r0`,
  `crc8 r5, r1, r2, r3`, `maccu r1, r5, r2, r3`, `ladd r1, r1, r2, r3, r1`,
  `ldivu r1, r1, r1, r2, r3`, `lmul r1, r0, r2, r3, r0, r0`.
- Registers: `r0`-`r11`, `cp`, `dp`, `sp`, `lr`. Mnemonics and registers are case-insensitive.
- Branch, call and `ldap` operands are the printed displacements in
  halfwords (negative backward), not targets, because llvm-objdump prints
  them that way. Labels can be used in expressions, but the value is used
  as the displacement.
- Where two encodings print the same text, the first form in the table is
  used: the 16-bit form before the PFIX form, `ldw r11, cp[5]` as RU6,
  bit position 32 as field 11 (field 0 also prints 32), a backward
  displacement of 0 as the forward form.

## Checks

- `tests/test_xcore.c`: 78 syntax, PFIX, bit position, data and error
  checks. The expected bytes were checked with llvm-objdump-21, because
  llvm-mc 21 has no XCore assembly parser.
- `tests/test_xcore_catalog.c` (decode, print, assemble, compare): every
  form. With `--samples 64` and seeds 1-3: about 13,376 texts per seed,
  0 gaps, 0 mismatches, 100-101 "equivalent".
- `cdisasm/tools/xcore/llvm_xcheck.py`: this replaces an llvm-mc cross-check.
  cdisasm text is assembled by xxasm, and llvm-objdump-21 decodes the bytes.
  Seeds 1 and 2: 19,864 and 19,890 texts. llvm-objdump printed the
  assembled text for all of them, 0 different.
