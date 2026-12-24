# HP PA-RISC backend coverage

`src/xxasm_hppa.c` assembles HP PA-RISC 1.0, 1.1, 2.0 and 2.0W from the forms
of cdisasm's PA-RISC table (`cdisasm/tools/data/hppa/hppa_opcodes.txt`, 292
forms: 173 PA-RISC 1.0, 20 PA-RISC 1.1, 99 PA-RISC 2.0). It has no table of
its own: an instruction is matched against the printed templates of the
forms with its mnemonic, every operand is written into the form's bit
fields and must be held exactly, and the word must decode again, as that
form, on the selected level. Output is big-endian.

## Processors

| Name | cdisasm CPU | Instructions |
|---|---|---|
| `hppa1.0`, `hppa` | `CDISASM_CPU_HPPA_10` | PA-RISC 1.0 |
| `hppa1.1` | `CDISASM_CPU_HPPA_11` | + PA-RISC 1.1 (FP double word, fmpyadd/fmpysub, ...) |
| `hppa2.0`, `parisc` | `CDISASM_CPU_HPPA_20` | + PA-RISC 2.0 (narrow, 32-bit addresses) |
| `hppa2.0w`, `hppa64` | `CDISASM_CPU_HPPA_20W` | PA-RISC 2.0 wide (64-bit addresses) |

The GNU as directive `.level 1.0|1.1|2.0|2.0w` selects the level too.

## Syntax

- What GNU objdump prints (`ldw 4(sr2,r1),r2`, `fcpy,dbl fr4,fr5`,
  `b,l 0x124,rp`) and what GNU as reads (`ldw 4(%sr2,%r1),%r2`). The `%` is
  optional. Register names: `r0-r31`, `rp dp sp ret0 ret1 arg0-arg3 mrp`,
  `fr0-fr31` with `L`/`R` halves, `fpe0-fpe7`, `sr0-sr7`, `cr0-cr31` and
  their names (`sar`, `iva`, `eiem`, `pcsq`, ...).
- Branch targets are addresses: a number, a label, `$+N` or GNU's `.+N`.
  Narrow levels wrap them to 32 bits; 2.0W does not.
- `L%x`/`R%x` give the left 21 and right 11 bits of a value. `addil` may
  leave out its implied `r1`, as GNU as writes it.
- `b,l target,rp` uses the 22-bit form on PA-RISC 2.0, as GNU as does.
- Displacements: PA-RISC 2.0's 16-bit displacements are accepted on every
  level, as GNU objdump prints them; GNU as allows only 14 bits on narrow
  levels.
- Forms that GNU objdump names by bits outside the operands (fcnv against
  fcnvff/fcnvxf/fcnvfx/fcnvfxt, a missing FP format) get those bits set so
  that the word decodes as the printed name.
- Not assembled: the 7 placeholder forms (`CDISASM_HPPA_FORM_QUIRK`, for
  example `cldw,o` whose displacement GNU objdump drops) and texts with
  `(null)` completers. No relocation operators beyond `L%`/`R%`, no macros.

## Checks

- `tests/test_hppa.c`: 76 syntax, level, range, alias, label and error
  checks; encodings from GNU as 2.47 (`hppa-linux-gnu-as`).
- `tests/test_hppa_catalog.c` (decode, print, assemble, compare): every
  form, 16 samples, in four print styles (HEX_PREFIX with or without
  PERCENT and NUMERIC) on hppa2.0 and hppa2.0w: 32,548 passes, 3,756
  equivalent words, 1,072 placeholders, 0 gaps, 0 mismatches.
- `cdisasm/tools/hppa/gas_xcheck.py`: cdisasm text in GNU as syntax
  assembled by xxasm and by GNU as 2.47 (16 samples per form, seed 3).
  hppa2.0: 4,572 lines, 3,801 byte-identical, 0 unexplained; hppa2.0w:
  4,025 byte-identical, 0 unexplained. The rest: placeholder texts (110),
  GNU as rejecting the text (452 / 215: 16-bit displacements on narrow
  levels, `,bc` completers, `%cr3`/`%cr4`/`%cr6`, `uxor,nwc`, ...), blank FP
  formats (139), fcnv naming (58), `,ma 0(...)` written by GNU as with the
  short-displacement form (4), the R half of a dbl operand (1) and the same
  text from two encodings (7 / 20).
