# SuperH backend coverage

`src/xxasm_sh.c` assembles Hitachi/Renesas SuperH: SH-1, SH-2, SH-2E, SH-2A
(with its 32-bit forms), SH-DSP, SH-3, SH-3E, SH3-DSP, SH-4, SH-4A,
SH4AL-DSP and the no-FPU / no-MMU variants, in both byte orders. It has no
table of its own: it matches the source against the templates of cdisasm's
SuperH form table (`cdisasm/tools/data/sh/sh_forms.txt`, 495 forms in three
spaces: 16-bit words, SH-2A 32-bit words, SH-DSP ALU halves), writes each
operand into the form's bit fields, and accepts an encoding only when every
field holds its operand exactly and cdisasm decodes the bytes again, on the
selected processor, as the same form (or a form with the same text and
operands).

The form table was derived from GNU objdump 2.47's output, run as a black
box (`cdisasm/tools/sh/probe.py`, `cdisasm/tools/sh/infer.py`); no binutils
source or table was used. Facts on addressing (the `(PC & ~3) + 4` base of
`mov.l @(disp,PC)` and `mova`) are from the Renesas SH programming manuals.

## Processors

One CPU id per machine GNU objdump distinguishes (`cdisasm_sh.h`, group
`0x00170000`). Each name is little-endian; append `eb` for big-endian (`el`
is accepted too). `processor CPU_ID, 0x100` is big-endian, `endian big` /
`endian little` switches.

| Name | CPU | Name | CPU |
|---|---|---|---|
| `sh` (`sh1`) | SH-1 | `sh4` | SH-4 |
| `sh2` | SH-2 | `sh4a` | SH-4A |
| `sh2e` | SH-2E (SH-2 + FPU) | `sh4al-dsp` | SH4AL-DSP |
| `sh-dsp` | SH-DSP | `sh4-nofpu` | SH-4 without FPU |
| `sh3` | SH-3 | `sh4-nommu-nofpu` | SH-4 without MMU or FPU |
| `sh3-nommu` | SH-3 without MMU | `sh4a-nofpu` | SH-4A without FPU |
| `sh3-dsp` | SH3-DSP | `sh2a` | SH-2A with FPU |
| `sh3e` | SH-3E | `sh2a-nofpu` | SH-2A without FPU |
| `sh2a-nofpu-or-sh4-nommu-nofpu` | common subset | `sh2a-or-sh4` | common subset |
| `sh2a-nofpu-or-sh3-nommu` | common subset | `sh2a-or-sh3e` | common subset |

## Syntax

- What GNU objdump prints: `mov.l @(4,r5),r1`, `mov.l @r15+,r14`,
  `sts.l pr,@-r15`, `fmov.d @(0,r0),dr0`, `movi20 #86016,r1`,
  `padd a1,m1,a0g movx.w @r4,x0 movy.w @r6,y0`. Spaces around `, ( ) @ + -`
  are free; mnemonics and register names are not case-sensitive.
- PC-relative operands (`bra bsr bt bf bt.s bf.s`, `mov.w`/`mov.l` from
  memory, `mova`, `ldrs`, `ldre`) are the target address, as objdump prints
  it (`bra 0x1004`, `mov.l 0x108,r1`); a label, `$` or `.` (the address of
  the instruction) works the same way (`bra .+4`). Out-of-range,
  misaligned and backward (`mov.w`, `mov.l`, `mova`) targets are errors.
- `!` starts a comment, so objdump's ` ! datum` after PC-relative loads is
  ignored. `.word` is 2 bytes, `.long` 4, in the selected byte order.
- 8-bit signed immediates also take their bit pattern (`mov #255,r1` is
  `mov #-1,r1`), as GNU as does.
- SH-2A: a load/store whose displacement the 16-bit form reaches gets the
  16-bit form (`mov.l @(60,r1),r2`), a larger one the 32-bit form
  (`mov.l @(64,r1),r2`), as GNU as does.
- SH-DSP: an ALU operation alone or followed by X/Y data moves is a 32-bit
  parallel word; data moves alone are a 16-bit word. `nopx` and `nopy` may
  be written or left out. Of the ALU encodings that print the same text
  (objdump prints `prnd` for 0x98xx and 0x99x0), the lowest is used, as GNU
  as does.
- Not supported: GNU as's `@(disp,pc)` operands, its `fmov.s`/`fmov.d`
  spellings of the 16-bit `fmov` forms (objdump prints `fmov fr..`), its
  macros and relaxation, and relocation operators.
- Not assembled (objdump artifacts, flagged `QUIRK` in cdisasm): the
  `pcmp` texts objdump prints for three X/Y move encodings, the
  `.word 0x... pmuls ...` text of the 0x4000-0x4FFF ALU halves, and
  parallel words with an undefined half.

## Checks

- `tests/test_sh.c`: 93 syntax, byte-order, PC-relative, SH-2A, SH-DSP,
  processor and error checks; encodings from GNU as 2.47
  (`sh-elf-as -isa=CPU -little`, `objcopy -O binary`), except movi20 (GNU
  as 2.47 stops with an internal error on it; bytes from objdump).
- `tests/test_sh_catalog.c` (decode, print, assemble, compare): every form
  but the 8 artifacts/pseudo forms (487 forms), on every machine that has
  it, both byte orders. `--samples 30` with seeds 1, 2 and 3: 236,988,
  237,103 and 237,012 passes; 4,801, 4,748 and 4,766 equivalent; 24
  shorter; 0 gaps and 0 mismatches. Words
  that come back different but print the same text are counted as
  equivalent (bits objdump ignores in SH-DSP ALU halves, register tables
  with repeated names) or shorter (SH-2A 32-bit forms with a displacement
  the 16-bit form reaches).
- `cdisasm/tools/sh/gas_xcheck.py`: cdisasm-printed text of 12 samples per
  form and machine (all 20 machines, both byte orders: 96,744 lines per
  seed) assembled by xxasm and by GNU as 2.47 (`-isa=MACHINE`,
  `objcopy -O binary`). Seeds 1 and 2: xxasm reproduces every line (the
  original bytes or bytes that print the same text), and its bytes equal
  GNU as's on every line GNU as accepts (92,179 and 92,194 lines). GNU as
  rejects 2,737 and 2,751 lines: SH-DSP texts with a register field objdump
  prints as a number (`movs.w @-r4,0x0`), SH-DSP operand combinations its
  operand checks refuse (`dct pabs m0,x0`, `pswap` on sh-dsp), and
  movi20/movi20s, which are not given to it (internal error).
- cdisasm: `tools/validation/sh_objdump_diff.py` compares the decoder with
  GNU objdump on all 65,536 16-bit words per machine and byte order, the
  SH-2A 32-bit and SH-DSP parallel forms by field sweeps, and random words:
  15,653,874 objdump lines, 0 differences (binutils 2.47; the Debian
  objdump 2.47.50 gives 0 differences too).
