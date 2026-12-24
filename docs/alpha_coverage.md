# DEC Alpha backend coverage

`src/xxasm_alpha.c` assembles DEC Alpha (AXP) code from the forms of
cdisasm's Alpha table (`cdisasm/tools/data/alpha/alpha_opcodes.txt`, 764
forms, 638 mnemonics). It has no table of its own: every operand is written
into the form's bit field, must fit it exactly, and the word must decode
again, on the selected processor, to the same form (or to an alias of it).
Code is little-endian 32-bit words. Build switch: `XXASM_ENABLE_ALPHA`
(needs cdisasm with `USE_ARCH_ALPHA`).

The table was derived by running GNU objdump 2.47 as a black box
(`cdisasm/tools/alpha/derive.py`, `discover.py`, `fixforms.py`); no
binutils source or table was read. Facts on the extensions come from the
Alpha Architecture Handbook.

## Processors

One cdisasm CPU id per objdump machine. The CPUs differ only in the
PALcode-mode instructions of opcodes 0x19, 0x1B, 0x1D, 0x1E and 0x1F, as in
objdump.

| Name | CPU id | Instructions |
|---|---|---|
| `alpha` | `CDISASM_ALPHA_CPU_ALPHA` | base, BWX, MAX, FIX, CIX, CALL_PAL (objdump `-m alpha`); opcodes 0x19 ... 0x1F print as `pal19` ... `pal1f` |
| `ev4` | `CDISASM_ALPHA_CPU_EV4` | + the 21064 hw_* instructions (`-m alpha:ev4`) |
| `ev5`, `ev56`, `pca56` | `CDISASM_ALPHA_CPU_EV5` | + the 21164 hw_* instructions (`-m alpha:ev5`) |
| `ev6`, `ev67` | `CDISASM_ALPHA_CPU_EV6` | + the 21264 hw_* instructions (`-m alpha:ev6`) |

`ev56`, `pca56` and `ev67` are names of the ev5 and ev6 ids. objdump
decodes BWX, MAX, FIX and CIX on every machine, so every processor here
accepts them; GNU as restricts them by `-m` option (BWX from ev56, MAX from
pca56, FIX and CIX from ev6), xxasm does not.

## Syntax

- What objdump prints, which is also GNU as syntax with numeric registers:
  `ldq t0,8(sp)`, `addq t0,0x10,t1`, `cpys $f1,$f2,$f3`, `call_pal 0x83`,
  `callsys`, `hw_mfpr t0,0x10`, `addt/sud $f1,$f2,$f3`.
- Registers: software names (`v0 t0-t12 s0-s5 fp a0-a5 ra pv at gp sp
  zero`), numbers (`$0-$31`, `$f0-$f31`), any case, `$` optional on names.
- Branch and jump-hint operands (br, bsr, b<cond>, fb<cond>, the hint of
  jmp/jsr, the hw_jmp/hw_jsr displacement) are target addresses, as objdump
  prints them (`br 0x1004`, `jsr ra,(t12),0x2000`); a label works the same
  way. GNU as differs: there a plain number is a byte displacement and only
  a label expression is a target.
- ret/jcr hints and other unsigned fields (literals, PAL functions, IPR
  numbers) are numbers in their field's range; displacements are signed.
- Aliases that objdump prints: `nop`, `unop`, `fnop`, `mov`, `clr`, `not`,
  `negl`, `negq`, `sextl`, `fmov`, `fneg`, `fabs`, `fclr`, `br` without
  `zero`, `ret`, `jmp (reg)`, `implver`, the OSF/1 CALL_PAL names (`halt`,
  `draina`, `bpt`, `bugchk`, `callsys`, `imb`, `rduniq`, `wruniq`,
  `gentrap`), ... The general forms assemble too (`or zero,t0,t1`).
- GNU as names that objdump prints differently: `bis` (or), `bic` (andnot),
  `xornot` (eqv), `jsr_coroutine` (jcr).
- `unop` is `ldq_u zero,0(sp)` (0x2FFE0000), the word GNU as writes; the
  decoder prints `unop` for every ldq_u with ra = zero, as objdump does.
- Where objdump ignores bits (operate SBZ bits, the ra/rb fields of trapb,
  excb, mb, wmb, rc, rs, ...), xxasm writes them as zero.
- Not supported: GNU as macros (`ldbu` expansion on ev4, `ldgp`, `ldi`,
  `ldil`, relocation operators `!literal`, `!lituse_base`, `!gprel`, ...).

## Checks

- `tests/test_alpha.c`: 123 syntax, alias, label, processor and error
  checks; 78 encodings come from `alpha-linux-gnu-as -m21264a` (objcopy
  -O binary) and their text from objdump, the rest from as -m21064 /
  -m21164 / -m21264a.
- `tests/test_alpha_catalog.c` (decode, print, assemble, compare): every
  form on each CPU it has, in four print styles (software or numeric
  names, with or without aliases). `--samples 30`: default seed 270,800
  passes and 44,912 equivalents, `--seed 5` 269,792 and 45,724,
  `--seed 7` 270,292 and 45,352; 0 gaps, 0 mismatches each. Equivalents are texts with two encodings (bits
  objdump ignores, `mov t0,t1` = `bis zero,t0,t1`), which reassemble to a
  word cdisasm prints identically.
- `cdisasm/tools/alpha/gas_xcheck.py`: 16 samples per form printed with
  numeric names (with and without aliases), assembled by xxasm and by
  GNU as 2.47 (`-mev67` for non-PALcode forms, `-m21064` / `-m21164` /
  `-m21264a` for ev4 / ev5 / ev6 hw_* forms). Seeds 1 to 3: 24,628 texts
  byte-identical each, 0 differ. GNU as rejects 16 per seed:
  `jmp ($0)` / `jsr ($0)` (the one-operand form with register $0, which
  GNU as does not parse under `.set nomacro`).
