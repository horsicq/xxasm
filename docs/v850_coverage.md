<!-- Copyright (c) 2026 hors<horsicq@gmail.com> -->
# V850 backend coverage

`src/xxasm_v850.c` assembles the Renesas/NEC V850 family (V850, V850E/E1,
V850E2, V850E2V3, V850E3V5 = RH850) from the forms of cdisasm's V850 table
(`cdisasm/tools/data/v850/v850_forms.txt`, 315 forms after expansion,
253 mnemonics). It has no table of its own: each operand is parsed by the
kind the form gives it and written into the form's fields, and an encoding
is accepted only when cdisasm decodes the bytes again, for the selected
processor, as the same mnemonic with the same operands
(`cdisasm_v850_decode`, operand by operand).

The table was written from the Renesas V850 / V850E / V850E2 / V850E2V3 /
RH850 (V850E3V5) architecture manuals (instruction formats I-XIV) and
checked against GNU binutils 2.47 (`all-objdump -m v850 ... v850e3v5` and
`v850-elf-as`, run as black boxes only: `cdisasm/tools/v850/probe.py`,
`cdisasm/tools/validation/v850_objdump_diff.py`,
`cdisasm/tools/v850/as_xcheck.py`). No binutils source or table was used.

## Processors

The CPU ids are the machine classes objdump distinguishes; objdump decodes
`v850-rh850` as `v850`, `v850e1` as `v850e` and `v850e2v4` as `v850e3v5`.

| Name | CPU id | Forms | Instructions |
|---|---|---|---|
| `v850`, `v850-rh850` | 0x001A0000 | 79 | V850 |
| `v850e`, `v850e1` | 0x001A0001 | 125 | + V850E (prepare/dispose, callt, switch, mul/div, bsw, sld.bu/hu, ...) |
| `v850e2` | 0x001A0002 | 161 | + V850E2 (48-bit jr/jarl/jmp disp32, ld/st disp23, sch*, adf/sbf, divq, mac, caxi, ...) |
| `v850e2v3` | 0x001A0003 | 249 | + FPU (single and double), syscall, synce/m/p, rie, the maddf family |
| `v850e3v5`, `v850e2v4` | 0x001A0004 | 309 | + RH850 (loop, b<cond> disp17, bins, rotl, ld.dw/st.dw, cache/pref, pushsp/popsp, hvcall, TLB, ldsr/stsr selID, fmaf family) |

An instruction the processor does not have is an error ("not available on
..."). Mode must be 0. Code and data are little-endian.

## Syntax

What objdump prints, which is also v850-elf-as's syntax (except where noted):

- `ld.w -4[sp], r10`, `st.b r1, 3[r2]`, `sld.bu 3[ep], r1`, `jmp [lp]`,
  `jarl 0x1000, lp`, `prepare {r20 - r21, lp}, 4, sp`,
  `dispose 4, {r20 - r29, lp}, lp`, `setf nz, r1`, `cmov lt, -1, r1, r2`,
  `cmpf.s olt, r1, r2, 0`, `pushsp r1-r5`, `bins r1, 16, 1, r2`,
  `cache chbii, [r1]`, `ldsr r1, psw` (V850E3V5: `ldsr r1, psw, 0`).
- Registers `r0`-`r31`, `zero` (r0), `hp` (r2), `sp` (r3), `gp` (r4),
  `tp` (r5), `ep` (r30), `lp` (r31); `vr0`-`vr31`. Case is ignored.
- Branch, call and loop targets are absolute expressions (numbers, labels).
  NOTE: v850-elf-as reads a plain *number* as a displacement
  (`jr 0x100` at 0x10 goes to 0x110 in gas, to 0x100 in xxasm and objdump's
  listing); labels mean the same in both.
- Condition and system register names: objdump's "a/b" names whole or any
  part (`c/l`, `c`, `l`; `psw/vmtid`, `psw`, `vmtid`; `olt/uge`, `olt`);
  system registers, cache and prefetch operations also by number. A
  V850E3V5 system register with selID != 0 is printed by cdisasm (and taken
  by xxasm and gas) as its number: `ldsr r1, 5, 1`.
- gas branch spellings `bc`, `bz`, `bnc`, `bnz`, `bt` = `bl`, `be`, `bnl`,
  `bne`, `br`.
- `dispose imm, {list}` without the jump register is `..., r0`; a V850E3V5
  `ldsr`/`stsr`/`ldtc.sr`/... without the selID takes 0.
- `divhn`/`divhun`/`divn`/`divun`/`sdiv*n` take the shift count objdump
  prints (32 - 2 * field); `bins` takes position and width (the width as
  objdump prints it, an unsigned 64-bit number for msb < lsb encodings).

The shortest form that holds the operands is used, else the first of the
table: `jr`/`jarl` disp22 before disp32, `ld`/`st` disp16 before disp23,
`b<cond>` disp9 before disp17 (V850E3V5), `mov imm5` before `mov imm32`,
`prepare` imm16 before imm16 << 16 before imm32.

Differences from v850-elf-as 2.47:

- gas needs `-mextension` for divhn/divhun/divn/divun/sdivhn/sdivhun/sdivn/
  sdivun, roundf.*, macacc/macuacc/ldacc/staccl/stacch; xxasm always takes
  them on the processors objdump decodes them for.
- An odd displacement of ld.h / ld.hu / st.h / st.w disp23 (48-bit form):
  gas clears bit 0; xxasm keeps the value (objdump prints it back).
- A jr/jarl/b<cond> target out of the short form's reach: gas keeps the
  short form and drops the high bits (`bne 0x200` -> `8a 05`, a branch to
  itself); xxasm takes the long form (V850E2+ disp32, V850E3V5 disp17) or
  reports the error.
- V850E3V5 `br` beyond disp9: gas writes `jr` disp22, xxasm the `br` disp17
  objdump names (both 4 bytes).
- xxasm takes objdump's "a/b" names, `, r0` after a dispose list, and the
  same text with any of the a/b parts; gas takes single names only and
  rejects `r0` in dispose.
- Data is not reordered or relaxed by sections; `align`/`org` are xxasm's.

## Checks

- `tests/test_v850.c`: 197 checks. 150 are v850-elf-as 2.47 encodings of
  the same line assembled alone at address 0 (`-mv850` ... `-mv850e3v5`);
  29 are checked against objdump instead (objdump spellings, absolute
  targets at other addresses, labels, size selection, and the three
  encodings gas gets wrong, see above); 18 are errors.
- `tests/test_v850_catalog.c` (decode, print, assemble, compare; each form
  on the newest processor that has it): every form. `--samples 64`, seeds
  1, 3, 5: 19,647 / 19,662 / 19,683 texts give the same bytes,
  513 / 498 / 477 equivalent (bits the instruction ignores, or the same
  operand values printed another way, such as mov imm32 with a value
  that fits imm5), 0 gaps, 0 mismatches, all 315 forms sampled. The ctest
  runs 32 samples per form (9,818 pass, 262 equivalent).
- `cdisasm/tools/v850/as_xcheck.py`: cdisasm texts of random byte strings
  valid for the processor plus 16 fillings of every form, assembled by xxasm
  and by v850-elf-as 2.47 -mextension (`objcopy -O binary -j .text`),
  about 21,000-25,000 texts per run, seeds 1, 2, 3 for `v850`, `v850e`,
  `v850e2`, `v850e2v3`, `v850e3v5` and seed 1 for `v850e1`, `v850e2v4`:
  - `v850` / `v850e` / `v850e1`: every text identical (21,292 / 22,027 /
    22,027 at seed 1);
  - `v850e2` seed 1: 22,604 texts, 22,538 identical, 30 gas-odd-disp,
    36 gas-wraps; `v850e2v3`: 24,021, 23,955, 30, 36;
  - `v850e3v5` (= `v850e2v4`) seed 1: 24,973 texts, 24,889 identical,
    30 gas-odd-disp, 18 gas-br-jr, 36 gas-wraps; seeds 2 / 3: 24,885 /
    24,892 identical;
  - every run: 0 gas rejects, 0 different, 0 xxasm rejects.
